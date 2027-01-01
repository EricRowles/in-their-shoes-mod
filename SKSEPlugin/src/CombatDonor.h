#pragma once

namespace InTheirShoes::CombatDonor {

    // Makes the player's combat AI (CombatAI) fight as the donor: the donor's combat packages (which cast its unique
    // spells), combat style, spells and shouts. Its weapons, stats and factions are on the player already.
    void InstallHooks();

    // Points the donor's combat packages that target the player at the puppet, until
    // PackageRetarget::RestorePlayerToPuppet. Main thread.
    void RetargetPackagesToPuppet(RE::Actor* a_donor, RE::Actor* a_puppet);

}
