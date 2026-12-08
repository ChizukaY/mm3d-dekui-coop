// Copyright 2026 Dekui co-op contributors
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
// Small reliable messages between the two games (Event packet), beside the
// SaveData snapshots: changes that must not wait for a scene exit or that are
// counted rather than ORed.
//   Keys:  a player's small key count of one temple changed by delta (found,
//          used); the partner applies the same delta.
//   Live:  the chest and collectible flags of the scene a player is in, as the
//          game holds them while playing (the save table only gets them on exit).
//   Warp:  "come here": the entrance a player just used, for the partner to
//          follow (story cutscene, temple, boss).
//   Enemy: an enemy or boss of the scene was hurt (its health now) or killed,
//          named by what both games spawned alike (coop_enemies.h).
// Every event carries the sender's day and total day: one from another cycle
// (Song of Time) is dropped.
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include "mm3d/coop/coop_protocol.h"

namespace MM3D::Coop::Events {
enum class Kind : std::uint8_t { Keys = 1, Live = 2, Warp = 3, Enemy = 4 };
enum class WarpReason : std::uint8_t { Cutscene = 1, Temple = 2, Boss = 3 };

struct Cycle {
    std::uint32_t day = 0, total_day = 0;
    bool operator==(const Cycle&) const = default;
};
struct Keys {
    Cycle cycle;
    std::uint8_t dungeon = 0; // 0 Woodfall .. 3 Stone Tower
    std::int8_t delta = 0;
    bool operator==(const Keys&) const = default;
};
struct Live {
    Cycle cycle;
    std::uint16_t scene = 0;
    std::uint32_t chest = 0, collect = 0;
    bool operator==(const Live&) const = default;
};
struct Warp {
    Cycle cycle;
    std::uint16_t entrance = 0;  // as the game stores it (scene, spawn, layer)
    std::uint16_t scene = 0;     // scene the sender entered (for messages and checks)
    std::uint16_t cutscene = 0;  // sender's cutscene index on arrival (0 none)
    WarpReason reason = WarpReason::Cutscene;
    bool operator==(const Warp&) const = default;
};
// The same enemy in both games: spawned in the same scene and room, same actor
// and parameters, same home position (rounded).
struct EnemyKey {
    std::uint16_t scene = 0, id = 0, params = 0;
    std::uint8_t room = 0;
    std::array<std::int16_t, 3> home{};
    bool operator==(const EnemyKey&) const = default;
};
struct Enemy {
    Cycle cycle;
    EnemyKey key;
    std::int8_t life = 0;  // the sender's health for it after the hit
    bool killed = false;   // its health reached 0
    bool operator==(const Enemy&) const = default;
};
using Event = std::variant<Keys, Live, Warp, Enemy>;

inline std::string Encode(const Event& event) {
    Detail::Writer w;
    const auto cycle = [&](const Cycle& c) { w.U32(c.day); w.U32(c.total_day); };
    if (const auto* k = std::get_if<Keys>(&event)) {
        w.U8(std::uint8_t(Kind::Keys)); cycle(k->cycle);
        w.U8(k->dungeon); w.U8(static_cast<std::uint8_t>(k->delta));
    } else if (const auto* l = std::get_if<Live>(&event)) {
        w.U8(std::uint8_t(Kind::Live)); cycle(l->cycle);
        w.U16(l->scene); w.U32(l->chest); w.U32(l->collect);
    } else if (const auto* p = std::get_if<Warp>(&event)) {
        w.U8(std::uint8_t(Kind::Warp)); cycle(p->cycle);
        w.U16(p->entrance); w.U16(p->scene); w.U16(p->cutscene); w.U8(std::uint8_t(p->reason));
    } else if (const auto* e = std::get_if<Enemy>(&event)) {
        w.U8(std::uint8_t(Kind::Enemy)); cycle(e->cycle);
        w.U16(e->key.scene); w.U16(e->key.id); w.U16(e->key.params); w.U8(e->key.room);
        for (auto v : e->key.home) w.U16(static_cast<std::uint16_t>(v));
        w.U8(static_cast<std::uint8_t>(e->life)); w.U8(e->killed ? 1 : 0);
    }
    return std::move(w.bytes);
}

inline std::optional<Event> Decode(std::string_view bytes) {
    Detail::Reader r{bytes};
    const auto kind = Kind(r.U8());
    Cycle c;
    c.day = r.U32(); c.total_day = r.U32();
    std::optional<Event> out;
    if (kind == Kind::Keys) {
        Keys k{c};
        k.dungeon = r.U8(); k.delta = static_cast<std::int8_t>(r.U8());
        if (k.dungeon < 4 && k.delta != 0) out = k;
    } else if (kind == Kind::Live) {
        Live l{c};
        l.scene = r.U16(); l.chest = r.U32(); l.collect = r.U32();
        if (l.scene < 120) out = l;
    } else if (kind == Kind::Warp) {
        Warp p{c};
        p.entrance = r.U16(); p.scene = r.U16(); p.cutscene = r.U16(); p.reason = WarpReason(r.U8());
        if (p.scene < 120 && p.reason >= WarpReason::Cutscene && p.reason <= WarpReason::Boss) out = p;
    } else if (kind == Kind::Enemy) {
        Enemy e{c};
        e.key.scene = r.U16(); e.key.id = r.U16(); e.key.params = r.U16(); e.key.room = r.U8();
        for (auto& v : e.key.home) v = static_cast<std::int16_t>(r.U16());
        e.life = static_cast<std::int8_t>(r.U8());
        const auto killed = r.U8();
        e.killed = killed == 1;
        if (e.key.scene < 120 && killed <= 1) out = e;
    }
    if (!r.ok || r.at != bytes.size()) return {};
    return out;
}
} // namespace MM3D::Coop::Events
