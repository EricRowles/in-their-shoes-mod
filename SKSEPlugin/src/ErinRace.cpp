#include "PCH.h"
#include "ErinRace.h"
#include "NativeLookup.h"

#include <functional>

namespace InTheirShoes::ErinRace {

    namespace {
        // Papyrus natives of the ErinRace script
        using GetCurrentComplexionNumber_t = std::function<std::int32_t(RE::StaticFunctionTag*, RE::Actor*)>;
        using SetSkinByComplexionNumber_t = std::function<void(RE::StaticFunctionTag*, RE::Actor*, std::int32_t)>;
        using UpdateSkin_t = std::function<void(RE::StaticFunctionTag*, RE::Actor*)>;

        const GetCurrentComplexionNumber_t* s_getSkin{ nullptr };
        const SetSkinByComplexionNumber_t* s_setSkin{ nullptr };
        const UpdateSkin_t* s_updateSkin{ nullptr };
        REX::W32::HMODULE s_module{ nullptr };

        bool IsAvailable() {
            return s_module && s_getSkin && s_setSkin && s_updateSkin;
        }

        template <class Function>
        const Function* FindNative(const char* a_name, std::uint32_t a_paramCount) {
            const auto* function = static_cast<const Function*>(FindNativeCallback("ErinRace", a_name, a_paramCount));
            return function && *function ? function : nullptr;
        }

        // Whether the object's class is defined in the Erin race's plugin
        bool IsFromPlugin(const void* a_object) {
            const void* vtable = *static_cast<const void* const*>(a_object);
            REX::W32::MEMORY_BASIC_INFORMATION info{};
            return REX::W32::VirtualQuery(vtable, &info, sizeof(info)) != 0 && info.allocationBase == s_module;
        }
    }

    void Initialize() {
        s_module = REX::W32::GetModuleHandleW(L"MuErinRace.dll");
        if (!s_module) return;

        s_getSkin = FindNative<GetCurrentComplexionNumber_t>("GetCurrentComplexionNumber", 1);
        s_setSkin = FindNative<SetSkinByComplexionNumber_t>("SetSkinByComplexionNumber", 2);
        s_updateSkin = FindNative<UpdateSkin_t>("UpdateSkin", 1);
        if (IsAvailable()) {
            SKSE::log::info("Found the Erin race's skin functions.");
        } else {
            SKSE::log::warn("The Erin race's skin functions weren't found; its SkinTexture won't be moved between actors.");
        }
    }

    std::int32_t GetSkin(RE::Actor* a_actor) {
        return a_actor && IsAvailable() ? (*s_getSkin)(nullptr, a_actor) : kNoSkin;
    }

    void SetSkin(RE::Actor* a_npc, std::int32_t a_skin) {
        if (!a_npc || !IsAvailable() || GetSkin(a_npc) == a_skin) return;
        (*s_setSkin)(nullptr, a_npc, a_skin);
        (*s_updateSkin)(nullptr, a_npc);
        if (GetSkin(a_npc) == a_skin) {
            SKSE::log::info("Set the Erin race skin of actor {:08X} to {}.", a_npc->GetFormID(), a_skin);
        } else {
            // Expected while the actor's own head is still loaded; the next 3D update tries again
            SKSE::log::info("The Erin race's plugin didn't take skin {} for actor {:08X}.", a_skin, a_npc->GetFormID());
        }
    }

    void OnPlayerRaceChanged() {
        auto* player = RE::PlayerCharacter::GetSingleton();
        auto* holder = RE::ScriptEventSourceHolder::GetSingleton();
        auto* source = holder ? holder->GetEventSource<RE::TESSwitchRaceCompleteEvent>() : nullptr;
        if (!player || !source || !IsAvailable()) return;

        // The plugin only checks the player's race on load, in RaceMenu and after SwitchRace, which FaceManager can't
        // use (#39). Until then it painted the Dragonborn's skin on the donor's body. It gets the event SwitchRace
        // sends; other listeners don't, as scripts would take it for a real race change.
        std::vector<RE::BSTEventSink<RE::TESSwitchRaceCompleteEvent>*> sinks;
        {
            RE::BSSpinLockGuard locker(source->lock);
            for (auto* sink : source->sinks) {
                if (sink && IsFromPlugin(sink)) sinks.push_back(sink);
            }
        }
        const RE::TESSwitchRaceCompleteEvent event{ RE::NiPointer<RE::TESObjectREFR>(player) };
        for (auto* sink : sinks) {
            sink->ProcessEvent(&event, source);
        }
        SKSE::log::info("Had the Erin race's plugin check the player's race ({} listeners).", sinks.size());
    }

}
