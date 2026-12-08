// Copyright 2026 Dekui co-op contributors
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
// M3 step 1: the partner is shown as an Elegy of Emptiness shell (actor 0x1F,
// the Link-shaped statue of the partner's form, drawn from gameplay_keep so it
// exists in every scene). It is spawned with the game's own SpawnActor from
// the emulator thread (see GuestCall in arm_dynarmic.cpp) and moved every game
// update to the partner's last received position and facing.
//
// Guest addresses/offsets (USA v1.1 + Restoration):
//   0x22074C SpawnActor(ActorLists*, GlobalContext*, Id, rx, ry, rz, param, Vec3 pos)
//            hard-float: r0-r3 = lists, gctx, id, rx; stack = ry, rz, param; s0-s2 = pos
//   GlobalContext+0x20B0 ActorLists
//   Actor+0x03 room (0xFF keeps the actor across room changes)
//   Actor+0x04 flags (bit0 targetable), +0x24 pos, +0x30 world rot, +0x64 velocity,
//   +0x70 xz speed, +0x74 y speed, +0xC0 shape rot, +0x140 update fn, +0x144 draw fn
//   Clearing update+draw is Actor_Kill: the game deletes the actor next update.
#include <bit>
#include <cmath>
#include <cstdint>
#include <optional>
#include "mm3d/coop/coop_probe.h"

namespace MM3D::Coop {

inline constexpr U32 SpawnActorPC = 0x22074c;
inline constexpr U32 ActorListsOffset = 0x20b0;
inline constexpr std::uint16_t ElegyStatueId = 0x1f;
inline constexpr U32 ActorFlags = 0x04, ActorVelocity = 0x64, ActorSpeedXZ = 0x70,
                     ActorSpeedY = 0x74, ActorShapeRot = 0xc0, ActorUpdate = 0x140,
                     ActorDraw = 0x144;
// ActorLists: per category {s32 count; Actor* first; ...} from +0x10, 12 bytes
// each (the Player list's first actor is GlobalContext+0x20DC); Actor+0x134 next.
inline constexpr U32 ActorListHeads = 0x20c0, ActorListStride = 0xc, ActorNext = 0x134, ActorCategories = 12;

// Elegy shell index is the Player form; Fierce Deity has no shell, show Human.
inline std::uint16_t ShellParam(std::uint8_t form) {
    return form >= 1 && form <= 4 ? form : 4;
}

struct SpawnRequest {
    U32 lists = 0, game = 0;
    std::uint16_t id = ElegyStatueId, param = 4;
    std::int16_t rx = 0, ry = 0, rz = 0;
    std::array<float, 3> pos{};
};

template <class M> void Set(M& m, U32 at, U32 value, unsigned bytes) {
    if (bytes == 4) { m.Write(at, value); return; }
    const U32 shift = (at & 3) * 8, mask = (bytes == 1 ? 0xffu : 0xffffu) << shift;
    if (auto word = m.Read(at & ~3u)) m.Write(at & ~3u, (*word & ~mask) | ((value << shift) & mask));
}

class Puppet {
public:
    // Once per game update. Returns a spawn request when the guest should call
    // SpawnActor now; the caller reports the result through Spawned().
    template <class M>
    std::optional<SpawnRequest> Update(M& m, const PlayerState& local,
                                       const std::optional<PlayerState>& remote) {
        const auto game = PlayContext(m);
        if (!game || !local.in_game) { Forget(); return {}; }
        // A scene change or new GlobalContext frees every actor, ours included.
        if (actor && (*game != owner || local.scene != scene || !Alive(m))) Forget();
        const bool want = remote && remote->in_game && remote->scene == local.scene;
        if (actor && (!want || ShellParam(remote->form) != param)) Kill(m);
        if (!want) return {};
        if (actor) { Move(m, *remote); return {}; }
        if (cooldown) { --cooldown; return {}; }
        SpawnRequest request;
        request.game = *game;
        request.lists = *game + ActorListsOffset;
        request.param = ShellParam(remote->form);
        request.ry = static_cast<std::int16_t>(remote->facing);
        request.pos = remote->pos;
        pending_scene = local.scene;
        return request;
    }

    template <class M> void Spawned(M& m, const SpawnRequest& request, U32 result) {
        if (!GuestPointer(result, 0x1f8) || (m.Read(result).value_or(0) & 0xffff) != ElegyStatueId) {
            cooldown = 90; // about three seconds before retrying
            ++failures;
            return;
        }
        actor = result;
        owner = request.game;
        scene = pending_scene;
        param = request.param;
        Set(m, actor + 3, 0xff, 1);                 // survive room changes
        header = m.Read(result).value_or(0);
        Set(m, actor + ActorFlags, m.Read(actor + ActorFlags).value_or(0) & ~1u, 4); // not targetable
        ++spawns;
    }

    template <class M> void Kill(M& m) {
        if (actor && Alive(m)) {
            m.Write(actor + ActorUpdate, 0);
            m.Write(actor + ActorDraw, 0);
            Set(m, actor + ActorFlags, m.Read(actor + ActorFlags).value_or(0) & ~1u, 4);
        }
        Forget();
    }

    void Forget() { actor = owner = 0; }
    U32 Actor() const { return actor; }
    unsigned Spawns() const { return spawns; }
    unsigned Failures() const { return failures; }

private:
    template <class M> bool Alive(M& m) const {
        return m.Read(actor) == header && m.Read(actor + ActorUpdate).value_or(0) != 0 && Linked(m);
    }

    // Still in the game's actor list of its category. The game can delete the
    // shell on its own; its freed memory keeps the old header, and writing the
    // position into it corrupted the heap (both games froze, the guest looping
    // on a null list node at 0x1262F4).
    template <class M> bool Linked(M& m) const {
        const auto category = (header >> 16) & 0xff;
        if (category >= ActorCategories) return false;
        U32 node = m.Read(owner + ActorListHeads + category * ActorListStride + 4).value_or(0);
        for (unsigned i = 0; i < 1024 && GuestPointer(node, 0x1f8); ++i) {
            if (node == actor) return true;
            node = m.Read(node + ActorNext).value_or(0);
        }
        return false;
    }

    template <class M> void Move(M& m, const PlayerState& remote) {
        for (unsigned i = 0; i < 3; ++i) {
            if (!std::isfinite(remote.pos[i])) return;
            m.Write(actor + ActorPos + i * 4, std::bit_cast<U32>(remote.pos[i]));
            m.Write(actor + ActorVelocity + i * 4, 0);
        }
        m.Write(actor + ActorSpeedXZ, 0);
        m.Write(actor + ActorSpeedY, 0);
        Set(m, actor + ActorRot + 2, remote.facing, 2);
        Set(m, actor + ActorShapeRot + 2, remote.facing, 2);
        Set(m, actor + 3, 0xff, 1);
    }

    U32 actor = 0, owner = 0, header = 0;
    std::uint16_t scene = 0xffff, pending_scene = 0xffff, param = 0;
    unsigned cooldown = 0, spawns = 0, failures = 0;
};

} // namespace MM3D::Coop
