#pragma once

// A hotkey that can hold Shift with its key: Compact Mode's two tab hotkeys,
// Shift+Right and Shift+Left by default. Every other hotkey is one key, or two
// or three held together (the second half of this file).
// GucciBot (2026-12-22): Juice's tabs for Compact Mode. Plain arrows wouldn't
// do as the default, since they move a platformer player. Only rules, no game
// and no ImGui, so tools/run_keychord_tests.cpp runs them offline.

#include <cstddef>
#include <optional>
#include <span>
#include <vector>

namespace gucci::keychord {

    // A hotkey is saved as one number, its key's virtual key code (0 for
    // none). Shift held with the key is this bit on top, well above every
    // code cocos has (the highest is a controller's stick, 0x1203).
    inline constexpr int kShift = 0x10000;

    constexpr bool hasShift(int hotkey) {
        return hotkey > 0 && (hotkey & kShift) != 0;
    }
    // The hotkey's key without its Shift.
    constexpr int keyOf(int hotkey) {
        return hotkey > 0 ? hotkey & ~kShift : hotkey;
    }
    // Shift itself: the plain code, the left one or the right one.
    constexpr bool isShift(int key) {
        return key == 0x10 || key == 0xA0 || key == 0xA1;
    }

    // What a key going down makes a hotkey whose button waits for one. Nothing
    // yet for Shift: it goes down before the key it's held with, so the button
    // goes on waiting for that key.
    constexpr std::optional<int> captured(int key, bool shiftHeld) {
        if (isShift(key))
            return std::nullopt;
        return shiftHeld && key > 0 ? key | kShift : key;
    }

    // Whether a modifier besides Shift is held with `key`. GucciBot
    // (2026-12-22): the key itself isn't one. Ctrl counts as held while its
    // own press comes in, so Shift+Ctrl could be picked for a tab and never
    // did anything; Shift+Alt the same.
    constexpr bool otherMods(int key, bool ctrl, bool alt, bool command) {
        bool const isCtrl = key == 0x11 || key == 0xA2 || key == 0xA3;
        bool const isAlt = key == 0x12 || key == 0xA4 || key == 0xA5;
        return (ctrl && !isCtrl) || (alt && !isAlt) || command;
    }

    // Which of the hotkeys a key going down is, or -1. One with Shift comes
    // first, and needs Shift held and no other modifier (with Ctrl, Alt, the
    // Windows or the Command key it's some other shortcut). Then one without,
    // whatever is held, as every other hotkey works.
    template <std::size_t N>
    constexpr int find(const int (&hotkeys)[N], int key, bool shift, bool otherMods) {
        if (key <= 0)
            return -1;
        for (std::size_t i = 0; i < N; ++i)
            if (hasShift(hotkeys[i]) && keyOf(hotkeys[i]) == key && shift && !otherMods)
                return static_cast<int>(i);
        for (std::size_t i = 0; i < N; ++i)
            if (!hasShift(hotkeys[i]) && hotkeys[i] == key)
                return static_cast<int>(i);
        return -1;
    }

    // Hotkeys kept from the game. A press taken takes that key's repeats and
    // its release too, so the game never gets half of one: a release with no
    // press before it would let go of a move held on another key, and go into
    // a recording. A key the game already had stays the game's until it comes
    // up, even if Shift goes down meanwhile.
    class Taken {
    public:
        struct Event {
            bool mine = false;  // keep it from the game
            int pressed = -1;   // which hotkey this press is
        };

        // `listening`: the hotkeys act right now. Only a new press asks.
        template <std::size_t N>
        Event on(const int (&hotkeys)[N], int key, bool down, bool repeat, bool shift, bool otherMods,
                 bool listening) {
            if (!down)
                return {letGo(key), -1};
            if (repeat)
                return {holds(key), -1};
            // A new press: if the last one was taken, its release never came
            // here (ImGui can take one).
            letGo(key);
            int const i = listening ? find(hotkeys, key, shift, otherMods) : -1;
            if (i < 0)
                return {};
            m_held.push_back(key);
            return {true, i};
        }

        bool holds(int key) const {
            for (int const k : m_held)
                if (k == key)
                    return true;
            return false;
        }

    private:
        bool letGo(int key) {
            for (std::size_t i = 0; i < m_held.size(); ++i)
                if (m_held[i] == key) {
                    m_held.erase(m_held.begin() + static_cast<std::ptrdiff_t>(i));
                    return true;
                }
            return false;
        }

        std::vector<int> m_held;
    };

    // ---- several keys held together (DenisGMD, 2026-12-25: H + B, or H + I + T)

    // Saved as one number too: this bit, then the keys, a byte each, from the
    // lowest up. A Shift, Ctrl or Alt among them is either one of the two.
    inline constexpr int kTogether = 0x40000000;
    inline constexpr int kMostKeys = 3;

    constexpr bool isTogether(int hotkey) {
        return hotkey > 0 && (hotkey & kTogether) != 0;
    }
    // The i-th of its keys, 0 past the last.
    constexpr int keyAt(int hotkey, int i) {
        return isTogether(hotkey) && i >= 0 && i < kMostKeys ? hotkey >> (8 * i) & 0xFF : 0;
    }
    constexpr int sideless(int key) {
        switch (key) {
            case 0xA0:
            case 0xA1: return 0x10;
            case 0xA2:
            case 0xA3: return 0x11;
            case 0xA4:
            case 0xA5: return 0x12;
            default: return key;
        }
    }

    // The hotkey these keys make, in the order they went down. One key is
    // itself, as ever.
    constexpr int together(std::span<int const> keys) {
        if (keys.size() < 2)
            return keys.empty() ? 0 : keys[0];
        int out = kTogether;
        for (std::size_t i = 0; i < keys.size() && i < kMostKeys; ++i)
            out |= (sideless(keys[i]) & 0xFF) << (8 * i);
        return out;
    }

    // The keys that are down right now.
    class Held {
    public:
        void on(int key, bool down) {
            std::erase(m_keys, key);
            if (down && key > 0)
                m_keys.push_back(key);
        }
        bool has(int key) const {
            for (int const k : m_keys)
                if (sideless(k) == sideless(key))
                    return true;
            return false;
        }
        void clear() { m_keys.clear(); }

    private:
        std::vector<int> m_keys;
    };

    // Whether `key` going down makes a hotkey of several keys whole: it's one
    // of them and the others are held. In any order, and whatever else is held.
    inline bool completes(int hotkey, int key, Held const& held) {
        bool mine = false;
        for (int i = 0; i < kMostKeys; ++i) {
            int const k = keyAt(hotkey, i);
            if (k == 0)
                continue;
            if (k == sideless(key))
                mine = true;
            else if (!held.has(k))
                return false;
        }
        return mine;
    }

    // What a hotkey's button takes: the keys held down together, up to three,
    // once the first of them comes up again.
    class Pick {
    public:
        // Nothing yet while they're still down. A key that was down before the
        // button was clicked isn't one of them.
        std::optional<int> on(int key, bool down) {
            bool const mine = has(key);
            if (!down)
                return mine ? std::optional(done()) : std::nullopt;
            // A controller's buttons don't fit in a byte: one on its own.
            if (key > 0xFF && m_keys.empty())
                return key;
            if (!mine && key > 0 && key <= 0xFF && m_keys.size() < kMostKeys)
                m_keys.push_back(key);
            return std::nullopt;
        }
        bool has(int key) const {
            for (int const k : m_keys)
                if (k == key)
                    return true;
            return false;
        }
        int done() {
            int const got = together(m_keys);
            m_keys.clear();
            return got;
        }
        // As a hotkey, so far.
        int soFar() const { return together(m_keys); }
        void clear() { m_keys.clear(); }

    private:
        std::vector<int> m_keys;
    };

} // namespace gucci::keychord
