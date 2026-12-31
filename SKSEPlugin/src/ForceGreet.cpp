#include "PCH.h"
#include "ForceGreet.h"
#include "DialogueManager.h"
#include "GameUtil.h"
#include "PackageUtil.h"
#include "Session.h"

#include <atomic>

namespace InTheirShoes {

    using namespace PackageUtil;

    namespace {
        // A ForceGreet package that has had its conversation. Its procedure reports done until the scene it runs in
        // ends or the player runs another package. The hook reads it on AI threads; the rest is the main thread's.
        std::atomic<RE::FormID> s_greetedPackage{ 0 };
        // The scene it runs in (0 for none)
        RE::FormID s_greetedScene{ 0 };
        // The package that last tried to open self-dialogue at the puppet since idle AI engaged
        RE::FormID s_greetAttemptPackage{ 0 };
        // The ForceGreet package whose arrival opened the current self-dialogue
        RE::FormID s_greetingPackage{ 0 };

        using Execute_t = std::uint64_t(void*, RE::IProcedureTreeItem::ExecStateContext*);
        REL::Relocation<Execute_t> s_origExecute;

        // Procedures are told apart by vtable (CommonLib has no class for BGSProcedureForceGreet or
        // BGSProcedureDialogue). Branches are matched by RTTI, so sequences (a branch subclass) are searched too (#46).
        bool HasProcedureTreeProcedure(const RE::IProcedureTreeItem* a_item, std::uintptr_t a_procVtbl) {
            if (!a_item) return false;
            if (const auto* procItem = skyrim_cast<const RE::BGSProcedureTreeProcedure*>(a_item)) {
                if (procItem->procedure && *reinterpret_cast<const std::uintptr_t*>(procItem->procedure) == a_procVtbl) {
                    return true;
                }
            } else if (const auto* branch = skyrim_cast<const RE::BGSProcedureTreeBranch*>(a_item)) {
                for (const auto* child : branch->conditions) {
                    if (HasProcedureTreeProcedure(child, a_procVtbl)) {
                        return true;
                    }
                }
            }
            return false;
        }

        bool HasProcedure(const RE::TESPackage* a_pkg, RE::PACKAGE_PROCEDURE_TYPE a_type, std::uintptr_t a_procVtbl) {
            if (!a_pkg) return false;
            if (a_pkg->procedureType == a_type) {
                return true;
            }
            const auto* customData = skyrim_cast<const RE::TESCustomPackageData*>(a_pkg->data);
            if (!customData) return false;
            if (HasProcedureTreeProcedure(customData->procedureTree, a_procVtbl)) {
                return true;
            }
            return customData->templateParent && HasProcedure(customData->templateParent, a_type, a_procVtbl);
        }

        bool HasDialogueProcedure(const RE::TESPackage* a_pkg) {
            static const std::uintptr_t kDialogueVtbl = REL::Relocation<std::uintptr_t>(RE::VTABLE_BGSProcedureDialogue[0]).address();
            return HasProcedure(a_pkg, RE::PACKAGE_PROCEDURE_TYPE::kDialogue, kDialogueVtbl);
        }

        RE::TESTopic* GetForceGreetTopic(const RE::TESPackage* a_pkg) {
            const auto* customData = a_pkg ? skyrim_cast<const RE::TESCustomPackageData*>(a_pkg->data) : nullptr;
            if (!customData) return nullptr;

            RE::TESTopic* topic = nullptr;
            ForEachPackageInput<RE::BGSPackageDataTopic>(a_pkg, [&](RE::BGSPackageDataTopic* a_input) {
                // kind 0 names a topic form; others index the engine's named topics
                if (!topic && a_input->kind == 0 && a_input->topic) {
                    topic = a_input->topic;
                }
            });
            if (topic) return topic;
            return customData->templateParent ? GetForceGreetTopic(customData->templateParent) : nullptr;
        }

        // Whether this ForceGreet procedure is the impersonating player's
        bool IsPlayerForceGreet(const RE::IProcedureTreeItem::ExecStateContext* a_execState) {
            return Session::GetSingleton()->IsActive() && a_execState && a_execState->context &&
                   a_execState->context->actor == RE::PlayerCharacter::GetSingleton() && a_execState->nodeState;
        }

        // Ends a procedure as succeeded, ending its package, as the engine does (AE ID 29479)
        void MarkProcedureSucceeded(RE::IProcedureTreeItem::ExecStateContext* a_execState) {
            a_execState->isComplete = true;
            a_execState->markedComplete = true;
            if (a_execState->successCompletesPackage) {
                a_execState->context->packageComplete = true;
            }
        }

        // BGSProcedureForceGreet greets the handle at nodeState+0x20, which its InitExecState (AE ID 28696) fills with
        // the player's (ID 403520) rather than reading a package target, so PackageRetarget can't reach it: the player
        // spun in place greeting itself. Points it at the puppet. (PackageRetarget still handles the package's other
        // inputs that name the player, such as a Travel branch's location.)
        void RetargetForceGreetToPuppet(RE::IProcedureTreeItem::ExecStateContext* a_execState) {
            constexpr std::uintptr_t kTargetHandleOffset = 0x20;
            if (auto* puppet = Session::GetSingleton()->GetPuppet()) {
                *reinterpret_cast<RE::ObjectRefHandle*>(reinterpret_cast<std::uintptr_t>(a_execState->nodeState) + kTargetHandleOffset) =
                    puppet->GetHandle();
            }
        }

        std::uint64_t Hook_Execute(void* a_this, RE::IProcedureTreeItem::ExecStateContext* a_execState) {
            if (!IsPlayerForceGreet(a_execState)) {
                return s_origExecute(a_this, a_execState);
            }
            // The procedure never sees the self-dialogue, so it greeted again and its scene never ended (#38). Once
            // greeted, succeed as the engine would.
            auto* context = a_execState->context;
            auto* package = context->package ? context->package->package : nullptr;
            const auto greeted = s_greetedPackage.load();
            if (package && greeted && package->GetFormID() == greeted) {
                MarkProcedureSucceeded(a_execState);
                return 0;
            }
            // Here rather than in InitExecState: Execute (ID 28698) reads the target before acting on it, and a procedure
            // restored from a save runs Execute without InitExecState
            RetargetForceGreetToPuppet(a_execState);
            auto ret = s_origExecute(a_this, a_execState);
            // ForceGreet sets forceGoodbye (+0xB2) while pathing, which would close self-dialogue next frame
            if (auto* topicMgr = RE::MenuTopicManager::GetSingleton()) {
                topicMgr->forceGoodbye = false;
            }
            return ret;
        }
    }

    void ForceGreet::InstallHooks() {
        REL::Relocation<std::uintptr_t> vtbl{ RE::VTABLE_BGSProcedureForceGreet[0] };
        s_origExecute = vtbl.write_vfunc(0x0C, &Hook_Execute);
        SKSE::log::info("Hooked BGSProcedureForceGreet::Execute (0x0C)");
    }

    bool ForceGreet::IsForceGreet(const RE::TESPackage* a_pkg) {
        static const std::uintptr_t kForceGreetVtbl = REL::Relocation<std::uintptr_t>(RE::VTABLE_BGSProcedureForceGreet[0]).address();
        return HasProcedure(a_pkg, RE::PACKAGE_PROCEDURE_TYPE::kGreet, kForceGreetVtbl);
    }

    void ForceGreet::AllowNewAttempt() {
        s_greetAttemptPackage = 0;
    }

    void ForceGreet::GreetPuppetInRange() {
        // Opens self-dialogue once per approach when a retargeted greet package brings the player to the puppet.
        // Travel and follow packages don't count: they stay in range, so they reopened it whenever idle AI engaged.
        auto* player = RE::PlayerCharacter::GetSingleton();
        auto* puppet = Session::GetSingleton()->GetPuppet();
        auto* curPkg = player ? player->GetCurrentPackage() : nullptr;
        if (!puppet || !curPkg) return;
        const auto pkgID = curPkg->GetFormID();
        if (pkgID == s_greetAttemptPackage || pkgID == s_greetedPackage.load()) return;

        const bool isForceGreetPkg = IsForceGreet(curPkg);
        if (!isForceGreetPkg && !(HasDialogueProcedure(curPkg) && PackageTargetsActor(curPkg, puppet))) return;

        float greetDist = isForceGreetPkg ? 300.0f : 250.0f;
        float dist = player->GetDistance(puppet, false, false);
        if (dist <= greetDist) {
            auto* topic = GetForceGreetTopic(curPkg);
            SKSE::log::info("Player package {:08X} reached puppet target (dist: {:.1f}, topic: {:08X}) - opening self-dialogue.",
                curPkg->GetFormID(), dist, topic ? topic->GetFormID() : 0);
            // Opening stops idle AI; this keeps a failed attempt from repeating every frame
            s_greetAttemptPackage = pkgID;
            if (DialogueManager::GetSingleton()->OpenSelfDialogue(puppet, topic) && isForceGreetPkg) {
                s_greetingPackage = pkgID;
            }
        }
    }

    void ForceGreet::OnSelfDialogueEnded() {
        if (!s_greetingPackage) return;
        auto* scene = GetPlayingScene(RE::PlayerCharacter::GetSingleton());
        s_greetedScene = scene ? scene->GetFormID() : 0;
        s_greetedPackage = s_greetingPackage;
        s_greetingPackage = 0;
        SKSE::log::info("ForceGreet package {:08X} has greeted (scene {:08X}); it now reports done",
            s_greetedPackage.load(), s_greetedScene);
    }

    void ForceGreet::ReleaseGreetedPackage() {
        const auto greeted = s_greetedPackage.load();
        if (!greeted) return;
        auto* player = RE::PlayerCharacter::GetSingleton();
        auto* scene = GetPlayingScene(player);
        auto* pkg = player ? player->GetCurrentPackage() : nullptr;
        const bool done = s_greetedScene ? (!scene || scene->GetFormID() != s_greetedScene)
                                        : (pkg && pkg->GetFormID() != greeted);
        if (!done) return;
        SKSE::log::info("Released greeted ForceGreet package {:08X}", greeted);
        s_greetedPackage = 0;
        s_greetedScene = 0;
    }

    void ForceGreet::Clear() {
        s_greetAttemptPackage = 0;
        s_greetingPackage = 0;
        s_greetedPackage = 0;
        s_greetedScene = 0;
    }

}
