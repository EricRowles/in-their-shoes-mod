#include "PCH.h"
#include "ErinRace.h"
#include "LookMessages.h"
#include "SerializationUtil.h"
#include "Version.h"

#include <mutex>

// Add-on for In Their Shoes: keeps what the Erin race's own plugin paints on the Dragonborn with the Dragonborn's look
// (#57). Driven by In Their Shoes' LookMessages. Does nothing without the race.

SKSEPluginInfo(
    .Version = { ITS_VERSION_MAJOR, ITS_VERSION_MINOR, ITS_VERSION_PATCH, 0 },
    .Name = "InTheirShoes_ErinRace",
    .Author = "ParanoidKing",
    .SupportEmail = "",
    .StructCompatibility = SKSE::StructCompatibility::Independent,
    .RuntimeCompatibility = SKSE::VersionIndependence::AddressLibrary
)

namespace InTheirShoes {
    namespace {
        // The Dragonborn's look, for the puppet. Saved, as the race's plugin forgets the puppet's while the puppet has
        // its own head, which it does on load.
        ErinRace::Look s_look;
        std::mutex s_lookLock;

        // Whether the race's functions were found; set once, before any game is loaded
        bool s_ready{ false };

        ErinRace::Look GetLook() {
            std::scoped_lock lock(s_lookLock);
            return s_look;
        }

        void SetLook(ErinRace::Look a_look) {
            std::scoped_lock lock(s_lookLock);
            s_look = std::move(a_look);
        }

        void OnLookMessage(SKSE::MessagingInterface::Message* a_message) {
            auto* actor = a_message ? static_cast<RE::Actor*>(a_message->data) : nullptr;
            if (!actor || !s_ready) return;

            switch (a_message->type) {
                case LookMessages::kDragonbornCaptured:
                    SetLook(ErinRace::CaptureLook(actor));
                    break;
                // The two times CheckPlayerRace asks for: before the 3D for another race, after the swap for an Erin
                case LookMessages::kPlayerLookChanging:
                    if (!ErinRace::IsErinRace(actor->GetRace())) ErinRace::CheckPlayerRace();
                    break;
                case LookMessages::kPlayerLookChanged:
                    if (ErinRace::IsErinRace(actor->GetRace())) ErinRace::CheckPlayerRace();
                    break;
                case LookMessages::kPuppetUpdated:
                    ErinRace::ApplyLook(actor, GetLook());
                    break;
            }
        }

        void OnSKSEMessage(SKSE::MessagingInterface::Message* a_message) {
            if (!a_message) return;
            if (a_message->type == SKSE::MessagingInterface::kPostLoad) {
                // Every plugin is loaded now, so In Their Shoes can be listened to
                if (!REX::W32::GetModuleHandleW(L"MuErinRace.dll")) {
                    SKSE::log::info("The Erin race isn't installed; nothing to do.");
                } else if (!SKSE::GetMessagingInterface()->RegisterListener(LookMessages::kSender, OnLookMessage)) {
                    SKSE::log::error("In Their Shoes isn't loaded; nothing to do.");
                }
            } else if (a_message->type == SKSE::MessagingInterface::kDataLoaded && REX::W32::GetModuleHandleW(L"MuErinRace.dll")) {
                s_ready = ErinRace::Initialize();
                if (s_ready) {
                    SKSE::log::info("Found the Erin race's functions.");
                } else {
                    SKSE::log::error("The Erin race's functions weren't found; its skin and tints won't move with the Dragonborn's look.");
                }
            }
        }

        // --- Co-save ---

        using Serialization::Serde;
        constexpr std::uint32_t kUniqueID = 'ITSE';
        constexpr std::uint32_t kLookRecord = 'LOOK';
        constexpr std::uint32_t kLookVersion = 1;

        void SaveCallback(Serde* a_serde) {
            const auto look = GetLook();
            if (look.IsEmpty() || !a_serde->OpenRecord(kLookRecord, kLookVersion)) return;
            Serialization::Write(a_serde, look.skin);
            Serialization::WriteList(a_serde, look.tints, [&](const ErinRace::Tint& a_tint) { Serialization::Write(a_serde, a_tint); });
        }

        void LoadCallback(Serde* a_serde) {
            SetLook({});
            std::uint32_t type = 0;
            std::uint32_t version = 0;
            std::uint32_t length = 0;
            while (a_serde->GetNextRecordInfo(type, version, length)) {
                if (type != kLookRecord || version != kLookVersion) continue;
                ErinRace::Look look;
                const bool ok = Serialization::Read(a_serde, look.skin) && Serialization::ReadList(a_serde, [&] {
                    ErinRace::Tint tint;
                    if (!Serialization::Read(a_serde, tint)) return false;
                    look.tints.push_back(tint);
                    return true;
                });
                if (ok) {
                    SKSE::log::info("Loaded the Dragonborn's look (skin {}, {} tints).", look.skin, look.tints.size());
                    SetLook(std::move(look));
                } else {
                    SKSE::log::warn("The saved look is truncated; ignored it.");
                }
            }
        }

        void RevertCallback(Serde*) {
            SetLook({});
        }
    }
}

SKSEPluginLoad(const SKSE::LoadInterface* a_skse) {
    SKSE::Init(a_skse, {
        .logLevel = REX::ELogLevel::Info,
        .logPattern = "[%Y-%m-%d %H:%M:%S.%e] [%l] [%t] [%s:%#] %v",
    });

    auto* serde = SKSE::GetSerializationInterface();
    serde->SetUniqueID(InTheirShoes::kUniqueID);
    serde->SetSaveCallback(InTheirShoes::SaveCallback);
    serde->SetLoadCallback(InTheirShoes::LoadCallback);
    serde->SetRevertCallback(InTheirShoes::RevertCallback);
    return SKSE::GetMessagingInterface()->RegisterListener(InTheirShoes::OnSKSEMessage);
}
