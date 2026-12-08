// Copyright 2026 Dekui co-op contributors
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
// Local player 2 (mm3d/local_player2.h): spawns and keeps the second Player
// actor in player 1's game. Experimental; every step is logged.
#include <cmath>
#include <cstdlib>
#include <cstdint>
#include <optional>
#include <bit>
#include <fmt/format.h>
#include "common/logging/log.h"
#include "mm3d/coop/coop_probe.h"
#include "mm3d/coop/coop_puppet.h"
#include "mm3d/coop/coop_clone.h"
#include "mm3d/coop/coop_lockstep.h"
#include "mm3d/link_pose_capture.h"
#include "mm3d/local_player2.h"
#include <array>
#include <string>

namespace MM3D::Coop {
class SecondPlayer {
public:
    static constexpr U32 PlayerCategory = 2, ActorPrev = 0x130;
    // Actor_Init (0x191214) reads the actor's object slot (actor+0x1E, "ldrsb r1, [r4, #30]")
    // before calling its init. A spawned Player gets the shared slot 0, which holds only the
    // human model: in Deku, Goron or Zora form its init waits forever for its model. While
    // our SpawnActor call runs, the second Player takes Link's slot instead (arm_dynarmic.cpp).
    static constexpr U32 InitSlotPC = 0x191340, InitSlotWord = 0xe1d411de, InitSlotSVC = 0xfffa30, ObjectSlot = 0x1e;
    static constexpr unsigned SettleUpdates = 90; // 3 s in a scene first
    static constexpr float Beside = 50.f;           // spawned this far to Link's side
    static constexpr float LeashDistance = 500.f, LeashHeight = 400.f; // brought back beyond this

    template <class M> std::optional<SpawnRequest> Update(M& m, const PlayerState& local) {
        const bool on = LocalPlayer2::enabled.load();
        const auto game = local.in_game ? PlayContext(m) : std::nullopt;
        if (!game || *game != owner || local.scene != scene) {
            if (actor) LOG_INFO(Core_ARM11, "Local player 2: scene left, second Link gone with it");
            Forget();
            owner = game.value_or(0);
            scene = local.scene;
            settled = 0;
            failures = 0;
        }
        if (!game) {
            if (on) LocalPlayer2::SetStatus("P2: waiting for a scene");
            return {};
        }
        if (settled < SettleUpdates) ++settled;
        ++ticks;
        if (actor && !Alive(m)) {
            LOG_INFO(Core_ARM11, "Local player 2: second Link {:08X} no longer in the actor list (header {:08X}, update {:08X})",
                     actor, m.Read(actor).value_or(0), m.Read(actor + ActorUpdate).value_or(0));
            LocalPlayer2::SetStatus("P2: the game removed the second Link, trying again");
            ++failures;
            cooldown = 150;
            last_result = actor;
            Forget();
        }
        if (actor && !on) {
            Kill(m);
            return {};
        }
        if (actor) {
            KeepBehind(m);
            // Only the current form's model is loaded: follow Link's form.
            const auto form1 = Get(m, first + 0x1ff, 1), form2 = Get(m, actor + 0x1ff, 1);
            mismatch = form1 && form2 && *form1 != *form2 ? mismatch + 1 : 0;
            if (mismatch > 45) {
                LOG_INFO(Core_ARM11, "Local player 2: Link is now form {}, second Link form {}: respawning it", *form1, *form2);
                Kill(m);
                LocalPlayer2::SetStatus("P2: changing form with you");
                cooldown = 15;
                mismatch = 0;
                return {};
            }
            Leash(m, local);
            // Pulled back for local play only (online lockstep: no pull-back, the same on both PCs).
            PullNormalCamera(m, Lockstep::Network().Wanted() ? 0.f : LocalPlayer2::Zoom::Extra(LocalPlayer2::apart.load()));
            Report(m, local);
            return {};
        }
        if (!on) return {};
        if (failures >= 3) {
            LocalPlayer2::SetStatus(fmt::format("P2: spawning failed 3 times (last result {:08X})", last_result));
            return {};
        }
        if (local.paused || settled < SettleUpdates) {
            LocalPlayer2::SetStatus(local.paused ? "P2: game paused" : "P2: arriving, spawning in a moment");
            return {};
        }
        if (Get(m, *game + 0xc529, 1).value_or(1) != 0) {
            LocalPlayer2::SetStatus("P2: scene changing");
            return {};
        }
        if (cooldown) { --cooldown; return {}; }
        const auto player = PlayerActor(m, *game);
        if (!player) {
            LocalPlayer2::SetStatus("P2: player 1 not found");
            return {};
        }
        SpawnRequest r;
        r.game = *game;
        r.lists = *game + ActorListsOffset;
        r.id = 0;
        r.param = static_cast<std::uint16_t>(Get(m, *player + 0x1c, 2).value_or(0xffff));
        r.ry = static_cast<std::int16_t>(local.facing);
        const float angle = local.facing * 3.14159265f / 32768.f;
        r.pos = {local.pos[0] + std::cos(angle) * Beside, local.pos[1], local.pos[2] - std::sin(angle) * Beside};
        first = *player;
        LOG_INFO(Core_ARM11, "Local player 2: spawning a second Player (params {:04X}) at {:.0f} {:.0f} {:.0f}, Link is {:08X}",
                 r.param, r.pos[0], r.pos[1], r.pos[2], first);
        return r;
    }

    template <class M> void Spawned(M& m, const SpawnRequest& r, U32 result) {
        const auto header = GuestPointer(result, 0x1f8) ? m.Read(result) : std::nullopt;
        if (!header || (*header & 0xffffff) != 0x020000) {
            ++failures;
            cooldown = 150;
            last_result = result;
            LOG_INFO(Core_ARM11, "Local player 2: SpawnActor returned {:08X} (header {:08X}), attempt {} of 3", result,
                     header.value_or(0), failures);
            return;
        }
        actor = result;
        this->header = *header;
        const U32 head_at = r.game + ActorListHeads + PlayerCategory * ActorListStride + 4;
        LOG_INFO(Core_ARM11, "Local player 2: second Player {:08X} spawned; list head {:08X}, next {:08X}, update {:08X}",
                 actor, m.Read(head_at).value_or(0), m.Read(actor + ActorNext).value_or(0),
                 m.Read(actor + ActorUpdate).value_or(0));
        KeepBehind(m);
    }

    template <class M> void Kill(M& m) {
        if (actor && Alive(m)) {
            m.Write(actor + ActorUpdate, 0);
            m.Write(actor + ActorDraw, 0);
            LOG_INFO(Core_ARM11, "Local player 2: turned off, second Link {:08X} removed", actor);
        }
        LocalPlayer2::SetStatus("P2: off");
        Forget();
    }

    void Forget() {
        actor = 0;
        LocalPlayer2::apart = 0;
    }

    // The second Link as the renderer's animated clone (its own game drawing
    // shows nothing): player 1's pose this frame, moved to the second Link's
    // place and turned to its facing. Its draw is turned off (stray parts).
    template <class M> void HideNative(M& m, const PlayerState& local) {
        static const bool native = [] { const char* v = std::getenv("DEKUI_P2_NATIVE_DRAW"); return v && *v == '1'; }();
        if (native || !actor || !local.in_game || !m.Read(actor + ActorDraw).value_or(0)) return;
        m.Write(actor + ActorDraw, 0);
        LOG_INFO(Core_ARM11, "Local player 2: second Link {:08X} drawn as a clone of Link's model (game update)", actor);
    }

    template <class M>
    std::optional<CoopClone::WorldPose> Clone(M& m, const PlayerState& local, const CoopClone::WorldPose& pose) {
        if (!actor || !local.in_game) return {};
        const auto f = [&](U32 at) { return std::bit_cast<float>(m.Read(actor + at).value_or(0)); };
        const std::array<float, 3> to{f(0x24), f(0x28), f(0x2c)};
        const auto facing = static_cast<std::int16_t>(Get(m, actor + ActorFacing, 2).value_or(0));
        if (!std::isfinite(to[0] + to[1] + to[2])) return {};
        static const bool native = [] { const char* v = std::getenv("DEKUI_P2_NATIVE_DRAW"); return v && *v == '1'; }();
        if (!native && m.Read(actor + ActorDraw).value_or(0)) {
            m.Write(actor + ActorDraw, 0);
            LOG_INFO(Core_ARM11, "Local player 2: second Link {:08X} drawn as a clone of Link's model", actor);
        }
        return Move(pose, local.pos, static_cast<std::int16_t>(local.facing), to, facing);
    }

    // pose (world bones at from / from_yaw) placed at to / to_yaw.
    static CoopClone::WorldPose Move(const CoopClone::WorldPose& pose, const std::array<float, 3>& from,
                                     std::int16_t from_yaw, const std::array<float, 3>& to, std::int16_t to_yaw) {
        const float d = static_cast<std::int16_t>(to_yaw - from_yaw) * 3.14159265f / 32768.f;
        const float c = std::cos(d), s = std::sin(d);
        // x' = x c + z s ; z' = -x s + z c (yaw 0 faces +z)
        const std::array<std::array<float, 3>, 3> r{{{c, 0, s}, {0, 1, 0}, {-s, 0, c}}};
        CoopClone::WorldPose out{pose.frame, {}};
        out.bones.reserve(pose.bones.size());
        for (const auto& b : pose.bones) {
            CoopClone::Matrix12 o{};
            for (unsigned row = 0; row < 3; ++row) {
                for (unsigned col = 0; col < 3; ++col)
                    o[row * 4 + col] = r[row][0] * b[col] + r[row][1] * b[4 + col] + r[row][2] * b[8 + col];
                const float px = b[3] - from[0], py = b[7] - from[1], pz = b[11] - from[2];
                o[row * 4 + 3] = r[row][0] * px + r[row][1] * py + r[row][2] * pz + to[row];
            }
            out.bones.push_back(o);
        }
        return out;
    }

    // On screen and, every 5 s, in the log: where the second Link is and
    // whether the game updates and draws it.
    template <class M> void Report(M& m, const PlayerState& local) {
        const auto f = [&](U32 at) { return std::bit_cast<float>(m.Read(actor + at).value_or(0)); };
        const float x = f(0x24), y = f(0x28), z = f(0x2c);
        const U32 update = m.Read(actor + ActorUpdate).value_or(0), draw = m.Read(actor + ActorDraw).value_or(0);
        const U32 flags = m.Read(actor + 0x04).value_or(0);
        const float dx = x - local.pos[0], dy = y - local.pos[1], dz = z - local.pos[2];
        const float distance = std::isfinite(dx + dy + dz) ? std::sqrt(dx * dx + dy * dy + dz * dz) : -1.f;
        LocalPlayer2::apart = std::sqrt(dx * dx + dz * dz);
        LinkPoseCapture::track_drawn = true;
        if (ticks % 30 == 0) {
            // How often each Link's skeleton instance (Player+0x368 -> +0x90) was drawn lately.
            p1_skeleton = SkeletonOf(m, first);
            p2_skeleton = SkeletonOf(m, actor);
            p1_draws = p2_draws = 0;
            for (auto& slot : LinkPoseCapture::drawn) {
                const U32 instance = slot.exchange(0);
                if (instance && instance == p1_skeleton) ++p1_draws;
                if (instance && instance == p2_skeleton) ++p2_draws;
            }
        }        const auto bones = [&](U32 instance) -> U32 {
            const U32 wrapper = m.Read(instance + 0xc).value_or(0);
            const U32 data = GuestPointer(wrapper) ? m.Read(wrapper).value_or(0) : 0;
            return GuestPointer(data, 16) ? m.Read(data + 8).value_or(0) : 0;
        };
        const U32 form1 = Get(m, first + 0x1ff, 1).value_or(0xff), form2 = Get(m, actor + 0x1ff, 1).value_or(0xff);
        LocalPlayer2::SetStatus(fmt::format(
            "P2: spawned, {} from you, camera +{}, {}{} | form {} (you {})", static_cast<int>(distance),
            static_cast<int>(LocalPlayer2::zoom_extra.load()),
            draw ? "game draw" : (CoopClone::Showing() ? "clone shown" : "clone NOT shown (be human once)"),
            update ? "" : ", not updated", form2, form1));
        if (ticks % 150 == 0)
            LOG_INFO(Core_ARM11, "Local player 2: {:08X} at {:.0f} {:.0f} {:.0f} (Link {:.0f} {:.0f} {:.0f}), update {:08X} draw {:08X} flags {:08X} header {:08X} scale {:.4f}",
                     actor, x, y, z, local.pos[0], local.pos[1], local.pos[2], update, draw, flags,
                     m.Read(actor).value_or(0), f(0x58));
        if (ticks % 150 == 0 && std::getenv("DEKUI_P2_DUMP")) {
            for (U32 who : {first, actor}) {
                const U32 block = m.Read(who + 0x368).value_or(0);
                std::string line;
                for (U32 o = 0; o < 0x200 && GuestPointer(block, 0x200); o += 4) {
                    const U32 v = m.Read(block + o).value_or(0);
                    if (GuestPointer(v, 0x28) && bones(v)) line += fmt::format(" +{:X}={:08X}/{}", o, v, bones(v));
                }
                LOG_INFO(Core_ARM11, "Local player 2: model block of {:08X} ({:08X}):{}", who, block, line);
            }
        }
        if (ticks % 150 == 0)
            LOG_INFO(Core_ARM11, "Local player 2: forms P2 {} Link {}, skeleton P2 {:08X} ({} bones, {} draws) Link {:08X} ({} bones, {} draws)",
                     form2, form1, p2_skeleton, bones(p2_skeleton), p2_draws, p1_skeleton, bones(p1_skeleton), p1_draws);
    }
    U32 Actor() const { return actor; }

private:
    // The game's NORMAL camera (before the stick turns it into the free camera)
    // keeps its distance between two values copied from its setting into the
    // camera; both are raised while the Links are apart, and put back after.
    template <class M> void PullNormalCamera(M& m, float extra) {
        const U32 cam = owner + 0x408;
        const auto mode = m.Read(cam + 0x158), state = m.Read(cam + 0x154);
        const bool normal = mode && (*mode & 0xffff) == 0 && state && m.Read(cam + 0xa4) == std::optional<U32>(first);
        const auto restore = [&] {
            if (!pull.active) return;
            if (pull.camera == cam && m.Read(cam + 0x158) && normal) {
                m.Write(cam + pull.max_offset, std::bit_cast<U32>(pull.max));
                if (pull.min_offset) m.Write(cam + pull.min_offset, std::bit_cast<U32>(pull.min));
            }
            pull.active = false;
        };
        if (!normal || extra <= 0.f) {
            restore();
            if (!normal) pull.found = false;
            return;
        }
        const U32 setting = *state >> 16;
        if (!pull.found || pull.camera != cam || pull.setting != setting) {
            restore();
            pull = {};
            const auto value = [&](U32 index) -> std::optional<float> {
                if (!setting || setting >= 0x5b) return {};
                const U32 modes = m.Read(0x667894 + setting * 12 + 8).value_or(0);
                if (!GuestPointer(modes, 8)) return {};
                const U32 info = m.Read(modes).value_or(0), params = m.Read(modes + 4).value_or(0);
                if ((info != 0xa0002 && info != 0xa0018) || !GuestPointer(params, 0x28)) return {};
                const U32 v = m.Read(params + index * 4).value_or(0);
                if ((v >> 16) != index) return {};
                return static_cast<float>(v & 0xffff);
            };
            const U32 form = Get(m, first + 0x1ff, 1).value_or(0xff);
            const U32 flags3 = m.Read(first + 0x11db8).value_or(0);
            const float height = form == 1 ? ((flags3 & 0x1000) ? 34.f : 80.f) : form == 2 ? 74.f : form == 3 ? 36.f : form == 4 ? 44.f : 0.f;
            const auto low = value(1), high = value(2);
            if (!height || !low || !high) return;
            const float scale = height * .01f * (.8f - (68.f / height) * -.2f);
            const float want_max = *high * scale, want_min = *low * scale;
            for (U32 o = 0; o < 0x198; o += 4) {
                const float v = std::bit_cast<float>(m.Read(cam + o).value_or(0));
                if (!pull.max_offset && std::abs(v - want_max) < .05f) pull.max_offset = o;
                else if (!pull.min_offset && std::abs(v - want_min) < .05f) pull.min_offset = o;
            }
            if (!pull.max_offset) return;
            pull.found = true;
            pull.camera = cam;
            pull.setting = setting;
            pull.max = want_max;
            pull.min = want_min;
            LOG_INFO(Core_ARM11, "Local player 2: normal camera distance {:.0f}-{:.0f} at camera+{:X}/+{:X} (setting {})",
                     want_min, want_max, pull.min_offset, pull.max_offset, setting);
        }
        pull.active = true;
        m.Write(cam + pull.max_offset, std::bit_cast<U32>(pull.max + extra));
        if (pull.min_offset) m.Write(cam + pull.min_offset, std::bit_cast<U32>(pull.min + extra * .8f));
        LocalPlayer2::zoom_extra = extra;
    }

    // Too far from Link (lost, fallen, other room): put back at Link's side.
    template <class M> void Leash(M& m, const PlayerState& local) {
        const auto f = [&](U32 at) { return std::bit_cast<float>(m.Read(actor + at).value_or(0)); };
        const float dx = f(0x24) - local.pos[0], dy = f(0x28) - local.pos[1], dz = f(0x2c) - local.pos[2];
        const bool lost = !std::isfinite(dx + dy + dz);
        if (!lost && dx * dx + dz * dz < LeashDistance * LeashDistance && std::abs(dy) < LeashHeight) {
            far = 0;
            return;
        }
        if (++far < 30 && !lost) return; // a second away first (jumps, short falls)
        far = 0;
        Bring(m, local);
        LOG_INFO(Core_ARM11, "Local player 2: second Link too far ({:.0f} {:.0f} {:.0f}), brought back next to Link", dx, dy, dz);
    }
public:
    // Put at Link's side now (leash, back from down).
    template <class M> void Bring(M& m, const PlayerState& local) {
        if (!actor) return;
        const float angle = local.facing * 3.14159265f / 32768.f;
        const std::array<float, 3> to{local.pos[0] + std::cos(angle) * Beside, local.pos[1],
                                      local.pos[2] - std::sin(angle) * Beside};
        for (unsigned i = 0; i < 3; ++i) m.Write(actor + 0x24 + i * 4, std::bit_cast<U32>(to[i]));
        for (unsigned i = 0; i < 3; ++i) m.Write(actor + ActorVelocity + i * 4, 0);
    }

private:

    template <class M> static U32 SkeletonOf(M& m, U32 player) {
        const U32 block = player ? m.Read(player + 0x368).value_or(0) : 0;
        const U32 instance = GuestPointer(block, 0x100) ? m.Read(block + 0x90).value_or(0) : 0;
        return GuestPointer(instance, 0x28) ? instance : 0;
    }
    // The skeleton instance is inside the Player, pointed to by it, or points back to it.
    template <class M> static bool Owns(M& m, U32 player, U32 instance) {
        if (!player) return false;
        if (instance >= player && instance - player < 0x14000) return true;
        for (U32 offset = 0; offset < 0x14000; offset += 4)
            if (m.Read(player + offset) == std::optional<U32>(instance)) return true;
        for (U32 offset = 0; offset < 0x400; offset += 4)
            if (m.Read(instance + offset) == std::optional<U32>(player)) return true;
        return false;
    }
    template <class M> bool Alive(M& m) const {
        if (m.Read(actor) != std::optional<U32>(header) || m.Read(actor + ActorUpdate).value_or(0) == 0) return false;
        U32 node = m.Read(owner + ActorListHeads + PlayerCategory * ActorListStride + 4).value_or(0);
        for (unsigned i = 0; i < 64 && GuestPointer(node, 0x1f8); ++i) {
            if (node == actor) return true;
            node = m.Read(node + ActorNext).value_or(0);
        }
        return false;
    }

    // Player 1 must stay first in the Player list ("the player" for the game).
    template <class M> void KeepBehind(M& m) {
        const U32 head_at = owner + ActorListHeads + PlayerCategory * ActorListStride + 4;
        if (m.Read(head_at).value_or(0) != actor) return;
        const U32 next = m.Read(actor + ActorNext).value_or(0);
        if (!GuestPointer(next, 0x1f8)) {
            LOG_INFO(Core_ARM11, "Local player 2: second Link is alone in the Player list, removing it");
            Kill(m);
            return;
        }
        U32 tail = next;
        for (unsigned i = 0; i < 64; ++i) {
            const U32 after = m.Read(tail + ActorNext).value_or(0);
            if (!GuestPointer(after, 0x1f8)) break;
            tail = after;
        }
        m.Write(head_at, next);
        m.Write(next + ActorPrev, 0);
        m.Write(tail + ActorNext, actor);
        m.Write(actor + ActorPrev, tail);
        m.Write(actor + ActorNext, 0);
        LOG_INFO(Core_ARM11, "Local player 2: moved behind Link {:08X} in the Player list", next);
    }

    U32 actor = 0, header = 0, owner = 0, first = 0;
    std::uint16_t scene = 0xffff;
    unsigned settled = 0, cooldown = 0, failures = 0, ticks = 0, mismatch = 0, far = 0;
    U32 last_result = 0, p1_skeleton = 0, p2_skeleton = 0;
    unsigned p1_draws = 0, p2_draws = 0;
    struct Pull {
        U32 camera = 0, setting = 0, max_offset = 0, min_offset = 0;
        float max = 0, min = 0;
        bool found = false, active = false;
    } pull;
};
} // namespace MM3D::Coop
