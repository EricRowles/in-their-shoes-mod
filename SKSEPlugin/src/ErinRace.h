#pragma once

#include <array>
#include <cstdint>
#include <vector>

namespace InTheirShoes {

    // The Erin race's plugin (MuErinRace) paints skin textures, picked with its "SkinTexture" slider, over the skin of
    // the actors it knows, and tints their head parts (eyelashes, ears, tail...) and body. It keeps both per actor, so
    // it has to be told when the Dragonborn's look moves (#57).
    // Does nothing without that plugin.
    namespace ErinRace {
        inline constexpr std::int32_t kNoSkin = -1;

        // One of the plugin's tint colors
        struct Tint {
            std::uint32_t headPart{ 0 };  // kBody for the body's
            std::uint32_t tintSlot{ 0 };
            std::uint32_t maskSlot{ 0 };
            std::array<float, 4> hsva{};  // hue in degrees, the others as percentages
        };
        inline constexpr std::uint32_t kBody = 0xFFFFFFFF;

        // What the plugin adds to an actor
        struct Look {
            std::int32_t skin{ kNoSkin };
            std::vector<Tint> tints;

            bool IsEmpty() const { return skin == kNoSkin && tints.empty(); }
        };

        // Looks up the plugin's functions. Call once the game's data is loaded.
        void Initialize();

        // Empty if the actor isn't of the race
        Look CaptureLook(RE::Actor* a_actor);

        // Gives the look to an NPC, whose head must be loaded: the plugin recognizes the race by the head's mesh. Does
        // nothing if the NPC already has it. Main thread only.
        void ApplyLook(RE::Actor* a_npc, const Look& a_look);

        // Whether the race is one of the Erin race's
        bool IsErinRace(const RE::TESRace* a_race);

        // Has the plugin check the player's race. On its own it only does on load, in RaceMenu and after SwitchRace,
        // which FaceManager can't use (#39). When the player stops being an Erin, call it before the 3D is rebuilt, or
        // the plugin paints the new body too. When the player becomes one, call it on the main thread and after the
        // swap: the plugin then changes the loaded 3D, as on load, and doing that inside Revert froze the game (#57).
        void CheckPlayerRace();
    }

}
