#pragma once

#include <cstdint>

namespace InTheirShoes {

    // The Erin race's plugin (MuErinRace) paints skin textures, picked with its "SkinTexture" slider, over the skin of
    // the actors it knows. It keeps the pick per actor, so it has to be told when the Dragonborn's look moves (#57).
    // Does nothing without that plugin.
    namespace ErinRace {
        inline constexpr std::int32_t kNoSkin = -1;

        // Looks up the plugin's functions. Call once the game's data is loaded.
        void Initialize();

        // The number of the skin the plugin paints on the actor, or kNoSkin
        std::int32_t GetSkin(RE::Actor* a_actor);

        // Paints the skin on an NPC, whose head must be loaded: the plugin recognizes the race by the head's mesh
        void SetSkin(RE::Actor* a_npc, std::int32_t a_skin);

        // Has the plugin check the player's race again. Call once the player's record is changed but before its 3D is
        // rebuilt, which the plugin paints as it is built.
        void OnPlayerRaceChanged();
    }

}
