// Copyright 2026 Dekui co-op contributors
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
// Online lockstep (coop.ini lockstep=1, experimental): both PCs run the same
// game from power-on, on the host's save, with local player 2 on. Only pads
// travel: the host's pad is player 1, the joining player's pad is player 2.
// Each 3DS input update N waits until both pads for N are known; a pad is
// used `delay` updates after it is pressed, which hides the network trip.
// Every second each side sends a hash of its game (save data in memory, both
// Links' places); a different hash for the same game update is a desync.
//
// HID thread: Exchange(). Network thread (coop.cpp): TakeOutgoing(),
// Receive(). Wire: 'I' + u64 update + 12 bytes of pad; 'H' + u64 + u64 hash.
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace MM3D::Lockstep {

// One input update: both players' pads.
struct Entry {
    std::uint32_t hex = 0;      // player 1: 3DS HID pad bits
    std::int16_t x = 0, y = 0;  // player 1: circle pad
    std::uint32_t p2 = 0;       // player 2: LocalPlayer2 buttons (same bits as the 3DS pad)
    float p2x = 0, p2y = 0;     // player 2: stick
    std::uint32_t joins = 0;    // player 1's "join player 2" key presses so far
};
static_assert(sizeof(Entry) == 24);
inline bool operator==(const Entry& a, const Entry& b) { return std::memcmp(&a, &b, sizeof(Entry)) == 0; }

// One player's half of an entry, as sent.
struct Half {
    std::uint32_t buttons = 0;
    std::int16_t x = 0, y = 0; // circle pad, -0x9A..0x9A
    std::uint32_t joins = 0;
};
inline constexpr std::uint32_t PlayerButtons = 0xcf0f; // A B Select Start R L X Y ZL ZR
inline constexpr float StickRange = 0x9a;
inline constexpr std::uint32_t ResyncBit = 0x80000000u; // in the host's pad: resync at this update
inline constexpr std::uint32_t ViewBit = 0x40000000u;   // in the joining PC's pad: its view follows player 2

// coop.ini lockstep_own_view: the joining PC's view follows player 2. The game's own
// camera stays the same on both PCs; what the game reads from the picture (its view
// matrices, which actors are in sight) is made from that camera on both PCs
// (arm_dynarmic.cpp), and actors in sight of player 2 count as in sight on both.
inline std::atomic<bool> own_view{false};

namespace Wire {
inline void Put(std::string& s, std::uint64_t v, int bytes) {
    for (int i = 0; i < bytes; ++i) s.push_back(static_cast<char>(v >> (8 * i)));
}
inline std::uint64_t Get(std::string_view s, std::size_t at, int bytes) {
    std::uint64_t v = 0;
    for (int i = 0; i < bytes; ++i) v |= std::uint64_t(static_cast<unsigned char>(s[at + i])) << (8 * i);
    return v;
}
inline std::string Inputs(std::uint64_t update, const Half& h) {
    std::string s = "I";
    Put(s, update, 8);
    Put(s, h.buttons, 4);
    Put(s, static_cast<std::uint16_t>(h.x), 2);
    Put(s, static_cast<std::uint16_t>(h.y), 2);
    Put(s, h.joins, 4);
    return s;
}
inline std::string Hash(std::uint64_t game_update, std::uint64_t hash) {
    std::string s = "H";
    Put(s, game_update, 8);
    Put(s, hash, 8);
    return s;
}
} // namespace Wire

class Net {
public:
    // Network thread: the session is (or is no longer) connected in lockstep.
    void Start(bool hosting, unsigned delay_updates) {
        std::scoped_lock lock{mutex};
        host = hosting;
        delay = delay_updates;
        active = true;
        failed = false;
        mine.clear(); // the partner's pads may already be here
        outgoing.clear();
        hashes.clear();
        inbox.clear();
        resync_wanted = resync_in_flight = resync_due = views_differ = false;
        changed.notify_all();
    }

    // Resync from the host: when the hash checks differ, the host flags its next pad
    // (ResyncBit); at the first game update after both PCs used that pad, the game
    // thread runs Resync (arm_dynarmic.cpp): the host sends its game memory pages that
    // differ from the joining PC's (coop_resync.h), which writes them, then both go on.
    void RequestResync() {
        std::scoped_lock lock{mutex};
        if (active && host && !resync_in_flight) resync_wanted = true;
    }
    bool TakeResyncDue() {
        std::scoped_lock lock{mutex};
        const bool due = resync_due;
        resync_due = false;
        return due;
    }
    // Game thread, during a resync.
    void Post(std::string bytes) {
        std::scoped_lock lock{mutex};
        if (active) outgoing.push_back(std::move(bytes));
    }
    std::optional<std::string> WaitFor(char kind, std::chrono::milliseconds timeout) {
        std::unique_lock lock{mutex};
        if (!changed.wait_for(lock, timeout, [&] { return !active || inbox.count(kind); }) || !active)
            return std::nullopt;
        auto bytes = std::move(inbox[kind]);
        inbox.erase(kind);
        return bytes;
    }
    void ResyncDone(std::uint64_t game_update, unsigned ms, bool ok) {
        std::scoped_lock lock{mutex};
        resync_in_flight = false;
        resynced_at = game_update;
        if (ok) {
            ++resyncs;
            last_resync_ms = ms;
        } else if (active) {
            active = false;
            failed = true;
            reason = "resync failed; playing alone";
        }
        changed.notify_all();
    }
    unsigned Resyncs() const {
        std::scoped_lock lock{mutex};
        return resyncs;
    }
    void Stop(const std::string& why) {
        std::scoped_lock lock{mutex};
        if (active) {
            active = false;
            failed = true;
            reason = why;
        }
        changed.notify_all();
    }
    // Configuration: lockstep wanted (the first input update waits for the partner).
    void Want(bool on) {
        std::scoped_lock lock{mutex};
        wanted = on;
        changed.notify_all();
    }
    bool Wanted() const {
        std::scoped_lock lock{mutex};
        return wanted;
    }
    bool Hosting() const {
        std::scoped_lock lock{mutex};
        return host;
    }
    // Both PCs: the joining PC's view follows player 2 (ViewBit, seen at the same update).
    bool ViewsDiffer() const {
        std::scoped_lock lock{mutex};
        return active && views_differ;
    }
    bool Active() const {
        std::scoped_lock lock{mutex};
        return active;
    }
    std::string Status() const {
        std::scoped_lock lock{mutex};
        if (active) return fmt_status();
        return failed ? "lockstep stopped: " + reason : std::string();
    }

    // HID thread, input update `update` (1, 2, ...): `local` is this PC's pad;
    // returns the entry both PCs use, or nullopt when not in lockstep.
    std::optional<Entry> Exchange(std::uint64_t update, const Half& local) {
        std::unique_lock lock{mutex};
        if (update == 1 && wanted && !active && !failed) {
            // Power-on: wait for the partner so both start together.
            if (!changed.wait_for(lock, std::chrono::seconds(StartWait), [&] { return active || !wanted; })) {
                failed = true;
                reason = "no partner within 2 minutes; playing alone";
            }
        }
        if (!active) return std::nullopt;
        const std::uint64_t at = update + delay;
        Half sent = local;
        if (host && resync_wanted && !resync_in_flight) {
            // The resync request rides in the host's pad: both PCs see it at the same update.
            sent.buttons |= ResyncBit;
            resync_wanted = false;
            resync_in_flight = true;
        }
        if (!host && own_view.load()) sent.buttons |= ViewBit;
        mine[at] = sent;
        outgoing.push_back(Wire::Inputs(at, sent));
        const Half own = Take(mine, update);
        if (update > delay) {
            const bool ok = changed.wait_for(lock, std::chrono::seconds(PartnerWait),
                                             [&] { return !active || remote.count(update); });
            if (!active) return std::nullopt;
            if (!ok) {
                active = false;
                failed = true;
                reason = "the partner stopped sending (10 s); playing alone";
                return std::nullopt;
            }
            if (remote.size() > waited_most) waited_most = remote.size();
        }
        const Half other = update > delay ? Take(remote, update) : Half{};
        ++exchanged;
        const Half& p1 = host ? own : other;
        const Half& p2 = host ? other : own;
        Entry e;
        if (p1.buttons & ResyncBit) resync_due = true;
        views_differ = (p2.buttons & ViewBit) != 0;
        e.hex = p1.buttons & ~ResyncBit;
        e.x = p1.x;
        e.y = p1.y;
        e.joins = p1.joins;
        e.p2 = p2.buttons & PlayerButtons;
        e.p2x = p2.x / StickRange;
        e.p2y = p2.y / StickRange;
        return e;
    }

    // Game thread, every 60 game updates.
    void LocalHash(std::uint64_t game_update, std::uint64_t hash) {
        std::scoped_lock lock{mutex};
        if (!active) return;
        outgoing.push_back(Wire::Hash(game_update, hash));
        Compare(game_update, hash, true);
    }

    // Network thread.
    std::vector<std::string> TakeOutgoing() {
        std::scoped_lock lock{mutex};
        std::vector<std::string> out(outgoing.begin(), outgoing.end());
        outgoing.clear();
        return out;
    }
    void Receive(std::string_view bytes) {
        std::scoped_lock lock{mutex};
        if (!(active || wanted) || failed || bytes.empty()) return;
        if (bytes[0] == 'I' && bytes.size() == 21) {
            Half h;
            const std::uint64_t at = Wire::Get(bytes, 1, 8);
            h.buttons = static_cast<std::uint32_t>(Wire::Get(bytes, 9, 4));
            h.x = static_cast<std::int16_t>(Wire::Get(bytes, 13, 2));
            h.y = static_cast<std::int16_t>(Wire::Get(bytes, 15, 2));
            h.joins = static_cast<std::uint32_t>(Wire::Get(bytes, 17, 4));
            remote[at] = h;
            changed.notify_all();
        } else if (active && bytes[0] == 'H' && bytes.size() == 17) {
            Compare(Wire::Get(bytes, 1, 8), Wire::Get(bytes, 9, 8), false);
        } else if (active && (bytes[0] == 'S' || bytes[0] == 'N' || bytes[0] == 'P')) {
            inbox[bytes[0]] = std::string(bytes); // resync messages (coop_resync.h)
            changed.notify_all();
        }
    }

    // Results (log and status).
    std::uint64_t Exchanged() const { return exchanged; }
    unsigned Matched() const { return matched; }
    std::optional<std::uint64_t> FirstDesync() const { return first_desync; }

    static constexpr int StartWait = 120, PartnerWait = 10;

private:
    static Half Take(std::map<std::uint64_t, Half>& from, std::uint64_t update) {
        const auto it = from.find(update);
        if (it == from.end()) return {};
        const Half h = it->second;
        from.erase(from.begin(), std::next(it));
        return h;
    }
    void Compare(std::uint64_t game_update, std::uint64_t hash, bool own) {
        auto& slot = hashes[game_update];
        (own ? slot.first : slot.second) = hash;
        if (!slot.first || !slot.second) return;
        last_matched = *slot.first == *slot.second;
        if (last_matched) ++matched;
        else {
            ++mismatched;
            if (!first_desync) first_desync = game_update;
            // A check made before the last resync says nothing about the game now.
            if (host && auto_resync && !resync_in_flight && game_update > resynced_at) resync_wanted = true;
        }
        hashes.erase(hashes.begin(), hashes.find(game_update));
        hashes.erase(game_update);
    }
    std::string fmt_status() const {
        std::string s = "lockstep on (delay " + std::to_string(delay) + " updates), " + std::to_string(matched) +
                        " checks in step";
        if (first_desync)
            s += (last_matched ? ", back in step after a desync at game update " : ", DESYNC since game update ") +
                 std::to_string(*first_desync) + " (" + std::to_string(mismatched) + " checks differ)";
        if (resync_in_flight) s += ", resyncing from the host";
        if (resyncs)
            s += ", " + std::to_string(resyncs) + " resync" + (resyncs > 1 ? "s" : "") + " (last " +
                 std::to_string(last_resync_ms) + " ms)";
        return s;
    }

    mutable std::mutex mutex;
    std::condition_variable changed;
    bool wanted = false, active = false, failed = false, host = false;
    unsigned delay = 6;
    std::string reason;
    std::map<std::uint64_t, Half> remote, mine;
    std::deque<std::string> outgoing;
    std::map<std::uint64_t, std::pair<std::optional<std::uint64_t>, std::optional<std::uint64_t>>> hashes;
    std::uint64_t exchanged = 0;
    std::size_t waited_most = 0;
    unsigned matched = 0, mismatched = 0;
    bool last_matched = true;
    std::map<char, std::string> inbox; // resync messages
    bool resync_wanted = false, resync_in_flight = false, resync_due = false, views_differ = false;
    std::uint64_t resynced_at = 0;
    unsigned resyncs = 0, last_resync_ms = 0;

public:
    bool auto_resync = true; // tests: off to see a desync stay
    std::optional<std::uint64_t> first_desync;
};

inline Net& Network() {
    static Net net;
    return net;
}

// The game's random seed: Rand_Seed (0x1393F8: ldr r1, =seed; str r0, [r1]) is given
// the 3DS tick count at power-on (0x103EE0) and when a game starts (0x1385A4), which
// differs from PC to PC. In lockstep (and lockstep research) its first instruction is
// an SVC that sets the new seed from the old one instead, so both PCs draw the same
// random numbers.
inline constexpr std::uint32_t SeedPC = 0x1393f8, SeedWord = 0xe59f1004, SeedSVC = 0xfffa23, SeedAddress = 0x656b9c;
inline std::uint32_t NextSeed(std::uint32_t old) { return old * 0x19660d + 0x3c6ef35f; }
// Own view (arm_dynarmic.cpp): Actor_DrawAll projects each actor with play+0xC474 (the
// view-projection, at 0x1754B0) and tests whether it is in sight (0x175638; 0 in sight,
// 1 outside the picture, 2 too far; kept at actor+0x124 and in flag 0x40).
struct SightHook {
    std::uint32_t pc, word;
};
inline constexpr std::uint32_t SightSVC = 0xfffa24; // + index below
inline constexpr std::array<SightHook, 3> SightHooks{{
    {0x1754ac, 0xe2841024}, // add r1, r4, #36    before the projection
    {0x1754b4, 0xed940a3e}, // vldr s0, [r4, #248] after it
    {0x17563c, 0xe21000ff}, // ands r0, r0, #255  the in-sight result
}};
// The native in-sight test (0x190EA4), for player 2's view: projected position p and w,
// draw distance, extent and downward extent (s0..s2), play+0x210 and the projection's
// x and y scales (play+0x2B4, +0x2C8).
inline unsigned SightTest(float distance, float extent, float down, const std::array<float, 3>& p, float w,
                          std::uint32_t fov_bits, float x_scale, float y_scale) {
    if (p[2] >= distance + extent) return 2;
    if (!(-extent < p[2])) return 1;
    if (static_cast<std::int32_t>(std::bit_cast<std::uint32_t>(w)) < 0x3f800000) w = 1.f;
    float xe = extent, ye = extent, yd = down;
    if (fov_bits != 0x42700000) {
        const float k = y_scale * std::bit_cast<float>(0x3fddb3d8u);
        xe = extent * x_scale * std::bit_cast<float>(0x4038c089u);
        ye = extent * k;
        yd = k * down;
    }
    if (!(std::abs(p[0]) - xe < w)) return 1;
    if (p[1] + yd <= -w) return 1;
    return p[1] - ye < w ? 0 : 1;
}
// Research (DEKUI_RAND_TRACE=1): the three random number functions (Rand_Next and two
// Rand_ZeroOne copies) start with "ldr rN, =seed"; that load becomes an SVC that
// counts the callers, logged every 60 game updates ("Lockstep rand update").
struct RandHook {
    std::uint32_t pc, word, reg;
};
inline constexpr std::uint32_t RandSVC = 0xfffa20;
inline constexpr std::array<RandHook, 3> RandHooks{{{0x14f55c, 0xe59f1014, 1}, {0x1e8980, 0xe59f002c, 0}, {0x20a8f8, 0xe59f002c, 0}}};
inline bool RandTrace() {
    static const bool on = std::getenv("DEKUI_RAND_TRACE") != nullptr;
    return on;
}
inline bool FixedSeed() {
    static const bool research = std::getenv("DEKUI_HASH_LOG") || std::getenv("DEKUI_INPUT_REPLAY") ||
                                 std::getenv("DEKUI_INPUT_RECORD");
    return research || Network().Wanted();
}

} // namespace MM3D::Lockstep
