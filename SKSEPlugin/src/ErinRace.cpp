#include "PCH.h"
#include "ErinRace.h"
#include "NativeLookup.h"

#include <algorithm>
#include <cmath>
#include <functional>

namespace InTheirShoes::ErinRace {

    namespace {
        // Papyrus natives of the ErinRace script
        using GetCurrentComplexionNumber_t = std::function<std::int32_t(RE::StaticFunctionTag*, RE::Actor*)>;
        using SetSkinByComplexionNumber_t = std::function<void(RE::StaticFunctionTag*, RE::Actor*, std::int32_t)>;
        using UpdateSkin_t = std::function<void(RE::StaticFunctionTag*, RE::Actor*)>;
        using RevalidationErinActor_t = std::function<void(RE::StaticFunctionTag*, RE::Actor*)>;

        // Tints are addressed by head part, tint slot and mask slot; the last argument of the getters picks hue,
        // saturation, value or alpha. The bool of the updates is whether to do it at once rather than next frame.
        using GetHSVAEx_t = std::function<float(RE::StaticFunctionTag*, RE::Actor*, std::uint32_t, std::uint8_t, std::uint8_t, std::uint32_t)>;
        using SetHeadPartTintEx_t = std::function<void(RE::StaticFunctionTag*, RE::Actor*, std::uint32_t, std::uint8_t, std::uint8_t, float, float, float, float)>;
        using GetSkinHSVAEx_t = std::function<float(RE::StaticFunctionTag*, RE::Actor*, std::uint8_t, std::uint32_t)>;
        using SetSkinTintEx_t = std::function<void(RE::StaticFunctionTag*, RE::Actor*, std::uint8_t, float, float, float, float)>;
        using UpdateTint_t = std::function<void(RE::StaticFunctionTag*, RE::Actor*, bool)>;

        const GetCurrentComplexionNumber_t* s_getSkin{ nullptr };
        const SetSkinByComplexionNumber_t* s_setSkin{ nullptr };
        const UpdateSkin_t* s_updateSkin{ nullptr };
        const RevalidationErinActor_t* s_revalidate{ nullptr };
        const GetHSVAEx_t* s_getHeadTint{ nullptr };
        const SetHeadPartTintEx_t* s_setHeadTint{ nullptr };
        const UpdateTint_t* s_updateHeadTint{ nullptr };
        const GetSkinHSVAEx_t* s_getBodyTint{ nullptr };
        const SetSkinTintEx_t* s_setBodyTint{ nullptr };
        const UpdateTint_t* s_updateBodyTint{ nullptr };
        REX::W32::HMODULE s_module{ nullptr };

        // The head part and tint slots the plugin registers for an actor: head, eyes, eye base, eyelashes (two), brows,
        // ears, tail and horns. Each has kMaskSlots masks, as does the body.
        constexpr std::pair<std::uint32_t, std::uint32_t> kHeadTintSlots[] = {
            { 1, 0 }, { 2, 0 }, { 2, 1 }, { 4, 0 }, { 4, 1 }, { 6, 0 }, { 35, 0 }, { 36, 0 }, { 37, 0 }
        };
        constexpr std::uint32_t kMaskSlots = 4;

        bool IsAvailable() {
            return s_module && s_getSkin && s_setSkin && s_updateSkin && s_revalidate;
        }

        bool AreTintsAvailable() {
            return IsAvailable() && s_getHeadTint && s_setHeadTint && s_updateHeadTint && s_getBodyTint && s_setBodyTint && s_updateBodyTint;
        }

        std::array<float, 4> GetTint(RE::Actor* a_actor, const Tint& a_slot) {
            const auto tintSlot = static_cast<std::uint8_t>(a_slot.tintSlot);
            const auto maskSlot = static_cast<std::uint8_t>(a_slot.maskSlot);
            std::array<float, 4> hsva{};
            for (std::uint32_t i = 0; i < hsva.size(); ++i) {
                hsva[i] = a_slot.headPart == kBody ? (*s_getBodyTint)(nullptr, a_actor, maskSlot, i) :
                                                     (*s_getHeadTint)(nullptr, a_actor, a_slot.headPart, tintSlot, maskSlot, i);
            }
            return hsva;
        }

        void SetTint(RE::Actor* a_actor, const Tint& a_tint) {
            const auto tintSlot = static_cast<std::uint8_t>(a_tint.tintSlot);
            const auto maskSlot = static_cast<std::uint8_t>(a_tint.maskSlot);
            const auto& [h, s, v, a] = a_tint.hsva;
            if (a_tint.headPart == kBody) {
                (*s_setBodyTint)(nullptr, a_actor, maskSlot, h, s, v, a);
            } else {
                (*s_setHeadTint)(nullptr, a_actor, a_tint.headPart, tintSlot, maskSlot, h, s, v, a);
            }
        }

        bool HasTint(RE::Actor* a_actor, const Tint& a_tint) {
            // The plugin keeps colors as RGB, so they don't come back exactly
            return std::ranges::equal(GetTint(a_actor, a_tint), a_tint.hsva, [](float a_lhs, float a_rhs) { return std::abs(a_lhs - a_rhs) < 0.5f; });
        }

        // The number of the skin the plugin paints on the actor, or kNoSkin
        std::int32_t GetSkin(RE::Actor* a_actor) {
            return (*s_getSkin)(nullptr, a_actor);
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
        s_revalidate = FindNative<RevalidationErinActor_t>("RevalidationErinActor", 1);
        s_getHeadTint = FindNative<GetHSVAEx_t>("GetHSVAEx", 5);
        s_setHeadTint = FindNative<SetHeadPartTintEx_t>("SetHeadPartTintEx", 8);
        s_updateHeadTint = FindNative<UpdateTint_t>("UpdateHeadPartTint", 2);
        s_getBodyTint = FindNative<GetSkinHSVAEx_t>("GetSkinHSVAEx", 3);
        s_setBodyTint = FindNative<SetSkinTintEx_t>("SetSkinTintEx", 6);
        s_updateBodyTint = FindNative<UpdateTint_t>("UpdateSkinTint", 2);
        if (IsAvailable()) {
            SKSE::log::info("Found the Erin race's skin functions{}.", AreTintsAvailable() ? " and tint functions" : ", but not its tint functions");
        } else {
            SKSE::log::warn("The Erin race's skin functions weren't found; its SkinTexture won't be moved between actors.");
        }
    }

    Look CaptureLook(RE::Actor* a_actor) {
        Look look;
        if (!a_actor || !IsAvailable() || !IsErinRace(a_actor->GetRace())) return look;

        look.skin = GetSkin(a_actor);
        if (AreTintsAvailable()) {
            for (std::uint32_t mask = 0; mask < kMaskSlots; ++mask) {
                for (const auto& [headPart, tintSlot] : kHeadTintSlots) {
                    look.tints.push_back({ headPart, tintSlot, mask });
                }
                look.tints.push_back({ kBody, 0, mask });
            }
            for (auto& tint : look.tints) {
                tint.hsva = GetTint(a_actor, tint);
            }
            // All zero means the plugin has no tints for the actor
            if (std::ranges::all_of(look.tints, [](const Tint& a_tint) { return a_tint.hsva == std::array<float, 4>{}; })) {
                look.tints.clear();
            }
        }
        SKSE::log::info("Captured the Erin race look of actor {:08X} (skin {}, {} tints).", a_actor->GetFormID(), look.skin, look.tints.size());
        return look;
    }

    void ApplyLook(RE::Actor* a_npc, const Look& a_look) {
        if (!a_npc || !IsAvailable() || a_look.IsEmpty()) return;

        const bool useTints = AreTintsAvailable();
        const auto hasTint = [&](const Tint& a_tint) { return HasTint(a_npc, a_tint); };
        const auto hasLook = [&] { return GetSkin(a_npc) == a_look.skin && (!useTints || std::ranges::all_of(a_look.tints, hasTint)); };
        if (hasLook()) return;

        // The plugin remembers whether an actor is of its race from the first time it saw the actor's head, which for
        // the puppet is often its own rather than the Dragonborn's. This also gives a newly recognized actor the
        // plugin's default tints, so it comes before setting them.
        (*s_revalidate)(nullptr, a_npc);
        if (GetSkin(a_npc) != a_look.skin) {
            (*s_setSkin)(nullptr, a_npc, a_look.skin);
            (*s_updateSkin)(nullptr, a_npc);
        }
        if (useTints) {
            bool headChanged = false;
            bool bodyChanged = false;
            for (const auto& tint : a_look.tints) {
                if (hasTint(tint)) continue;
                SetTint(a_npc, tint);
                (tint.headPart == kBody ? bodyChanged : headChanged) = true;
            }
            if (headChanged) (*s_updateHeadTint)(nullptr, a_npc, false);
            if (bodyChanged) (*s_updateBodyTint)(nullptr, a_npc, false);
        }

        if (hasLook()) {
            SKSE::log::info("Gave actor {:08X} the Dragonborn's Erin race look (skin {}).", a_npc->GetFormID(), a_look.skin);
        } else {
            // Expected while the actor's own head is still loaded; the next 3D update tries again
            SKSE::log::info("The Erin race's plugin didn't take the whole look (skin {}) for actor {:08X}.", a_look.skin, a_npc->GetFormID());
        }
    }

    bool IsErinRace(const RE::TESRace* a_race) {
        const auto* file = a_race ? a_race->GetFile(0) : nullptr;
        return file && file->GetFilename() == "ErinRace.esm"sv;
    }

    void CheckPlayerRace() {
        auto* player = RE::PlayerCharacter::GetSingleton();
        auto* holder = RE::ScriptEventSourceHolder::GetSingleton();
        auto* source = holder ? holder->GetEventSource<RE::TESSwitchRaceCompleteEvent>() : nullptr;
        if (!player || !source || !IsAvailable()) return;

        // The plugin gets the event SwitchRace sends; other listeners don't, as scripts would take it for a real race
        // change
        std::vector<RE::BSTEventSink<RE::TESSwitchRaceCompleteEvent>*> sinks;
        {
            RE::BSSpinLockGuard locker(source->lock);
            for (auto* sink : source->sinks) {
                if (sink && IsFromPlugin(sink)) sinks.push_back(sink);
            }
        }
        SKSE::log::info("Having the Erin race's plugin check the player's race ({} listeners).", sinks.size());
        const RE::TESSwitchRaceCompleteEvent event{ RE::NiPointer<RE::TESObjectREFR>(player) };
        for (auto* sink : sinks) {
            sink->ProcessEvent(&event, source);
        }
        SKSE::log::info("The Erin race's plugin checked the player's race.");
    }

}
