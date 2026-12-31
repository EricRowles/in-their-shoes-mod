#pragma once

#include <array>
#include <optional>
#include <string>
#include <vector>

#include "ErinRace.h"

namespace InTheirShoes {

    struct FaceSnapshot {
        RE::TESRace* race{ nullptr };
        RE::TESNPC* faceNPC{ nullptr };
        RE::TESObjectARMO* skin{ nullptr };
        RE::TESObjectARMO* farSkin{ nullptr };
        RE::BGSVoiceType* voiceType{ nullptr };
        RE::BGSColorForm* hairColor{ nullptr };
        RE::BGSTextureSet* faceDetails{ nullptr };
        RE::Color bodyTintColor{};
        float height{ 1.0f };
        float scale{ 1.0f };
        float weight{ 50.0f };
        RE::SEX sex{ RE::SEX::kNone };
        RE::BSFixedString fullName;

        // Face Morphs
        std::array<float, RE::TESNPC::FaceData::Morphs::kTotal> morphs{};
        std::array<std::int32_t, RE::TESNPC::FaceData::Parts::kTotal> parts{};

        // Head Parts
        std::vector<RE::BGSHeadPart*> headParts;

        // Tint Layers
        std::vector<RE::TESNPC::Layer> tintLayers;

        // The player only: the skin tone and makeup it really shows, which come from its own tint masks and not its
        // record's layers, as layers for the puppet's record (#57)
        std::vector<RE::TESNPC::Layer> playerTintLayers;

        // 3D Rendered Hair Tint Color
        RE::NiColor hairTintColor{ 0.0f, 0.0f, 0.0f };
        bool hasHairTintColor{ false };

        // 3D Rendered Skin Tint Color
        RE::NiColor skinTintColor{ 0.0f, 0.0f, 0.0f };
        bool hasSkinTintColor{ false };

        // RaceMenu's own data (RaceMenu::CapturePreset); empty without RaceMenu
        std::string raceMenuPreset;

        // What the Erin race's plugin adds (ErinRace::CaptureLook); empty for other races
        ErinRace::Look erinLook;
    };

    // Appearance capture/apply. The Dragonborn's saved appearance lives in ImpersonationManager's Baseline.
    namespace FaceManager {
        // Empty if the actor has no NPC base record
        std::optional<FaceSnapshot> CaptureSnapshot(RE::Actor* a_actor);

        // a_asPuppet: the puppet gets the Dragonborn's look but no voice type or face template of its own
        bool ApplySnapshot(RE::Actor* a_targetActor, const FaceSnapshot& a_snapshot, bool a_update3D = true, bool a_asPuppet = false);

        // Puts back only the snapshot's skin and hair colors, on the actor's current 3D
        void ReapplyTints(RE::Actor* a_actor, const FaceSnapshot& a_snapshot);

        // Hides the player's makeup, war paint and dirt. Applying the Dragonborn's RaceMenu preset brings them back.
        void HidePlayerMakeup();
    }

}
