// Copyright 2026 Dekui co-op contributors
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
// Live scene flags: the chest and collectible flags of the scene being played.
//
// The game copies a scene's entry of the save table (coop_progress.h,
// SaveData+0x24C) into GlobalContext when the scene loads, works on that copy
// and writes it back on exit. A chest the partner opens in the scene we are
// in must go into that copy, or the exit would overwrite it.
//
// The copy is the MM ActorContext scene flags (N64 layout: chest +0,
// switches[4] +4, cleared room +0x14, temporary cleared +0x18, collectibles
// +0x1C), inside GlobalContext's ActorContext (0x20B0: lists at +0x10 = 0x20C0,
// lens actors to 0x21D0, then the target context, the scene flags, ... and
// the Elegy statues at 0x2394). Its exact offset on 3DS is not documented, so
// Finder looks for it: on every settled check, a candidate must hold all the
// saved chest and collectible bits of the scene (the game only adds bits while
// playing), and scores when it equals the saved words exactly on arrival.
#include <array>
#include <bit>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <fmt/format.h>
#include "mm3d/coop/coop_progress.h"

namespace MM3D::Coop::Live {
using U32 = std::uint32_t;
inline constexpr U32 SearchBegin = 0x21d0, SearchEnd = 0x2394;
inline constexpr U32 Chest = 0x00, Switch0 = 0x04, Switch1 = 0x08, Collect = 0x1c;
inline constexpr unsigned Candidates = (SearchEnd - Collect - 4 - SearchBegin) / 4 + 1;

struct Saved {
    U32 chest = 0, switch0 = 0, switch1 = 0, collect = 0;
};
inline Saved FromSave(const Progress::Snapshot& s, U32 scene) {
    using namespace Progress;
    return {Load(s, SceneEntry(scene, SceneChests), 4), Load(s, SceneEntry(scene, SceneSwitches), 4),
            Load(s, SceneEntry(scene, SceneSwitches2), 4), Load(s, SceneEntry(scene, SceneCollectibles), 4)};
}

// read(offset) returns the GlobalContext word at that offset.
using Reader = std::function<std::optional<U32>(U32)>;

class Finder {
public:
    // arrival: first check after settling in a newly entered scene.
    // Returns a line for the log when the found offset changes.
    std::optional<std::string> Observe(const Reader& read, const Saved& saved, bool arrival) {
        for (unsigned i = 0; i < Candidates; ++i) {
            if (!alive[i]) continue;
            const U32 at = SearchBegin + i * 4;
            const auto chest = read(at + Chest), collect = read(at + Collect);
            if (!chest || !collect) continue;
            if ((*chest & saved.chest) != saved.chest || (*collect & saved.collect) != saved.collect) {
                alive[i] = false;
                continue;
            }
            if (!arrival) continue;
            const auto s0 = read(at + Switch0), s1 = read(at + Switch1);
            score[i] += (saved.chest && *chest == saved.chest) + (saved.collect && *collect == saved.collect) +
                        (saved.switch0 && s0 && *s0 == saved.switch0) + (saved.switch1 && s1 && *s1 == saved.switch1);
        }
        unsigned best = Candidates, best_score = 0, second = 0;
        for (unsigned i = 0; i < Candidates; ++i) {
            if (!alive[i]) continue;
            if (score[i] > best_score) { second = best_score; best_score = score[i]; best = i; }
            else if (score[i] > second) second = score[i];
        }
        std::optional<U32> now;
        if (best < Candidates && best_score >= 3 && best_score >= second + 2) now = SearchBegin + best * 4;
        if (now == found) return {};
        found = now;
        return now ? fmt::format("live scene flags found at GlobalContext+{:#x} (score {}, next {})", *now,
                                 best_score, second)
                   : std::string("live scene flags lost");
    }
    std::optional<U32> Offset() const { return found; }
    unsigned Alive() const {
        unsigned n = 0;
        for (bool a : alive) n += a;
        return n;
    }

private:
    std::array<bool, Candidates> alive = [] { std::array<bool, Candidates> a; a.fill(true); return a; }();
    std::array<unsigned, Candidates> score{};
    std::optional<U32> found;
};

// Chest actors (actor category 11) in GlobalContext's actor lists; flag =
// params & 0x1F (MM's En_Box).
inline constexpr U32 ChestListFirst = 0x20c0 + 11 * 0xc + 4, ActorNext = 0x134, ActorParams = 0x1c,
                     ActorFlags = 0x04, ActorUpdate = 0x140, ActorDraw = 0x144;
} // namespace MM3D::Coop::Live
