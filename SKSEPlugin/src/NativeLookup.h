#pragma once

namespace InTheirShoes {

    // Where a global native function of another SKSE plugin keeps its C++ callback, or null if there is no such native.
    // SKSE's NativeFunction stores a function pointer there, CommonLib's a std::function: both right after the
    // engine's NativeFunctionBase.
    inline const void* FindNativeCallback(const char* a_script, const char* a_name, std::uint32_t a_paramCount) {
        auto* vm = RE::BSScript::Internal::VirtualMachine::GetSingleton();
        RE::BSTSmartPointer<RE::BSScript::ObjectTypeInfo> type;
        if (!vm || !vm->GetScriptObjectType(a_script, type) || !type || !type->IsLinkedValid()) return nullptr;

        const RE::BSFixedString name(a_name);
        const auto* functions = type->GetGlobalFuncIter();
        for (std::uint32_t i = 0; i < type->GetNumGlobalFuncs(); ++i) {
            const auto* function = functions[i].func.get();
            if (!function || function->GetName() != name) continue;
            if (!function->GetIsNative() || function->GetParamCount() != a_paramCount) return nullptr;
            return reinterpret_cast<const std::byte*>(function) + sizeof(RE::BSScript::NF_util::NativeFunctionBase);
        }
        return nullptr;
    }

}
