#pragma once

namespace InTheirShoes {

    // A script's global native function, or null if there is none with that many parameters
    inline const RE::BSScript::IFunction* FindGlobalNative(const char* a_script, const char* a_name, std::uint32_t a_paramCount) {
        auto* vm = RE::BSScript::Internal::VirtualMachine::GetSingleton();
        RE::BSTSmartPointer<RE::BSScript::ObjectTypeInfo> type;
        if (!vm || !vm->GetScriptObjectType(a_script, type) || !type) return nullptr;

        // The script type keeps the function alive
        RE::BSTSmartPointer<RE::BSScript::IFunction> function;
        if (!type->LookupDeclaredStaticFunction(a_name, function, true)) return nullptr;
        return function->GetIsNative() && function->GetParamCount() == a_paramCount ? function.get() : nullptr;
    }

}
