#include "PCH.h"
#include "RaceMenu.h"

#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>

namespace InTheirShoes::RaceMenu {

    // RaceMenu 0.4.19.16 doesn't register the "Preset" interface its IPluginInterface.h declares, and the interfaces it
    // does register can't read the extra face sliders or sculpts. Its Papyrus natives reach all of it, so their C++
    // functions are called directly: a script call would only run after Impersonate has changed the actors.

    namespace {
        // Papyrus natives as RaceMenu declares them. SKSE passes a string as its character pointer.
        using SaveCharacterPreset_t = void(void* a_tag, RE::Actor* a_actor, const char* a_fileName);
        using LoadCharacterPresetEx_t = bool(void* a_tag, RE::Actor* a_actor, const char* a_fileName, RE::BGSColorForm* a_hairColor, std::uint32_t a_flags);
        using ReferenceFunction_t = void(void* a_tag, RE::TESObjectREFR* a_ref);

        SaveCharacterPreset_t* s_savePreset{ nullptr };
        LoadCharacterPresetEx_t* s_loadPreset{ nullptr };
        ReferenceFunction_t* s_removeSkinOverrides{ nullptr };
        ReferenceFunction_t* s_updateTransforms{ nullptr };

        // Overrides, body morphs, transforms and skin overrides
        constexpr std::uint32_t kApplyAll = 0xF;

        // RaceMenu only reads and writes presets as files in its preset folder. Ours exists only during a call.
        constexpr auto kPresetName = "InTheirShoes_Temp";
        const std::filesystem::path kPresetPath{ "Data/SKSE/Plugins/CharGen/Presets/InTheirShoes_Temp.jslot" };
        std::mutex s_presetFileLock;

        void DeletePresetFile() {
            std::error_code error;
            std::filesystem::remove(kPresetPath, error);
        }

        // The C++ function behind a global native registered by an SKSE plugin, or null
        template <class Function>
        Function* FindNative(const char* a_script, const char* a_name, std::uint32_t a_paramCount) {
            auto* vm = RE::BSScript::Internal::VirtualMachine::GetSingleton();
            RE::BSTSmartPointer<RE::BSScript::ObjectTypeInfo> type;
            if (!vm || !vm->GetScriptObjectType(a_script, type) || !type || !type->IsLinkedValid()) return nullptr;

            const RE::BSFixedString name(a_name);
            const auto* functions = type->GetGlobalFuncIter();
            for (std::uint32_t i = 0; i < type->GetNumGlobalFuncs(); ++i) {
                const auto* function = functions[i].func.get();
                if (!function || function->GetName() != name) continue;
                if (!function->GetIsNative() || function->GetParamCount() != a_paramCount) return nullptr;
                // SKSE's NativeFunction keeps its callback right after the engine's NativeFunctionBase
                constexpr auto kCallback = sizeof(RE::BSScript::NF_util::NativeFunctionBase);
                return *reinterpret_cast<Function* const*>(reinterpret_cast<std::uintptr_t>(function) + kCallback);
            }
            return nullptr;
        }

        bool IsAvailable() {
            return s_savePreset && s_loadPreset && s_removeSkinOverrides && s_updateTransforms;
        }
    }

    void Initialize() {
        if (!REX::W32::GetModuleHandleW(L"skee64.dll")) {
            SKSE::log::info("RaceMenu isn't installed; only the game's own appearance data is copied.");
            return;
        }
        s_savePreset = FindNative<SaveCharacterPreset_t>("CharGen", "SaveCharacterPreset", 2);
        s_loadPreset = FindNative<LoadCharacterPresetEx_t>("CharGen", "LoadCharacterPresetEx", 4);
        s_removeSkinOverrides = FindNative<ReferenceFunction_t>("NiOverride", "RemoveAllReferenceSkinOverrides", 1);
        s_updateTransforms = FindNative<ReferenceFunction_t>("NiOverride", "UpdateAllReferenceTransforms", 1);
        if (IsAvailable()) {
            SKSE::log::info("Found RaceMenu's preset functions.");
        } else {
            SKSE::log::warn("RaceMenu's preset functions weren't found; its sliders and body scales won't be copied.");
        }
    }

    std::string CapturePreset(RE::Actor* a_actor) {
        if (!a_actor || !IsAvailable()) return {};

        std::scoped_lock lock(s_presetFileLock);
        DeletePresetFile();
        s_savePreset(nullptr, a_actor, kPresetName);
        std::string preset;
        if (std::ifstream file(kPresetPath, std::ios::binary); file) {
            preset.assign(std::istreambuf_iterator<char>(file), {});
        }
        DeletePresetFile();

        if (preset.empty()) {
            SKSE::log::error("RaceMenu didn't save the appearance of actor {:08X}.", a_actor->GetFormID());
        } else {
            SKSE::log::info("Captured the RaceMenu data of actor {:08X} ({} bytes).", a_actor->GetFormID(), preset.size());
        }
        return preset;
    }

    bool ApplyPreset(RE::Actor* a_actor, const std::string& a_preset) {
        if (!a_actor || a_preset.empty() || !IsAvailable()) return false;

        std::scoped_lock lock(s_presetFileLock);
        std::error_code error;
        std::filesystem::create_directories(kPresetPath.parent_path(), error);
        {
            std::ofstream file(kPresetPath, std::ios::binary | std::ios::trunc);
            file.write(a_preset.data(), static_cast<std::streamsize>(a_preset.size()));
            file.close();
            if (!file) {
                SKSE::log::error("Couldn't write the RaceMenu preset for actor {:08X}.", a_actor->GetFormID());
                DeletePresetFile();
                return false;
            }
        }
        // Loading a preset replaces everything but skin overrides, which it only adds to
        s_removeSkinOverrides(nullptr, a_actor);
        const bool applied = s_loadPreset(nullptr, a_actor, kPresetName, nullptr, kApplyAll);
        DeletePresetFile();

        if (applied) {
            SKSE::log::info("Applied RaceMenu data to actor {:08X}.", a_actor->GetFormID());
        } else {
            SKSE::log::error("RaceMenu couldn't apply its data to actor {:08X}.", a_actor->GetFormID());
        }
        return applied;
    }

    void UpdateTransforms(RE::Actor* a_actor) {
        if (a_actor && IsAvailable()) {
            s_updateTransforms(nullptr, a_actor);
        }
    }

}
