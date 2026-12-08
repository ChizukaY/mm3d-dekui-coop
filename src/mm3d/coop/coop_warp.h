// Copyright 2026 Dekui co-op contributors
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
// "Come here": when a player enters a temple, a boss lair, or arrives in a
// scene with a story cutscene, the partner is taken to the same entrance
// after a 3 second notice (follow_partner, F1 > Co-op).
//
// The warp uses the game's own scene transition (Restoration's GlobalContext,
// N64 MM PlayState order): next_entrance (u16) at +0xC52E, transition trigger
// (s8) at +0xC529 (N64 transitionTrigger, 0 off, 20 start; Restoration reads
// it as "nothing pending"), transition type (u8) at +0xC533 (2 fade to black).
// The arrival entrance is CommonData sub1.entrance (0x7751D4 + 0x3518), the
// cutscene index SaveData+0x18 (0xFFF0-0xFFFF: a scene's entrance cutscene).
// The game's arrival values are logged ("Co-op warp: arrived ...").
//
// Only the player who arrived sends a warp; an arrival caused by a warp sends
// nothing, a player already in that scene ignores it, and warps have a
// cooldown, so the two games never bounce each other around.
#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>
#include <fmt/format.h>
#include "common/logging/log.h"
#include "mm3d/coop/coop.h"
#include "mm3d/coop/coop_events.h"
#include "mm3d/coop/coop_probe.h"
#include "mm3d/coop/coop_progress.h"

namespace MM3D::Coop {
namespace WarpRules {
using U32 = std::uint32_t;
inline constexpr U32 NextEntrance = 0xc52e, TransitionTrigger = 0xc529, TransitionType = 0xc533;
inline constexpr std::uint8_t TriggerStart = 20, FadeBlack = 2;
inline constexpr U32 Entrance = 0x7751d4 + 0x3518;     // CommonData sub1.entrance
inline constexpr U32 CutsceneIndex = Progress::SaveBase + 0x18;
inline constexpr U32 PlayerFlags1 = 0x11db0;
// Player flags1: dead 0x80, frozen by a cutscene 0x20000000, world frozen (talking, item) 0x10000000.
inline constexpr U32 BusyFlags = 0x80u | 0x10000000u | 0x20000000u;

inline constexpr std::array<std::uint16_t, 5> TempleScenes{0x1b, 0x21, 0x49, 0x16, 0x18};
inline constexpr std::array<std::uint16_t, 6> BossScenes{0x1f, 0x44, 0x5f, 0x36, 0x56, 0x0b};
inline bool In(auto list, std::uint16_t scene) { return std::find(list.begin(), list.end(), scene) != list.end(); }

inline std::string SceneName(std::uint16_t scene) {
    switch (scene) {
    case 0x1b: return "Woodfall Temple";
    case 0x21: return "Snowhead Temple";
    case 0x49: return "Great Bay Temple";
    case 0x16: case 0x18: return "Stone Tower Temple";
    case 0x1f: return "Odolwa";
    case 0x44: return "Goht";
    case 0x5f: return "Gyorg";
    case 0x36: return "Twinmold";
    case 0x56: return "Igos du Ikana";
    case 0x0b: return "Majora";
    default: return fmt::format("scene {:02X}", scene);
    }
}

// Why an arrival calls the partner, if it does.
inline std::optional<Events::WarpReason> Reason(std::uint16_t from, std::uint16_t to, std::uint16_t cutscene) {
    if (In(BossScenes, to) && !In(BossScenes, from)) return Events::WarpReason::Boss;
    if (In(TempleScenes, to) && !In(TempleScenes, from)) return Events::WarpReason::Temple;
    if (cutscene >= 0xfff0) return Events::WarpReason::Cutscene;
    return {};
}

inline std::string Describe(const Events::Warp& w) {
    switch (w.reason) {
    case Events::WarpReason::Boss: return "the fight with " + SceneName(w.scene);
    case Events::WarpReason::Temple: return SceneName(w.scene);
    default: return "a cutscene";
    }
}

// Can the warp happen now? Empty when yes, else why not (for the log).
struct Moment {
    bool follow = true, in_game = false, paused = false, transition = false, busy = false, dead = false;
    std::uint16_t scene = 0xffff;
};
inline std::optional<std::string> Blocked(const Moment& m, const Events::Warp& w) {
    if (!m.follow) return "following is off";
    if (!m.in_game) return "not in game";
    if (m.scene == w.scene) return "already there";
    if (m.dead) return "no health";
    if (m.paused) return "paused";
    if (m.transition) return "already changing scene";
    if (m.busy) return "in a cutscene or talking";
    return {};
}
} // namespace WarpRules

class WarpSync {
public:
    static constexpr unsigned NoticeUpdates = 90;    // 3 s at 30 updates a second
    static constexpr unsigned GiveUpUpdates = 600;   // a warp waits 20 s for a safe moment
    static constexpr unsigned CooldownUpdates = 600; // 20 s between warps

    template <class M> void Tick(M& m, const PlayerState& local, std::vector<Events::Warp> incoming) {
        ++ticks;
        if (!Active()) {
            pending.reset();
            return;
        }
        for (auto& w : incoming) Receive(local, w);
        if (local.in_game && local.scene != scene) Arrive(m, local);
        if (!local.in_game) return;
        Latch(m);
        if (pending && ticks >= due) Attempt(m, local);
    }

private:
    template <class M> static void WriteByte(M& m, std::uint32_t at, std::uint32_t value) {
        const auto word = m.Read(at & ~3u);
        if (!word) return;
        const auto shift = (at & 3) * 8;
        m.Write(at & ~3u, (*word & ~(0xffu << shift)) | ((value & 0xff) << shift));
    }

    // The entrance a scene change goes to, read while the transition starts
    // (CommonData sub1.entrance read 0 in every scene on a test PC).
    template <class M> void Latch(M& m) {
        const auto game = PlayContext(m);
        if (!game || Get(m, *game + WarpRules::TransitionTrigger, 1).value_or(0) == 0) return;
        const auto next = Get(m, *game + WarpRules::NextEntrance, 2);
        if (next && *next != 0 && *next != 0xffff) latched = static_cast<std::uint16_t>(*next);
    }

    template <class M> void Arrive(M& m, const PlayerState& local) {
        const auto from = scene;
        scene = local.scene;
        const auto saved = static_cast<std::uint16_t>(Get(m, WarpRules::Entrance, 2).value_or(0xffff));
        const std::uint16_t entrance = latched ? *latched : (saved ? saved : 0xffff);
        latched.reset();
        const auto cutscene = static_cast<std::uint16_t>(Get(m, WarpRules::CutsceneIndex, 2).value_or(0));
        const bool warped = expect_scene && *expect_scene == scene;
        expect_scene.reset();
        LOG_INFO(Core_ARM11, "Co-op warp: arrived scene {:02X} from {:02X}, entrance {:#06x} (saved {:#06x}), cutscene {:#06x}{}",
                 scene, from, entrance, saved, cutscene, warped ? " (warped there)" : "");
        if (warped || from == 0xffff || entrance == 0xffff) return;
        const auto reason = WarpRules::Reason(from, scene, cutscene);
        if (!reason) return;
        const auto day = Get(m, Progress::SaveBase + Progress::Day, 4).value_or(0);
        const auto total = Get(m, Progress::SaveBase + Progress::TotalDay, 4).value_or(0);
        const Events::Warp w{{day, total}, entrance, scene, cutscene, *reason};
        SendEvent(w);
        LOG_INFO(Core_ARM11, "Co-op warp: calling the partner to {}", WarpRules::Describe(w));
    }

    void Receive(const PlayerState& local, const Events::Warp& w) {
        if (!FollowPartner()) {
            LOG_INFO(Core_ARM11, "Co-op warp: partner went to {}, following is off", WarpRules::Describe(w));
            return;
        }
        if (local.in_game && local.scene == w.scene) return; // already there
        if (local.in_game && w.cycle.day != local.day) {
            LOG_INFO(Core_ARM11, "Co-op warp: ignored, partner on another day");
            return;
        }
        if (last_warp && ticks - *last_warp < CooldownUpdates) {
            LOG_INFO(Core_ARM11, "Co-op warp: ignored (a warp less than 20 s ago)");
            return;
        }
        pending = w;
        due = ticks + NoticeUpdates;
        since = ticks;
        Notify(fmt::format("Your partner went to {}: joining in 3 s (F1 > Co-op to turn off)", WarpRules::Describe(w)));
    }

    template <class M> void Attempt(M& m, const PlayerState& local) {
        const auto game = PlayContext(m);
        WarpRules::Moment now;
        now.follow = FollowPartner();
        now.in_game = local.in_game && game;
        now.paused = local.paused;
        now.scene = local.scene;
        now.dead = local.health == 0;
        if (game) {
            now.transition = Get(m, *game + WarpRules::TransitionTrigger, 1).value_or(1) != 0;
            if (const auto player = PlayerActor(m, *game))
                now.busy = (m.Read(*player + WarpRules::PlayerFlags1).value_or(0) & WarpRules::BusyFlags) != 0;
        }
        if (const auto why = WarpRules::Blocked(now, *pending)) {
            if (*why == "already there" || *why == "following is off" || ticks - since > GiveUpUpdates) {
                LOG_INFO(Core_ARM11, "Co-op warp: to {} dropped ({})", WarpRules::Describe(*pending), *why);
                if (*why != "already there") Notify("Could not join your partner (" + *why + ")");
                pending.reset();
            } else {
                due = ticks + 15; // try again in half a second
            }
            return;
        }
        // The game's own transition, as a door or warp would start it.
        const auto entrance = m.Read((*game + WarpRules::NextEntrance) & ~3u);
        if (!entrance) return;
        const auto shift = ((*game + WarpRules::NextEntrance) & 3) * 8;
        m.Write((*game + WarpRules::NextEntrance) & ~3u,
                (*entrance & ~(0xffffu << shift)) | (std::uint32_t(pending->entrance) << shift));
        WriteByte(m, *game + WarpRules::TransitionType, WarpRules::FadeBlack);
        WriteByte(m, *game + WarpRules::TransitionTrigger, WarpRules::TriggerStart);
        LOG_INFO(Core_ARM11, "Co-op warp: to {} (scene {:02X}, entrance {:#06x}) from scene {:02X}",
                 WarpRules::Describe(*pending), pending->scene, pending->entrance, local.scene);
        expect_scene = pending->scene;
        last_warp = ticks;
        pending.reset();
    }

    unsigned ticks = 0, due = 0, since = 0;
    std::uint16_t scene = 0xffff;
    std::optional<Events::Warp> pending;
    std::optional<std::uint16_t> expect_scene, latched;
    std::optional<unsigned> last_warp;
};
} // namespace MM3D::Coop
