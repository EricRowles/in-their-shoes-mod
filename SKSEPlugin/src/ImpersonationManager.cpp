#include "PCH.h"
#include "ImpersonationManager.h"
#include "ActorHooks.h"
#include "AliasSwapManager.h"
#include "FactionManager.h"
#include "FaceManager.h"
#include "Forms.h"
#include "GameUtil.h"
#include "Lifecycle.h"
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

        // The idle a_actor is playing outside furniture (sweeping, drinking, an idle marker's animation), or null.
        // lastIdlePlayed stays set after the idle ends, so it only counts while the animation drives the actor.
        // TEMPORARY (#48): what the donor's process and 3D hold while it sweeps or carries drinks, which
        // lastIdlePlayed doesn't show. Remove once the idle takeover reads the right state.
        void LogIdleDiagnostics(RE::Actor* a_actor) {
            auto* process = a_actor->GetActorRuntimeData().currentProcess;
            const auto* high = process ? process->high : nullptr;
            const auto* middleHigh = process ? process->middleHigh : nullptr;
            const auto* processIdle = high ? high->currentProcessIdle : nullptr;
            const auto* furnitureIdle = middleHigh ? middleHigh->furnitureIdle : nullptr;
            const auto* package = a_actor->GetCurrentPackage();
            SKSE::log::info("#48 donor {:08X}: processIdle {:08X} ('{}'), furnitureIdle {:08X} ('{}'), subgraph {:X}, "
                            "marker {}, package {:08X} (procedure {})",
                a_actor->GetFormID(), processIdle ? processIdle->GetFormID() : 0,
                processIdle ? processIdle->animEventName.c_str() : "", furnitureIdle ? furnitureIdle->GetFormID() : 0,
                furnitureIdle ? furnitureIdle->animEventName.c_str() : "",
                middleHigh ? middleHigh->currentFurnitureSubgraphID : 0, middleHigh ? middleHigh->currentFurnitureMarkerID : 0,
                package ? package->GetFormID() : 0, package ? static_cast<int>(package->procedureType.underlying()) : -1);

            // Props hang under the skeleton's AnimObject* nodes
            auto* root = a_actor->Get3D();
            std::function<void(RE::NiAVObject*)> visit = [&](RE::NiAVObject* a_object) {
                if (!a_object) return;
                const std::string_view name = a_object->name.c_str() ? a_object->name.c_str() : "";
                auto* node = a_object->AsNode();
                if (name.starts_with("AnimObject") && node) {
                    for (auto& child : node->GetChildren()) {
                        if (child) SKSE::log::info("#48 donor prop under {}: '{}'", name, child->name.c_str());
                    }
                }
                if (node) {
                    for (auto& child : node->GetChildren()) visit(child.get());
                }
            };
            visit(root);

            for (const char* variable : { "bAnimationDriven", "bIsSynced", "bInFurniture", "IsInIdle" }) {
                bool value = false;
                const bool found = a_actor->GetGraphVariableBool(variable, value);
                SKSE::log::info("#48 donor graph {} = {}{}", variable, value, found ? "" : " (not found)");
            }
        }

        RE::TESIdleForm* GetPlayingIdle(RE::Actor* a_actor) {
            LogIdleDiagnostics(a_actor);
            auto* process = a_actor->GetActorRuntimeData().currentProcess;
            auto* idle = process && process->middleHigh ? process->middleHigh->lastIdlePlayed : nullptr;
            const bool playing = IsPlayingIdle(a_actor);
            SKSE::log::info("Donor {:08X} idle: last played {:08X} ('{}'), animation-driven {}", a_actor->GetFormID(),
                idle ? idle->GetFormID() : 0, idle ? idle->animEventName.c_str() : "", playing);
            return playing ? idle : nullptr;
        }
    }

    void ImpersonationManager::RestorePuppetName() {
        auto* puppet = GetPuppet();
        if (!puppet || !_baseline || _baseline->face.fullName.empty()) return;
        const char* shown = puppet->GetDisplayFullName();
        if (shown && _baseline->face.fullName == shown) return;

        // A naming alias moved to the player leaves the puppet nameless, with no activation prompt (#23). The alias's
        // message outranks a custom name, so clear it first.
        auto* textData = puppet->extraList.GetByType<RE::ExtraTextDisplayData>();
        if (!textData) {
            puppet->extraList.Add(new RE::ExtraTextDisplayData(_baseline->face.fullName.c_str()));
        } else {
            textData->displayNameText = nullptr;
            textData->ownerQuest = nullptr;
            textData->ownerInstance = RE::ExtraTextDisplayData::DisplayDataType::kCustomName;
            textData->SetName(_baseline->face.fullName.c_str());
        }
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
        if (!a_event || a_event->reference != GetPlayer() || !IsActive()) {
            return RE::BSEventNotifyControl::kContinue;
        }
        SKSE::GetTaskInterface()->AddTask([]() {
            auto& self = GetSingleton();
            if (IsActive() && self._donorFace) {
                FaceManager::GetSingleton().ReapplyTints(GetPlayer(), *self._donorFace);
                SKSE::log::info("Reapplied the donor's skin and hair colors after the player's 3D was updated");
            }
        });
        return RE::BSEventNotifyControl::kContinue;
    }

    void ImpersonationManager::AttachDonor(RE::Actor* a_donor) {
        _donorKeepAlive.reset(a_donor);
        auto* base = a_donor ? a_donor->GetActorBase() : nullptr;
        Session::GetSingleton().SetDonor(a_donor, base ? ActorHooks::GetNPCVoiceType(base) : nullptr);
    }

    void ImpersonationManager::DetachDonor() {
        Session::GetSingleton().SetDonor(nullptr, nullptr);
        _donorKeepAlive.reset();
    }

    void ImpersonationManager::AttachPuppet(RE::Actor* a_puppet) {
        _puppetKeepAlive.reset(a_puppet);
        Session::GetSingleton().SetPuppet(a_puppet);
    }

    void ImpersonationManager::SetBaseline(Baseline a_baseline) {
        _baseline = std::move(a_baseline);
        Session::GetSingleton().SetOrigPlayerVoiceType(_baseline->face.voiceType);
    }

    void ImpersonationManager::CaptureBaseline(RE::Actor* a_player) {
        Baseline baseline;
        if (auto face = FaceManager::GetSingleton().CaptureSnapshot(a_player)) {
            baseline.face = std::move(*face);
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

    bool ImpersonationManager::Impersonate(RE::Actor* a_donor, RE::Actor* a_puppet) {
        auto* player = RE::PlayerCharacter::GetSingleton();
        if (!player || !a_donor || !a_puppet || a_donor == player || a_donor == a_puppet) {
            SKSE::log::warn("Impersonate called with invalid actors.");
            return false;
        }
        // The baseline (or the session being handed back) would capture the beast race
        if (IsPlayerTransformed()) {
            SKSE::log::warn("Impersonate refused: the player is transformed.");
            return false;
        }

        auto& faces = FaceManager::GetSingleton();

        // The player is about to be moved to the donor's spot; one still in furniture couldn't take the donor's (#48)
        LeaveFurniture(player);

        if (IsActive()) {
            // Donor-to-donor switch: hand the current state back to the old donor, who takes the player's place
            // (the quest script then moves the player to the new donor's spot)
            auto* oldDonor = GetDonor();
            if (oldDonor == a_donor) return false;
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
        _donorFace = faces.CaptureSnapshot(a_donor);
        if (_donorFace) {
            faces.ApplySnapshot(player, *_donorFace);
        } else {
            SKSE::log::error("Failed to capture the appearance of donor {:08X}.", a_donor->GetFormID());
        }
        StatManager::CopyStats(a_donor, player);
        InventoryManager::CopyDonorSpells(a_donor, player);
        InventoryManager::TransferAllItems(a_donor, player, _donorQuestItems);

        // What the donor was doing, for the player to take over in TakeOverDonorActivity once it is at the donor's
        // spot. The furniture is freed for it.
        _donorFurniture = LeaveFurniture(a_donor);
        _donorIdle = _donorFurniture ? nullptr : GetPlayingIdle(a_donor);
        if (auto marker = _storageMarker.get()) {
            a_donor->MoveTo(marker.get());
        }

        BeginSession(a_donor);
        return true;
    }

    ImpersonationManager::DonorActivity ImpersonationManager::TakeOverDonorActivity() {
        const auto furniture = std::exchange(_donorFurniture, {}).get();
        auto* idle = std::exchange(_donorIdle, nullptr);
        auto* player = RE::PlayerCharacter::GetSingleton();
        auto* process = player ? player->GetActorRuntimeData().currentProcess : nullptr;
        if (!process || !IsActive()) return DonorActivity::kNone;

        if (furniture) {
            // How TESFurniture::Activate (AE 17420) seats the player: it gives the player a created package that
            // uses the furniture, as an NPC's would. Activate first sends beds to the sleep menu and crafting
            // stations to theirs; calling this directly skips the sleep menu (a crafting station still opens its
            // menu once the player is in). Fails if the furniture has no free marker or the player is already
            // getting into furniture.
            using UseFurniture_t = bool(RE::PlayerCharacter*, RE::TESObjectREFR*);
            static REL::Relocation<UseFurniture_t> useFurniture{ REL::RelocationID(39411, 40486) };
            const bool entering = useFurniture(player, furniture.get());
            SKSE::log::info("Player {} the donor's furniture {:08X}", entering ? "is getting into" : "couldn't get into",
                furniture->GetFormID());
            return entering ? DonorActivity::kFurniture : DonorActivity::kNone;
        }
        if (idle) {
            // The idle brings its props (a broom, a tankard) through its animation. Moving ends it
            // (IdleAIManager::StopPlayerIdleOnMove).
            const bool playing = process->PlayIdle(player, idle, nullptr);
            SKSE::log::info("Player {} the donor's idle {:08X}", playing ? "plays" : "couldn't play", idle->GetFormID());
            return playing ? DonorActivity::kIdle : DonorActivity::kNone;
        }
        return DonorActivity::kNone;
    }

    bool ImpersonationManager::IsPlayerSettledInFurniture() {
        using enum RE::SIT_SLEEP_STATE;
        const auto* state = GetPlayer() ? GetPlayer()->AsActorState() : nullptr;
        const auto sitSleep = state ? state->GetSitSleepState() : kNormal;
        return sitSleep == kIsSitting || sitSleep == kIsSleeping;
    }

    bool ImpersonationManager::Revert() {
        auto* player = RE::PlayerCharacter::GetSingleton();
        if (!player || !IsActive()) return false;
        // Restoring the baseline race mid-transformation would be undone (to the donor's race) when it ends
        if (IsPlayerTransformed()) {
            SKSE::log::warn("Revert refused: the player is transformed.");
            return false;
        }

        auto* donor = GetDonor();
        auto* puppet = GetPuppet();
        EndSession();
        if (donor) {
            ReturnStateToDonor(donor);
        }

        if (_baseline) {
            FaceManager::GetSingleton().ApplySnapshot(player, _baseline->face);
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
        SKSE::log::info("Reverted to the Dragonborn.");
        return true;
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
        Session::GetSingleton().SetActive(true);

        SKSE::log::info("Beginning impersonation: Donor {:08X} ({})", a_donor->GetFormID(), a_donor->GetName());

        // After its items have moved to the player
        RemoveUniqueDonorOutfit(a_donor);
        auto& factions = FactionManager::GetSingleton();
        factions.CaptureDragonborn(player);
        AliasSwapManager::GetSingleton().SwapDonorAliasesToPlayer(a_donor, player);
        factions.TakeOnDonorFactions(a_donor, player);

        if (auto* puppet = GetPuppet()) {
            ApplyPuppetFollowState(puppet);
            puppet->EvaluatePackage(false, false);
        }

        Lifecycle::OnSessionBegin();
    }

    void ImpersonationManager::EndSession() {
        auto* donor = GetDonor();
        SKSE::log::info("Ending impersonation of donor {:08X}", donor ? donor->GetFormID() : 0u);

        // While the player still holds the aliases, whose factions stay with them
        FactionManager::GetSingleton().ReturnFactions(donor, GetPlayer());
        AliasSwapManager::GetSingleton().RestoreSwappedAliases(donor);

        Lifecycle::OnSessionEnd();

        Session::GetSingleton().SetActive(false);
        DetachDonor();
    }

    void ImpersonationManager::ApplyPuppetFollowState(RE::Actor* a_puppet) {
        // The follow package itself lives on the PlayerPuppet alias, gated by the ITS_PuppetFollows global.
        // Teammate status lets the puppet travel through load doors with the player.
        if (Settings::GetSingleton().DoesPuppetFollowPlayer()) {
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
            FaceManager::GetSingleton().ApplySnapshot(a_puppet, _baseline->face, true, true);
        }
        ApplyPuppetFollowState(a_puppet);
        a_puppet->AllowPCDialogue(true);
        a_puppet->AllowBleedoutDialogue(true);
        a_puppet->StopCombat();
        a_puppet->EvaluatePackage(true, true);
        SKSE::log::info("Configured puppet {:08X} (followsPlayer={}).", a_puppet->GetFormID(), Settings::GetSingleton().DoesPuppetFollowPlayer());
    }

    void ImpersonationManager::ReleasePuppet() {
        if (auto* puppet = GetPuppet()) {
            puppet->GetActorRuntimeData().boolBits.reset(RE::Actor::BOOL_BITS::kPlayerTeammate);
            puppet->EvaluatePackage(false, false);
        }
        AttachPuppet(nullptr);
    }

    void ImpersonationManager::OnPuppetFollowsChanged() {
        auto* puppet = GetPuppet();
        if (!puppet || !IsActive()) return;

        const bool follows = Settings::GetSingleton().DoesPuppetFollowPlayer();
        ApplyPuppetFollowState(puppet);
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
        FaceManager::GetSingleton().ApplySnapshot(puppet, _baseline->face, true, true);
        SKSE::log::info("Reapplied Dragonborn appearance to puppet {:08X} after its 3D loaded.", puppet->GetFormID());
    }

    void ImpersonationManager::Tick() {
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
            ImpersonationManager::GetSingleton()._leashQueued = false;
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
        AliasSwapManager::GetSingleton().SetSwappedAliases(std::move(a_aliases));
        Session::GetSingleton().SetActive(true);
        SKSE::log::info("Restored impersonation session: Donor {:08X} ({} swapped aliases)", a_donor->GetFormID(), aliasCount);
    }

    void ImpersonationManager::OnRevert() {
        // Put the in-memory player record back before another save loads over it
        if (_baseline) {
            if (auto* player = RE::PlayerCharacter::GetSingleton(); player && player->GetActorBase()) {
                FaceManager::GetSingleton().ApplySnapshot(player, _baseline->face, false);
            }
        }

        ClearSessionState();
    }

    void ImpersonationManager::ClearSessionState() {
        Session::GetSingleton().SetActive(false);
        DetachDonor();
        AttachPuppet(nullptr);
        _baseline.reset();
        _donorFace.reset();
        Session::GetSingleton().SetOrigPlayerVoiceType(nullptr);
        _donorQuestItems.clear();
        _donorFurniture = {};
        _donorIdle = nullptr;
        _leashQueued = false;
        _puppetRefresh = PuppetRefresh::kNone;
    }

    void ImpersonationManager::OnPostLoadGame() {
        if (!IsActive()) return;

        if (auto* donor = GetDonor()) {
            // Reapply the donor's look captured at the start: the parked donor has no 3D to re-capture tints from.
            if (_donorFace) {
                SKSE::GetTaskInterface()->AddTask([face = *_donorFace]() {
                    FaceManager::GetSingleton().ApplySnapshot(RE::PlayerCharacter::GetSingleton(), face);
                });
            } else {
                SKSE::GetTaskInterface()->AddTask([donorHandle = donor->GetHandle()]() {
                    if (auto d = donorHandle.get()) {
                        FaceManager::GetSingleton().CopyAppearance(d.get(), RE::PlayerCharacter::GetSingleton());
                    }
                });
            }
        }

        // The puppet's base record is not saved, so its appearance must be reapplied every load
        if (auto* puppet = GetPuppet()) {
            ConfigurePuppet(puppet);
        }
    }

}
