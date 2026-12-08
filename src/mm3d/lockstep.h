// Copyright 2026 Dekui co-op contributors
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
// Both players' pads, one entry per 3DS input update (Entry, coop_lockstep.h).
// The game reads player 1's pad and player 2's (local_player2.h, Frame()) as of
// the last input update, so a run is fixed by this stream of entries:
//   online lockstep (coop.ini lockstep=1) exchanges it with the partner;
//   DEKUI_INPUT_RECORD=<file>  writes the entries of this run;
//   DEKUI_INPUT_REPLAY=<file>  plays them back instead of the keyboard and pads
//                              (no input once the file ends).
// With DEKUI_HASH_LOG=1 (arm_dynarmic.cpp), two replays of one file can be
// compared game update by game update.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <vector>
#include "common/logging/log.h"
#include "mm3d/coop/coop.h"
#include "mm3d/coop/coop_lockstep.h"
#include "mm3d/local_player2.h"

namespace MM3D::Lockstep {

class Stream {
public:
    // Called once per input update, after the network exchange; replaces the entry when replaying.
    void Pad(Entry& e) {
        std::scoped_lock lock{mutex};
        Open();
        if (replaying) {
            e = updates <= replay.size() ? replay[updates - 1] : Entry{};
            return;
        }
        if (record) {
            std::fwrite(&e, sizeof(e), 1, record);
            if (updates % 240 == 0) std::fflush(record);
        }
    }
    std::uint64_t Next() { return ++updates; }
    std::uint64_t Updates() const { return updates; }
    bool Replaying() const { return replaying; }

    // Tests: replay from memory.
    void ReplayFrom(std::vector<Entry> entries) {
        std::scoped_lock lock{mutex};
        opened = true;
        replaying = true;
        replay = std::move(entries);
        updates = 0;
    }

private:
    void Open() {
        if (opened) return;
        opened = true;
        if (const char* path = std::getenv("DEKUI_INPUT_REPLAY")) {
            if (std::FILE* f = std::fopen(path, "rb")) {
                Entry e;
                while (std::fread(&e, sizeof(e), 1, f) == 1) replay.push_back(e);
                std::fclose(f);
                replaying = true;
            }
        } else if (const char* path = std::getenv("DEKUI_INPUT_RECORD")) {
            record = std::fopen(path, "wb");
        }
    }

    std::mutex mutex;
    bool opened = false, replaying = false;
    std::vector<Entry> replay;
    std::FILE* record = nullptr;
    std::uint64_t updates = 0;
};

inline Stream& Instance() {
    static Stream stream;
    return stream;
}

// HID thread, once per input update, after player 1's pad is known.
inline void Pad(std::uint32_t& hex, std::int16_t& x, std::int16_t& y) {
    namespace P2 = LocalPlayer2;
    static std::uint32_t joins = 0;
    const std::uint64_t update = Instance().Next();
    if (update == 1 && !Instance().Replaying()) Coop::CurrentConfig(); // loads coop.ini: lockstep wanted?
    if (P2::p1_join.exchange(false)) ++joins;
    Entry e;
    e.hex = hex;
    e.x = x;
    e.y = y;
    e.joins = joins;
    if (P2::enabled.load()) {
        const auto in = P2::Current();
        e.p2 = in.buttons;
        e.p2x = in.x;
        e.p2y = in.y;
    }
    // Online: this PC's pad is player 1 when hosting, player 2 when joining.
    if (!Instance().Replaying()) {
        const Half local{hex & 0xffff, x, y, joins};
        if (const auto both = Network().Exchange(update, local)) e = *both;
    }
    Instance().Pad(e);
    {
        // The log shows what both players press, when it changes.
        static Entry shown;
        const auto sign = [](float v) { return v > .3f ? 1 : v < -.3f ? -1 : 0; };
        if (e.hex != shown.hex || e.p2 != shown.p2 || e.joins != shown.joins || sign(e.x / 154.f) != sign(shown.x / 154.f) ||
            sign(e.y / 154.f) != sign(shown.y / 154.f) || sign(e.p2x) != sign(shown.p2x) || sign(e.p2y) != sign(shown.p2y)) {
            shown = e;
            LOG_INFO(Core_ARM11, "Lockstep pads at input update {}: P1 {:04X} ({}, {}) P2 {:04X} ({:.2f}, {:.2f})", update,
                     e.hex & 0xffff, e.x, e.y, e.p2, e.p2x, e.p2y);
        }
    }
    hex = e.hex;
    x = e.x;
    y = e.y;
    P2::Latch({e.p2, e.p2x, e.p2y}, e.joins);
}

} // namespace MM3D::Lockstep
