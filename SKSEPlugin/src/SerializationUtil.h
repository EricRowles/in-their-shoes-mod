#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace InTheirShoes::Serialization {

    using Serde = SKSE::SerializationInterface;

    // A record's layout is described once, by a function that lists its fields to an archive: a Writer saves them, a
    // Reader loads them. Fields return false only when the record ends early; callers then drop the whole record
    // rather than apply part of it.
    //
    //     bool Fields(auto& a_ar, auto& a_link) { return a_ar.Form(a_link.ref) && a_ar.Raw(a_link.count); }

    // Saved as raw bytes: plain data, never a pointer (forms are saved by ID). Engine types such as RE::Color
    // define copy operators, so "trivially copyable" is too strict.
    template <class T>
    concept RawData = std::is_standard_layout_v<T> && std::is_trivially_destructible_v<T> && !std::is_pointer_v<T>;

    class Writer {
    public:
        static constexpr bool kReading = false;
        explicit Writer(Serde* a_serde) : _serde(a_serde) {}

        template <RawData T>
        bool Raw(const T& a_value) {
            _serde->WriteRecordData(&a_value, sizeof(T));
            return true;
        }

        // Saved as a Saved, whatever the value's type
        template <RawData Saved, class T>
        bool RawAs(const T& a_value) { return Raw(static_cast<Saved>(a_value)); }

        // Whether there is a value, then the value (zeroed without one)
        template <RawData T>
        bool Optional(const std::optional<T>& a_value) { return Raw(a_value.has_value()) && Raw(a_value.value_or(T{})); }

        bool FormID(RE::FormID a_id) { return Raw(a_id); }
        bool Form(const RE::TESForm* a_form) { return FormID(a_form ? a_form->GetFormID() : RE::FormID{ 0 }); }

        bool String(std::string_view a_string, std::uint32_t /*a_maxLength*/) {
            Raw(static_cast<std::uint32_t>(a_string.size()));
            if (!a_string.empty()) {
                _serde->WriteRecordData(a_string.data(), static_cast<std::uint32_t>(a_string.size()));
            }
            return true;
        }

        // A count, then a_fields(archive, item) for each item
        template <class Item, class Fields, class Keep = std::identity>
        bool List(const std::vector<Item>& a_items, Fields&& a_fields, Keep&& = {}) {
            Raw(static_cast<std::uint32_t>(a_items.size()));
            for (const auto& item : a_items) {
                a_fields(*this, item);
            }
            return true;
        }

    private:
        Serde* _serde;
    };

    class Reader {
    public:
        static constexpr bool kReading = true;
        explicit Reader(Serde* a_serde) : _serde(a_serde) {}

        template <RawData T>
        bool Raw(T& a_out) { return _serde->ReadRecordData(&a_out, sizeof(T)) == sizeof(T); }

        template <RawData Saved, class T>
        bool RawAs(T& a_out) {
            Saved saved{};
            if (!Raw(saved)) return false;
            a_out = static_cast<T>(saved);
            return true;
        }

        template <RawData T>
        bool Optional(std::optional<T>& a_out) {
            bool hasValue = false;
            T value{};
            if (!Raw(hasValue) || !Raw(value)) return false;
            a_out = hasValue ? std::optional{ value } : std::nullopt;
            return true;
        }

        // Mapped to the current load order; 0 if it was saved as none or its plugin is gone
        bool FormID(RE::FormID& a_out) {
            if (!Raw(a_out)) return false;
            if (a_out != 0 && !_serde->ResolveFormID(a_out, a_out)) {
                a_out = 0;
            }
            return true;
        }

        // A form that no longer exists (or was saved as none) reads as nullptr. a_gone tells the two apart.
        template <class T>
        bool Form(T*& a_out, bool* a_gone = nullptr) {
            RE::FormID id = 0;
            if (!Raw(id)) return false;
            const bool saved = id != 0;
            a_out = saved && _serde->ResolveFormID(id, id) ? RE::TESForm::LookupByID<T>(id) : nullptr;
            if (a_gone) *a_gone = saved && !a_out;
            return true;
        }

        // Fails past a_maxLength, which guards against allocating from a corrupt length
        template <class T>
        bool String(T& a_out, std::uint32_t a_maxLength) {
            std::uint32_t length = 0;
            if (!Raw(length) || length > a_maxLength) return false;
            std::string string(length, '\0');
            if (length != 0 && _serde->ReadRecordData(string.data(), length) != length) return false;
            if constexpr (std::is_same_v<T, std::string>) {
                a_out = std::move(string);
            } else {
                a_out = string.c_str();
            }
            return true;
        }

        // Adds the items a_keep is true for (all, without one)
        template <class Item, class Fields, class Keep = std::identity>
        bool List(std::vector<Item>& a_out, Fields&& a_fields, Keep&& a_keep = {}) {
            std::uint32_t count = 0;
            if (!Raw(count)) return false;
            for (std::uint32_t i = 0; i < count; ++i) {
                Item item{};
                if (!a_fields(*this, item)) return false;
                if constexpr (!std::is_same_v<std::remove_cvref_t<Keep>, std::identity>) {
                    if (!a_keep(item)) continue;
                }
                a_out.push_back(std::move(item));
            }
            return true;
        }

    private:
        Serde* _serde;
    };

    // Plain data, one after another
    bool RawList(auto& a_ar, auto& a_items) {
        return a_ar.List(a_items, [](auto& a_itemAr, auto& a_item) { return a_itemAr.Raw(a_item); });
    }

    // Form IDs; those whose plugin is gone are left out
    bool FormIDList(auto& a_ar, auto& a_ids) {
        return a_ar.List(a_ids, [](auto& a_itemAr, auto& a_id) { return a_itemAr.FormID(a_id); },
            [](RE::FormID a_id) { return a_id != 0; });
    }

    // Factions with ranks; factions whose plugin is gone are left out
    using FactionRank = std::pair<RE::TESFaction*, std::int8_t>;

    bool FactionRankList(auto& a_ar, auto& a_factions) {
        return a_ar.List(a_factions, [](auto& a_itemAr, auto& a_entry) { return a_itemAr.Form(a_entry.first) && a_itemAr.Raw(a_entry.second); },
            [](const FactionRank& a_entry) { return a_entry.first != nullptr; });
    }

}
