#include "PCH.h"
#include "FaceManager.h"
#include "Forms.h"
#include "ActorHooks.h"
#include "RaceMenu.h"
#include "LookMessages.h"

#include <algorithm>
#include <cmath>

namespace InTheirShoes {

    namespace {
        std::uint8_t ToByte(float a_channel) {
            return static_cast<std::uint8_t>(std::clamp(a_channel * 255.0f, 0.0f, 255.0f));
        }

        // Sets a_out's red, green and blue (its alpha is left alone)
        void SetRGB(RE::Color& a_out, const RE::Color& a_from) {
            a_out.red = a_from.red;
            a_out.green = a_from.green;
            a_out.blue = a_from.blue;
        }

        void SetRGB(RE::Color& a_out, const RE::NiColor& a_from) {
            a_out.red = ToByte(a_from.red);
            a_out.green = ToByte(a_from.green);
            a_out.blue = ToByte(a_from.blue);
        }

        // Dispels the current race's abilities, diseases and addictions, as SwitchRace (ID 38754) does. SwitchRace
        // itself left the player with no head (#39).
        void DispelRaceMagic(RE::Actor* a_actor) {
            auto* race = a_actor->GetRace();
            if (!race || !race->actorEffects || !race->actorEffects->spells) return;
            RE::BSPointerHandle<RE::Actor> anyCaster{};
            for (std::uint32_t i = 0; i < race->actorEffects->numSpells; ++i) {
                auto* spell = race->actorEffects->spells[i];
                if (!spell) continue;
                using Type = RE::MagicSystem::SpellType;
                const auto type = spell->GetSpellType();
                if (type == Type::kAbility || type == Type::kDisease || type == Type::kAddiction) {
                    a_actor->AsMagicTarget()->DispelEffect(spell, anyCaster);
                }
            }
        }

        // A body tint of 0,0,0 means none was set
        bool IsBlack(const RE::Color& a_color) {
            return a_color.red == 0 && a_color.green == 0 && a_color.blue == 0;
        }

        // The color of the actor's skin tone tint layer: the layer whose index is the race's skin tone mask
        std::optional<RE::Color> FindRaceSkinTone(RE::TESRace* a_race, RE::SEX a_sex, const std::vector<RE::TESNPC::Layer>& a_layers) {
            auto sexIdx = (a_sex == RE::SEX::kFemale) ? 1 : 0;
            if (!a_race || !a_race->faceRelatedData[sexIdx] || !a_race->faceRelatedData[sexIdx]->tintMasks) {
                return std::nullopt;
            }
            for (const auto* asset : *a_race->faceRelatedData[sexIdx]->tintMasks) {
                if (asset && asset->texture.skinTone == RE::TESRace::FaceRelatedData::TintAsset::TintLayer::SkinTone::kSkinTone) {
                    for (const auto& layer : a_layers) {
                        if (layer.tintIndex == asset->texture.index) {
                            return layer.tintColor;
                        }
                    }
                    break;
                }
            }
            return std::nullopt;
        }

        // Calls a_fn(material) for each geometry under a_root whose lighting material is a Material
        template <class Material, class Fn>
        void ForEachMaterial(RE::NiAVObject* a_root, Fn&& a_fn) {
            if (!a_root) return;
            RE::BSVisit::TraverseScenegraphGeometries(a_root, [&](RE::BSGeometry* a_geom) {
                auto* shaderProp = a_geom ? a_geom->lightingShaderProp_cast() : nullptr;
                if (auto* material = shaderProp ? skyrim_cast<Material*>(shaderProp->material) : nullptr) {
                    a_fn(material);
                }
                return RE::BSVisit::BSVisitControl::kContinue;
            });
        }

        template <class Material>
        Material* FindMaterial(RE::NiAVObject* a_root) {
            Material* found = nullptr;
            ForEachMaterial<Material>(a_root, [&](Material* a_material) { if (!found) found = a_material; });
            return found;
        }

        // Sets the rendered hair and skin tints, which the record's colors don't reach once the 3D is built
        void Apply3DShaderTints(RE::Actor* a_actor, const std::optional<RE::NiColor>& a_hairTint, const std::optional<RE::NiColor>& a_skinTint) {
            if (!a_actor) return;
            if (a_hairTint) {
                ForEachMaterial<RE::BSLightingShaderMaterialHairTint>(a_actor->GetHeadPartObject(RE::BGSHeadPart::HeadPartType::kHair),
                    [&](auto* a_material) { a_material->tintColor = *a_hairTint; });
            }
            if (a_skinTint) {
                // The face, then every skin geometry of the body
                const auto setSkin = [&](auto* a_material) { a_material->tintColor = *a_skinTint; };
                ForEachMaterial<RE::BSLightingShaderMaterialFacegenTint>(a_actor->GetHeadPartObject(RE::BGSHeadPart::HeadPartType::kFace), setSkin);
                ForEachMaterial<RE::BSLightingShaderMaterialFacegenTint>(a_actor->Get3D(), setSkin);
            }
        }

        // The player is tinted from its own skin tone mask as well as bodyTintColor, so set the mask in both tint
        // lists (base and overlay), as Game.SetNthTintMaskColor does.
        void SetPlayerSkinTone(RE::PlayerCharacter* a_player, const RE::Color& a_color) {
            if (!a_player || REL::Module::IsVR()) return;
            auto& data = a_player->GetPlayerRuntimeData();
            for (auto* list : { &data.tintMasks, data.overlayTintMasks }) {
                if (!list) continue;
                for (auto* mask : *list) {
                    if (mask && mask->type == RE::TintMask::Type::kSkinTone) {
                        SetRGB(mask->color, a_color);
                    }
                }
            }
        }

        // The skin tint to apply: the rendered one if captured, else the body tint, else the race's skin tone layer
        std::optional<RE::NiColor> ResolveSkinTint(const FaceSnapshot& a_snapshot) {
            if (a_snapshot.hasSkinTintColor) {
                return a_snapshot.skinTintColor;
            }
            if (!IsBlack(a_snapshot.bodyTintColor)) {
                return RE::NiColor(a_snapshot.bodyTintColor);
            }
            if (auto tone = FindRaceSkinTone(a_snapshot.race, a_snapshot.sex, a_snapshot.tintLayers)) {
                return RE::NiColor(*tone);
            }
            return std::nullopt;
        }

        // Sets the record's skin and hair colors (and the player's skin tone mask, which must match them)
        void ApplyTintColors(RE::Actor* a_actor, RE::TESNPC* a_npc, const FaceSnapshot& a_snapshot, const std::optional<RE::NiColor>& a_skinTint) {
            a_npc->bodyTintColor = a_snapshot.bodyTintColor;
            if (a_skinTint) {
                SetRGB(a_npc->bodyTintColor, *a_skinTint);
            }
            a_npc->SetHairColor(a_snapshot.hairColor);
            if (a_actor->IsPlayerRef()) {
                SetPlayerSkinTone(RE::PlayerCharacter::GetSingleton(), a_npc->bodyTintColor);
            }
        }

        // The player's tint masks as an NPC's tint layers for its race. The engine makes masks from layers the same way
        // round (ID 24786): the mask points at the race's tint texture, whose index the layer has. A race tint without
        // a layer gets the race's default color, so masks that don't show are kept too, at 0.
        std::vector<RE::TESNPC::Layer> CapturePlayerTintLayers(RE::PlayerCharacter* a_player, RE::TESRace* a_race, RE::SEX a_sex) {
            std::vector<RE::TESNPC::Layer> layers;
            const auto* faceData = a_race ? a_race->faceRelatedData[a_sex == RE::SEX::kFemale ? 1 : 0] : nullptr;
            if (!a_player || !faceData || !faceData->tintMasks || REL::Module::IsVR()) return layers;

            using SkinTone = RE::TESRace::FaceRelatedData::TintAsset::TintLayer::SkinTone;
            for (const auto* mask : a_player->GetPlayerRuntimeData().tintMasks) {
                if (!mask) continue;
                const auto isMasks = [&](const RE::TESRace::FaceRelatedData::TintAsset* a_asset) {
                    if (!a_asset) return false;
                    const auto& texture = a_asset->texture;
                    // A race has one skin tone; the others are told apart by texture, by path if RaceMenu replaced it
                    if (mask->type == RE::TintMask::Type::kSkinTone) return texture.skinTone == SkinTone::kSkinTone;
                    return mask->texture && (mask->texture == &texture.file || mask->texture->textureName == texture.file.textureName);
                };
                const auto asset = std::ranges::find_if(*faceData->tintMasks, isMasks);
                if (asset == faceData->tintMasks->end()) continue;

                RE::TESNPC::Layer layer{};
                layer.tintColor = mask->color;
                layer.tintIndex = (*asset)->texture.index;
                layer.preset = 0xFFFF;  // none: the color is the layer's own
                layer.interpolationValue = static_cast<std::uint16_t>(std::lround(std::clamp(mask->alpha, 0.0f, 1.0f) * 100.0f));
                layers.push_back(layer);
            }
            SKSE::log::info("Captured {} of the player's {} tint masks.", layers.size(), a_player->GetPlayerRuntimeData().tintMasks.size());
            return layers;
        }

        void FreeTintLayers(RE::TESNPC* a_npc) {
            if (!a_npc->tintLayers) return;
            for (auto* layer : *a_npc->tintLayers) {
                if (layer) {
                    RE::free(layer);
                }
            }
            a_npc->tintLayers->clear();
        }
    }

    std::optional<FaceSnapshot> FaceManager::CaptureSnapshot(RE::Actor* a_actor) {
        if (!a_actor) return std::nullopt;

        auto* base = a_actor->GetActorBase();
        if (!base) return std::nullopt;

        auto* npc = skyrim_cast<RE::TESNPC*>(base);
        if (!npc) return std::nullopt;

        FaceSnapshot snapshot;

        snapshot.race = npc->GetRace();
        snapshot.skin = npc->skin;
        snapshot.farSkin = npc->farSkin;
        // None for the player's own base record: it is the target snapshots are applied to
        auto* faceNPC = npc->faceNPC ? npc->faceNPC : npc;
        snapshot.faceNPC = Forms::IsPlayerBase(npc) || Forms::IsPlayerBase(faceNPC) ? nullptr : faceNPC;
        const char* dispName = a_actor->GetDisplayFullName();
        if (dispName && dispName[0] != '\0') {
            snapshot.fullName = dispName;
        } else {
            snapshot.fullName = npc->GetFullName();
        }
        snapshot.height = npc->height;

        // What SetScale sets, as a percentage. GetScale also includes the race's and the record's heights.
        snapshot.scale = static_cast<float>(a_actor->GetReferenceRuntimeData().refScale) / 100.0f;

        snapshot.weight = npc->weight;
        snapshot.sex = npc->GetSex();
        snapshot.bodyTintColor = npc->bodyTintColor;

        // Tint layers
        if (npc->tintLayers) {
            for (auto* layer : *npc->tintLayers) {
                if (layer) {
                    snapshot.tintLayers.push_back(*layer);
                }
            }
        }

        if (a_actor->IsPlayerRef()) {
            snapshot.playerTintLayers = CapturePlayerTintLayers(RE::PlayerCharacter::GetSingleton(), snapshot.race, snapshot.sex);
        }

        // Resolve skin tone from race tint assets if bodyTintColor is uninitialized (common on vanilla NPCs)
        if (IsBlack(snapshot.bodyTintColor)) {
            if (auto tone = FindRaceSkinTone(a_actor->GetRace(), snapshot.sex, snapshot.tintLayers)) {
                SetRGB(snapshot.bodyTintColor, *tone);
                snapshot.skinTintColor = RE::NiColor(*tone);
                snapshot.hasSkinTintColor = true;
            }
        }

        snapshot.voiceType = ActorHooks::GetNPCVoiceType(npc);

        if (npc->headRelatedData) {
            snapshot.hairColor = npc->headRelatedData->hairColor;
            snapshot.faceDetails = npc->headRelatedData->faceDetails;
        } else {
            snapshot.hairColor = nullptr;
            snapshot.faceDetails = nullptr;
        }

        // The rendered hair and skin tints, read from the 3D (the skin tint overrides the race-derived one)
        if (auto* hairMat = FindMaterial<RE::BSLightingShaderMaterialHairTint>(a_actor->GetHeadPartObject(RE::BGSHeadPart::HeadPartType::kHair))) {
            snapshot.hairTintColor = hairMat->tintColor;
            snapshot.hasHairTintColor = true;
        }
        if (auto* faceMat = FindMaterial<RE::BSLightingShaderMaterialFacegenTint>(a_actor->GetHeadPartObject(RE::BGSHeadPart::HeadPartType::kFace))) {
            snapshot.skinTintColor = faceMat->tintColor;
            snapshot.hasSkinTintColor = true;
        }

        // Face morphs & parts
        if (npc->faceData) {
            std::ranges::copy(npc->faceData->morphs, snapshot.morphs.begin());
            std::ranges::copy(npc->faceData->parts, snapshot.parts.begin());
        }

        // Comprehensive Head parts capture (all types 0..6)
        for (int t = 0; t <= static_cast<int>(RE::BGSHeadPart::HeadPartType::kEyebrows); ++t) {
            auto type = static_cast<RE::BGSHeadPart::HeadPartType>(t);
            auto* part = npc->GetCurrentHeadPartByType(type);
            if (!part) part = npc->GetHeadPartByType(type);
            if (part) {
                snapshot.headParts.push_back(part);
            }
        }
        if (npc->headParts && npc->numHeadParts > 0) {
            for (std::int8_t i = 0; i < npc->numHeadParts; ++i) {
                if (npc->headParts[i]) {
                    if (!std::ranges::contains(snapshot.headParts, npc->headParts[i])) snapshot.headParts.push_back(npc->headParts[i]);
                }
            }
        }

        return snapshot;
    }

    bool FaceManager::ApplySnapshot(RE::Actor* a_targetActor, const FaceSnapshot& a_snapshot, bool a_update3D, bool a_asPuppet) {
        if (!a_targetActor) return false;

        auto* base = a_targetActor->GetActorBase();
        if (!base) return false;

        auto* targetNPC = skyrim_cast<RE::TESNPC*>(base);
        if (!targetNPC) return false;

        // Read before the record changes: a new sex or race needs a new skeleton and behavior graph (below)
        const bool bodyChanges = targetNPC->GetSex() != a_snapshot.sex || (a_snapshot.race && a_targetActor->GetRace() != a_snapshot.race);

        // 1. Race, Skin & Face NPC
        if (a_snapshot.race) {
            // Racial abilities follow the race, as in SwitchRace (#39). Skipped without a_update3D (game revert).
            const bool switchRaceMagic = a_update3D && a_targetActor->IsPlayerRef() && a_targetActor->GetRace() != a_snapshot.race;
            if (switchRaceMagic) {
                DispelRaceMagic(a_targetActor);
            }
            targetNPC->race = a_snapshot.race;
            targetNPC->originalRace = a_snapshot.race;
            a_targetActor->GetActorRuntimeData().race = a_snapshot.race;
            if (switchRaceMagic) {
                // The race spells only
                a_targetActor->CastPermanentMagic(false, false, true, false);
            }
        }
        targetNPC->skin = a_snapshot.skin;
        targetNPC->farSkin = a_snapshot.farSkin;

        if (!a_asPuppet && a_snapshot.faceNPC && a_snapshot.faceNPC != targetNPC && !Forms::IsPlayerBase(a_snapshot.faceNPC)) {
            targetNPC->faceNPC = a_snapshot.faceNPC;
        } else {
            targetNPC->faceNPC = nullptr;
        }

        if (!a_snapshot.fullName.empty()) {
            targetNPC->fullName = a_snapshot.fullName;
            a_targetActor->SetDisplayName(a_snapshot.fullName, false);
        }

        // 2. Sex & Voice Type
        if (a_snapshot.sex == RE::SEX::kFemale) {
            targetNPC->actorData.actorBaseFlags.set(RE::ACTOR_BASE_DATA::Flag::kFemale);
        } else {
            targetNPC->actorData.actorBaseFlags.reset(RE::ACTOR_BASE_DATA::Flag::kFemale);
        }

        // RaceMenu's data: read for the race and sex set above, and partly overwritten by the steps below
        const bool raceMenuApplied = a_update3D && RaceMenu::ApplyPreset(a_targetActor, a_snapshot.raceMenuPreset);

        if (a_asPuppet) {
            targetNPC->voiceType = nullptr;
        } else {
            targetNPC->voiceType = a_snapshot.voiceType;
        }

        // 3. Body scales & tint
        targetNPC->height = a_snapshot.height;
        if (a_update3D) {
            a_targetActor->SetScale(a_snapshot.scale);
        }
        targetNPC->weight = a_snapshot.weight;

        // 4. Face details (the skin and hair colors are set after the tint layers)
        targetNPC->SetFaceTexture(a_snapshot.faceDetails);

        // 5. Face morphs & parts
        if (!targetNPC->faceData) {
            targetNPC->faceData = RE::calloc<RE::TESNPC::FaceData>(1);  // zeroed
        }
        if (targetNPC->faceData) {
            std::ranges::copy(a_snapshot.morphs, targetNPC->faceData->morphs);
            std::ranges::copy(a_snapshot.parts, targetNPC->faceData->parts);
        }

        // 6. Headparts Replacement
        if (targetNPC->headParts) {
            RE::free(targetNPC->headParts);
            targetNPC->headParts = nullptr;
            targetNPC->numHeadParts = 0;
        }
        if (!a_snapshot.headParts.empty()) {
            auto count = static_cast<std::int8_t>(a_snapshot.headParts.size());
            if (count > 0) {
                auto* newParts = RE::calloc<RE::BGSHeadPart*>(static_cast<std::size_t>(count));
                if (newParts) {
                    for (std::int8_t i = 0; i < count; ++i) {
                        newParts[i] = a_snapshot.headParts[i];
                    }
                    targetNPC->headParts = newParts;
                    targetNPC->numHeadParts = count;
                }
            }
        }

        // 6b. Tint Layers Replication
        const auto& tintLayers = a_asPuppet && !a_snapshot.playerTintLayers.empty() ? a_snapshot.playerTintLayers : a_snapshot.tintLayers;
        if (!tintLayers.empty() && !targetNPC->tintLayers) {
            if (auto* raw = RE::calloc<RE::BSTArray<RE::TESNPC::Layer*>>(1)) {
                targetNPC->tintLayers = new (raw) RE::BSTArray<RE::TESNPC::Layer*>();
            }
        }
        FreeTintLayers(targetNPC);
        if (targetNPC->tintLayers) {
            for (const auto& layer : tintLayers) {
                if (auto* newLayer = RE::calloc<RE::TESNPC::Layer>(1)) {
                    *newLayer = layer;
                    targetNPC->tintLayers->push_back(newLayer);
                }
            }
        }

        // 7. Skin & hair colors
        const auto skinTint = ResolveSkinTint(a_snapshot);
        ApplyTintColors(a_targetActor, targetNPC, a_snapshot, skinTint);

        if (a_update3D) {
            if (a_targetActor->IsPlayerRef()) {
                LookMessages::Send(LookMessages::kPlayerLookChanging, a_targetActor);
            }
            // Queue kSkeleton so the reset loads animations for the new sex and race, as the sexchange command does
            // (IDs 22108, 39907). (#40) Also when RaceMenu's bone transforms were replaced: it doesn't undo the
            // removed ones on the bones of a loaded skeleton. (#57) Always for the puppet: its 3D may have loaded from
            // its own race and sex before or after its record changed. (#22)
            if (bodyChanges || raceMenuApplied || a_asPuppet) {
                if (auto* process = a_targetActor->GetActorRuntimeData().currentProcess; process && process->middleHigh) {
                    process->middleHigh->update3DModel.set(RE::RESET_3D_FLAGS::kSkeleton);
                }
            }
            a_targetActor->DoReset3D(true);
            a_targetActor->Update3DModel();
            if (raceMenuApplied) {
                RaceMenu::UpdateTransforms(a_targetActor);
            }
            a_targetActor->UpdateHairColor();
            a_targetActor->UpdateSkinColor();

            Apply3DShaderTints(a_targetActor, a_snapshot.hasHairTintColor ? std::optional{ a_snapshot.hairTintColor } : std::nullopt, skinTint);
        }

        SKSE::log::info("Applied appearance snapshot (Race: {:08X}, Sex: {}, Voice: {:08X}, Tints: {}, Parts: {}) to actor {:08X}",
            a_snapshot.race ? a_snapshot.race->GetFormID() : 0u,
            a_snapshot.sex == RE::SEX::kFemale ? "Female" : "Male",
            targetNPC->voiceType ? targetNPC->voiceType->GetFormID() : 0u,
            tintLayers.size(),
            a_snapshot.headParts.size(),
            a_targetActor->GetFormID()
        );

        return true;
    }

    void FaceManager::HidePlayerMakeup() {
        auto* player = RE::PlayerCharacter::GetSingleton();
        if (!player || REL::Module::IsVR()) return;
        for (auto* mask : player->GetPlayerRuntimeData().tintMasks) {
            if (mask && mask->type != RE::TintMask::Type::kSkinTone) {
                mask->alpha = 0.0f;
            }
        }
    }

    void FaceManager::ReapplyTints(RE::Actor* a_actor, const FaceSnapshot& a_snapshot) {
        auto* npc = a_actor ? skyrim_cast<RE::TESNPC*>(a_actor->GetActorBase()) : nullptr;
        if (!npc) return;

        const auto skinTint = ResolveSkinTint(a_snapshot);
        ApplyTintColors(a_actor, npc, a_snapshot, skinTint);
        a_actor->UpdateHairColor();
        a_actor->UpdateSkinColor();
        Apply3DShaderTints(a_actor, a_snapshot.hasHairTintColor ? std::optional{ a_snapshot.hairTintColor } : std::nullopt, skinTint);
    }

}
