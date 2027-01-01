#pragma once

namespace InTheirShoes::CombatAI {

    // Makes the AI-driven player fight as the donor would, by giving the player the engine's own combat AI, which
    // it normally lacks. CombatDonor makes that AI fight as the donor; CombatAim makes the player aim where it does.
    //
    // The player joins a fight once an enemy targets it; the engine lets only NPCs start one.

    void Install();

    // Whether idle AI keeps driving the player through combat: on in the MCM, and the game version supports it
    bool IsEnabled();

    // Every player update, on the main thread, after idle AI's. a_driving: idle AI drives the player.
    void Update(bool a_driving);

    // Whether the combat AI controls the player. Any thread (the hooks run on AI threads).
    bool IsFighting();

    // Before a save is written: keeps the combat AI out of it
    void OnSaveGame();
    // On revert, before a save loads
    void Clear();

}
