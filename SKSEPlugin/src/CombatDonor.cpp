#include "PCH.h"
#include "CombatDonor.h"
#include "CombatAI.h"
#include "Forms.h"
#include "HookUtil.h"
#include "PackageRetarget.h"
#include "Session.h"

namespace InTheirShoes::CombatDonor {

    namespace {
        // The engine reads these from the fighting actor's base record, which for the player is the Dragonborn's. The
        // hooks run on AI threads: they read only Session, CombatAI's flag and the donor, who is parked.
        using GetCombatPackage_t = RE::TESPackage*(RE::TESNPC*, RE::Actor*);
        using GetCombatStyle_t = RE::TESCombatStyle*(RE::Actor*);
        using AddToCombatInventory_t = bool(RE::CombatInventory*, RE::TESForm*);
        GetCombatPackage_t* g_originalGetCombatPackage{ nullptr };
        GetCombatStyle_t* g_originalGetCombatStyle{ nullptr };
        AddToCombatInventory_t* g_originalAddToCombatInventory{ nullptr };

        // The donor, if a_actor is the player fighting as it, else null
        RE::Actor* DonorOf(const RE::Actor* a_actor) {
            return a_actor && a_actor->IsPlayerRef() && CombatAI::IsFighting() ? Session::GetSingleton()->GetDonor() : nullptr;
        }

        // The package an actor runs in combat (ECOR), if its conditions hold
        RE::TESPackage* Hook_GetCombatPackage(RE::TESNPC* a_base, RE::Actor* a_actor) {
            auto* donor = DonorOf(a_actor);
            auto* donorBase = donor ? donor->GetActorBase() : nullptr;
            return g_originalGetCombatPackage(donorBase ? donorBase : a_base, a_actor);
        }

        // In the engine's order: set on the reference (by a script), the running package's, then the base record's
        RE::TESCombatStyle* Hook_GetCombatStyle(RE::Actor* a_actor) {
            if (auto* donor = DonorOf(a_actor)) {
                if (auto* extra = donor->extraList.GetByType<RE::ExtraCombatStyle>(); extra && extra->combatStyle) {
                    return extra->combatStyle;
                }
                if (auto* package = a_actor->GetCurrentPackage(); package && package->combatStyle) {
                    return package->combatStyle;
                }
                auto* donorBase = donor->GetActorBase();
                if (auto* style = donorBase ? donorBase->GetCombatStyle() : nullptr) return style;
            }
            return g_originalGetCombatStyle(a_actor);
        }

        // Whether the donor could fight with a_form. The player also has the Dragonborn's own spells and shouts (on
        // the base record), this mod's spells, and the words of the donor's shouts as separate spells. The donor's
        // shouts themselves are added by the hook below.
        bool IsForDonor(RE::TESForm* a_form, RE::Actor* a_donor) {
            if (a_form->Is(RE::FormType::Shout)) return false;
            auto* spell = a_form->As<RE::SpellItem>();
            if (!spell) return true;
            if (spell == Forms::impersonateSpell || spell == Forms::revertSpell) return false;
            if (a_donor->HasSpell(spell)) return true;
            const auto* playerBase = RE::PlayerCharacter::GetSingleton()->GetActorBase();
            const auto* dragonborns = playerBase ? playerBase->actorEffects : nullptr;
            return spell->GetSpellType() != RE::MagicSystem::SpellType::kVoicePower &&
                   !(dragonborns && dragonborns->GetIndex(spell));
        }

        // Called with each item, spell and shout the combat AI can use, and last with the unarmed "weapon". The
        // player doesn't have the donor's shouts (InventoryManager), so they're added before that one.
        bool Hook_AddToCombatInventory(RE::CombatInventory* a_inventory, RE::TESForm* a_form) {
            static REL::Relocation<RE::TESForm**> unarmed{ REL::ID(401061) };
            auto* controller = a_inventory ? a_inventory->parentController : nullptr;
            auto* donor = controller ? DonorOf(controller->attackerHandle.get().get()) : nullptr;
            if (!donor || !a_form) return g_originalAddToCombatInventory(a_inventory, a_form);

            if (a_form == *unarmed) {
                const auto* donorBase = donor->GetActorBase();
                if (const auto* effects = donorBase ? donorBase->actorEffects : nullptr) {
                    for (std::uint32_t i = 0; i < effects->numShouts; ++i) {
                        if (auto* shout = effects->shouts[i]) {
                            g_originalAddToCombatInventory(a_inventory, shout);
                        }
                    }
                }
            }
            return IsForDonor(a_form, donor) && g_originalAddToCombatInventory(a_inventory, a_form);
        }
    }

    void InstallHooks() {
        constexpr std::uint8_t kGetCombatPackage[] = { 0x48, 0x89, 0x5C, 0x24, 0x08 };     // mov [rsp+8], rbx
        constexpr std::uint8_t kGetCombatStyle[] = { 0x40, 0x53, 0x48, 0x83, 0xEC, 0x20 };  // push rbx; sub rsp, 20h
        constexpr std::uint8_t kAddToInventory[] = { 0x48, 0x8B, 0xC4, 0x55, 0x57 };        // mov rax, rsp; push rbp; push rdi
        g_originalGetCombatPackage = HookUtil::HookFunctionStart(REL::Relocation<std::uintptr_t>{ REL::ID(24673) }.address(),
            kGetCombatPackage, &Hook_GetCombatPackage, "combat override package"sv);
        g_originalGetCombatStyle = HookUtil::HookFunctionStart(REL::Relocation<std::uintptr_t>{ REL::ID(38536) }.address(),
            kGetCombatStyle, &Hook_GetCombatStyle, "combat style"sv);
        g_originalAddToCombatInventory = HookUtil::HookFunctionStart(REL::Relocation<std::uintptr_t>{ REL::ID(44882) }.address(),
            kAddToInventory, &Hook_AddToCombatInventory, "combat inventory"sv);
    }

    void RetargetPackagesToPuppet(RE::Actor* a_donor, RE::Actor* a_puppet) {
        auto* donorBase = a_donor ? a_donor->GetActorBase() : nullptr;
        auto* packages = donorBase ? donorBase->enterCombatOverRidePackList : nullptr;
        if (!packages || !a_puppet) return;
        packages->ForEachForm([&](RE::TESForm* a_form) {
            if (auto* package = a_form ? a_form->As<RE::TESPackage>() : nullptr) {
                PackageRetarget::GetSingleton()->RetargetPlayerToPuppet(package, a_puppet);
            }
            return RE::BSContainer::ForEachResult::kContinue;
        });
    }

}
