#include "PCH.h"
#include "Serialization.h"
#include "AliasSwapManager.h"
#include "FaceManager.h"
#include "ImpersonationManager.h"
#include "Lifecycle.h"
#include "SessionStash.h"
#include "Settings.h"

namespace InTheirShoes::Serialization {

    namespace {
        constexpr std::uint32_t kMaxStringLength = 1024;
        // A preset with every head part sculpted is a few hundred KB
        constexpr std::uint32_t kMaxRaceMenuPresetLength = 64 * 1024 * 1024;

        // --- Appearance (part of 'BASE', and the whole of 'DFAC') ---

        // Tint colors are saved as their three floats
        static_assert(sizeof(RE::NiColor) == 3 * sizeof(float));

        bool FaceFields(auto& a_ar, auto& a_face) {
            return a_ar.Form(a_face.race) &&
                   a_ar.Form(a_face.faceNPC) &&
                   a_ar.Form(a_face.hairColor) &&
                   a_ar.Form(a_face.voiceType) &&
                   a_ar.Raw(a_face.bodyTintColor) &&
                   a_ar.Raw(a_face.height) &&
                   a_ar.Raw(a_face.scale) &&
                   a_ar.Raw(a_face.weight) &&
                   a_ar.template RawAs<std::uint8_t>(a_face.sex) &&
                   a_ar.Raw(a_face.morphs) &&
                   a_ar.Raw(a_face.parts) &&
                   a_ar.List(a_face.headParts, [](auto& a_itemAr, auto& a_part) { return a_itemAr.Form(a_part); },
                       [](const RE::BGSHeadPart* a_part) { return a_part != nullptr; }) &&
                   a_ar.Optional(a_face.hairTint) &&
                   RawList(a_ar, a_face.tintLayers) &&
                   a_ar.Optional(a_face.skinTint) &&
                   a_ar.String(a_face.fullName, kMaxStringLength) &&
                   a_ar.Form(a_face.faceDetails) &&
                   a_ar.Form(a_face.skin) &&
                   a_ar.Form(a_face.farSkin);
        }

        // --- 'BASE': the Dragonborn's face, stats, spells and character progress ---

        bool BaselineFields(auto& a_ar, auto& a_baseline) {
            auto& spells = a_baseline.spells;
            auto& progress = a_baseline.progress;
            return FaceFields(a_ar, a_baseline.face) &&
                   a_ar.List(a_baseline.stats.baseValues, [](auto& a_itemAr, auto& a_entry) {
                       return a_itemAr.Raw(a_entry.first) && a_itemAr.Raw(a_entry.second);
                   }) &&
                   FormIDList(a_ar, spells.addedSpells) &&
                   a_ar.Form(spells.leftSpell) &&
                   a_ar.Form(spells.rightSpell) &&
                   a_ar.Form(spells.shout) &&
                   FormIDList(a_ar, spells.abilities) &&
                   a_ar.Raw(progress.level) &&
                   a_ar.Raw(progress.perkPoints) &&
                   a_ar.Raw(progress.skills) &&
                   FormIDList(a_ar, progress.perks);
        }

        // --- 'SESS': donor, puppet, swapped aliases and donor quest items carried by the player ---

        struct SavedSession {
            RE::Actor* donor{ nullptr };
            RE::Actor* puppet{ nullptr };
            std::vector<AliasSwapManager::SwappedAlias> aliases;
            std::vector<RE::FormID> questItems;
        };

        bool SessionFields(auto& a_ar, auto& a_session) {
            return a_ar.Form(a_session.donor) &&
                   a_ar.Form(a_session.puppet) &&
                   a_ar.List(a_session.aliases, [](auto& a_itemAr, auto& a_alias) {
                       return a_itemAr.FormID(a_alias.questFormID) && a_itemAr.Raw(a_alias.aliasID) && FactionRankList(a_itemAr, a_alias.factions);
                   }, [](const AliasSwapManager::SwappedAlias& a_alias) { return a_alias.questFormID != 0; }) &&
                   FormIDList(a_ar, a_session.questItems);
        }

        SavedSession GetSession() {
            const auto& questItems = ImpersonationManager::GetSingleton()->GetDonorQuestItems();
            return { Session::GetSingleton()->GetDonor(), Session::GetSingleton()->GetPuppet(),
                AliasSwapManager::GetSingleton()->GetSwappedAliases(), { questItems.begin(), questItems.end() } };
        }

        void RestoreSession(SavedSession a_session) {
            ImpersonationManager::GetSingleton()->RestoreSession(a_session.donor, a_session.puppet, std::move(a_session.aliases),
                { a_session.questItems.begin(), a_session.questItems.end() });
        }

        // --- 'SETT': the MCM's settings, in Settings::Id's order ---

        using SavedSettings = std::array<float, Settings::kCount>;

        SavedSettings GetSettings() {
            SavedSettings values{};
            for (std::size_t i = 0; i < values.size(); ++i) {
                values[i] = Settings::GetSingleton()->Get(static_cast<Settings::Id>(i));
            }
            return values;
        }

        void RestoreSettings(const SavedSettings& a_values) {
            for (std::size_t i = 0; i < a_values.size(); ++i) {
                Settings::GetSingleton()->Set(static_cast<Settings::Id>(i), a_values[i]);
            }
        }

        // --- Callbacks ---

        void SaveCallback(Serde* a_serde) {
            Writer writer(a_serde);
            if (a_serde->OpenRecord(kSettingsRecord, kSettingsVersion)) {
                writer.Raw(GetSettings());
            }
            auto& mgr = *ImpersonationManager::GetSingleton();
            if (const auto& baseline = mgr.GetBaseline(); baseline && a_serde->OpenRecord(kBaselineRecord, kBaselineVersion)) {
                BaselineFields(writer, *baseline);
                // After the baseline, which these are read into
                if (const auto& preset = baseline->face.raceMenuPreset; !preset.empty() && a_serde->OpenRecord(kRaceMenuRecord, kRaceMenuVersion)) {
                    writer.String(preset, kMaxRaceMenuPresetLength);
                }
                if (const auto& layers = baseline->face.playerTintLayers; !layers.empty() && a_serde->OpenRecord(kTintLayersRecord, kTintLayersVersion)) {
                    RawList(writer, layers);
                }
            }
            const auto& session = *Session::GetSingleton();
            if (!session.IsActive() || !session.GetDonor()) return;
            if (a_serde->OpenRecord(kSessionRecord, kSessionVersion)) {
                const auto saved = GetSession();
                SessionFields(writer, saved);
            }
            if (const auto& donorFace = mgr.GetDonorFace(); donorFace && a_serde->OpenRecord(kDonorFaceRecord, kDonorFaceVersion)) {
                FaceFields(writer, *donorFace);
            }
            for (const auto* stash : SessionStash::All()) {
                if (stash->IsActive() && a_serde->OpenRecord(stash->record, stash->version)) {
                    stash->Save(writer);
                }
            }
            SKSE::log::info("Saved the impersonation session.");
        }

        // Reads a record saved at a_version with a_read, if this build reads that version
        template <class ReadRecord>
        void LoadRecord(std::uint32_t a_version, std::uint32_t a_current, std::string_view a_name, ReadRecord&& a_read) {
            if (a_version != a_current) {
                SKSE::log::warn("Skipped the {} record: saved at version {}, this build reads version {}.", a_name, a_version, a_current);
            } else if (!a_read()) {
                SKSE::log::warn("The {} record is truncated; ignored it.", a_name);
            } else {
                SKSE::log::info("Loaded the {} record.", a_name);
            }
        }

        void LoadCallback(Serde* a_serde) {
            Lifecycle::OnGameRevert();

            Reader reader(a_serde);
            auto& mgr = *ImpersonationManager::GetSingleton();
            std::uint32_t type = 0;
            std::uint32_t version = 0;
            std::uint32_t length = 0;
            while (a_serde->GetNextRecordInfo(type, version, length)) {
                switch (type) {
                    case kSettingsRecord:
                        LoadRecord(version, kSettingsVersion, "settings"sv, [&] {
                            SavedSettings settings{};
                            if (!reader.Raw(settings)) return false;
                            RestoreSettings(settings);
                            return true;
                        });
                        break;
                    case kBaselineRecord:
                        LoadRecord(version, kBaselineVersion, "Dragonborn baseline"sv, [&] {
                            Baseline baseline;
                            if (!BaselineFields(reader, baseline)) return false;
                            FaceManager::ResolveSkinTint(baseline.face);
                            mgr.SetBaseline(std::move(baseline));
                            return true;
                        });
                        break;
                    case kRaceMenuRecord:
                        LoadRecord(version, kRaceMenuVersion, "Dragonborn RaceMenu data"sv, [&] {
                            std::string preset;
                            if (!reader.String(preset, kMaxRaceMenuPresetLength)) return false;
                            mgr.SetBaselineRaceMenuPreset(std::move(preset));
                            return true;
                        });
                        break;
                    case kTintLayersRecord:
                        LoadRecord(version, kTintLayersVersion, "Dragonborn tints"sv, [&] {
                            std::vector<RE::TESNPC::Layer> layers;
                            if (!RawList(reader, layers)) return false;
                            mgr.SetBaselineTintLayers(std::move(layers));
                            return true;
                        });
                        break;
                    case kSessionRecord:
                        LoadRecord(version, kSessionVersion, "session"sv, [&] {
                            SavedSession session;
                            if (!SessionFields(reader, session)) return false;
                            RestoreSession(std::move(session));
                            return true;
                        });
                        break;
                    case kDonorFaceRecord:
                        LoadRecord(version, kDonorFaceVersion, "donor appearance"sv, [&] {
                            FaceSnapshot donorFace;
                            if (!FaceFields(reader, donorFace)) return false;
                            FaceManager::ResolveSkinTint(donorFace);
                            mgr.SetDonorFace(std::move(donorFace));
                            return true;
                        });
                        break;
                    default: {
                        const auto stashes = SessionStash::All();
                        auto it = std::ranges::find(stashes, type, &SessionStash::record);
                        if (it != stashes.end()) {
                            auto* stash = *it;
                            LoadRecord(version, stash->version, stash->name, [&] { return stash->Load(reader); });
                        } else {
                            SKSE::log::warn("Unknown record type {:08X} in co-save", type);
                        }
                        break;
                    }
                }
            }
        }

        void RevertCallback(Serde*) {
            Lifecycle::OnGameRevert();
        }
    }

    void Register() {
        auto* serde = SKSE::GetSerializationInterface();
        if (!serde) {
            SKSE::log::error("Failed to obtain SKSE Serialization Interface!");
            return;
        }
        serde->SetUniqueID(kUniqueID);
        serde->SetSaveCallback(SaveCallback);
        serde->SetLoadCallback(LoadCallback);
        serde->SetRevertCallback(RevertCallback);
    }

}
