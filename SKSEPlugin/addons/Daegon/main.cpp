#include "PCH.h"
#include "NativeLookup.h"
#include "Version.h"

// Add-on for In Their Shoes: stops a crash in the Daegon and Kaeserius mod's plugin while playing as Kaeserius (#59).
// Does nothing without that mod.

SKSEPluginInfo(
    .Version = { ITS_VERSION_MAJOR, ITS_VERSION_MINOR, ITS_VERSION_PATCH, 0 },
    .Name = "InTheirShoes_Daegon",
    .Author = "ParanoidKing",
    .SupportEmail = "",
    .StructCompatibility = SKSE::StructCompatibility::Independent,
    .RuntimeCompatibility = SKSE::VersionIndependence::AddressLibrary
)

namespace InTheirShoes {
    namespace {
        // EnsureUniqueCombatTargets(Actor, Actor) gives two fighters different targets. It reads both actors' combat AI
        // (CombatController) after checking only that they're in combat. Kaeserius's quest alias script calls it every
        // 20 s in a fight, for the actor in the alias. That is the player while it plays Kaeserius, and the player has
        // combat AI only while idle AI fights for it. Without one there is no target to change, so the call is skipped.
        constexpr auto kScript = "k101PapyrusFunctionsScript";
        constexpr auto kFunction = "EnsureUniqueCombatTargets";
        constexpr std::uint32_t kParamCount = 2;

        using Variable = RE::BSScript::Variable;
        using StackFrame = RE::BSScript::StackFrame;
        using VM = RE::BSScript::Internal::VirtualMachine;
        using NativeFunction = RE::BSScript::NF_util::NativeFunctionBase;
        using MarshallAndDispatch_t = bool(const NativeFunction*, Variable&, VM&, RE::VMStackID, Variable&, const StackFrame&);
        constexpr std::size_t kMarshallAndDispatchIndex = 0x16;
        MarshallAndDispatch_t* s_original{ nullptr };

        bool HaveCombatAI(const StackFrame& a_frame) {
            const auto page = a_frame.GetPageForFrame();
            for (std::uint32_t i = 0; i < kParamCount; ++i) {
                const auto* actor = a_frame.GetStackFrameVariable(i, page).Unpack<RE::Actor*>();
                if (!actor || !actor->GetActorRuntimeData().combatController || !actor->GetCombatGroup()) return false;
            }
            return true;
        }

        // The mod's other natives with the same signature share this vtable
        bool MarshallAndDispatch(const NativeFunction* a_this, Variable& a_self, VM& a_vm, RE::VMStackID a_stackID,
            Variable& a_result, const StackFrame& a_frame) {
            static const RE::BSFixedString name{ kFunction };
            if (a_this->GetName() == name && !HaveCombatAI(a_frame)) {
                a_result.SetBool(false);  // No target was changed
                return true;
            }
            return s_original(a_this, a_self, a_vm, a_stackID, a_result, a_frame);
        }

        void OnSKSEMessage(SKSE::MessagingInterface::Message* a_message) {
            if (!a_message || a_message->type != SKSE::MessagingInterface::kDataLoaded || s_original) return;
            if (!REX::W32::GetModuleHandleW(L"k101PapyrusFunctions.dll")) {
                SKSE::log::info("The Daegon and Kaeserius mod isn't installed; nothing to do.");
                return;
            }
            const auto* function = FindGlobalNative(kScript, kFunction, kParamCount);
            if (!function) {
                SKSE::log::error("{}.{} wasn't found; fighting as Kaeserius may crash.", kScript, kFunction);
                return;
            }
            const auto vtable = *reinterpret_cast<const std::uintptr_t*>(function);
            s_original = reinterpret_cast<MarshallAndDispatch_t* const*>(vtable)[kMarshallAndDispatchIndex];
            REL::safe_write(vtable + kMarshallAndDispatchIndex * sizeof(std::uintptr_t), reinterpret_cast<std::uintptr_t>(&MarshallAndDispatch));
            SKSE::log::info("Guarded {}.{}.", kScript, kFunction);
        }
    }
}

SKSEPluginLoad(const SKSE::LoadInterface* a_skse) {
    SKSE::Init(a_skse, {
        .logLevel = REX::ELogLevel::Info,
        .logPattern = "[%Y-%m-%d %H:%M:%S.%e] [%l] [%t] [%s:%#] %v",
    });
    return SKSE::GetMessagingInterface()->RegisterListener(InTheirShoes::OnSKSEMessage);
}
