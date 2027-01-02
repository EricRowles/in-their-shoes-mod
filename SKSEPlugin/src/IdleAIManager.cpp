#include "PCH.h"
#include "IdleAIManager.h"
#include "AliasSwapManager.h"
#include "CombatAI.h"
#include "CombatDonor.h"
#include "Session.h"
#include "ForceGreet.h"
#include "Forms.h"
#include "GameClock.h"
#include "GameUtil.h"
#include "PackageRetarget.h"
#include "PackageUtil.h"
#include "PlayerBusy.h"
#include "PlayerMoveSpeed.h"
#include "Settings.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <span>
#include <string>
#include <utility>

namespace InTheirShoes {

    using namespace PackageUtil;

    // How often the donor's packages are synced to the player while idle AI runs
    constexpr float kPackageSyncSeconds = 1.5f;
    // How long StartNow waits for nothing to block idle AI before it gives up
    constexpr float kStartNowSeconds = 5.0f;

    namespace {
        // The default package list (DPLT) an NPC runs when none of its own packages apply: its own, its template's
        // (when it inherits it), else the game's DefaultMasterPackageList
        RE::BGSListForm* GetDefaultPackageList(RE::TESActorBase* a_base) {
            using UseFlag = RE::ACTOR_BASE_DATA::TEMPLATE_USE_FLAG;
            for (auto* npc = skyrim_cast<RE::TESNPC*>(a_base); npc;) {
                if (npc->defaultPackList) return npc->defaultPackList;
                const bool inherits = npc->UsesTemplate() && npc->actorData.templateUseFlags.all(UseFlag::kAIDefPackList);
                npc = inherits && npc->baseTemplateForm ? npc->baseTemplateForm->As<RE::TESNPC>() : nullptr;
            }
            auto* defaults = RE::BGSDefaultObjectManager::GetSingleton();
            return defaults ? defaults->GetObject<RE::BGSListForm>(RE::BGSDefaultObjectManager::DefaultObject::kDefaultPackList) : nullptr;
        }

        // Menus that stop running idle AI. Others (inventory, magic, map, journal, favorites, the console) only
        // pause its countdown, so the player can manage equipment while idle AI walks (#45). The container, barter,
        // crafting and book menus open from Activate, which already stops it, unless a script opens them.
        bool IsMenuThatStopsIdleAI() {
            static constexpr std::array kMenus = {
                RE::DialogueMenu::MENU_NAME, RE::LoadingMenu::MENU_NAME, RE::RaceSexMenu::MENU_NAME,
                RE::BarterMenu::MENU_NAME, RE::ContainerMenu::MENU_NAME, RE::CraftingMenu::MENU_NAME,
                RE::LockpickingMenu::MENU_NAME, RE::TrainingMenu::MENU_NAME, RE::SleepWaitMenu::MENU_NAME,
                RE::BookMenu::MENU_NAME,
            };
            auto* ui = RE::UI::GetSingleton();
            return ui && std::ranges::any_of(kMenus, [ui](std::string_view a_menu) { return ui->IsMenuOpen(a_menu); });
        }

        // While AI-driven, the player's update skips refreshing the activation prompt (AE 40447), so the last one
        // would stay (#61). The flag brings it back when control returns, even if the target hasn't changed.
        void ClearActivationPrompt(RE::PlayerCharacter* a_player) {
            auto* queue = RE::UIMessageQueue::GetSingleton();
            auto* strings = RE::InterfaceStrings::GetSingleton();
            auto* data = queue && strings ? static_cast<RE::HUDData*>(queue->CreateUIMessageData(strings->hudData)) : nullptr;
            if (data) {
                data->type = RE::HUD_MESSAGE_TYPE::kSetCrosshairTarget;
                data->text = "";
                data->crosshairRef = {};
                data->show = false;
                queue->AddMessage(RE::HUDMenu::MENU_NAME, RE::UI_MESSAGE_TYPE::kUpdate, data);
            }
            // Other mods' prompts (moreHUD, QuickLoot) follow SKSE's event
            if (auto* source = SKSE::GetCrosshairRefEventSource()) {
                const SKSE::CrosshairRefEvent noTarget{};
                source->SendEvent(&noTarget);
            }
            a_player->GetPlayerRuntimeData().playerFlags.shouldUpdateCrosshair = true;
        }

        // Input is matched by user event, so rebinding and controllers work, and only in the gameplay context,
        // where a menu hasn't taken it
        bool InGameplayContext() {
            auto* controlMap = RE::ControlMap::GetSingleton();
            if (!controlMap) return false;
            const auto& contexts = controlMap->GetRuntimeData().contextPriorityStack;
            return !contexts.empty() && contexts.back() == RE::UserEvents::INPUT_CONTEXT_ID::kGameplay;
        }

        RE::BSFixedString UserEventName(const RE::ButtonEvent* a_button) {
            RE::BSFixedString name = a_button->QUserEvent();
            auto* controlMap = RE::ControlMap::GetSingleton();
            if (name.empty() && controlMap) {
                name = RE::BSFixedString(controlMap->GetUserEventName(a_button->GetIDCode(), a_button->GetDevice()));
            }
            return name;
        }

        using UserEvent = RE::BSFixedString RE::UserEvents::*;
        constexpr std::array<UserEvent, 4> kMoveEvents = {
            &RE::UserEvents::forward, &RE::UserEvents::back, &RE::UserEvents::strafeLeft, &RE::UserEvents::strafeRight,
        };

        // Whether a_event, in gameplay, presses one of a_events or moves the left stick (Move; the right stick, like
        // the mouse, only moves the camera)
        bool IsGameplayInput(const RE::InputEvent* a_event, std::span<const UserEvent> a_events) {
            auto* userEvents = RE::UserEvents::GetSingleton();
            if (!userEvents || !InGameplayContext()) return false;

            switch (a_event->GetEventType()) {
                case RE::INPUT_EVENT_TYPE::kButton: {
                    const auto* button = static_cast<const RE::ButtonEvent*>(a_event);
                    if (!button->IsPressed()) return false;
                    const auto name = UserEventName(button);
                    return std::ranges::any_of(a_events, [&](auto a_member) { return name == userEvents->*a_member; });
                }
                case RE::INPUT_EVENT_TYPE::kThumbstick: {
                    const auto* stick = static_cast<const RE::ThumbstickEvent*>(a_event);
                    return stick->IsLeft() && (std::abs(stick->xValue) > 0.25f || std::abs(stick->yValue) > 0.25f);
                }
                default:
                    return false;
            }
        }
    }

    void IdleAIManager::Initialize() {
        if (_initialized) return;
        if (auto* inputDispatcher = RE::BSInputDeviceManager::GetSingleton()) {
            inputDispatcher->AddEventSink<RE::InputEvent*>(this);
            SKSE::log::info("IdleAIManager registered input event sink successfully.");
        } else {
            SKSE::log::warn("IdleAIManager failed to get BSInputDeviceManager singleton.");
        }
        InstallHooks();
        _initialized = true;
    }

    void IdleAIManager::InstallHooks() {
        ForceGreet::InstallHooks();

        REL::Relocation<std::uintptr_t> playerVtbl{ RE::VTABLE_PlayerCharacter[0] };
        _origPlayerCheckForCurrentAliasPackage = playerVtbl.write_vfunc(0x49, &Hook_Player_CheckForCurrentAliasPackage);
        SKSE::log::info("Hooked PlayerCharacter::CheckForCurrentAliasPackage (0x49)");
    }

    // The engine asks this first when it picks an actor's package (AE 37172), and runs whatever it returns: nothing
    // ties the package to an alias. So the MCM's generic sandbox is returned here, which outranks every other package.
    // Swapped aliases' packages made a player using furniture stand up while not AI-driven (#42), so none is
    // picked unless idle AI runs. Runs on AI threads: reads only Session and atomics.
    RE::TESPackage* IdleAIManager::Hook_Player_CheckForCurrentAliasPackage(RE::Actor* a_this) {
        if (Session::GetSingleton()->IsActive()) {
            const auto& self = *IdleAIManager::GetSingleton();
            if (!self._running.load()) return nullptr;
            // The original has no package for the dead either
            if (auto* picked = self._pickedPackage.load(); picked && !a_this->IsDead()) return picked;
        }
        return _origPlayerCheckForCurrentAliasPackage(a_this);
    }

    std::string_view IdleAIManager::ToString(StopReason a_reason) {
        switch (a_reason) {
            case StopReason::kInput: return "player input"sv;
            case StopReason::kCombat: return "combat"sv;
            case StopReason::kMenu: return "menu"sv;
            case StopReason::kSelfDialogue: return "self-dialogue"sv;
            case StopReason::kInactive: return "idle AI off or no impersonation"sv;
            case StopReason::kSessionChanged: return "impersonation changed"sv;
            case StopReason::kLostControl: return "something else turned AI-driven off"sv;
            default: return "unknown"sv;
        }
    }

    void IdleAIManager::Update() {
        auto* player = RE::PlayerCharacter::GetSingleton();
        if (!player) return;
        HandleRequests(player);

        // Ownership against the engine's state. SetAIDriven (Game.SetPlayerAIDriven) is a plain flag, not a
        // count, so a script that turns it off also ends idle AI's control.
        const auto& flags = player->GetPlayerRuntimeData().playerFlags;
        if (_owned && !flags.aiControlledPackage) {
            _owned = false;
            Disengage(player, StopReason::kLostControl);
        }

        const auto& settings = *Settings::GetSingleton();
        if (!settings.IsIdleAIEnabled() || !Session::GetSingleton()->IsActive()) {
            Disengage(player, StopReason::kInactive);
            _idleSeconds = 0.0f;
            ForceGreet::ReleaseGreetedPackage();
            return;
        }
        if (player->IsInCombat() && !CombatAI::IsEnabled()) {
            Disengage(player, StopReason::kCombat);
        } else if (IsRunning() && IsMenuThatStopsIdleAI()) {
            Disengage(player, StopReason::kMenu);
        }

        if (IsRunning()) {
            UpdateRunning(player);
        } else {
            UpdateIdleTime(player);
        }
        ForceGreet::ReleaseGreetedPackage();
    }

    void IdleAIManager::UpdateIdleTime(RE::PlayerCharacter* a_player) {
        // Idle time is game time (GameClock) while the player could be driven. Menus and the window being in the
        // background pause it (so alt+tab can't use it up, #45); anything that would stop idle AI resets it.
        // Sitting, sleeping or crafting counts as doing something, so idle AI doesn't walk the player away.
        // So does combat, unless the combat AI can fight for the player.
        BusyChecks checks(BusyCheck::kAIControlled, BusyCheck::kFurniture, BusyCheck::kWindowInactive, BusyCheck::kMenu);
        if (!CombatAI::IsEnabled()) {
            checks.set(BusyCheck::kCombat);
        }
        const auto blockedBy = WhatBlocks(a_player, checks);
        LogPlayerBusy(_blockedBy, blockedBy, "Idle AI"sv);
        if (blockedBy != PlayerBusy::kNo) {
            if (blockedBy != PlayerBusy::kWindowInactive && blockedBy != PlayerBusy::kMenu) {
                _idleSeconds = 0.0f;
            }
            return;
        }

        _idleSeconds += GameClock::FrameSeconds();
        if (_startNowUntil && GameClock::Now() < *_startNowUntil) {
            SKSE::log::info("Taking over the donor's activity: idle AI engages without waiting");
            Engage(a_player);
        } else if (_idleSeconds >= Settings::GetSingleton()->GetIdleTimeout()) {
            SKSE::log::info("Player idle timeout reached");
            Engage(a_player);
        }
    }

    void IdleAIManager::UpdateRunning(RE::PlayerCharacter* a_player) {
        auto* scene = GetPlayingScene(a_player);
        const ScenePhase scenePhase{ scene ? scene->GetFormID() : 0, scene ? scene->currentPhaseIndex : 0 };
        if (GameClock::SecondsSince(_lastPackageSyncTime) >= kPackageSyncSeconds || scenePhase != _syncedScenePhase) {
            _syncedScenePhase = scenePhase;
            _lastPackageSyncTime = GameClock::Now();
            SyncDonorPackagesToPlayer();
        }
        LogRunningPackage();

        const bool wasInCombat = std::exchange(_inCombat, a_player->IsInCombat());
        if (_inCombat) return;  // CombatAI has the player
        // An NPC puts its weapon away when it goes back to its packages; the player would keep it out
        if (wasInCombat && a_player->AsActorState()->IsWeaponDrawn()) {
            a_player->DrawWeaponMagicHands(false);
        }
        ForceGreet::GreetPuppetInRange();
    }

    void IdleAIManager::HandleRequests(RE::PlayerCharacter* a_player) {
        const auto requests = _requests.exchange(0, std::memory_order_acq_rel);
        if (!requests) return;
        if (requests & kPostLoad) {
            HandlePostLoad(a_player);
        }
        if (requests & kSessionChanged) {
            // Switching donors ends and begins a session in one call, so Update never sees it inactive. The
            // packages synced from the last donor go either way.
            _idleSeconds = 0.0f;
            Disengage(a_player, StopReason::kSessionChanged);
            ClearPlayerPackages();
            _startNowUntil.reset();
        }
        // After the session change: Impersonate posts that, then TakeOverDonorActivity posts this
        if (requests & kStartNow) {
            _startNowUntil = GameClock::Now() + kStartNowSeconds;
        }
        if (requests & kSelfDialogueEnded) {
            ForceGreet::OnSelfDialogueEnded();
        }
        if (requests & kPackageChanged) {
            UpdatePickedPackage();
        }
        if ((requests & kToggleRun) && IsRunning()) {
            PlayerMoveSpeed::ToggleAlwaysRun(a_player);
        }
        if (requests & kMoveInput) {
            EndPlayerIdleOnMove(a_player);
        }
        if (requests & kActionInput) {
            _idleSeconds = 0.0f;
            _startNowUntil.reset();
            Disengage(a_player, StopReason::kInput);
        }
    }

    void IdleAIManager::HandlePostLoad(RE::PlayerCharacter* a_player) {
        // A save made while idle AI ran keeps the player AI-driven (#35), and idle AI isn't running now. Ownership
        // isn't saved, so AI-driven is taken to be idle AI's if the player is impersonating.
        if (!Session::GetSingleton()->IsActive()) return;
        if (a_player->GetPlayerRuntimeData().playerFlags.aiControlledPackage) {
            a_player->SetAIDriven(false);
            SKSE::log::info("Turned off AI-driven saved while idle AI ran");
        }
        a_player->EvaluatePackage(false, false);
    }

    void IdleAIManager::Engage(RE::PlayerCharacter* a_player) {
        _running = true;
        _startNowUntil.reset();
        ForceGreet::AllowNewAttempt();
        _loggedPackage.Reset();
        _scenePackagesRunning = false;
        _inCombat = false;
        _lastPackageSyncTime = GameClock::Now();
        if (auto* scene = GetPlayingScene(a_player)) {
            _syncedScenePhase = { scene->GetFormID(), scene->currentPhaseIndex };
        } else {
            _syncedScenePhase = {};
        }

        // The packages are in place before AI-driven turns on, so the player doesn't briefly
        // run the wrong package
        SyncDonorPackagesToPlayer();
        a_player->AllowBleedoutDialogue(true);
        // Set here rather than through Game.SetPlayerAIDriven, so ownership changes in the same instant as the
        // engine's flag (#45). The Papyrus function calls this same engine function and nothing else.
        a_player->SetAIDriven(true);
        _owned = true;
        ClearActivationPrompt(a_player);
        _aiStartTime = GameClock::Now();
        // Before the package starts, so its first path already has the player's walk/run setting (#49)
        PlayerMoveSpeed::Apply(a_player);
        a_player->EvaluatePackage(true, true);
        SKSE::log::info("Idle AI drives the player");
    }

    void IdleAIManager::Disengage(RE::PlayerCharacter* a_player, StopReason a_reason) {
        if (!IsRunning()) return;
        _running = false;
        _scenePackagesRunning = false;
        PlayerMoveSpeed::Release();

        // Control goes back before the aliases change, or the AI's slope pitch could drive the camera (straight up
        // or down when stopping on a slope)
        if (_owned) {
            a_player->SetAIDriven(false);
            _owned = false;
        }
        UpdatePickedPackage();
        ClearPlayerPackages();
        a_player->EvaluatePackage(false, false);
        _loggedPackage.Reset();
        _idleSeconds = 0.0f;
        SKSE::log::info("Disengaged autonomous AI: {}", ToString(a_reason));
    }

    void IdleAIManager::StopForSelfDialogue() {
        if (auto* player = RE::PlayerCharacter::GetSingleton()) {
            Disengage(player, StopReason::kSelfDialogue);
        }
    }

    void IdleAIManager::LogRunningPackage() {
        // Report the first package seen after engaging (or that there is none), then every change
        if (!IsRunning() || GameClock::SecondsSince(_aiStartTime) < 1.0f) return;
        auto* player = RE::PlayerCharacter::GetSingleton();
        auto* pkg = player ? player->GetCurrentPackage() : nullptr;
        // The target changes too when a sandbox moves on to another marker or piece of furniture
        auto* target = GetPackageTarget(player);
        if (!_loggedPackage.Changed({ pkg, target })) return;
        if (pkg) {
            SKSE::log::info("Player is running package {:08X} on {}", pkg->GetFormID(), DescribeRef(target));
        } else {
            SKSE::log::info("Player has no current package");
        }
    }

    void IdleAIManager::OnSelfDialogueEnded() {
        Post(kSelfDialogueEnded);
    }

    bool IdleAIManager::IsActionInput(const RE::InputEvent* a_event) {
        // Only input that asks the player to act in the world takes control back (#45): moving, attacking, drawing
        // a weapon, activating, jumping, sneaking, shouting. Menu keys, hotkeys, the camera, Run/Sprint and keys
        // with no gameplay event (Alt, Tab) don't, so the player can manage equipment while idle AI walks.
        // Toggle Always Run switches its speed instead (#49).
        static constexpr std::array<UserEvent, 12> kActionEvents = {
            &RE::UserEvents::forward, &RE::UserEvents::back, &RE::UserEvents::strafeLeft, &RE::UserEvents::strafeRight,
            &RE::UserEvents::autoMove, &RE::UserEvents::activate, &RE::UserEvents::leftAttack,
            &RE::UserEvents::rightAttack, &RE::UserEvents::readyWeapon, &RE::UserEvents::jump, &RE::UserEvents::sneak,
            &RE::UserEvents::shout,
        };
        return IsGameplayInput(a_event, kActionEvents);
    }

    bool IdleAIManager::IsToggleRunInput(const RE::InputEvent* a_event) {
        if (a_event->GetEventType() != RE::INPUT_EVENT_TYPE::kButton) return false;
        const auto* button = static_cast<const RE::ButtonEvent*>(a_event);
        auto* userEvents = RE::UserEvents::GetSingleton();
        return button->IsDown() && userEvents && InGameplayContext() && UserEventName(button) == userEvents->toggleRun;
    }

    bool IdleAIManager::IsMovementInput(const RE::InputEvent* a_event) {
        return IsGameplayInput(a_event, kMoveEvents);
    }

    void IdleAIManager::EndPlayerIdleOnMove(RE::PlayerCharacter* a_player) {
        // A looping idle (one the player took over from the donor, or one idle AI started, like sweeping) ignores
        // movement, so moving ends it as getting up ends furniture (#48). AIProcess::StopCurrentIdle didn't end
        // sweeping; forcing the graph's default state does, as drawing a weapon did.
        static const RE::BSFixedString forceDefaultState{ "IdleForceDefaultState" };
        if (!Session::GetSingleton()->IsActive() || a_player->IsInCombat() || !IsPlayingIdle(a_player)) return;
        if (_lastIdleStopTime && GameClock::SecondsSince(*_lastIdleStopTime) < 1.0f) return;
        _lastIdleStopTime = GameClock::Now();
        a_player->NotifyAnimationGraph(forceDefaultState);
        SKSE::log::info("Movement input: ended the player's idle");
    }

    RE::BSEventNotifyControl IdleAIManager::ProcessEvent(
        RE::InputEvent* const* a_event,
        RE::BSTEventSource<RE::InputEvent*>* /*a_eventSource*/) {
        if (!a_event) {
            return RE::BSEventNotifyControl::kContinue;
        }
        // Runs on input threads, concurrently with Update, so it only posts the request (#45)
        for (auto* event = *a_event; event; event = event->next) {
            if (IsMovementInput(event)) {
                Post(kMoveInput);
            }
            if (IsActionInput(event)) {
                Post(kActionInput);
                break;
            }
            if (IsToggleRunInput(event)) {
                Post(kToggleRun);
            }
        }
        return RE::BSEventNotifyControl::kContinue;
    }

    void IdleAIManager::OnImpersonationChanged() {
        Post(kSessionChanged);
        SKSE::log::info("Idle AI: impersonation active = {}", Session::GetSingleton()->IsActive());
    }

    bool IdleAIManager::StartNow() {
        // The donor's current package is the activity (an idle marker's sweeping, a mod's drink carrying), and its
        // props come with its animations; the donor's idle form isn't recorded, so it can't be played alone
        auto* player = RE::PlayerCharacter::GetSingleton();
        if (!player || (player->IsInCombat() && !CombatAI::IsEnabled()) || !Settings::GetSingleton()->IsIdleAIEnabled() ||
            !Session::GetSingleton()->IsActive()) {
            return false;
        }
        Post(kStartNow);
        return true;
    }

    void IdleAIManager::RetargetAliasPackagesToPuppet() {
        // Swapped aliases' packages that target the player would make it target itself; point them at the puppet.
        auto& session = *Session::GetSingleton();
        auto* player = RE::PlayerCharacter::GetSingleton();
        auto* puppet = session.GetPuppet();
        auto* aliasArray = player ? player->extraList.GetByType<RE::ExtraAliasInstanceArray>() : nullptr;
        if (!puppet || !aliasArray) return;

        RE::BSReadLockGuard locker(aliasArray->lock);
        for (auto* inst : aliasArray->aliases) {
            if (!inst || !inst->quest || !inst->alias || !inst->instancedPackages) continue;
            if (!AliasSwapManager::GetSingleton()->IsSwappedAlias(inst->quest->GetFormID(), inst->alias->aliasID)) continue;

            for (auto* pkg : *inst->instancedPackages) {
                if (!pkg || pkg->GetFormType() != RE::FormType::Package) continue;
                PackageRetarget::GetSingleton()->RetargetPlayerToPuppet(pkg, puppet);
            }
        }
    }

    void IdleAIManager::OnGenericSandboxChanged() {
        Post(kPackageChanged);
    }

    void IdleAIManager::OnPostLoadGame() {
        Post(kPostLoad);
    }

    void IdleAIManager::UpdatePickedPackage() {
        // Scene package actions come from the player's base record, which the picked package would outrank
        const bool applies = IsRunning() && !_scenePackagesRunning && Settings::GetSingleton()->IsGenericSandboxEnabled();
        auto* picked = applies ? Forms::genericSandbox : nullptr;
        if (_pickedPackage.exchange(picked) == picked) return;
        if (auto* player = RE::PlayerCharacter::GetSingleton()) {
            player->EvaluatePackage(false, false);
        }
        SKSE::log::info("Idle package: {}", picked ? fmt::format("{:08X}, the generic sandbox", picked->GetFormID()) : "the donor's own"s);
    }

    void IdleAIManager::Clear() {
        // On revert, before a save loads, when no frame runs. The player is about to be replaced by the save's, so
        // the engine isn't touched here; HandlePostLoad tidies up what the save holds.
        _requests = 0;
        _running = false;
        PlayerMoveSpeed::Release();
        _owned = false;
        _idleSeconds = 0.0f;
        _scenePackagesRunning = false;
        _loggedPackage.Reset();
        _startNowUntil.reset();
        _lastIdleStopTime.reset();
        ClearPlayerPackages();
        _pickedPackage = nullptr;
        ForceGreet::Clear();
    }

    void IdleAIManager::SyncDonorPackagesToPlayer() {
        auto& session = *Session::GetSingleton();
        auto* donor = session.GetDonor();
        auto* player = RE::PlayerCharacter::GetSingleton();
        auto* puppet = session.GetPuppet();
        if (!session.IsActive() || !donor || !player || !IsRunning()) return;

        auto* donorBase = donor->GetActorBase();
        auto* playerBase = skyrim_cast<RE::TESNPC*>(player->GetActorBase());
        if (!donorBase || !playerBase) return;

        RetargetAliasPackagesToPuppet();
        CombatDonor::RetargetPackagesToPuppet(donor, puppet);

        // The donor's base packages go on the player's base record (ForceGreets retargeted to the puppet, other
        // player-targeted ones skipped); swapped aliases apply theirs directly; the MCM's sandbox outranks both.
        // The scene's package actions for the player's aliases come first, with the MCM's sandbox set aside while they run.
        auto& retarget = *PackageRetarget::GetSingleton();
        auto scenePkgs = GetScenePackagesInCurrentPhase(GetPlayingScene(player), player);
        for (auto* pkg : scenePkgs) {
            retarget.RetargetPlayerToPuppet(pkg, puppet);
        }
        const auto scenePkgCount = scenePkgs.size();
        _scenePackagesRunning = scenePkgCount > 0;
        UpdatePickedPackage();

        std::vector<RE::TESPackage*> donorPkgs = std::move(scenePkgs);
        auto addDonorPackage = [&](RE::TESPackage* a_pkg) {
            if (!a_pkg) return;
            if (ForceGreet::IsForceGreet(a_pkg) && puppet) {
                retarget.RetargetPlayerToPuppet(a_pkg, puppet);
            } else if (PackageTargetsActor(a_pkg, player)) {
                return;
            }
            if (!std::ranges::contains(donorPkgs, a_pkg)) {
                donorPkgs.push_back(a_pkg);
            }
        };
        for (auto* pkg : donorBase->aiPackages.packages) {
            addDonorPackage(pkg);
        }
        // The player has no default package list to fall back on, so the donor's goes last, below its own packages
        if (auto* defaultPackList = GetDefaultPackageList(donorBase)) {
            defaultPackList->ForEachForm([&](RE::TESForm* a_form) {
                addDonorPackage(a_form ? a_form->As<RE::TESPackage>() : nullptr);
                return RE::BSContainer::ForEachResult::kContinue;
            });
        }
        retarget.LogOthersRunningPuppetPackages();

        std::vector<RE::TESPackage*> playerPkgs;
        for (auto* pkg : playerBase->aiPackages.packages) {
            if (pkg) {
                playerPkgs.push_back(pkg);
            }
        }

        if (donorPkgs != playerPkgs) {
            playerBase->aiPackages.packages.clear();
            for (auto it = donorPkgs.rbegin(); it != donorPkgs.rend(); ++it) {
                playerBase->aiPackages.packages.push_front(*it);
            }
            player->EvaluatePackage(false, false);
            std::string ids;
            for (auto* pkg : donorPkgs) {
                ids += fmt::format(" {:08X}", pkg->GetFormID());
            }
            SKSE::log::info("Synchronized {} AI packages to player ({} from the scene):{}", donorPkgs.size(), scenePkgCount, ids);
        }
    }

    void IdleAIManager::ClearPlayerPackages() {
        PackageRetarget::GetSingleton()->RestorePlayerToPuppet();

        auto* player = RE::PlayerCharacter::GetSingleton();
        if (!player) return;
        if (auto* playerBase = skyrim_cast<RE::TESNPC*>(player->GetActorBase())) {
            playerBase->aiPackages.packages.clear();
        }
    }

}
