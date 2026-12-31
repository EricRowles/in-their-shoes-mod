#include "PCH.h"
#include "ImpersonationManager.h"
#include "ActorHooks.h"
#include "AliasSwapManager.h"
#include "DonorActivity.h"
#include "ErinRace.h"
#include "FaceManager.h"
#include "Forms.h"
#include "GameUtil.h"
#include "Lifecycle.h"
#include "RaceMenu.h"
#include "Settings.h"

namespace InTheirShoes {

    namespace {
        // Gives a unique donor an empty outfit so the engine never re-adds it, which duplicated items. Deliberately
        // breaks the rule against permanent base record changes.
        void RemoveUniqueDonorOutfit(RE::Actor* a_donor) {
            auto* npc = a_donor->GetActorBase();
            if (!Forms::emptyOutfit || !npc || !npc->IsUnique() || npc->IsDynamicForm()) return;
            // Set on the base record directly, not through Actor::SetDefaultOutfit: that first removes the old
            // outfit's items from the donor, which would take the skin if it came from the outfit
            npc->SetDefaultOutfit(Forms::emptyOutfit);
            npc->SetSleepOutfit(Forms::emptyOutfit);
            SKSE::log::info("Gave unique donor {:08X} an empty outfit.", a_donor->GetFormID());
        }

        bool IsSittingOrSleeping(RE::SIT_SLEEP_STATE a_state) {
            using enum RE::SIT_SLEEP_STATE;
            return a_state == kWantToSit || a_state == kWaitingForSitAnim || a_state == kIsSitting ||
                   a_state == kWantToSleep || a_state == kWaitingForSleepAnim || a_state == kIsSleeping;
        }

        // Makes a_actor leave its furniture at once, freeing it. Returns the furniture if a_actor was sitting or
        // lying in it, or getting in (not getting up, and not riding, which uses the sitting state too).
        RE::ObjectRefHandle LeaveFurniture(RE::Actor* a_actor) {
            if (!IsInFurniture(a_actor)) return {};
            const auto sitSleep = a_actor->AsActorState()->GetSitSleepState();
            const auto furniture = a_actor->GetOccupiedFurniture();
            a_actor->StopInteractingQuick(true);
            return IsSittingOrSleeping(sitSleep) ? furniture : RE::ObjectRefHandle{};
        }
    }

    void ImpersonationManager::RestorePuppetName() {
        auto* puppet = GetPuppet();
        if (!puppet || !_baseline || _baseline->face.fullName.empty()) return;
        const char* shown = puppet->GetDisplayFullName();
        if (shown && _baseline->face.fullName == shown) return;

        // A naming alias moved to the player leaves the puppet nameless, with no activation prompt (#23). The alias's
        // message outranks a custom name, so it is cleared (a_force).
        puppet->SetDisplayName(_baseline->face.fullName, true);
        SKSE::log::info("Restored the puppet's name (was '{}')", shown ? shown : "");
    }

    void ImpersonationManager::Initialize() {
        if (Forms::storageMarker) {
            _storageMarker = Forms::storageMarker->GetHandle();
        }
        if (auto* niNodeUpdates = SKSE::GetNiNodeUpdateEventSource()) {
            niNodeUpdates->AddEventSink(this);
        }
    }

    RE::BSEventNotifyControl ImpersonationManager::ProcessEvent(const SKSE::NiNodeUpdateEvent* a_event, RE::BSTEventSource<SKSE::NiNodeUpdateEvent>*) {
        // RaceMenu writes the Dragonborn's tints back on load and 3D load, replacing the donor's skin (#14). Reapply
        // the donor's once that update rebuilds the 3D. May arrive off the main thread: reads only Session.
        if (!a_event || !a_event->reference || !IsActive()) {
            return RE::BSEventNotifyControl::kContinue;
        }
        if (a_event->reference == GetPuppet()) {
            // Applying a RaceMenu preset queues a rebuild, which drops the rendered tints ApplySnapshot set (#57)
            SKSE::GetTaskInterface()->AddTask([]() {
                auto& self = *GetSingleton();
                if (auto* puppet = GetPuppet(); IsActive() && puppet && self._baseline) {
                    FaceManager::ReapplyTints(puppet, self._baseline->face);
                    self._erinPuppetPending = true;
                }
            });
            return RE::BSEventNotifyControl::kContinue;
        }
        if (a_event->reference != GetPlayer()) {
            return RE::BSEventNotifyControl::kContinue;
        }
        SKSE::GetTaskInterface()->AddTask([]() {
            auto& self = *GetSingleton();
            if (IsActive() && self._donorFace) {
                if (self.HasRaceMenuBaseline()) {
                    FaceManager::HidePlayerMakeup();
                }
                FaceManager::ReapplyTints(GetPlayer(), *self._donorFace);
                SKSE::log::info("Reapplied the donor's skin and hair colors after the player's 3D was updated");
            }
        });
        return RE::BSEventNotifyControl::kContinue;
    }

    void ImpersonationManager::AttachDonor(RE::Actor* a_donor) {
        _donorKeepAlive.reset(a_donor);
        auto* base = a_donor ? a_donor->GetActorBase() : nullptr;
        Session::GetSingleton()->SetDonor(a_donor, base ? ActorHooks::GetNPCVoiceType(base) : nullptr);
    }

    void ImpersonationManager::DetachDonor() {
        Session::GetSingleton()->SetDonor(nullptr, nullptr);
        _donorKeepAlive.reset();
    }

    void ImpersonationManager::AttachPuppet(RE::Actor* a_puppet) {
        _puppetKeepAlive.reset(a_puppet);
        Session::GetSingleton()->SetPuppet(a_puppet);
    }

    void ImpersonationManager::SetBaseline(Baseline a_baseline) {
        _baseline = std::move(a_baseline);
        Session::GetSingleton()->SetOrigPlayerVoiceType(_baseline->face.voiceType);
    }

    void ImpersonationManager::SetBaselineRaceMenuPreset(std::string a_preset) {
        if (_baseline) {
            _baseline->face.raceMenuPreset = std::move(a_preset);
        }
    }

    void ImpersonationManager::SetBaselineTintLayers(std::vector<RE::TESNPC::Layer> a_layers) {
        if (_baseline) {
            _baseline->face.playerTintLayers = std::move(a_layers);
        }
    }

    void ImpersonationManager::SetBaselineErinLook(ErinRace::Look a_look) {
        if (_baseline) {
            _baseline->face.erinLook = std::move(a_look);
        }
    }

    void ImpersonationManager::CaptureBaseline(RE::Actor* a_player) {
        Baseline baseline;
        if (auto face = FaceManager::CaptureSnapshot(a_player)) {
            baseline.face = std::move(*face);
            baseline.face.raceMenuPreset = RaceMenu::CapturePreset(a_player);
            baseline.face.erinLook = ErinRace::CaptureLook(a_player);
        }
        if (auto stats = StatManager::CaptureSnapshot(a_player)) {
            baseline.stats = std::move(*stats);
        }
        InventoryManager::StashPlayerSpells(a_player, baseline.spells);
        baseline.progress = StatManager::CaptureProgress(RE::PlayerCharacter::GetSingleton());
        SetBaseline(std::move(baseline));
        SKSE::log::info("Captured Dragonborn baseline (name '{}').", _baseline->face.fullName.c_str());
    }

    bool ImpersonationManager::IsPlayerTransformed() {
        // These quests run for the whole transformation and restore the race they saved when it began.
        return IsQuestRunning(Forms::playerWerewolfQuest) || IsQuestRunning(Forms::dlc1PlayerVampireQuest);
    }

    std::string_view ImpersonationManager::Impersonate(RE::Actor* a_donor, RE::Actor* a_puppet) {
        constexpr auto kFailed = "Impersonation failed."sv;
        auto* player = RE::PlayerCharacter::GetSingleton();
        if (!player || !a_donor || !a_puppet || a_donor == player || a_donor == a_puppet) {
            SKSE::log::warn("Impersonate called with invalid actors.");
            return kFailed;
        }
        // The baseline (or the session being handed back) would capture the beast race
        if (IsPlayerTransformed()) {
            SKSE::log::warn("Impersonate refused: the player is transformed.");
            return "Cannot impersonate while transformed."sv;
        }

        // The player is about to be moved to the donor's spot; one still in furniture couldn't take the donor's (#48)
        LeaveFurniture(player);

        if (IsActive()) {
            // Donor-to-donor switch: hand the current state back to the old donor, who takes the player's place
            // (the quest script then moves the player to the new donor's spot)
            auto* oldDonor = GetDonor();
            if (oldDonor == a_donor) return kFailed;
            EndSession();
            if (oldDonor) {
                ReturnStateToDonor(oldDonor);
                oldDonor->MoveTo(player);
                oldDonor->StopCombat();
                oldDonor->EvaluatePackage(false, false);
            }
        } else {
            // First impersonation: the puppet takes on the Dragonborn's look, stats and worn gear. The rest of the
            // Dragonborn's items wait in a chest in the holding cell.
            CaptureBaseline(player);
            AttachPuppet(a_puppet);
            ConfigurePuppet(a_puppet);
            StatManager::CopyStats(player, a_puppet);
            InventoryManager::TransferAllItems(player, a_puppet, _donorQuestItems, Forms::playerStorageChest);
        }

        // Kept for the session: the donor's rendered skin and hair tints can only be read while its 3D is
        // loaded, and on a later load it is parked out of sight
        _donorFace = FaceManager::CaptureSnapshot(a_donor);
        if (_donorFace) {
            if (HasRaceMenuBaseline()) {
                _donorFace->raceMenuPreset = RaceMenu::CapturePreset(a_donor);
                // The masks are made for the Dragonborn's race's face
                FaceManager::HidePlayerMakeup();
            }
            FaceManager::ApplySnapshot(player, *_donorFace);
            // Only needed once: from here RaceMenu saves it with the player
            _donorFace->raceMenuPreset.clear();
        } else {
            SKSE::log::error("Failed to capture the appearance of donor {:08X}.", a_donor->GetFormID());
        }
        StatManager::CopyStats(a_donor, player);
        InventoryManager::CopyDonorSpells(a_donor, player);
        InventoryManager::TransferAllItems(a_donor, player, _donorQuestItems);

        // What the donor was doing, for the player to take over (TakeOverDonorActivity): its sandbox activity, read
        // while it still runs its package, and its furniture, freed for the player once it is at the donor's spot
        DonorActivity::Capture(a_donor);
        _donorFurniture = LeaveFurniture(a_donor);
        if (auto marker = _storageMarker.get()) {
            a_donor->MoveTo(marker.get());
        }

        BeginSession(a_donor);
        return ""sv;
    }

    bool ImpersonationManager::TakeDonorFurniture() {
        const auto furniture = std::exchange(_donorFurniture, {}).get();
        auto* player = RE::PlayerCharacter::GetSingleton();
        if (!furniture || !player || !IsActive()) return false;

        // How TESFurniture::Activate (AE 17420) seats the player: it gives the player a created package that uses
        // the furniture, as an NPC's would. Activate first sends beds to the sleep menu and crafting stations to
        // theirs; calling this directly skips the sleep menu (a crafting station still opens its menu once the
        // player is in). Fails if the furniture has no free marker or the player is already getting into furniture.
        using UseFurniture_t = bool(RE::PlayerCharacter*, RE::TESObjectREFR*);
        static REL::Relocation<UseFurniture_t> useFurniture{ REL::RelocationID(39411, 40486) };
        const bool entering = useFurniture(player, furniture.get());
        SKSE::log::info("Player {} the donor's furniture {:08X}", entering ? "is getting into" : "couldn't get into",
            furniture->GetFormID());
        return entering;
    }

    bool ImpersonationManager::IsPlayerSettledInFurniture() {
        using enum RE::SIT_SLEEP_STATE;
        const auto* state = GetPlayer() ? GetPlayer()->AsActorState() : nullptr;
        const auto sitSleep = state ? state->GetSitSleepState() : kNormal;
        return sitSleep == kIsSitting || sitSleep == kIsSleeping;
    }

    std::string_view ImpersonationManager::Revert() {
        auto* player = RE::PlayerCharacter::GetSingleton();
        if (!player || !IsActive()) return "Couldn't return to your body."sv;
        // Restoring the baseline race mid-transformation would be undone (to the donor's race) when it ends
        if (IsPlayerTransformed()) {
            SKSE::log::warn("Revert refused: the player is transformed.");
            return "Cannot return to your body while transformed."sv;
        }

        auto* donor = GetDonor();
        auto* puppet = GetPuppet();
        EndSession();
        if (donor) {
            ReturnStateToDonor(donor);
        }

        if (_baseline) {
            FaceManager::ApplySnapshot(player, _baseline->face);
            StatManager::ApplySnapshot(player, _baseline->stats);
            StatManager::RestoreProgress(player, _baseline->progress);
        }
        if (puppet) {
            InventoryManager::TransferAllItems(puppet, player, _donorQuestItems);
        }
        // After the puppet's items: that transfer first clears the player's inventory
        InventoryManager::TakeAllItems(Forms::playerStorageChest, player);
        if (_baseline) {
            InventoryManager::RestorePlayerSpells(player, _baseline->spells);
        }

        ReleasePuppet();
        ClearSessionState();
        _erinPlayerPending = true;
        SKSE::log::info("Reverted to the Dragonborn.");
        return ""sv;
    }

    void ImpersonationManager::ReturnStateToDonor(RE::Actor* a_donor) {
        auto* player = RE::PlayerCharacter::GetSingleton();
        StatManager::CopyStats(player, a_donor);
        InventoryManager::TransferAllItems(player, a_donor, _donorQuestItems);
        InventoryManager::ReturnSpellsToDonor(player, a_donor, _baseline ? _baseline->spells : SpellSnapshot{});
        _donorQuestItems.clear();
    }

    void ImpersonationManager::BeginSession(RE::Actor* a_donor) {
        auto* player = RE::PlayerCharacter::GetSingleton();
        AttachDonor(a_donor);
        Session::GetSingleton()->SetActive(true);

        SKSE::log::info("Beginning impersonation: Donor {:08X} ({})", a_donor->GetFormID(), a_donor->GetName());

        // After its items have moved to the player
        RemoveUniqueDonorOutfit(a_donor);
        AliasSwapManager::GetSingleton()->SwapDonorAliasesToPlayer(a_donor, player);

        if (auto* puppet = GetPuppet()) {
            ApplyPuppetFollowState(puppet);
            puppet->EvaluatePackage(false, false);
        }

        Lifecycle::OnSessionBegin();
        _erinPlayerPending = true;
    }

    void ImpersonationManager::EndSession() {
        auto* donor = GetDonor();
        SKSE::log::info("Ending impersonation of donor {:08X}", donor ? donor->GetFormID() : 0u);

        // While the player still holds the aliases, whose factions stay with them
        Lifecycle::OnSessionEnd();
        AliasSwapManager::GetSingleton()->RestoreSwappedAliases(donor);

        Session::GetSingleton()->SetActive(false);
        DetachDonor();
    }

    void ImpersonationManager::ApplyPuppetFollowState(RE::Actor* a_puppet) {
        // The follow package itself lives on the PlayerPuppet alias, gated by the ITS_PuppetFollows global.
        // Teammate status lets the puppet travel through load doors with the player.
        const bool follows = Settings::GetSingleton()->DoesPuppetFollowPlayer();
        if (Forms::puppetFollows) {
            Forms::puppetFollows->value = follows ? 1.0f : 0.0f;
        }
        if (!a_puppet) return;
        if (follows) {
            a_puppet->GetActorRuntimeData().boolBits.set(RE::Actor::BOOL_BITS::kPlayerTeammate);
        } else {
            a_puppet->GetActorRuntimeData().boolBits.reset(RE::Actor::BOOL_BITS::kPlayerTeammate);
        }
    }

    void ImpersonationManager::ConfigurePuppet(RE::Actor* a_puppet) {
        if (_baseline) {
            // The puppet's 3D may still be loading, and a reset before it attaches is lost: reapply when it is.
            // A reset also keeps the skeleton of the puppet's own race and sex (#22).
            auto* base = a_puppet->GetActorBase();
            bool bodyChanges = base && (base->GetSex() != _baseline->face.sex || a_puppet->GetRace() != _baseline->face.race);
            _puppetRefresh = bodyChanges ? PuppetRefresh::kReloadThenReapply : PuppetRefresh::kReapply;
            FaceManager::ApplySnapshot(a_puppet, _baseline->face, true, true);
        }
        ApplyPuppetFollowState(a_puppet);
        a_puppet->AllowPCDialogue(true);
        a_puppet->AllowBleedoutDialogue(true);
        a_puppet->StopCombat();
        a_puppet->EvaluatePackage(true, true);
        SKSE::log::info("Configured puppet {:08X} (followsPlayer={}).", a_puppet->GetFormID(), Settings::GetSingleton()->DoesPuppetFollowPlayer());
    }

    void ImpersonationManager::ReleasePuppet() {
        if (auto* puppet = GetPuppet()) {
            puppet->GetActorRuntimeData().boolBits.reset(RE::Actor::BOOL_BITS::kPlayerTeammate);
            puppet->EvaluatePackage(false, false);
        }
        AttachPuppet(nullptr);
    }

    void ImpersonationManager::OnPuppetFollowsChanged() {
        auto* puppet = IsActive() ? GetPuppet() : nullptr;
        ApplyPuppetFollowState(puppet);
        if (!puppet) return;

        const bool follows = Settings::GetSingleton()->DoesPuppetFollowPlayer();
        auto* player = RE::PlayerCharacter::GetSingleton();
        if (follows && player &&
            (puppet->GetParentCell() != player->GetParentCell() || puppet->GetPosition().GetDistance(player->GetPosition()) > 1000.0f)) {
            puppet->MoveTo(player);
            SKSE::log::info("Teleported the puppet to the player.");
        }
        puppet->EvaluatePackage(true, true);
        SKSE::log::info("Updated puppet follows player: {}", follows);
    }

    void ImpersonationManager::RefreshPuppetAppearanceWhenLoaded() {
        auto* puppet = GetPuppet();
        if (!puppet || !_baseline) {
            _puppetRefresh = PuppetRefresh::kNone;
            return;
        }
        // Reloaded over several frames: enabling in the frame it was disabled left it disabled
        if (_puppetRefresh == PuppetRefresh::kEnableThenReapply) {
            if (puppet->Is3DLoaded()) return;
            _puppetRefresh = PuppetRefresh::kReapply;
            puppet->Enable(false);
            SKSE::log::info("Reloaded puppet {:08X}'s 3D for the Dragonborn's race and sex.", puppet->GetFormID());
            return;
        }
        if (!puppet->Is3DLoaded()) return;

        if (_puppetRefresh == PuppetRefresh::kReloadThenReapply) {
            _puppetRefresh = PuppetRefresh::kEnableThenReapply;
            puppet->Disable();
            return;
        }
        _puppetRefresh = PuppetRefresh::kNone;
        FaceManager::ApplySnapshot(puppet, _baseline->face, true, true);
        SKSE::log::info("Reapplied Dragonborn appearance to puppet {:08X} after its 3D loaded.", puppet->GetFormID());
    }

    void ImpersonationManager::UpdateErinRace() {
        if (auto* player = GetPlayer(); _erinPlayerPending.exchange(false) && player && ErinRace::IsErinRace(player->GetRace())) {
            ErinRace::CheckPlayerRace();
        }
        if (auto* puppet = GetPuppet(); _erinPuppetPending.exchange(false) && IsActive() && puppet && _baseline) {
            ErinRace::ApplyLook(puppet, _baseline->face.erinLook);
        }
    }

    void ImpersonationManager::Tick() {
        UpdateErinRace();
        if (_puppetRefresh != PuppetRefresh::kNone) {
            RefreshPuppetAppearanceWhenLoaded();
        }

        if (!IsActive() || _leashQueued) return;

        // The OriginalDonor alias's hold-position package keeps the donor's own AI at the marker. This leash
        // catches the rest: other mods' MoveTo on the donor (NativeRedirect leaves it on the donor)

        auto* donor = GetDonor();
        auto marker = _storageMarker.get();
        if (!donor || !marker) return;

        bool needsLeash = donor->GetParentCell() != marker->GetParentCell() ||
                          donor->GetPosition().GetDistance(marker->GetPosition()) > 500.0f;
        if (!needsLeash) return;

        auto* player = RE::PlayerCharacter::GetSingleton();
        auto* ui = RE::UI::GetSingleton();
        auto* cell = player->GetParentCell();
        bool worldReady = cell && cell->IsAttached() && player->Get3D() &&
                          !(ui && ui->IsMenuOpen(RE::LoadingMenu::MENU_NAME));
        if (!worldReady) return;

        SKSE::log::info("Donor {:08X} moved away from holding marker; leashing back.", donor->GetFormID());
        _leashQueued = true;
        SKSE::GetTaskInterface()->AddTask([donorHandle = donor->GetHandle(), markerHandle = _storageMarker]() {
            ImpersonationManager::GetSingleton()->_leashQueued = false;
            auto d = donorHandle.get();
            auto m = markerHandle.get();
            if (d && m) {
                d->MoveTo(m.get());
            }
        });
    }

    void ImpersonationManager::RestoreSession(RE::Actor* a_donor, RE::Actor* a_puppet,
        std::vector<AliasSwapManager::SwappedAlias> a_aliases, std::unordered_set<RE::FormID> a_questItems) {
        _donorQuestItems = std::move(a_questItems);
        if (a_puppet) {
            AttachPuppet(a_puppet);
        }
        if (!a_donor) {
            SKSE::log::warn("Impersonation session donor no longer exists; session not restored.");
            return;
        }

        AttachDonor(a_donor);
        const auto aliasCount = a_aliases.size();
        AliasSwapManager::GetSingleton()->SetSwappedAliases(std::move(a_aliases));
        Session::GetSingleton()->SetActive(true);
        SKSE::log::info("Restored impersonation session: Donor {:08X} ({} swapped aliases)", a_donor->GetFormID(), aliasCount);
    }

    void ImpersonationManager::OnRevert() {
        // Put the in-memory player record back before another save loads over it
        if (_baseline) {
            if (auto* player = RE::PlayerCharacter::GetSingleton(); player && player->GetActorBase()) {
                FaceManager::ApplySnapshot(player, _baseline->face, false);
            }
        }

        ClearSessionState();
    }

    void ImpersonationManager::ClearSessionState() {
        Session::GetSingleton()->SetActive(false);
        DetachDonor();
        AttachPuppet(nullptr);
        _baseline.reset();
        _donorFace.reset();
        Session::GetSingleton()->SetOrigPlayerVoiceType(nullptr);
        _donorQuestItems.clear();
        _donorFurniture = {};
        _leashQueued = false;
        _puppetRefresh = PuppetRefresh::kNone;
    }

    void ImpersonationManager::OnPostLoadGame() {
        if (!IsActive()) return;

        // Reapply the donor's look captured at the start: the parked donor has no 3D to re-capture tints from
        if (_donorFace) {
            SKSE::GetTaskInterface()->AddTask([face = *_donorFace]() {
                FaceManager::ApplySnapshot(RE::PlayerCharacter::GetSingleton(), face);
            });
        }

        // The puppet's base record is not saved, so its appearance must be reapplied every load
        if (auto* puppet = GetPuppet()) {
            ConfigurePuppet(puppet);
        }
    }

}
