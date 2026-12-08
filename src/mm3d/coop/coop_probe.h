// Copyright 2026 Dekui co-op contributors
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
// M1: read-only observation of the local player in guest memory (USA v1.1 +
// Restoration layout, same addresses as the rest of src/mm3d).
//
//   0x72F5C0              pointer to the game-state owner; +0x16C = current State*
//   State+0x13C (u16)     state type; 0x0402 = Play (GlobalContext)
//   GlobalContext+0x148   SceneId (u16)
//   GlobalContext+0xAAC   pause flags (u16; bit0 calc, bit1 draw)
//   GlobalContext+0x20DC  ActorLists.lists[Player].first  -> Player actor
//   Actor+0x00 (u16 id, u8 type, u8 room)   player is id 0, type 2
//   Actor+0x24 Vec3 pos (float x3), Actor+0x30 Vec3s rot (s16 x3), Actor+0xC2 shape yaw
//   Player+0x1FF (u8)     active form
//   CommonData 0x7751D8: +0x0C night, +0x10 extra time speed (s32), +0x14 day, +0x20 time (u16), +0x26 save form,
//                        +0x13C current health (0x775314)
#include <bit>
#include <cmath>
#include <cstdint>
#include <optional>
#include "mm3d/coop/coop_protocol.h"

namespace MM3D::Coop {
using U32 = std::uint32_t;
inline constexpr U32 StateOwner = 0x72f5c0, CurrentState = 0x16c, StateType = 0x13c;
inline constexpr U32 PlayStateType = 0x0402;
inline constexpr U32 SceneOffset = 0x148, PauseOffset = 0xaac, PlayerOffset = 0x20dc;
inline constexpr U32 ActorPos = 0x24, ActorRot = 0x30, ActorFacing = 0xc2, PlayerForm = 0x1ff;
inline constexpr U32 Common = 0x7751d8;
inline constexpr U32 Night = Common + 0x0c, TimeSpeed = Common + 0x10, Day = Common + 0x14, Time = Common + 0x20;
inline constexpr U32 SaveForm = Common + 0x26, Health = 0x775314;

inline bool GuestPointer(U32 p, U32 size = 4) {
    return p >= 0x100000 && p < 0x3ffff000 && !(p & 3) && p + size > p;
}

template <class M> std::optional<U32> Get(M& m, U32 at, unsigned bytes) {
    const auto word = m.Read(at & ~3u);
    if (!word) return {};
    const U32 value = *word >> ((at & 3) * 8);
    return bytes == 1 ? (value & 0xff) : bytes == 2 ? (value & 0xffff) : value;
}

// Pointer to the GlobalContext while the Play state is active.
template <class M> std::optional<U32> PlayContext(M& m) {
    const auto owner = m.Read(StateOwner);
    if (!owner || !GuestPointer(*owner)) return {};
    const auto game = m.Read(*owner + CurrentState);
    if (!game || !GuestPointer(*game, 0x11030)) return {};
    const auto type = Get(m, *game + StateType, 2);
    if (!type || *type != PlayStateType) return {};
    return *game;
}

template <class M> std::optional<U32> PlayerActor(M& m, U32 game) {
    const auto player = m.Read(game + PlayerOffset);
    if (!player || !GuestPointer(*player, 0x1f8)) return {};
    const auto head = m.Read(*player);
    if (!head || (*head & 0xffffff) != 0x020000) return {}; // id 0, type Player
    return *player;
}

// Always returns a snapshot; in_game tells whether the player fields are valid.
template <class M> PlayerState Probe(M& m) {
    PlayerState s;
    s.day = static_cast<std::uint8_t>(Get(m, Day, 4).value_or(0));
    s.night = Get(m, Night, 1).value_or(0) ? 1 : 0;
    s.time = static_cast<std::uint16_t>(Get(m, Time, 2).value_or(0));
    s.time_speed = static_cast<std::int8_t>(Get(m, TimeSpeed, 4).value_or(0));
    s.health = static_cast<std::uint16_t>(Get(m, Health, 2).value_or(0));
    s.form = static_cast<std::uint8_t>(Get(m, SaveForm, 1).value_or(0xff));
    const auto game = PlayContext(m);
    if (!game) return s;
    s.scene = static_cast<std::uint16_t>(Get(m, *game + SceneOffset, 2).value_or(0xffff));
    s.paused = static_cast<std::uint8_t>(Get(m, *game + PauseOffset, 2).value_or(0) & 3);
    const auto player = PlayerActor(m, *game);
    if (!player) return s;
    for (unsigned i = 0; i < 3; ++i) {
        const float v = std::bit_cast<float>(m.Read(*player + ActorPos + i * 4).value_or(0));
        if (!std::isfinite(v)) return s;
        s.pos[i] = v;
        s.rot[i] = static_cast<std::int16_t>(Get(m, *player + ActorRot + i * 2, 2).value_or(0));
    }
    s.room = static_cast<std::uint8_t>(Get(m, *player + 3, 1).value_or(0xff));
    s.facing = static_cast<std::uint16_t>(Get(m, *player + ActorFacing, 2).value_or(0));
    s.form = static_cast<std::uint8_t>(Get(m, *player + PlayerForm, 1).value_or(s.form));
    s.in_game = 1;
    return s;
}

} // namespace MM3D::Coop
