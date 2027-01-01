#include "PCH.h"
#include "CombatAI.h"
#include "CombatAim.h"
#include "CombatDonor.h"
#include "HookUtil.h"
#include "Settings.h"

#include <atomic>

namespace InTheirShoes::CombatAI {

    namespace {
        // An NPC in combat has a CombatController, which picks its target, moves it, attacks, casts and equips. The
        // player only has a combat group (who fights whom), and its UpdateCombat override does nothing. So while idle
        // AI drives the player in combat, it gets a controller, and UpdateCombat runs an NPC's.
        //
        // The engine destroys an NPC's controller in its task queue. SKSE tasks run there too (on a job thread, #15), so
        // Reconcile does the same. Found in AE 1.6.1170; the SE IDs aren't known, and the controller's layout changed
        // in 1.6.629.
        constexpr std::size_t kUpdateCombat = 0xE4;
        constexpr std::size_t kStopCombat = 0xE5;
        using CombatFunction = void(RE::Actor*);
        using DoesPackageRun_t = bool(RE::AIProcess*, RE::Actor*, RE::TESPackage*);

        bool g_installed{ false };
        CombatFunction* g_playerUpdateCombat{ nullptr };
        CombatFunction* g_playerStopCombat{ nullptr };
        CombatFunction* g_npcUpdateCombat{ nullptr };
        DoesPackageRun_t* g_originalDoesPackageRun{ nullptr };

        // Read by hooks on AI threads
        std::atomic<bool> g_fighting{ false };

        // Whether the player should have a controller, for the queued Reconcile
        std::atomic<bool> g_wanted{ false };
        std::atomic<bool> g_reconcileQueued{ false };
        // The controller given to the player. The engine may have destroyed it, so it's only compared.
        std::atomic<RE::CombatController*> g_controller{ nullptr };
        // Taken off the player while a save is written
        std::atomic<bool> g_hidden{ false };

        RE::CombatController*& ControllerOf(RE::Actor* a_actor) { return a_actor->GetActorRuntimeData().combatController; }

        bool IsAttached(RE::Actor* a_player) {
            auto* controller = g_controller.load();
            return controller && ControllerOf(a_player) == controller;
        }

        // Creates a controller for a_actor, a member of a_group. The caller stores it on the actor.
        RE::CombatController* CreateController(RE::Actor* a_actor, RE::CombatGroup* a_group) {
            using func_t = RE::CombatController*(RE::CombatManager*, RE::Actor*, RE::CombatGroup*);
            static REL::Relocation<func_t> func{ REL::ID(46874) };
            return func(RE::CombatManager::GetSingleton(), a_actor, a_group);
        }

        // Whether there is a fight for the combat AI. The player stays in combat while any enemy has it as a target,
        // but loses its combat group once its own targets are dead or lost. An NPC stops fighting then.
        bool CanFight(RE::Actor* a_player) {
            return a_player->IsInCombat() && a_player->GetCombatGroup() && !a_player->IsDead();
        }

        // Destroys the player's controller the way Actor::StopCombat (AE 38566) does, but leaves the player in its
        // combat group, which goes on without the AI. The group is null if the player's targets are gone; these calls
        // allow that, but setting the controller's target to null (AE 33235) crashes then (#59).
        void DestroyController(RE::Actor* a_player) {
            static REL::Relocation<void(RE::CombatBehaviorController*)> abortBehavior{ REL::ID(47364) };
            static REL::Relocation<void(RE::CombatGroup*, RE::Actor*)> removeAttackerOf{ REL::ID(44721) };
            static REL::Relocation<void(RE::Actor*)> clearCombatFlags{ REL::ID(37592) };
            static REL::Relocation<void(RE::CombatController*)> destruct{ REL::ID(33215) };

            auto* controller = ControllerOf(a_player);
            auto* group = a_player->GetCombatGroup();
            controller->combatGroup = group;
            if (controller->behaviorController) {
                abortBehavior(controller->behaviorController);  // Ends an attack or a spell under way
            }
            if (const auto target = controller->targetHandle.get(); group && target) {
                removeAttackerOf(group, target.get());
            }
            // The destructor takes the actor out of the controller's group
            controller->combatGroup = nullptr;
            clearCombatFlags(a_player);
            destruct(controller);
            RE::free(controller);
            ControllerOf(a_player) = nullptr;
            a_player->GetActorRuntimeData().currentCombatTarget = {};
        }

        // Tells scripts (OnCombatStateChanged) that the player's combat ended, as Actor::StopCombat does for an NPC. The
        // combat AI's first update told them it started (AE 33231), so without this the donor's alias scripts, which
        // are on the player, would go on as if it still fought (#59).
        void SendCombatEnded(RE::Actor* a_player) {
            RE::TESCombatEvent event{};
            event.actor.reset(a_player);
            event.newState = RE::ACTOR_COMBAT_STATE::kNone;
            RE::ScriptEventSourceHolder::GetSingleton()->SendEvent(&event);
        }

        void Attach(RE::PlayerCharacter* a_player) {
            a_player->EndInterruptPackage(false);
            // Before the controller exists: it asks for the combat style (CombatDonor) as it's made
            g_fighting = true;
            auto* controller = CreateController(a_player, a_player->GetCombatGroup());
            if (!controller) {
                g_fighting = false;
                SKSE::log::error("The player couldn't be given combat AI");
                return;
            }
            g_controller = controller;
            ControllerOf(a_player) = controller;
            // Picks the donor's combat override package. Not resetAI, which ends combat.
            a_player->EvaluatePackage(true, false);
            const auto* style = controller->combatStyle;
            SKSE::log::info("Combat AI fights for the player, combat style {:08X}", style ? style->GetFormID() : 0);
        }

        void Release(RE::PlayerCharacter* a_player) {
            g_fighting = false;
            DestroyController(a_player);
            g_controller = nullptr;
            SendCombatEnded(a_player);
            a_player->EvaluatePackage(false, false);
            SKSE::log::info("Combat AI released the player");
        }

        void Unhide(RE::PlayerCharacter* a_player) {
            if (!g_hidden.exchange(false)) return;
            if (auto*& controller = ControllerOf(a_player); !controller) {
                controller = g_controller.load();
            }
        }

        // In the engine's task queue
        void Reconcile() {
            g_reconcileQueued = false;
            auto* player = RE::PlayerCharacter::GetSingleton();
            if (!player) return;
            Unhide(player);

            const bool wanted = g_wanted && CanFight(player);
            if (IsAttached(player)) {
                if (wanted) {
                    g_fighting = true;  // Idle AI stopped and started again before this ran
                } else {
                    Release(player);
                }
            } else if (wanted && !ControllerOf(player)) {
                Attach(player);
            }
        }

        void QueueReconcile() {
            if (!g_reconcileQueued.exchange(true)) {
                SKSE::GetTaskInterface()->AddTask(Reconcile);
            }
        }

        // Runs in the engine's combat jobs, for every member of a combat group
        void Hook_UpdateCombat(RE::Actor* a_this) {
            g_playerUpdateCombat(a_this);
            if (!g_fighting || !IsAttached(a_this)) return;
            // The engine moves the player between groups, or out of one, without its controller
            auto* group = a_this->GetCombatGroup();
            if (!group) return;
            ControllerOf(a_this)->combatGroup = group;
            g_npcUpdateCombat(a_this);
        }

        // The combat AI ends its fight this way (no target left), as do scripts
        void Hook_StopCombat(RE::Actor* a_this) {
            if (IsAttached(a_this)) {
                Release(static_cast<RE::PlayerCharacter*>(a_this));
            }
            g_playerStopCombat(a_this);
        }

        // Whether an actor's package acts now (AE 39199). In combat an NPC's stops, or it would move the actor against
        // the combat AI, except combat packages (a boss's unique spell) and ones that ignore combat. The engine lets
        // the player's always run, so the NPC's rule is applied here. Runs on AI threads.
        bool Hook_DoesPackageRun(RE::AIProcess* a_process, RE::Actor* a_actor, RE::TESPackage* a_package) {
            if (!a_actor || !a_package || !a_actor->IsPlayerRef() || !IsFighting()) {
                return g_originalDoesPackageRun(a_process, a_actor, a_package);
            }
            // In combat, and not running a package that ignores it
            static REL::Relocation<bool(RE::Actor*)> isCombatInControl{ REL::ID(38563) };
            if (!isCombatInControl(a_actor)) return true;

            constexpr std::uint8_t kCombatPackage = 4;  // Interrupt Override: Combat. CommonLib's enum is off by one.
            const auto& data = a_package->packData;
            return data.interruptOverrideType.underlying() == kCombatPackage ||
                   data.packType == RE::PACKAGE_TYPE::kGetUpFromChairBed || data.packType == RE::PACKAGE_TYPE::kDismountActor;
        }
    }

    void Install() {
        if (!REL::Module::IsAE() || REL::Module::get().version() < SKSE::RUNTIME_SSE_1_6_629) {
            SKSE::log::warn("Combat AI needs Skyrim 1.6.629 or later; idle AI stops in combat");
            return;
        }
        constexpr std::uint8_t kDoesPackageRun[] = { 0x40, 0x53, 0x48, 0x83, 0xEC, 0x20 };  // push rbx; sub rsp, 20h
        g_originalDoesPackageRun = HookUtil::HookFunctionStart(REL::Relocation<std::uintptr_t>{ REL::ID(39199) }.address(),
            kDoesPackageRun, &Hook_DoesPackageRun, "package suspension in combat"sv);
        if (!g_originalDoesPackageRun) {
            SKSE::log::error("Combat AI is unavailable; idle AI stops in combat");
            return;
        }

        REL::Relocation<CombatFunction**> npcVtbl{ RE::VTABLE_Character[0] };
        g_npcUpdateCombat = npcVtbl.get()[kUpdateCombat];

        REL::Relocation<std::uintptr_t> playerVtbl{ RE::VTABLE_PlayerCharacter[0] };
        g_playerUpdateCombat = reinterpret_cast<CombatFunction*>(playerVtbl.write_vfunc(kUpdateCombat, &Hook_UpdateCombat));
        g_playerStopCombat = reinterpret_cast<CombatFunction*>(playerVtbl.write_vfunc(kStopCombat, &Hook_StopCombat));
        CombatDonor::InstallHooks();
        CombatAim::InstallHooks();
        g_installed = true;
        SKSE::log::info("Hooked PlayerCharacter::UpdateCombat and StopCombat");
    }

    bool IsEnabled() {
        return g_installed && Settings::GetSingleton()->IsCombatAIEnabled();
    }

    bool IsFighting() {
        return g_fighting.load(std::memory_order_relaxed);
    }

    void Update(bool a_driving) {
        auto* player = RE::PlayerCharacter::GetSingleton();
        if (!g_installed || !player) return;
        // Compared every frame because nothing announces the end of the player's combat: the engine just clears its
        // combat group. It costs a few flag reads.
        const bool wanted = a_driving && IsEnabled() && CanFight(player);
        g_wanted = wanted;
        if (!wanted) {
            // At once, so the AI makes no move after control goes back
            g_fighting = false;
        }
        if (wanted != IsAttached(player)) {
            QueueReconcile();
        }
    }

    void OnSaveGame() {
        // A saved controller would be recreated on load, even without this plugin
        auto* player = RE::PlayerCharacter::GetSingleton();
        if (!player || !IsAttached(player)) return;
        g_hidden = true;
        ControllerOf(player) = nullptr;
        QueueReconcile();
    }

    void Clear() {
        g_wanted = false;
        g_fighting = false;
        // The engine destroys the player's controller with the rest of the game
        if (auto* player = RE::PlayerCharacter::GetSingleton()) {
            Unhide(player);
        }
        g_controller = nullptr;
    }

}
