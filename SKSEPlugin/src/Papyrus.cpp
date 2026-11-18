#include "PCH.h"
#include "Papyrus.h"
#include "IdleAIManager.h"
#include "AliasSwapManager.h"
#include "FactionManager.h"
#include "DialogueManager.h"
#include "DonorActivity.h"
#include "GameUtil.h"
#include "ImpersonationManager.h"
#include "Session.h"
#include "Settings.h"
#include "Version.h"
#include <RE/C/ControlMap.h>
#include <RE/T/TESRace.h>
#include <RE/F/FunctionArguments.h>

namespace InTheirShoes::Papyrus {

    namespace {
        bool Impersonate(RE::StaticFunctionTag*, RE::Actor* a_donor, RE::Actor* a_puppet) {
            // While the donor still runs its package, for TakeOverDonorActivity
            DonorActivity::Capture(a_donor);
            if (ImpersonationManager::GetSingleton().Impersonate(a_donor, a_puppet)) return true;
            DonorActivity::Clear();
            return false;
        }

        bool Revert(RE::StaticFunctionTag*) {
            return ImpersonationManager::GetSingleton().Revert();
        }

        // --- Settings (ITS_MCMScript) ---

        void SetIdleAIEnabled(RE::StaticFunctionTag*, bool a_enabled) {
            Settings::GetSingleton().SetIdleAIEnabled(a_enabled);
        }

        void SetIdleAITimeout(RE::StaticFunctionTag*, float a_seconds) {
            Settings::GetSingleton().SetIdleTimeout(a_seconds);
        }

        // IdleAIManager's state is the main thread's (its Update runs there), so the change is handled there
        void SetIdleAIPackage(RE::StaticFunctionTag*, std::int32_t a_index) {
            Settings::GetSingleton().SetIdlePackage(a_index);
            SKSE::GetTaskInterface()->AddTask([] { IdleAIManager::GetSingleton().OnIdlePackageChanged(); });
        }

        void SetIdleTravelDestination(RE::StaticFunctionTag*, std::int32_t a_index) {
            Settings::GetSingleton().SetTravelDestination(a_index);
            SKSE::GetTaskInterface()->AddTask([] { IdleAIManager::GetSingleton().OnTravelDestinationChanged(); });
        }

        void SetIdleChatterTime(RE::StaticFunctionTag*, float a_seconds) {
            Settings::GetSingleton().SetIdleChatterInterval(a_seconds);
        }

        void SetNPCVoiceEnabled(RE::StaticFunctionTag*, bool a_enabled) {
            Settings::GetSingleton().SetNPCVoiceEnabled(a_enabled);
        }

        void SetNativeRedirectEnabled(RE::StaticFunctionTag*, bool a_enabled) {
            Settings::GetSingleton().SetNativeRedirectEnabled(a_enabled);
        }

        void SetPuppetFollowsPlayer(RE::StaticFunctionTag*, bool a_follows) {
            Settings::GetSingleton().SetPuppetFollowsPlayer(a_follows);
            ImpersonationManager::GetSingleton().OnPuppetFollowsChanged();
        }

        // ITS_IdlePackage.Apply: see IdleAIManager::BeginIdlePackageApply
        std::int32_t BeginIdlePackageApply(RE::StaticFunctionTag*, std::int32_t a_sequence, bool a_aiDriven) {
            return std::to_underlying(IdleAIManager::GetSingleton().BeginIdlePackageApply(a_sequence, a_aiDriven));
        }

        RE::BSFixedString GetCurrentSceneName(RE::StaticFunctionTag*) {
            auto* scene = GetPlayingScene(RE::PlayerCharacter::GetSingleton());
            if (!scene) return ""sv;
            // Editor IDs are only kept in memory with a mod such as powerofthree's Tweaks
            const std::string_view editorID = scene->GetFormEditorID();
            return editorID.empty() ? fmt::format("{:08X}", scene->GetFormID()) : std::string(editorID);
        }

        std::int32_t GetTemporaryFactionCount(RE::StaticFunctionTag*) {
            return static_cast<std::int32_t>(FactionManager::GetSingleton().GetGivenFactions().size());
        }

        std::int32_t GetTemporaryAliasCount(RE::StaticFunctionTag*) {
            return static_cast<std::int32_t>(AliasSwapManager::GetSingleton().GetSwappedAliasCount());
        }

        bool OpenSelfDialogue(RE::StaticFunctionTag*, RE::Actor* a_speaker) {
            SKSE::log::info("OpenSelfDialogue called from Papyrus with speaker {:08X}",
                a_speaker ? a_speaker->GetFormID() : 0u);
            return DialogueManager::GetSingleton().OpenSelfDialogue(a_speaker);
        }

        // ValidateImpersonateTarget's result. The values are part of the Papyrus API (documented in ITS_NG.psc,
        // checked in ITS_QuestScript.psc), so never renumber them.
        enum class TargetValidation : std::int32_t {
            kValid = 0,
            kInvalid = 1,
            kPlayer = 2,
            kDead = 3,
            kChild = 4,
            kNotHumanoid = 5,
            kMounted = 6,
            kGhost = 7,
            kPlayerTransformed = 8,
            kSpawned = 9,
        };

        TargetValidation ValidateTarget(RE::Actor* a_target) {
            if (!a_target) {
                return TargetValidation::kInvalid;
            }
            if (a_target->IsPlayerRef()) {
                return TargetValidation::kPlayer;
            }
            auto* actorState = a_target->AsActorState();
            if (actorState) {
                auto lifeState = actorState->GetLifeState();
                if (lifeState == RE::ACTOR_LIFE_STATE::kDead ||
                    lifeState == RE::ACTOR_LIFE_STATE::kDying ||
                    lifeState == RE::ACTOR_LIFE_STATE::kBleedout ||
                    lifeState == RE::ACTOR_LIFE_STATE::kEssentialDown) {
                    return TargetValidation::kDead;
                }
            }
            if (a_target->IsDead() || a_target->IsInKillMove()) {
                return TargetValidation::kDead;
            }
            if (a_target->IsGhost()) {
                return TargetValidation::kGhost;
            }
            // A spawned actor (FF form ID, e.g. a leveled bandit) can be deleted while parked, and a session saved
            // with a missing donor can't be restored or reverted
            if (a_target->IsDynamicForm()) {
                return TargetValidation::kSpawned;
            }
            auto* base = a_target->GetActorBase();
            if (!base) {
                return TargetValidation::kInvalid;
            }
            auto* npc = skyrim_cast<RE::TESNPC*>(base);
            if (!npc) {
                return TargetValidation::kNotHumanoid;
            }
            auto* race = npc->GetRace();
            if (!race) {
                race = a_target->GetRace();
            }
            if (!race || !race->data.flags.all(RE::RACE_DATA::Flag::kFaceGenHead)) {
                return TargetValidation::kNotHumanoid;
            }
            if (race->IsChildRace() || race->data.flags.all(RE::RACE_DATA::Flag::kChild)) {
                return TargetValidation::kChild;
            }
            if (a_target->IsOnMount()) {
                return TargetValidation::kMounted;
            }
            if (ImpersonationManager::IsPlayerTransformed()) {
                return TargetValidation::kPlayerTransformed;
            }
            return TargetValidation::kValid;
        }

        std::int32_t ValidateImpersonateTarget(RE::StaticFunctionTag*, RE::Actor* a_target) {
            return std::to_underlying(ValidateTarget(a_target));
        }

        // The plugin's version (project VERSION in CMakeLists.txt), shown in the MCM
        RE::BSFixedString GetPluginVersion(RE::StaticFunctionTag*) {
            return fmt::format("{}.{}.{}", ITS_VERSION_MAJOR, ITS_VERSION_MINOR, ITS_VERSION_PATCH);
        }

        // The plugin owns whether the player is impersonating; ITS_QuestScript keeps its aliases in line with it
        bool IsImpersonating(RE::StaticFunctionTag*) {
            return Session::GetSingleton().IsActive();
        }

        RE::Actor* GetDonor(RE::StaticFunctionTag*) {
            auto& session = Session::GetSingleton();
            return session.IsActive() ? session.GetDonor() : nullptr;
        }

        RE::Actor* GetPuppet(RE::StaticFunctionTag*) {
            auto& session = Session::GetSingleton();
            return session.IsActive() ? session.GetPuppet() : nullptr;
        }

        // The donor's name for the MCM: "None" when not impersonating, "Not Found" when a saved session's donor no
        // longer exists (the Dragonborn's baseline was loaded without a session)
        RE::BSFixedString GetDonorName(RE::StaticFunctionTag*) {
            auto& session = Session::GetSingleton();
            if (auto* donor = session.IsActive() ? session.GetDonor() : nullptr) {
                return donor->GetDisplayFullName();
            }
            return ImpersonationManager::GetSingleton().GetBaseline() ? "Not Found"sv : "None"sv;
        }

        bool IsPlayerTransformed(RE::StaticFunctionTag*) {
            return ImpersonationManager::IsPlayerTransformed();
        }

        // The player takes over what the donor was doing (#48): its furniture, or else its package, through idle AI
        // The player takes over what the donor was doing (#48). A donor's sandbox activity resumes through idle AI on
        // the same marker or seat, so a seated eater keeps eating: starting the package after the engine seated the
        // player made it stand up. Otherwise the player takes the donor's furniture, or else runs its package.
        std::int32_t TakeOverDonorActivity(RE::StaticFunctionTag*) {
            auto& idleAI = IdleAIManager::GetSingleton();
            if (const auto resume = DonorActivity::Arm(); resume != DonorActivity::Resume::kNone) {
                if (idleAI.StartNow()) return resume == DonorActivity::Resume::kFurniture ? 1 : 2;
                DonorActivity::Clear();
            }
            if (ImpersonationManager::GetSingleton().TakeDonorFurniture()) return 1;
            return idleAI.StartNow() ? 2 : 0;
        }

        bool IsPlayerSettledInFurniture(RE::StaticFunctionTag*) {
            return ImpersonationManager::IsPlayerSettledInFurniture();
        }

        using VM = RE::BSScript::IVirtualMachine;

        // --- Trigger events ---
        // A trigger with a script property set to the donor also gets the player's enter/leave events for the donor.
        // Runs on any thread: reads only Session and the VM's locked script table.

        using SendEvent_t = void(VM*, RE::VMHandle, const RE::BSFixedString&, RE::BSScript::IFunctionArguments*);
        REL::Relocation<SendEvent_t> _origSendEvent;

        bool IsPlayerArgument(const RE::BSScript::IFunctionArguments* a_args) {
            RE::BSScrapArray<RE::BSScript::Variable> args;
            (*a_args)(args);
            return !args.empty() && HoldsForm(args[0], RE::PlayerCharacter::GetSingleton());
        }

        // Whether any script on the object has a variable (auto properties included) holding a_donor
        bool HasDonorProperty(VM* a_vm, RE::VMHandle a_handle, const RE::Actor* a_donor) {
            auto* vm = static_cast<RE::BSScript::Internal::VirtualMachine*>(a_vm);
            RE::BSSpinLockGuard locker(vm->attachedScriptsLock);
            auto it = vm->attachedScripts.find(a_handle);
            if (it == vm->attachedScripts.end()) return false;
            for (auto& script : it->second) {
                const auto* object = script.get();
                const auto* type = object ? object->GetTypeInfo() : nullptr;
                if (!type) continue;
                for (std::uint32_t i = 0; i < type->GetTotalNumVariables(); ++i) {
                    if (HoldsForm(object->variables[i], a_donor)) return true;
                }
            }
            return false;
        }

        void SendEvent(VM* a_vm, RE::VMHandle a_handle, const RE::BSFixedString& a_eventName, RE::BSScript::IFunctionArguments* a_args) {
            static const RE::BSFixedString onTriggerEnter{ "OnTriggerEnter" };
            static const RE::BSFixedString onTriggerLeave{ "OnTriggerLeave" };
            auto& session = Session::GetSingleton();
            auto* donor = session.IsActive() ? session.GetDonor() : nullptr;
            // The VM owns a_args once the event is sent, so they're read first
            const bool sendForDonor = donor && a_args && (a_eventName == onTriggerEnter || a_eventName == onTriggerLeave) &&
                                      IsPlayerArgument(a_args) && HasDonorProperty(a_vm, a_handle, donor);
            _origSendEvent(a_vm, a_handle, a_eventName, a_args);
            if (sendForDonor) {
                SKSE::log::info("Sent {} for the donor to handle {:X}", a_eventName.c_str(), a_handle);
                _origSendEvent(a_vm, a_handle, a_eventName, RE::MakeFunctionArguments(static_cast<RE::TESObjectREFR*>(donor)));
            }
        }

        void HookSendEvent() {
            if (_origSendEvent.address()) return;
            REL::Relocation<std::uintptr_t> vtbl{ RE::VTABLE_BSScript__Internal__VirtualMachine[0] };
            _origSendEvent = vtbl.write_vfunc(0x24, &SendEvent);
            SKSE::log::info("Hooked VirtualMachine::SendEvent (0x24) to send trigger events for the donor.");
        }
    }

    bool Register(RE::BSScript::IVirtualMachine* a_vm) {
        if (!a_vm) {
            SKSE::log::error("Papyrus VM is null!");
            return false;
        }

        HookSendEvent();

        constexpr std::string_view className = "ITS_NG";

        a_vm->RegisterFunction("Impersonate", className, Impersonate);
        a_vm->RegisterFunction("Revert", className, Revert);
        a_vm->RegisterFunction("SetIdleAIEnabled", className, SetIdleAIEnabled);
        a_vm->RegisterFunction("SetIdleAITimeout", className, SetIdleAITimeout);
        a_vm->RegisterFunction("SetIdleAIPackage", className, SetIdleAIPackage);
        a_vm->RegisterFunction("SetIdleTravelDestination", className, SetIdleTravelDestination);
        a_vm->RegisterFunction("GetCurrentSceneName", className, GetCurrentSceneName);
        a_vm->RegisterFunction("GetTemporaryFactionCount", className, GetTemporaryFactionCount);
        a_vm->RegisterFunction("GetTemporaryAliasCount", className, GetTemporaryAliasCount);
        a_vm->RegisterFunction("SetIdleChatterTime", className, SetIdleChatterTime);
        a_vm->RegisterFunction("OpenSelfDialogue", className, OpenSelfDialogue);
        a_vm->RegisterFunction("SetNPCVoiceEnabled", className, SetNPCVoiceEnabled);
        a_vm->RegisterFunction("SetNativeRedirectEnabled", className, SetNativeRedirectEnabled);
        a_vm->RegisterFunction("SetPuppetFollowsPlayer", className, SetPuppetFollowsPlayer);
        a_vm->RegisterFunction("ValidateImpersonateTarget", className, ValidateImpersonateTarget);
        a_vm->RegisterFunction("IsPlayerTransformed", className, IsPlayerTransformed);
        a_vm->RegisterFunction("TakeOverDonorActivity", className, TakeOverDonorActivity);
        a_vm->RegisterFunction("IsPlayerSettledInFurniture", className, IsPlayerSettledInFurniture);
        a_vm->RegisterFunction("GetPluginVersion", className, GetPluginVersion);
        a_vm->RegisterFunction("IsImpersonating", className, IsImpersonating);
        a_vm->RegisterFunction("GetDonor", className, GetDonor);
        a_vm->RegisterFunction("GetPuppet", className, GetPuppet);
        a_vm->RegisterFunction("GetDonorName", className, GetDonorName);
        a_vm->RegisterFunction("BeginIdlePackageApply", className, BeginIdlePackageApply);

        SKSE::log::info("Registered ITS_NG Papyrus functions.");
        return true;
    }

}
