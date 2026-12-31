#pragma once

#include <string>

namespace InTheirShoes {

    // RaceMenu's (skee64) own appearance data, which the engine's records don't hold: extra face sliders, sculpts,
    // body morphs, bone transforms (body scales), overlays and skin overrides (#57). Moved between actors as the text
    // of a RaceMenu preset. Does nothing without RaceMenu.
    namespace RaceMenu {
        // Looks up RaceMenu's functions. Call once the game's data is loaded.
        void Initialize();

        // The actor's RaceMenu data, or "" without RaceMenu
        std::string CapturePreset(RE::Actor* a_actor);

        // Replaces all of the actor's RaceMenu data. Also sets head parts, weight, face morphs and skin color, so apply
        // it before the rest of a FaceSnapshot, but after the race and sex, which it is applied for.
        bool ApplyPreset(RE::Actor* a_actor, const std::string& a_preset);

        // Applies the bone transforms again, after the actor's skeleton was reloaded
        void UpdateTransforms(RE::Actor* a_actor);
    }

}
