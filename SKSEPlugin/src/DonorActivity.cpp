#include "PCH.h"
#include "DonorActivity.h"
#include "GameClock.h"
#include "GameUtil.h"
#include "HookUtil.h"

#include <mutex>
#include <optional>
#include <unordered_map>

#include "RE/I/IProcedureTreeItem.h"

namespace InTheirShoes::DonorActivity {

    namespace {
        // BGSProcedureSandbox picks an activity (AE 29010) and sets it with AE 29003 (SE 28264, matched by function
        // spacing): (exec state, ExecStateContext*, activity type, target handle*). The exec state keeps the type at
        // +0x3C and the target at +0x80. A package started on the player picks afresh, so a sweeper walked off to
        // another marker and a seated eater stood up (#48); replaying the donor's choice resumes it.
        using SetActivity_t = void(void*, RE::IProcedureTreeItem::ExecStateContext*, std::int32_t, RE::ObjectRefHandle*);
        SetActivity_t* g_original{ nullptr };
        constexpr std::uintptr_t kTypeOffset = 0x3C;
        constexpr std::uintptr_t kTargetOffset = 0x80;
        // An armed activity is only replayed if the package picks within this long (game time) of being armed
        constexpr float kArmedSeconds = 10.0f;
        // Recorded actors are forgotten in bulk past this many (only loaded, sandboxing NPCs are recorded)
        constexpr std::size_t kMaxRecorded = 512;

        struct Activity {
            RE::FormID package{ 0 };
            std::int32_t type{ -1 };
            RE::ObjectRefHandle target;
        };

        std::mutex s_lock;
        std::unordered_map<RE::FormID, Activity> s_recorded;
        std::optional<Activity> s_captured;
        std::optional<Activity> s_armed;
        GameClock::TimePoint s_armedTime{};

        void SetActivity(void* a_state, RE::IProcedureTreeItem::ExecStateContext* a_ctx, std::int32_t a_type,
            RE::ObjectRefHandle* a_target) {
            auto* context = a_ctx ? a_ctx->context : nullptr;
            auto* actor = context ? context->actor : nullptr;
            auto* package = context && context->package ? context->package->package : nullptr;
            const bool isPlayer = actor && actor->IsPlayerRef();

            RE::ObjectRefHandle replayed;
            if (isPlayer && package) {
                std::scoped_lock lock(s_lock);
                if (s_armed && GameClock::SecondsSince(s_armedTime) > kArmedSeconds) {
                    s_armed.reset();
                }
                if (s_armed && s_armed->package == package->GetFormID()) {
                    SKSE::log::info("Player resumes the donor's sandbox activity {} on {:X} (instead of {} on {:X})",
                        s_armed->type, s_armed->target.native_handle(), a_type, a_target ? a_target->native_handle() : 0);
                    a_type = s_armed->type;
                    replayed = s_armed->target;
                    a_target = &replayed;
                    s_armed.reset();
                }
            }

            g_original(a_state, a_ctx, a_type, a_target);

            if (actor && !isPlayer && package && a_state) {
                const auto* raw = static_cast<const std::uint8_t*>(a_state);
                Activity activity{ package->GetFormID(), *reinterpret_cast<const std::int32_t*>(raw + kTypeOffset),
                    *reinterpret_cast<const RE::ObjectRefHandle*>(raw + kTargetOffset) };
                std::scoped_lock lock(s_lock);
                if (s_recorded.size() >= kMaxRecorded) {
                    s_recorded.clear();
                }
                s_recorded[actor->GetFormID()] = activity;
            }
        }
    }

    void Install() {
        // Every caller goes through it: the chooser's two calls and the sandbox's sit-to-eat switch
        constexpr std::uint8_t kPrologue[] = { 0x40, 0x55, 0x56, 0x57, 0x41, 0x56, 0x41, 0x57 };  // push rbp, rsi, rdi, r14, r15
        g_original = HookUtil::HookFunctionStart(REL::Relocation<std::uintptr_t>{ RELOCATION_ID(28264, 29003) }.address(),
            kPrologue, &SetActivity, "sandbox activity setter"sv);
    }

    void Capture(RE::Actor* a_donor) {
        const auto* package = a_donor ? a_donor->GetCurrentPackage() : nullptr;
        std::scoped_lock lock(s_lock);
        s_captured.reset();
        s_armed.reset();
        if (!package) return;
        SKSE::log::info("Donor is running package {:08X} on {}", package->GetFormID(), DescribeRef(GetPackageTarget(a_donor)));
        auto it = s_recorded.find(a_donor->GetFormID());
        // Only an activity of the package the donor is running now; an older package's is stale
        if (it != s_recorded.end() && it->second.package == package->GetFormID()) {
            s_captured = it->second;
            SKSE::log::info("Donor's sandbox activity: {} on {}", s_captured->type, DescribeRef(s_captured->target.get().get()));
        }
    }

    Resume Arm() {
        std::scoped_lock lock(s_lock);
        s_armed = std::exchange(s_captured, std::nullopt);
        if (!s_armed) return Resume::kNone;
        s_armedTime = GameClock::Now();
        const auto target = s_armed->target.get();
        const auto* base = target ? target->GetBaseObject() : nullptr;
        return base && base->Is(RE::FormType::Furniture) ? Resume::kFurniture : Resume::kActivity;
    }

    void Clear() {
        std::scoped_lock lock(s_lock);
        s_captured.reset();
        s_armed.reset();
    }

}
