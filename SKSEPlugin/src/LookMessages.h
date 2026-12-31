#pragma once

namespace InTheirShoes {

    // SKSE messages that tell add-on plugins when a look moves between actors, for appearance data another mod keeps
    // to itself. Listen with RegisterListener(kSender, ...) from kPostLoad on. A message's data is the RE::Actor*.
    namespace LookMessages {
        inline constexpr auto kSender = "InTheirShoes";

        enum Type : std::uint32_t {
            // The player still looks like the Dragonborn: time to save anything the puppet needs. Sent when the first
            // donor is impersonated, not on a switch to another.
            kDragonbornCaptured = 1,
            // The player has a new race and record, and its 3D is about to be rebuilt. Any thread.
            kPlayerLookChanging,
            // The swap or revert is done. Main thread.
            kPlayerLookChanged,
            // The puppet's 3D was updated and has the Dragonborn's look. Main thread.
            kPuppetUpdated
        };

        inline void Send(Type a_type, RE::Actor* a_actor) {
            SKSE::GetMessagingInterface()->Dispatch(a_type, a_actor, sizeof(a_actor), nullptr);
        }
    }

}
