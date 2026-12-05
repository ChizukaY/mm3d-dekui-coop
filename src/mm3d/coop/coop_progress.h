// Copyright 2026 Dekui co-op contributors
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
// M4: shared story progress.
//
// A snapshot is the raw SaveData block (USA v1.1 + Restoration layout). Its
// base is derived from addresses the rest of src/mm3d already writes:
// health max 0x775312, sword/shield 0x775352, items 0x775354, upgrades
// 0x7753CC, quest 0x7753D0, dungeon items 0x7753D4, small keys 0x7753DE.
//
// Phase 1 (always): differences are only logged, for discovery.
// Phase 2 (sync_progress=1): Merge() grows the local save with what the
// partner has, using rules that never remove anything:
//   items/masks: fill an empty slot; bottles: grant an empty bottle
//   upgrades: per-field maximum; quest bits: OR; owl statues: OR
//   max health/heart pieces, magic, defence, sword/shield: maximum
//   dungeon map/compass/boss key: OR
// Ammo, rupees, current health/magic, bottle contents, small keys, time/day
// and the unidentified event flag arrays stay local.
//   per-scene chest and collectible flags: OR (not into the scene being played)
#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include <fmt/format.h>

namespace MM3D::Coop::Progress {
using U32 = std::uint32_t;

inline constexpr U32 SaveBase = 0x7751dc;
inline constexpr U32 SaveSize = 0x1a88;
using Snapshot = std::array<std::uint8_t, SaveSize>;

// Offsets in SaveData.
inline constexpr U32 HealthMax = 0x136, HealthNow = 0x138, MagicNow = 0x13b, Rupees = 0x13c,
                     RazorHp = 0x13e, MagicUnlocked = 0x142, MagicUpgrade = 0x143,
                     Defence = 0x144, OwlStatues = 0x148, SwordShield = 0x176, Items = 0x178,
                     Masks = 0x190, Bottles = 0x1a8, ItemCounts = 0x1af, Upgrades = 0x1f0,
                     Quest = 0x1f4, DungeonItems = 0x1f8, SmallKeys = 0x202;
inline constexpr std::uint8_t NoItem = 0xff, EmptyBottle = 0x12;
// Per-scene flag table: 120 entries of 0x20 bytes (8 words) at SaveData+0x24C,
// indexed by scene id, in the OoT/MM order:
//   +00 chests  +04 switches  +08 switches  +0C cleared rooms
//   +10 collectibles  +14 ?  +18 visited rooms  +1C ?
// Play-test evidence (2026-12-05): entering a scene sets +18 (room bits:
// grotto rooms 9 then 4) and +1C (0x10); scene 0x1A and 0x63 got +00/+04 bits
// in the same entries; opening the 20-rupee chest in a grotto set scene 07
// +10 bit 7. The game writes an entry when the player leaves that scene.
// Merged: chests and collectibles (OR). Switches and the rest stay local.
inline constexpr U32 SceneFlags = 0x24c, SceneStride = 0x20, SceneCount = 120;
inline constexpr U32 SceneChests = 0x00, SceneCollectibles = 0x10;
inline constexpr std::array<U32, 2> SceneMerged{SceneChests, SceneCollectibles};
inline constexpr std::array<const char*, 8> SceneWordNames{
    "chest", "switch", "switch2", "cleared", "collect", "w14", "rooms", "w1C"};
inline constexpr U32 SceneEntry(U32 scene, U32 word) { return SceneFlags + scene * SceneStride + word; }
// Remains, songs (no Saria/Sun), notebook, lullaby intro. Heart pieces handled apart.
inline constexpr U32 QuestBits = 0x0105f7cf, HeartPieceShift = 28;

template <class M> std::optional<Snapshot> Capture(M& m) {
    Snapshot s{};
    for (U32 i = 0; i < SaveSize; i += 4) {
        const auto word = m.Read(SaveBase + i);
        if (!word) return {};
        for (U32 b = 0; b < 4 && i + b < SaveSize; ++b) s[i + b] = (*word >> (b * 8)) & 0xff;
    }
    return s;
}

inline U32 Load(const Snapshot& s, U32 at, unsigned size) {
    U32 v = 0;
    for (unsigned i = 0; i < size; ++i) v |= U32(s[at + i]) << (i * 8);
    return v;
}
inline void Store(Snapshot& s, U32 at, unsigned size, U32 v) {
    for (unsigned i = 0; i < size; ++i) s[at + i] = (v >> (i * 8)) & 0xff;
}

struct Change {
    U32 offset = 0;
    unsigned size = 1;
    U32 before = 0, after = 0;
    std::string field;
};

// Volatile bytes that change during normal play and are never shared.
inline bool Volatile(U32 offset) {
    return offset < 0x40 ||                                   // mask, time, day, form, ...
           (offset >= 0x124 && offset < 0x12d) ||             // counters ticking every frame
           (offset >= 0x140 && offset < 0x142) ||
           (offset >= 0x1a84 && offset < 0x1a86) ||
           (offset >= HealthNow && offset < HealthNow + 2) ||
           (offset >= MagicNow && offset < RazorHp + 2) ||    // magic, rupees, razor hp
           (offset >= Bottles && offset < Upgrades);          // bottle contents, ammo, ...
}

// Byte ranges [begin, end) that differ, volatile bytes excluded; for logs.
inline std::vector<std::pair<U32, U32>> Differences(const Snapshot& a, const Snapshot& b) {
    std::vector<std::pair<U32, U32>> ranges;
    for (U32 i = 0; i < SaveSize; ++i) {
        if (a[i] == b[i] || Volatile(i)) continue;
        if (!ranges.empty() && ranges.back().second + 4 >= i) ranges.back().second = i + 1;
        else ranges.push_back({i, i + 1});
    }
    return ranges;
}

inline std::string DescribeDifferences(const Snapshot& local, const Snapshot& remote,
                                       std::size_t limit = 24) {
    const auto ranges = Differences(local, remote);
    std::string text = fmt::format("{} differing range(s)", ranges.size());
    // Scene table: every differing word, as local>remote.
    std::string scenes;
    for (U32 s = 0; s < SceneCount; ++s)
        for (U32 w = 0; w < SceneStride; w += 4) {
            const U32 at = SceneFlags + s * SceneStride + w;
            const U32 l = Load(local, at, 4), r = Load(remote, at, 4);
            if (l != r) scenes += fmt::format(" s{:02X}.{}:{:X}>{:X}", s, SceneWordNames[w / 4], l, r);
        }
    if (!scenes.empty()) text += " | scene words" + scenes;
    for (std::size_t i = 0; i < ranges.size() && i < limit; ++i) {
        const auto [begin, end] = ranges[i];
        if (begin >= SceneFlags && end <= SceneFlags + SceneCount * SceneStride) continue;
        text += fmt::format(" | {:#06x}+{} @{:08X}", begin, end - begin, SaveBase + begin);
        if (end - begin <= 4)
            text += fmt::format(" {:0{}X}>{:0{}X}", Load(local, begin, end - begin), (end - begin) * 2,
                                Load(remote, begin, end - begin), (end - begin) * 2);
    }
    if (ranges.size() > limit) text += " | ...";
    return text;
}

namespace Detail {
inline void Set(Snapshot& s, std::vector<Change>& out, U32 at, unsigned size, U32 value,
                std::string field) {
    const U32 before = Load(s, at, size);
    if (before == value) return;
    Store(s, at, size, value);
    out.push_back({at, size, before, value, std::move(field)});
}
inline U32 MaxBits(U32 a, U32 b, unsigned shift, unsigned width) {
    const U32 mask = ((1u << width) - 1) << shift;
    return (a & ~mask) | std::max(a & mask, b & mask);
}
} // namespace Detail

// Item/mask values this player used up (e.g. a letter handed over): never
// refilled from the partner while the partner still holds that same value.
// Chest/collectible bits this player lost (e.g. the Song of Time resets
// chests) are not put back from the partner either.
struct Consumed {
    std::array<std::uint8_t, 48> items{};
    std::array<std::array<U32, SceneMerged.size()>, SceneCount> scene_bits{};
    std::uint8_t& operator[](std::size_t i) { return items[i]; }
    std::uint8_t operator[](std::size_t i) const { return items[i]; }
};
inline Consumed NoneConsumed() { Consumed c; c.items.fill(NoItem); return c; }

// Updates `consumed` from two successive local snapshots.
inline void TrackConsumed(Consumed& consumed, const Snapshot& before, const Snapshot& after) {
    for (U32 i = 0; i < 48; ++i) {
        const U32 at = Items + i; // items then masks are contiguous
        if (before[at] != NoItem && after[at] == NoItem) consumed[i] = before[at];
        else if (after[at] != NoItem) consumed[i] = NoItem;
    }
    for (U32 s = 0; s < SceneCount; ++s)
        for (std::size_t k = 0; k < SceneMerged.size(); ++k) {
            const U32 at = SceneEntry(s, SceneMerged[k]);
            const U32 old = Load(before, at, 4), now = Load(after, at, 4);
            auto& lost = consumed.scene_bits[s][k];
            lost = (lost | (old & ~now)) & ~now;
        }
}

// Bits the partner no longer has either (both reset the cycle) may be merged
// again later, when the partner earns them anew.
inline void ForgetConsumed(Consumed& consumed, const Snapshot& remote) {
    for (U32 s = 0; s < SceneCount; ++s)
        for (std::size_t k = 0; k < SceneMerged.size(); ++k)
            consumed.scene_bits[s][k] &= Load(remote, SceneEntry(s, SceneMerged[k]), 4);
}

// Grows `local` with the partner's progress; returns what changed.
// `current_scene`: the scene being played, whose table entry the game rewrites
// from its live flags on exit; it is merged after the player leaves.
inline std::vector<Change> Merge(Snapshot& local, const Snapshot& remote,
                                 const Consumed& consumed = NoneConsumed(),
                                 std::optional<U32> current_scene = std::nullopt) {
    using Detail::Set;
    std::vector<Change> out;
    for (U32 i = 0; i < 48; ++i) {
        const U32 at = Items + i;
        if (local[at] == NoItem && remote[at] != NoItem && consumed[i] != remote[at])
            Set(local, out, at, 1, remote[at],
                fmt::format("{} slot {}", i < 24 ? "item" : "mask", i % 24));
    }
    for (U32 i = 0; i < 7; ++i)
        if (local[Bottles + i] == NoItem && remote[Bottles + i] != NoItem)
            Set(local, out, Bottles + i, 1, EmptyBottle, fmt::format("bottle {}", i));

    U32 upgrades = Load(local, Upgrades, 4);
    const U32 theirs = Load(remote, Upgrades, 4);
    for (auto [shift, width] : {std::pair{0u, 3u}, {3u, 3u}, {12u, 2u}, {17u, 3u}, {20u, 3u}})
        upgrades = Detail::MaxBits(upgrades, theirs, shift, width);
    Set(local, out, Upgrades, 4, upgrades, "upgrades (quiver/bombs/wallet/sticks/nuts)");

    // Heart pieces follow whoever has more heart containers.
    U32 quest = Load(local, Quest, 4);
    const U32 their_quest = Load(remote, Quest, 4);
    quest |= their_quest & QuestBits;
    const U32 hp = Load(local, HealthMax, 2), their_hp = Load(remote, HealthMax, 2);
    const U32 pieces = quest >> HeartPieceShift, their_pieces = their_quest >> HeartPieceShift;
    if (their_hp > hp && their_hp <= 20 * 16) {
        Set(local, out, HealthMax, 2, their_hp, "max health");
        quest = (quest & ~(0xfu << HeartPieceShift)) | (their_pieces << HeartPieceShift);
    } else if (their_hp == hp && their_pieces > pieces && their_pieces < 4) {
        quest = (quest & ~(0xfu << HeartPieceShift)) | (their_pieces << HeartPieceShift);
    }
    Set(local, out, Quest, 4, quest, "quest status (remains/songs/notebook/heart pieces)");

    for (auto [at, name] : {std::pair{MagicUnlocked, "magic"}, {MagicUpgrade, "magic upgrade"},
                            {Defence, "enhanced defence"}})
        if (remote[at] > local[at]) Set(local, out, at, 1, remote[at], name);
    Set(local, out, OwlStatues, 2, Load(local, OwlStatues, 2) | Load(remote, OwlStatues, 2),
        "owl statues");

    // Sword (bits 0-3) and shield (bits 4-7): keep the best of each.
    const U32 gear = local[SwordShield], their_gear = remote[SwordShield];
    U32 merged = Detail::MaxBits(Detail::MaxBits(gear, their_gear, 0, 4), their_gear, 4, 4);
    if ((merged & 15) > (gear & 15) && (merged & 15) == 2)
        Set(local, out, RazorHp, 2, Load(remote, RazorHp, 2), "razor sword durability");
    Set(local, out, SwordShield, 1, merged, "sword/shield");

    for (U32 i = 0; i < 4; ++i)
        Set(local, out, DungeonItems + i, 1, local[DungeonItems + i] | (remote[DungeonItems + i] & 7),
            fmt::format("temple {} map/compass/boss key", i));
    for (U32 s = 0; s < SceneCount; ++s) {
        if (current_scene && *current_scene == s) continue;
        for (std::size_t k = 0; k < SceneMerged.size(); ++k) {
            const U32 at = SceneEntry(s, SceneMerged[k]);
            const U32 mine = Load(local, at, 4);
            const U32 add = Load(remote, at, 4) & ~mine & ~consumed.scene_bits[s][k];
            if (add)
                Set(local, out, at, 4, mine | add,
                    fmt::format("scene {:02X} {} flags", s, SceneWordNames[SceneMerged[k] / 4]));
        }
    }
    return out;
}

// Serialized for the wire: raw bytes (the caller frames them).
inline std::string_view Bytes(const Snapshot& s) {
    return {reinterpret_cast<const char*>(s.data()), s.size()};
}
inline std::optional<Snapshot> FromBytes(std::string_view bytes) {
    if (bytes.size() != SaveSize) return {};
    Snapshot s;
    std::copy(bytes.begin(), bytes.end(), reinterpret_cast<char*>(s.data()));
    return s;
}

// Writes the changed bytes back to guest memory (read-modify-write words).
template <class M> void Apply(M& m, const std::vector<Change>& changes) {
    for (const auto& c : changes) {
        for (unsigned i = 0; i < c.size; ++i) {
            const U32 at = SaveBase + c.offset + i, word = at & ~3u, shift = (at & 3) * 8;
            const auto old = m.Read(word);
            if (!old) continue;
            const U32 byte = (c.after >> (i * 8)) & 0xff;
            m.Write(word, (*old & ~(0xffu << shift)) | (byte << shift));
        }
    }
}

} // namespace MM3D::Coop::Progress
