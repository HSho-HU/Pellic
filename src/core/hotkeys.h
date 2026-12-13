#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace pellic {

// Every action the global keyboard hook can trigger.
enum class HotkeyAction : int {
    CaptureRegion = 0,
    CaptureActiveDisplay,
    CaptureAllDisplays,
    RecordRegion,
    RecordActiveDisplay,
    RecordAllDisplays,
};

inline constexpr int kHotkeyActionCount = 6;

inline constexpr uint32_t kModCtrl = 1u;
inline constexpr uint32_t kModAlt = 2u;
inline constexpr uint32_t kModShift = 4u;
inline constexpr uint32_t kModWin = 8u;
inline constexpr uint32_t kModMask = kModCtrl | kModAlt | kModShift | kModWin;

// A virtual-key code plus an exact modifier set. vk == 0 means "not set".
struct Hotkey {
    uint32_t vk = 0;
    uint32_t mods = 0;

    bool IsSet() const noexcept { return vk != 0; }
    bool operator==(const Hotkey& other) const noexcept { return vk == other.vk && mods == other.mods; }
    bool operator!=(const Hotkey& other) const noexcept { return !(*this == other); }
};

inline constexpr HotkeyAction HotkeyActionAt(int index) noexcept {
    return static_cast<HotkeyAction>(index);
}
inline constexpr int HotkeyActionIndex(HotkeyAction action) noexcept {
    return static_cast<int>(action);
}

bool IsRecordAction(HotkeyAction action) noexcept;
// Key written to settings.ini for the action (for example "hotkey_capture_region").
const char* HotkeyIniKey(HotkeyAction action) noexcept;
Hotkey DefaultHotkey(HotkeyAction action) noexcept;

// Whether a combination may be registered. Rejects pure modifier keys, Esc (cancels the
// key capture), mouse buttons, toggle keys, and printable or editing keys without Ctrl, Alt or
// Win (they would hijack ordinary typing everywhere).
bool IsValidHotkey(const Hotkey& hotkey) noexcept;

// "Ctrl+Alt+PrtScr". Round-trips through ParseHotkey. Unnamed keys are written as 0xNN.
std::string FormatHotkey(const Hotkey& hotkey);
std::wstring FormatHotkeyWide(const Hotkey& hotkey);
std::optional<Hotkey> ParseHotkey(std::string_view text) noexcept;

struct HotkeySet {
    std::array<Hotkey, kHotkeyActionCount> keys{};

    static HotkeySet Defaults() noexcept;

    Hotkey& operator[](HotkeyAction action) noexcept { return keys[static_cast<size_t>(action)]; }
    const Hotkey& operator[](HotkeyAction action) const noexcept { return keys[static_cast<size_t>(action)]; }

    // The action bound to exactly this combination, if any.
    std::optional<HotkeyAction> Find(const Hotkey& hotkey) const noexcept;
    // Another action (not `except`) already using the combination.
    std::optional<HotkeyAction> FindConflict(HotkeyAction except, const Hotkey& hotkey) const noexcept;
    bool HasDuplicates() const noexcept;
    bool operator==(const HotkeySet& other) const noexcept { return keys == other.keys; }
    bool operator!=(const HotkeySet& other) const noexcept { return !(*this == other); }
};

enum class HotkeyAssignResult { Ok, Invalid, Duplicate };

// Assigns when the combination is valid and unused; otherwise leaves the set untouched and
// reports the conflicting action.
HotkeyAssignResult TryAssignHotkey(
    HotkeySet& set,
    HotkeyAction action,
    const Hotkey& hotkey,
    HotkeyAction* conflict = nullptr) noexcept;

// Repairs a set read from disk: invalid entries fall back to their default, a combination that
// repeats an earlier action is reset, and if that still collides the whole set returns to the defaults.
HotkeySet SanitizeHotkeySet(HotkeySet set) noexcept;

}  // namespace pellic
