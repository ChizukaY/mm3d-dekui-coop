// Copyright 2026 Dekui co-op contributors
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
// Shared enemies (sync_enemies, F1 > Co-op), stage 1 and 2: kills and damage.
//
// Both games load the same scenes from the same save, so an enemy is named by
// what spawned it: scene, room, actor id, parameters and home position
// (Events::EnemyKey). Every game update the enemies (actor category 5) and
// bosses (9) of the actor lists are read: when one's health (Actor+0xBB,
// Restoration "life") drops, the partner is told its new health, and that it
// was killed when it reached 0.
//
// The partner, in the same scene and cycle, lowers its matching actor's health
// to that value (never raises it). A killed enemy is removed the way the game
// removes actors (update and draw cleared, not targetable): no second drop and
// the room counts it gone (doors of cleared rooms open). A boss is never
// removed, only its health lowered: its death, cutscene and reward stay the
// game's own (a boss at 0 falls at the next hit).
//
// Actors are only touched while found in the live actor lists this update,
// not during a scene change, a pause or a scene's first seconds.
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <unordered_map>
#include <vector>
#include <bit>
#include <string>
#include <fmt/format.h>
#include "common/logging/log.h"
#include "mm3d/coop/coop.h"
#include "mm3d/coop/coop_events.h"
#include "mm3d/coop/coop_probe.h"
#include "mm3d/coop/coop_progress.h"
#include "mm3d/coop/coop_puppet.h"

namespace MM3D::Coop {
namespace EnemyRules {
inline constexpr U32 EnemyCategory = 5, BossCategory = 9;
inline constexpr U32 ActorRoom = 0x03, ActorHome = 0x08, ActorParams = 0x1c, ActorLife = 0xbb;
inline constexpr U32 TransitionTrigger = 0xc529;
inline constexpr unsigned MaxActors = 256;

inline std::int16_t Round(float v) {
    if (!std::isfinite(v) || v > 32767.f || v < -32768.f) return 0;
    return static_cast<std::int16_t>(std::lround(v));
}

// What the partner does with a matching actor: its new health, and whether to
// remove it.
struct Apply {
    std::optional<std::int8_t> life;
    bool remove = false;
};
inline Apply Decide(std::int8_t mine, const Events::Enemy& e, bool boss) {
    Apply a;
    if (mine <= 0) return a; // already dead or not a health-counting actor here
    const std::int8_t target = e.life < 0 ? 0 : e.life;
    if (target < mine) a.life = target;
    a.remove = e.killed && !boss;
    return a;
}
} // namespace EnemyRules

class EnemySync {
public:
    static constexpr unsigned SettleUpdates = 60; // ~2 s in a scene before touching anything
    static constexpr unsigned KeepKills = 900;    // a kill waits 30 s for its room to load

    struct Seen {
        Events::EnemyKey key;
        U32 header = 0;
        std::int8_t life = 0;
        bool boss = false;
    };

    template <class M> void Tick(M& m, const PlayerState& local, std::vector<Events::Enemy> incoming) {
        ++ticks;
        if (!SyncEnemies() || !local.in_game) {
            Reset();
            return;
        }
        const auto game = PlayContext(m);
        if (!game || *game != owner || local.scene != scene) {
            Reset();
            owner = game.value_or(0);
            scene = local.scene;
        }
        if (!game) return;
        if (settled < SettleUpdates) ++settled;
        const auto day = Get(m, Progress::SaveBase + Progress::Day, 4).value_or(0);
        const auto total = Get(m, Progress::SaveBase + Progress::TotalDay, 4).value_or(0);
        const Events::Cycle cycle{day, total};
        for (auto& e : incoming)
            if (e.key.scene == scene && e.cycle == cycle) pending.push_back({e, ticks});
        std::erase_if(pending, [&](const auto& p) { return ticks - p.second > KeepKills; });
        // Not while the game is changing scene, paused or just arrived.
        if (local.paused || settled < SettleUpdates ||
            Get(m, *game + EnemyRules::TransitionTrigger, 1).value_or(1) != 0)
            return;

        std::unordered_map<U32, Seen> now;
        for (U32 category : {EnemyRules::EnemyCategory, EnemyRules::BossCategory}) {
            U32 node = m.Read(*game + ActorListHeads + category * ActorListStride + 4).value_or(0);
            for (unsigned i = 0; i < EnemyRules::MaxActors && GuestPointer(node, 0x1f8); ++i) {
                if (auto s = Read(m, node, category == EnemyRules::BossCategory)) now[node] = *s;
                node = m.Read(node + ActorNext).value_or(0);
            }
        }
        // Hurt or killed here: tell the partner.
        for (const auto& [actor, s] : now) {
            const auto it = seen.find(actor);
            if (it == seen.end() || it->second.header != s.header || !(it->second.key == s.key)) continue;
            const auto before = it->second.life;
            if (s.life >= before || before <= 0) continue;
            if (applied.count(actor) && applied[actor] == s.life) continue; // our own write
            Events::Enemy e{cycle, s.key, s.life, s.life <= 0};
            SendEvent(e);
            LOG_INFO(Core_ARM11, "Co-op enemies: {} {:04X} (params {:04X}, room {}) {} here, health {} -> {}",
                     s.boss ? "boss" : "enemy", s.key.id, s.key.params, s.key.room,
                     e.killed ? "killed" : "hurt", before, s.life);
        }
        // The partner's hits and kills.
        for (auto p = pending.begin(); p != pending.end();) {
            bool done = false, matched = false;
            for (const auto& [actor, s] : now) {
                if (!(s.key == p->first.key)) continue;
                matched = true;
                const auto a = EnemyRules::Decide(s.life, p->first, s.boss);
                if (a.life) {
                    Set(m, actor + EnemyRules::ActorLife, static_cast<std::uint8_t>(*a.life), 1);
                    applied[actor] = *a.life;
                    now[actor].life = *a.life;
                }
                if (a.remove) {
                    m.Write(actor + ActorUpdate, 0);
                    m.Write(actor + ActorDraw, 0);
                    Set(m, actor + ActorFlags, m.Read(actor + ActorFlags).value_or(0) & ~1u, 4);
                }
                if (a.life || a.remove)
                    LOG_INFO(Core_ARM11, "Co-op enemies: {} {:04X} (params {:04X}, room {}) {} by the partner{}",
                             s.boss ? "boss" : "enemy", s.key.id, s.key.params, s.key.room,
                             a.remove ? "killed" : "hurt",
                             a.life ? fmt::format(", health {}", *a.life) : std::string{});
                done = true;
                break;
            }
            // Not loaded here (another room): a kill waits a while, a hit is dropped.
            if (done || (!matched && !p->first.killed)) p = pending.erase(p);
            else ++p;
        }
        seen = std::move(now);
        std::erase_if(applied, [&](const auto& a) { return !seen.count(a.first); });
    }

    template <class M> std::optional<Seen> Read(M& m, U32 actor, bool boss) const {
        const auto header = m.Read(actor);
        const auto params = Get(m, actor + EnemyRules::ActorParams, 2);
        const auto life = Get(m, actor + EnemyRules::ActorLife, 1);
        if (!header || !params || !life || m.Read(actor + ActorUpdate).value_or(0) == 0) return {};
        Seen s;
        s.header = *header;
        s.boss = boss;
        s.life = static_cast<std::int8_t>(*life);
        s.key.scene = scene;
        s.key.id = static_cast<std::uint16_t>(*header & 0xffff);
        s.key.room = static_cast<std::uint8_t>(*header >> 24);
        s.key.params = static_cast<std::uint16_t>(*params);
        for (unsigned i = 0; i < 3; ++i)
            s.key.home[i] = EnemyRules::Round(std::bit_cast<float>(m.Read(actor + EnemyRules::ActorHome + i * 4).value_or(0)));
        return s;
    }

    void Reset() {
        seen.clear();
        applied.clear();
        pending.clear();
        settled = 0;
    }

private:
    unsigned ticks = 0, settled = 0;
    U32 owner = 0;
    std::uint16_t scene = 0xffff;
    std::unordered_map<U32, Seen> seen;
    std::unordered_map<U32, std::int8_t> applied;
    std::vector<std::pair<Events::Enemy, unsigned>> pending;
};
} // namespace MM3D::Coop
