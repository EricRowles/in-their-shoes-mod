#pragma once

#include "SerializationUtil.h"

namespace InTheirShoes::Serialization {

    // The co-save's ID. It was 'ALTA' before 0.9, whose records this version doesn't read: a session must be
    // reverted before updating from an older version.
    inline constexpr std::uint32_t kUniqueID = 'ITSH';

    // Each record has its own version. When a layout changes, bump that record's version; only the current one is
    // read, so an older record is skipped (and logged).

    // The Dragonborn's face, stats, spells and character progress
    inline constexpr std::uint32_t kBaselineRecord = 'BASE';
    inline constexpr std::uint32_t kBaselineVersion = 1;
    // Donor, puppet, swapped aliases (with their factions) and donor quest items carried by the player
    inline constexpr std::uint32_t kSessionRecord = 'SESS';
    inline constexpr std::uint32_t kSessionVersion = 1;
    // The donor's appearance as captured when impersonation began
    inline constexpr std::uint32_t kDonorFaceRecord = 'DFAC';
    inline constexpr std::uint32_t kDonorFaceVersion = 1;
    // The Dragonborn's RaceMenu data. RaceMenu saves extra face sliders and sculpts only for the player, who has the
    // donor's during the session (#57).
    inline constexpr std::uint32_t kRaceMenuRecord = 'RMNU';
    inline constexpr std::uint32_t kRaceMenuVersion = 1;
    // The Dragonborn's skin tone and makeup, for the puppet. The player's own tint masks have the donor's during the
    // session (#57).
    inline constexpr std::uint32_t kTintLayersRecord = 'TINT';
    inline constexpr std::uint32_t kTintLayersVersion = 1;
    // The MCM's settings (Settings)
    inline constexpr std::uint32_t kSettingsRecord = 'SETT';
    inline constexpr std::uint32_t kSettingsVersion = 4;
    // SessionStash records are declared with their stashes

    void Register();

}
