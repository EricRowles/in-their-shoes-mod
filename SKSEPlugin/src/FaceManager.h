#pragma once

#include <array>
#include <optional>
#include <string>
#include <vector>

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

        // The rendered hair tint, if the 3D was loaded
        std::optional<RE::NiColor> hairTint;
        // The skin tint to show (ResolveSkinTint)
        std::optional<RE::NiColor> skinTint;

        // RaceMenu's own data (RaceMenu::CapturePreset); empty without RaceMenu
        std::string raceMenuPreset;
    };

    // Appearance capture/apply. The Dragonborn's saved appearance lives in ImpersonationManager's Baseline.
    namespace FaceManager {
        // Empty if the actor has no NPC base record
        std::optional<FaceSnapshot> CaptureSnapshot(RE::Actor* a_actor);

        // Without a rendered skin tint, uses the body tint, else the race's skin tone. CaptureSnapshot does this; saves
        // from v0.8.0 can hold a snapshot without one.
        void ResolveSkinTint(FaceSnapshot& a_snapshot);

        // Gives the actor the snapshot's look and rebuilds its 3D.
        // a_asPuppet: the puppet gets the Dragonborn's look but no voice type or face template of its own
        void ApplySnapshot(RE::Actor* a_actor, const FaceSnapshot& a_snapshot, bool a_asPuppet = false);

        // Puts the snapshot in the actor's records only, for an actor about to be replaced by a save's
        void ApplyRecord(RE::Actor* a_actor, const FaceSnapshot& a_snapshot);

        // Puts back only the snapshot's skin and hair colors, on the actor's current 3D
        void ReapplyTints(RE::Actor* a_actor, const FaceSnapshot& a_snapshot);

        // Hides the player's makeup, war paint and dirt. Applying the Dragonborn's RaceMenu preset brings them back.
        void HidePlayerMakeup();
    }

}
