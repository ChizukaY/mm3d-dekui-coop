// Copyright 2026 Dekui co-op contributors
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
// Local player 2: rupees and item counts of its own (option, on by default).
//
// One save, so items, masks, songs, upgrades and quest status stay shared.
// Rupees (SaveData+0x13C, 0x775318), the pending rupee change (0x7751FC) and
// the item counts (24 bytes at SaveData+0x1B4, 0x775390, one per item slot, read by the game's AMMO() at 0x224EF8:
// arrows, bombs, bombchus, sticks, nuts, beans, powder kegs...) are player 2's
// own while its Player updates: they are swapped in at Player_Update's call to
// Player_UpdateCommon (0x1FA0B0) and swapped back at the next instruction
// (0x1FA0B4, MOV r0,#39, hooked too). What player 2 spends or gains while it
// updates (arrows shot, bombs drawn) lands in its own wallet.
// Pickups lying on the ground are taken by the game's player (player 1) only.
// The wallet is kept in user/coop/p2_wallet.txt.
#include <array>
#include <cstdint>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include "mm3d/coop/coop_probe.h"
#include "mm3d/coop/coop_puppet.h"

namespace MM3D::Coop {
struct Wallet {
    static constexpr U32 RupeesAt = 0x775318, PendingAt = 0x7751fc, CountsAt = 0x775390, Counts = 24;
    static constexpr U32 ReturnPC = 0x1fa0b4, ReturnWord = 0xe3a00027, ReturnSVC = 0xfffb3d;
    // Slots shown on screen: bow, bombs, bombchus, sticks, nuts, beans, kegs.
    static constexpr std::array<std::pair<unsigned, const char*>, 7> Shown{
        {{1, "arrows"}, {6, "bombs"}, {7, "bombchus"}, {8, "sticks"}, {9, "nuts"}, {10, "beans"}, {12, "kegs"}}};

    std::uint16_t rupees = 0, pending = 0;
    std::array<std::uint8_t, Counts> counts{};
    bool operator==(const Wallet&) const = default;

    template <class M> static Wallet Read(M& m) {
        Wallet w;
        w.rupees = static_cast<std::uint16_t>(Get(m, RupeesAt, 2).value_or(0));
        w.pending = static_cast<std::uint16_t>(Get(m, PendingAt, 2).value_or(0));
        for (U32 i = 0; i < Counts; ++i) w.counts[i] = static_cast<std::uint8_t>(Get(m, CountsAt + i, 1).value_or(0));
        return w;
    }
    template <class M> void Write(M& m) const {
        Set(m, RupeesAt, rupees, 2);
        Set(m, PendingAt, pending, 2);
        for (U32 i = 0; i < Counts; ++i) Set(m, CountsAt + i, counts[i], 1);
    }
    static U32 Instruction(U32 pc, U32 word) { return pc == ReturnPC && word == ReturnWord ? 0xef000000 | ReturnSVC : word; }

    std::string Text() const {
        std::string s = std::to_string(rupees + static_cast<std::int16_t>(pending)) + " rupees";
        for (const auto& [slot, name] : Shown)
            if (counts[slot]) s += ", " + std::to_string(counts[slot]) + " " + name;
        return s;
    }
    std::string Serialize() const {
        std::string s = std::to_string(rupees) + " " + std::to_string(pending);
        for (auto c : counts) s += " " + std::to_string(c);
        return s;
    }
    static std::optional<Wallet> Parse(const std::string& text) {
        Wallet w;
        std::istringstream in(text);
        unsigned v = 0;
        if (!(in >> v) || v > 0xffff) return {};
        w.rupees = static_cast<std::uint16_t>(v);
        if (!(in >> v) || v > 0xffff) return {};
        w.pending = static_cast<std::uint16_t>(v);
        for (auto& c : w.counts) {
            if (!(in >> v) || v > 0xff) return {};
            c = static_cast<std::uint8_t>(v);
        }
        return w;
    }
};

// Swaps player 2's wallet in for its update and back after.
class WalletSwap {
public:
    // The wallet starts as a copy of player 1's, unless one was saved.
    template <class M> void Begin(M& m) {
        if (active) return;
        mine = Wallet::Read(m);
        if (!p2) p2 = Loaded().value_or(mine);
        p2->Write(m);
        active = true;
    }
    template <class M> void End(M& m) {
        if (!active) return;
        const auto now = Wallet::Read(m);
        if (now != *p2) dirty = true;
        p2 = now;
        mine.Write(m);
        active = false;
    }
    bool Active() const { return active; }
    std::optional<Wallet> Player2() const { return p2; }

    // Saved now and then (emulator thread).
    void Save(const std::string& path, unsigned tick) {
        if (!dirty || !p2 || path.empty() || tick - saved_at < 150) return;
        saved_at = tick;
        dirty = false;
        std::ofstream out(path, std::ios::trunc);
        out << p2->Serialize() << "\n";
    }
    void SetPath(std::string p) { path = std::move(p); }
    // Out of the game (file select, title): read again from the file next time.
    void Reset() {
        if (!active) p2.reset();
    }

private:
    std::optional<Wallet> Loaded() const {
        if (path.empty()) return {};
        std::ifstream in(path);
        std::string line;
        if (!std::getline(in, line)) return {};
        return Wallet::Parse(line);
    }
    Wallet mine;
    std::optional<Wallet> p2;
    std::string path;
    bool active = false, dirty = false;
    unsigned saved_at = 0;
};
} // namespace MM3D::Coop
