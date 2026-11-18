#pragma once

namespace InTheirShoes::DonorActivity {

    // Trampoline space Install needs, in calls
    inline constexpr std::size_t kTrampolineCalls = 3;

    // Hooks the sandbox procedure's activity choice, which records what each NPC's sandbox is doing (its package,
    // activity and the marker or furniture it uses) and lets the player resume the donor's (#48). The hook runs on AI
    // threads and only touches its own locked state.
    void Install();

    // Notes what a_donor's sandbox is doing, before Impersonate parks it
    void Capture(RE::Actor* a_donor);

    // What the player is set to resume
    enum class Resume { kNone, kActivity, kFurniture };
    // Makes the player's next sandbox choice in the donor's package the captured activity, on the same marker or
    // furniture, rather than a new pick. Call just before idle AI starts the package.
    Resume Arm();
    // Forgets the captured and armed activity
    void Clear();

}
