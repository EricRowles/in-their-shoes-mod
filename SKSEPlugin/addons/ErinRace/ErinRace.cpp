#include "PCH.h"
#include "ErinRace.h"
#include "NativeLookup.h"

#include <algorithm>
#include <cmath>
#include <functional>

namespace InTheirShoes::ErinRace {

    namespace {
        // A global native of the ErinRace script. The plugin is made with CommonLib, whose NativeFunction this reaches
        // into, and is called directly as a script call would only run after the look has moved.
        template <class Signature>
        class Native;

        template <class R, class... Args>
        class Native<R(Args...)> {
            using Function = RE::BSScript::NativeFunction<false, R(RE::StaticFunctionTag*, Args...), R, RE::StaticFunctionTag*, Args...>;
            struct Access : Function {
                static const auto& GetCallback(const RE::BSScript::IFunction* a_function) { return static_cast<const Access*>(a_function)->_stub; }
            };

        public:
            bool Find(const char* a_name) {
                const auto* function = FindGlobalNative("ErinRace", a_name, sizeof...(Args));
                _callback = function ? std::addressof(Access::GetCallback(function)) : nullptr;
                return _callback && *_callback;
            }

            R operator()(Args... a_args) const { return (*_callback)(nullptr, a_args...); }

        private:
            const std::function<R(RE::StaticFunctionTag*, Args...)>* _callback{ nullptr };
        };

        Native<std::int32_t(RE::Actor*)> s_getSkin;
        Native<void(RE::Actor*, std::int32_t)> s_setSkin;
        Native<void(RE::Actor*)> s_updateSkin;
        Native<void(RE::Actor*)> s_revalidate;
        // Tints are addressed by head part, tint slot and mask slot; the last argument of the getters picks hue,
        // saturation, value or alpha. The bool of the updates is whether to do it at once rather than next frame.
        Native<float(RE::Actor*, std::uint32_t, std::uint8_t, std::uint8_t, std::uint32_t)> s_getHeadTint;
        Native<void(RE::Actor*, std::uint32_t, std::uint8_t, std::uint8_t, float, float, float, float)> s_setHeadTint;
        Native<void(RE::Actor*, bool)> s_updateHeadTint;
        Native<float(RE::Actor*, std::uint8_t, std::uint32_t)> s_getBodyTint;
        Native<void(RE::Actor*, std::uint8_t, float, float, float, float)> s_setBodyTint;
        Native<void(RE::Actor*, bool)> s_updateBodyTint;
        REX::W32::HMODULE s_module{ nullptr };

        // The head part and tint slots the plugin registers for an actor: head, eyes, eye base, eyelashes (two), brows,
        // ears, tail and horns. Each has kMaskSlots masks, as does the body.
        constexpr std::pair<std::uint32_t, std::uint32_t> kHeadTintSlots[] = {
            { 1, 0 }, { 2, 0 }, { 2, 1 }, { 4, 0 }, { 4, 1 }, { 6, 0 }, { 35, 0 }, { 36, 0 }, { 37, 0 }
        };
        constexpr std::uint32_t kMaskSlots = 4;

        std::array<float, 4> GetTint(RE::Actor* a_actor, const Tint& a_slot) {
            const auto tintSlot = static_cast<std::uint8_t>(a_slot.tintSlot);
            const auto maskSlot = static_cast<std::uint8_t>(a_slot.maskSlot);
            std::array<float, 4> hsva{};
            for (std::uint32_t i = 0; i < hsva.size(); ++i) {
                hsva[i] = a_slot.headPart == kBody ? s_getBodyTint(a_actor, maskSlot, i) :
                                                     s_getHeadTint(a_actor, a_slot.headPart, tintSlot, maskSlot, i);
            }
            return hsva;
        }

        void SetTint(RE::Actor* a_actor, const Tint& a_tint) {
            const auto tintSlot = static_cast<std::uint8_t>(a_tint.tintSlot);
            const auto maskSlot = static_cast<std::uint8_t>(a_tint.maskSlot);
            const auto& [h, s, v, a] = a_tint.hsva;
            if (a_tint.headPart == kBody) {
                s_setBodyTint(a_actor, maskSlot, h, s, v, a);
            } else {
                s_setHeadTint(a_actor, a_tint.headPart, tintSlot, maskSlot, h, s, v, a);
            }
        }

        bool HasTint(RE::Actor* a_actor, const Tint& a_tint) {
            // The plugin keeps colors as RGB, so they don't come back exactly
            return std::ranges::equal(GetTint(a_actor, a_tint), a_tint.hsva, [](float a_lhs, float a_rhs) { return std::abs(a_lhs - a_rhs) < 0.5f; });
        }

        // Whether the object's class is defined in the Erin race's plugin
        bool IsFromPlugin(const void* a_object) {
            const void* vtable = *static_cast<const void* const*>(a_object);
            REX::W32::MEMORY_BASIC_INFORMATION info{};
            return REX::W32::VirtualQuery(vtable, &info, sizeof(info)) != 0 && info.allocationBase == s_module;
        }
    }

    bool Initialize() {
        s_module = REX::W32::GetModuleHandleW(L"MuErinRace.dll");
        return s_module &&
               s_getSkin.Find("GetCurrentComplexionNumber") && s_setSkin.Find("SetSkinByComplexionNumber") &&
               s_updateSkin.Find("UpdateSkin") && s_revalidate.Find("RevalidationErinActor") &&
               s_getHeadTint.Find("GetHSVAEx") && s_setHeadTint.Find("SetHeadPartTintEx") && s_updateHeadTint.Find("UpdateHeadPartTint") &&
               s_getBodyTint.Find("GetSkinHSVAEx") && s_setBodyTint.Find("SetSkinTintEx") && s_updateBodyTint.Find("UpdateSkinTint");
    }

    Look CaptureLook(RE::Actor* a_actor) {
        Look look;
        if (!IsErinRace(a_actor->GetRace())) return look;

        look.skin = s_getSkin(a_actor);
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
        SKSE::log::info("Captured the Erin race look of actor {:08X} (skin {}, {} tints).", a_actor->GetFormID(), look.skin, look.tints.size());
        return look;
    }

    void ApplyLook(RE::Actor* a_npc, const Look& a_look) {
        if (a_look.IsEmpty()) return;

        const auto hasTint = [&](const Tint& a_tint) { return HasTint(a_npc, a_tint); };
        const auto hasLook = [&] { return s_getSkin(a_npc) == a_look.skin && std::ranges::all_of(a_look.tints, hasTint); };
        if (hasLook()) return;

        // The plugin remembers whether an actor is of its race from the first time it saw the actor's head, which for
        // the puppet is often its own rather than the Dragonborn's. This also gives a newly recognized actor the
        // plugin's default tints, so it comes before setting them.
        s_revalidate(a_npc);
        if (s_getSkin(a_npc) != a_look.skin) {
            s_setSkin(a_npc, a_look.skin);
            s_updateSkin(a_npc);
        }
        bool headChanged = false;
        bool bodyChanged = false;
        for (const auto& tint : a_look.tints) {
            if (hasTint(tint)) continue;
            SetTint(a_npc, tint);
            (tint.headPart == kBody ? bodyChanged : headChanged) = true;
        }
        if (headChanged) s_updateHeadTint(a_npc, false);
        if (bodyChanged) s_updateBodyTint(a_npc, false);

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
        if (!player || !source) return;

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
    }

}
