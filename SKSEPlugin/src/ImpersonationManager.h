#pragma once

#include <atomic>
#include <optional>
#include <string_view>
#include <unordered_set>
#include <cstdint>

#include "AliasSwapManager.h"
#include "FaceManager.h"
#include "InventoryManager.h"
#include "Session.h"
#include "StatManager.h"

namespace InTheirShoes {

    // The Dragonborn's own state, captured on the first impersonation and restored on revert
    struct Baseline {
        FaceSnapshot face;
        StatSnapshot stats;
        SpellSnapshot spells;
        ProgressSnapshot progress;
    };

    // Owns the impersonation session: swapping appearance, stats, spells, items and aliases between the
    // three actors, and keeping the donor parked. Who is who is published in Session for the hooks.
    // Not thread-safe.
    class ImpersonationManager :
        public REX::Singleton<ImpersonationManager>,
        public RE::BSTEventSink<SKSE::NiNodeUpdateEvent> {
    public:
        void Initialize();
        void Tick();

        // BSTEventSink<SKSE::NiNodeUpdateEvent>: puts the skin and hair colors back after the player's or the puppet's
        // 3D is rebuilt (#14, #57)
        RE::BSEventNotifyControl ProcessEvent(const SKSE::NiNodeUpdateEvent* a_event, RE::BSTEventSource<SKSE::NiNodeUpdateEvent>* a_eventSource) override;

        // Impersonate and Revert return "" on success, otherwise why they failed (shown to the player).
        // Both refuse while the player is in Werewolf or Vampire Lord form, or changing into or out of it.

        // Starts impersonating a_donor, or switches to it if already impersonating someone else.
        // Moves the donor to the storage marker; the caller positions the puppet beforehand.
        std::string_view Impersonate(RE::Actor* a_donor, RE::Actor* a_puppet);
        // Puts the player in the furniture (chair, bed, crafting station...) the donor was using when Impersonate
        // parked it (#48). The caller moves the player to the donor's spot first. Whether the player is getting in.
        bool TakeDonorFurniture();
        // Whether the player is sitting or lying in furniture, past the enter animation
        static bool IsPlayerSettledInFurniture();

        // Ends impersonation: the donor gets the player's current items/spells/stats, and the
        // player gets their baseline back. The caller moves the actors afterwards.
        std::string_view Revert();

        // Applies Settings::DoesPuppetFollowPlayer to the puppet, bringing it to the player if it now follows
        void OnPuppetFollowsChanged();

        // Gives the puppet the Dragonborn's name back if a quest alias renamed it
        void RestorePuppetName();

        // Serialization
        const std::optional<Baseline>& GetBaseline() const { return _baseline; }
        void SetBaseline(Baseline a_baseline);
        // Saved in a record of its own, read after the baseline
        void SetBaselineRaceMenuPreset(std::string a_preset);
        void SetBaselineTintLayers(std::vector<RE::TESNPC::Layer> a_layers);
        void SetBaselineErinLook(ErinRace::Look a_look);
        // The donor's appearance as captured when impersonation began (rendered tints included)
        const std::optional<FaceSnapshot>& GetDonorFace() const { return _donorFace; }
        void SetDonorFace(FaceSnapshot a_face) { _donorFace = std::move(a_face); }
        // Donor quest items the player carries ('SESS' record)
        const std::unordered_set<RE::FormID>& GetDonorQuestItems() const { return _donorQuestItems; }
        // Restores a saved session; a_donor is null if it no longer exists, and the session then isn't restored
        void RestoreSession(RE::Actor* a_donor, RE::Actor* a_puppet, std::vector<AliasSwapManager::SwappedAlias> a_aliases,
            std::unordered_set<RE::FormID> a_questItems);
        void OnRevert();
        void OnPostLoadGame();

    private:
        friend REX::Singleton<ImpersonationManager>;
        ImpersonationManager() = default;
        ~ImpersonationManager() = default;

        static bool IsActive() { return Session::GetSingleton()->IsActive(); }
        static RE::Actor* GetDonor() { return Session::GetSingleton()->GetDonor(); }
        static RE::Actor* GetPuppet() { return Session::GetSingleton()->GetPuppet(); }
        static RE::Actor* GetPlayer() { return Session::GetPlayer(); }

        static bool IsPlayerTransformed();
        void CaptureBaseline(RE::Actor* a_player);
        // Whether the Dragonborn's RaceMenu data can be put back, so the player's may be replaced with the donor's
        bool HasRaceMenuBaseline() const { return _baseline && !_baseline->face.raceMenuPreset.empty(); }
        void BeginSession(RE::Actor* a_donor);
        void EndSession();
        void ReturnStateToDonor(RE::Actor* a_donor);
        // Forgets every part of the session, once Revert has handed its state back or a game revert discards it
        void ClearSessionState();

        void AttachDonor(RE::Actor* a_donor);
        void DetachDonor();
        void AttachPuppet(RE::Actor* a_puppet);
        void ConfigurePuppet(RE::Actor* a_puppet);
        void ReleasePuppet();
        void ApplyPuppetFollowState(RE::Actor* a_puppet);
        void RefreshPuppetAppearanceWhenLoaded();

        RE::NiPointer<RE::Actor> _donorKeepAlive;
        RE::NiPointer<RE::Actor> _puppetKeepAlive;
        bool _leashQueued{ false };
        // What the puppet still needs once its 3D is loaded (see ConfigurePuppet)
        enum class PuppetRefresh { kNone, kReapply, kReloadThenReapply, kEnableThenReapply };
        PuppetRefresh _puppetRefresh{ PuppetRefresh::kNone };

        // Has the Erin race's plugin catch up with a swap, if one of these was requested (from any thread)
        void UpdateErinRace();
        std::atomic<bool> _erinPlayerPending{ false };
        std::atomic<bool> _erinPuppetPending{ false };
        RE::ObjectRefHandle _storageMarker;
        std::optional<Baseline> _baseline;
        std::optional<FaceSnapshot> _donorFace;
        std::unordered_set<RE::FormID> _donorQuestItems;
        // Furniture the donor left for the player during Impersonate, until TakeDonorFurniture
        RE::ObjectRefHandle _donorFurniture;
    };

}
