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

        // Sets the record's skin and hair colors (and the player's skin tone mask, which must match them)
        void SetTintColors(RE::Actor* a_actor, RE::TESNPC* a_npc, const FaceSnapshot& a_snapshot) {
            a_npc->bodyTintColor = a_snapshot.bodyTintColor;
            if (a_snapshot.skinTint) {
                SetRGB(a_npc->bodyTintColor, *a_snapshot.skinTint);
            }
            a_npc->SetHairColor(a_snapshot.hairColor);
            if (a_actor->IsPlayerRef()) {
                SetPlayerSkinTone(RE::PlayerCharacter::GetSingleton(), a_npc->bodyTintColor);
            }
        }

        // Shows the record's skin and hair colors on the current 3D
        void Update3DTints(RE::Actor* a_actor, const FaceSnapshot& a_snapshot) {
            a_actor->UpdateHairColor();
            a_actor->UpdateSkinColor();
            Apply3DShaderTints(a_actor, a_snapshot.hairTint, a_snapshot.skinTint);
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

        // The race, face template, name and sex: what RaceMenu's data is applied for
        void SetIdentity(RE::Actor* a_actor, RE::TESNPC* a_npc, const FaceSnapshot& a_snapshot, bool a_asPuppet) {
            if (a_snapshot.race) {
                a_npc->race = a_snapshot.race;
                a_npc->originalRace = a_snapshot.race;
                a_actor->GetActorRuntimeData().race = a_snapshot.race;
            }
            a_npc->skin = a_snapshot.skin;
            a_npc->farSkin = a_snapshot.farSkin;
            const bool hasFaceNPC = !a_asPuppet && a_snapshot.faceNPC != a_npc && !Forms::IsPlayerBase(a_snapshot.faceNPC);
            a_npc->faceNPC = hasFaceNPC ? a_snapshot.faceNPC : nullptr;

            if (!a_snapshot.fullName.empty()) {
                a_npc->fullName = a_snapshot.fullName;
                a_actor->SetDisplayName(a_snapshot.fullName, false);
            }
            if (a_snapshot.sex == RE::SEX::kFemale) {
                a_npc->actorData.actorBaseFlags.set(RE::ACTOR_BASE_DATA::Flag::kFemale);
            } else {
                a_npc->actorData.actorBaseFlags.reset(RE::ACTOR_BASE_DATA::Flag::kFemale);
            }
        }

        void SetHeadParts(RE::TESNPC* a_npc, const std::vector<RE::BGSHeadPart*>& a_parts) {
            if (a_npc->headParts) {
                RE::free(a_npc->headParts);
                a_npc->headParts = nullptr;
                a_npc->numHeadParts = 0;
            }
            if (a_parts.empty()) return;
            if (auto* parts = RE::calloc<RE::BGSHeadPart*>(a_parts.size())) {
                std::ranges::copy(a_parts, parts);
                a_npc->headParts = parts;
                a_npc->numHeadParts = static_cast<std::int8_t>(a_parts.size());
            }
        }

        void SetTintLayers(RE::TESNPC* a_npc, const std::vector<RE::TESNPC::Layer>& a_layers) {
            if (!a_layers.empty() && !a_npc->tintLayers) {
                if (auto* raw = RE::calloc<RE::BSTArray<RE::TESNPC::Layer*>>(1)) {
                    a_npc->tintLayers = new (raw) RE::BSTArray<RE::TESNPC::Layer*>();
                }
            }
            if (!a_npc->tintLayers) return;
            for (auto* layer : *a_npc->tintLayers) {
                if (layer) RE::free(layer);
            }
            a_npc->tintLayers->clear();
            for (const auto& layer : a_layers) {
                if (auto* newLayer = RE::calloc<RE::TESNPC::Layer>(1)) {
                    *newLayer = layer;
                    a_npc->tintLayers->push_back(newLayer);
                }
            }
        }

        // The rest of the record
        void SetFeatures(RE::Actor* a_actor, RE::TESNPC* a_npc, const FaceSnapshot& a_snapshot, bool a_asPuppet) {
            a_npc->voiceType = a_asPuppet ? nullptr : a_snapshot.voiceType;
            a_npc->height = a_snapshot.height;
            a_npc->weight = a_snapshot.weight;
            a_npc->SetFaceTexture(a_snapshot.faceDetails);
            if (!a_npc->faceData) {
                a_npc->faceData = RE::calloc<RE::TESNPC::FaceData>(1);  // zeroed
            }
            if (a_npc->faceData) {
                std::ranges::copy(a_snapshot.morphs, a_npc->faceData->morphs);
                std::ranges::copy(a_snapshot.parts, a_npc->faceData->parts);
            }
            SetHeadParts(a_npc, a_snapshot.headParts);
            SetTintLayers(a_npc, a_asPuppet && !a_snapshot.playerTintLayers.empty() ? a_snapshot.playerTintLayers : a_snapshot.tintLayers);
            SetTintColors(a_actor, a_npc, a_snapshot);  // after the tint layers
        }

    }

    void FaceManager::ResolveSkinTint(FaceSnapshot& a_snapshot) {
        if (a_snapshot.skinTint) return;
        if (!IsBlack(a_snapshot.bodyTintColor)) {
            a_snapshot.skinTint = RE::NiColor(a_snapshot.bodyTintColor);
        } else if (auto tone = FindRaceSkinTone(a_snapshot.race, a_snapshot.sex, a_snapshot.tintLayers)) {
            // Common on vanilla NPCs
            a_snapshot.skinTint = RE::NiColor(*tone);
        }
    }

    std::optional<FaceSnapshot> FaceManager::CaptureSnapshot(RE::Actor* a_actor) {
        auto* npc = a_actor ? a_actor->GetActorBase() : nullptr;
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

        snapshot.voiceType = ActorHooks::GetNPCVoiceType(npc);

        if (npc->headRelatedData) {
            snapshot.hairColor = npc->headRelatedData->hairColor;
            snapshot.faceDetails = npc->headRelatedData->faceDetails;
        } else {
            snapshot.hairColor = nullptr;
            snapshot.faceDetails = nullptr;
        }

        // The rendered hair and skin tints, read from the 3D
        if (auto* hairMat = FindMaterial<RE::BSLightingShaderMaterialHairTint>(a_actor->GetHeadPartObject(RE::BGSHeadPart::HeadPartType::kHair))) {
            snapshot.hairTint = hairMat->tintColor;
        }
        if (auto* faceMat = FindMaterial<RE::BSLightingShaderMaterialFacegenTint>(a_actor->GetHeadPartObject(RE::BGSHeadPart::HeadPartType::kFace))) {
            snapshot.skinTint = faceMat->tintColor;
        }
        ResolveSkinTint(snapshot);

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

    void FaceManager::ApplyRecord(RE::Actor* a_actor, const FaceSnapshot& a_snapshot) {
        auto* npc = a_actor ? a_actor->GetActorBase() : nullptr;
        if (!npc) return;
        SetIdentity(a_actor, npc, a_snapshot, false);
        SetFeatures(a_actor, npc, a_snapshot, false);
    }

    void FaceManager::ApplySnapshot(RE::Actor* a_actor, const FaceSnapshot& a_snapshot, bool a_asPuppet) {
        auto* npc = a_actor ? a_actor->GetActorBase() : nullptr;
        if (!npc) return;

        // Read before the record changes
        const bool raceChanges = a_snapshot.race && a_actor->GetRace() != a_snapshot.race;
        const bool sexChanges = npc->GetSex() != a_snapshot.sex;

        // Racial abilities follow the race, as in SwitchRace (#39)
        const bool switchRaceMagic = raceChanges && a_actor->IsPlayerRef();
        if (switchRaceMagic) {
            DispelRaceMagic(a_actor);
        }
        SetIdentity(a_actor, npc, a_snapshot, a_asPuppet);
        if (switchRaceMagic) {
            // The race spells only
            a_actor->CastPermanentMagic(false, false, true, false);
        }
        // Read for the race and sex set above, and partly overwritten by the features below
        const bool raceMenuApplied = RaceMenu::ApplyPreset(a_actor, a_snapshot.raceMenuPreset);
        SetFeatures(a_actor, npc, a_snapshot, a_asPuppet);
        a_actor->SetScale(a_snapshot.scale);

        if (a_actor->IsPlayerRef()) {
            LookMessages::Send(LookMessages::kPlayerLookChanging, a_actor);
        }
        // Queue kSkeleton so the reset loads animations for a new race or sex, as the sexchange command does (IDs 22108,
        // 39907). (#40) Also when RaceMenu's bone transforms were replaced: it doesn't undo the removed ones on the
        // bones of a loaded skeleton. (#57) Always for the puppet: its 3D may have loaded from its own race and sex
        // before or after its record changed. (#22)
        if (raceChanges || sexChanges || raceMenuApplied || a_asPuppet) {
            if (auto* process = a_actor->GetActorRuntimeData().currentProcess; process && process->middleHigh) {
                process->middleHigh->update3DModel.set(RE::RESET_3D_FLAGS::kSkeleton);
            }
        }
        a_actor->DoReset3D(true);
        a_actor->Update3DModel();
        if (raceMenuApplied) {
            RaceMenu::UpdateTransforms(a_actor);
        }
        Update3DTints(a_actor, a_snapshot);

        SKSE::log::info("Applied appearance snapshot (Race: {:08X}, Sex: {}, Voice: {:08X}, Tints: {}, Parts: {}) to actor {:08X}",
            a_snapshot.race ? a_snapshot.race->GetFormID() : 0u,
            a_snapshot.sex == RE::SEX::kFemale ? "Female" : "Male",
            npc->voiceType ? npc->voiceType->GetFormID() : 0u,
            npc->tintLayers ? npc->tintLayers->size() : 0,
            a_snapshot.headParts.size(),
            a_actor->GetFormID()
        );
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
        auto* npc = a_actor ? a_actor->GetActorBase() : nullptr;
        if (!npc) return;

        SetTintColors(a_actor, npc, a_snapshot);
        Update3DTints(a_actor, a_snapshot);
    }

}
