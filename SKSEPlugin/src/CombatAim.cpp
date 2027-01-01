#include "PCH.h"
#include "CombatAim.h"
#include "CombatAI.h"
#include "HookUtil.h"

#include <cmath>
#include <optional>

namespace InTheirShoes::CombatAim {

    namespace {
        // Sets the player's combat target to the hostile nearest the crosshair, every frame (#55)
        using ScanForTarget_t = std::uint64_t(RE::Actor*, float, bool);
        using Launch_t = RE::ProjectileHandle*(RE::ProjectileHandle*, RE::Projectile::LaunchData&);
        ScanForTarget_t* g_originalScanForTarget{ nullptr };
        Launch_t* g_originalLaunch{ nullptr };

        // Runs on job threads. Skipped while the combat AI fights, whose target it would replace.
        std::uint64_t Hook_ScanForTarget(RE::Actor* a_actor, float a_range, bool a_flag) {
            if (a_actor && a_actor->IsPlayerRef() && CombatAI::IsFighting()) return 0;
            return g_originalScanForTarget(a_actor, a_range, a_flag);
        }

        // Where the combat AI aims a_source: the weapon or magic caster the projectile comes from
        std::optional<RE::NiPoint3> GetAimPoint(RE::CombatController* a_controller, const void* a_source) {
            static REL::Relocation<bool(RE::CombatController*, const void*, RE::NiPoint3&)> func{ REL::ID(418638) };
            RE::NiPoint3 point;
            if (!a_source || !func(a_controller, a_source, point)) return std::nullopt;
            return point;
        }

        std::optional<RE::NiPoint3> GetAimPoint(RE::Actor* a_player, const RE::Projectile::LaunchData& a_data) {
            auto* controller = a_player->GetActorRuntimeData().combatController;
            if (!controller) return std::nullopt;
            const void* source = a_data.weaponSource;
            if (!source) {
                source = a_player->GetMagicCaster(a_data.castingSource);
            }
            if (const auto point = GetAimPoint(controller, source)) return point;

            // A package's spell has no combat aim: aim at the middle of its target
            const auto enemy = controller->targetHandle.get();
            const RE::TESObjectREFR* target = a_data.desiredTarget ? a_data.desiredTarget : enemy.get();
            if (!target) return std::nullopt;
            auto point = target->GetPosition();
            point.z += target->GetHeight() * 0.5f;
            return point;
        }

        // The engine launches the player's projectiles along the camera's line of sight, and an NPC's at its AI's aim
        // point. This computes the angles the way it does for an NPC (AE 47340).
        RE::ProjectileHandle* Hook_Launch(RE::ProjectileHandle* a_result, RE::Projectile::LaunchData& a_data) {
            auto* player = RE::PlayerCharacter::GetSingleton();
            if (player && a_data.shooter == player && CombatAI::IsFighting()) {
                if (const auto point = GetAimPoint(player, a_data)) {
                    const auto direction = *point - a_data.origin;
                    if (const auto length = direction.Length(); length > 1.0f) {
                        a_data.angleZ = std::atan2(direction.x, direction.y);
                        a_data.angleX = -std::asin(direction.z / length);
                        a_data.autoAim = false;
                    }
                }
            }
            return g_originalLaunch(a_result, a_data);
        }
    }

    void InstallHooks() {
        constexpr std::uint8_t kScanForTarget[] = { 0x48, 0x8B, 0xC4, 0x55, 0x56 };  // mov rax, rsp; push rbp; push rsi
        constexpr std::uint8_t kLaunch[] = { 0x48, 0x89, 0x4C, 0x24, 0x08 };         // mov [rsp+8], rcx
        g_originalScanForTarget = HookUtil::HookFunctionStart(REL::Relocation<std::uintptr_t>{ REL::ID(41246) }.address(),
            kScanForTarget, &Hook_ScanForTarget, "player target scan"sv);
        g_originalLaunch = HookUtil::HookFunctionStart(REL::Relocation<std::uintptr_t>{ REL::ID(44108) }.address(),
            kLaunch, &Hook_Launch, "projectile launch"sv);
    }

}
