// Copyright 2026 Dekui co-op contributors
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
// M4 driver, called once per game update from the emulator thread.
#include <array>
#include <cstdlib>
#include <optional>
#include <utility>
#include "common/logging/log.h"
#include "mm3d/coop/coop.h"
#include "mm3d/coop/coop_events.h"
#include "mm3d/coop/coop_live.h"
#include "mm3d/coop/coop_probe.h"
#include "mm3d/coop/coop_progress.h"

namespace MM3D::Coop {

class ProgressSync {
public:
    static constexpr unsigned Period = 30;       // about once per second
    static constexpr unsigned SettleUpdates = 60; // same scene for ~2 s before merging

    template <class M> void Tick(M& m, const PlayerState& local) {
        if (!Active()) {
            keys_known = false;
            return;
        }
        if (local.scene != scene) {
            scene = local.scene;
            settled = 0;
            arrived = false;
        } else if (settled < SettleUpdates) ++settled;
        if (++ticks % Period) return;
        for (auto& event : TakeEvents()) {
            if (const auto* k = std::get_if<Events::Keys>(&event)) pending_keys.push_back(*k);
            else if (const auto* l = std::get_if<Events::Live>(&event)) remote_live = *l;
            else if (const auto* w = std::get_if<Events::Warp>(&event)) warps.push_back(*w);
            else if (const auto* e = std::get_if<Events::Enemy>(&event)) enemies.push_back(*e);
        }
        if (!local.in_game) {
            keys_known = false;
            return;
        }
        auto now = Progress::Capture(m);
        if (!now) return;
        if (previous) Progress::TrackConsumed(consumed, *previous, *now);
        previous = now;
        const Events::Cycle cycle{Progress::Load(*now, Progress::Day, 4), Progress::Load(*now, Progress::TotalDay, 4)};
        const bool sharing = SyncProgressEnabled();
        if (sharing) SyncKeys(m, *now, cycle);
        else keys_known = false;
        if (sharing && settled >= SettleUpdates && !local.paused) {
            SyncLive(m, *now, local, cycle, !arrived);
            arrived = true;
        }
        if (!sent || !Progress::Differences(*sent, *now).empty()) {
            PublishProgress(*now);
            sent = now;
        }
        if (auto incoming = TakeRemoteProgress()) {
            remote = incoming;
            Progress::ForgetConsumed(consumed, *remote);
            const auto text = Progress::DescribeDifferences(*now, *remote);
            LOG_INFO(Core_ARM11, "Co-op progress: partner snapshot received, {}", text);
            ProgressStatus(fmt::format("{} differing range(s)", Progress::Differences(*now, *remote).size()));
            merge_due = true;
        }
        if (!merge_due || !remote || !sharing) return;
        // Safe moment: playing, not paused, settled in the scene (not mid-transition).
        if (local.paused || settled < SettleUpdates) return;
        if (!Progress::SameCycle(*now, *remote)) {
            ProgressStatus("waiting: not on the same day as the partner");
            return; // merge_due stays: retried once the days match
        }
        auto merged = *now;
        // The host's game is the reference for slots both changed (trades, items used up).
        auto changes = remote_base ? Progress::AdoptSlots(merged, *remote, *remote_base, Joining())
                                   : std::vector<Progress::Change>{};
        remote_base = remote;
        auto grown = Progress::Merge(merged, *remote, consumed, std::optional<Progress::U32>(local.scene));
        changes.insert(changes.end(), grown.begin(), grown.end());
        merge_due = false;
        if (changes.empty()) return;
        if (!BackupSavesOnce()) {
            ProgressStatus("merge skipped: save backup failed");
            return;
        }
        Progress::Apply(m, changes);
        JournalMerge(changes, "merged partner progress");
        ++merges;
        ProgressStatus(fmt::format("merged {} change(s), {} merge(s) this session", changes.size(), merges));
        previous = merged;
        sent.reset(); // share the merged result
    }

    // Warp events received (coop_warp.h), taken once.
    std::vector<Events::Warp> TakeWarps() { return std::exchange(warps, {}); }
    std::vector<Events::Enemy> TakeEnemies() { return std::exchange(enemies, {}); }

private:
    // Small keys are counted, not ORed: each player's gains and uses go to the
    // other as deltas (a key found in a shared chest counts for both).
    template <class M> void SyncKeys(M& m, Progress::Snapshot& now, const Events::Cycle& cycle) {
        for (Progress::U32 t = 0; t < Progress::Temples; ++t) {
            const int count = Progress::KeyCount(now, t);
            if (keys_known && count != keys[t]) {
                const int delta = count - keys[t];
                SendEvent(Events::Keys{cycle, static_cast<std::uint8_t>(t), static_cast<std::int8_t>(delta)});
                LOG_INFO(Core_ARM11, "Co-op keys: temple {} {} -> {}, sent {:+}", t, keys[t], count, delta);
            }
            keys[t] = count;
        }
        keys_known = true;
        std::vector<Progress::Change> changes;
        for (const auto& k : pending_keys) {
            if (!(k.cycle == cycle)) {
                LOG_INFO(Core_ARM11, "Co-op keys: partner's {:+} for temple {} dropped (another day or cycle)",
                         k.delta, k.dungeon);
                continue;
            }
            keys[k.dungeon] = Progress::KeyByte(keys[k.dungeon] + k.delta);
            Progress::Detail::Set(now, changes, Progress::SmallKeys + k.dungeon, 1,
                                  static_cast<std::uint8_t>(keys[k.dungeon]),
                                  fmt::format("temple {} small keys ({:+} from the partner)", k.dungeon, k.delta));
        }
        pending_keys.clear();
        if (changes.empty() || !BackupSavesOnce()) return;
        Progress::Apply(m, changes);
        JournalMerge(changes, "partner's small keys");
    }

    // The chests and collectibles of the scene being played (Live namespace).
    template <class M>
    void SyncLive(M& m, const Progress::Snapshot& now, const PlayerState& local, const Events::Cycle& cycle,
                  bool arrival) {
        const auto game = PlayContext(m);
        if (!game || local.scene >= Progress::SceneCount) return;
        const Live::Reader read = [&](Progress::U32 off) { return m.Read(*game + off); };
        const auto saved = Live::FromSave(now, local.scene);
        if (const auto line = finder.Observe(read, saved, arrival))
            LOG_INFO(Core_ARM11, "Co-op live flags: {}", *line);
        const auto offset = finder.Offset();
        if (!offset) {
            if (arrival && dumps < 8 && (saved.chest || saved.collect || saved.switch0)) {
                ++dumps;
                std::string words;
                for (Progress::U32 at = Live::SearchBegin; at < Live::SearchEnd; at += 4)
                    words += fmt::format(" {:08X}", read(at).value_or(0));
                LOG_INFO(Core_ARM11,
                         "Co-op live flags: searching ({} candidates left), scene {:02X} saved chest {:08X} switch "
                         "{:08X} {:08X} collect {:08X}; GlobalContext+{:#x}:{}",
                         finder.Alive(), local.scene, saved.chest, saved.switch0, saved.switch1, saved.collect,
                         Live::SearchBegin, words);
            }
            return;
        }
        const auto chest = read(*offset + Live::Chest), collect = read(*offset + Live::Collect);
        if (!chest || !collect) return;
        const Events::Live mine{cycle, local.scene, *chest, *collect};
        if (!(mine == sent_live)) {
            SendEvent(mine);
            sent_live = mine;
        }
        if (!remote_live || remote_live->scene != local.scene || !(remote_live->cycle == cycle)) return;
        const auto add_chest = remote_live->chest & ~*chest, add_collect = remote_live->collect & ~*collect;
        if (!add_chest && !add_collect) return;
        m.Write(*game + *offset + Live::Chest, *chest | add_chest);
        m.Write(*game + *offset + Live::Collect, *collect | add_collect);
        sent_live.chest |= add_chest; // already the partner's: no echo
        sent_live.collect |= add_collect;
        unsigned hidden = 0;
        // A chest still closed here was opened by the partner: it leaves (as the
        // game removes an actor) and comes back open when the room reloads.
        auto actor = m.Read(*game + Live::ChestListFirst).value_or(0);
        for (unsigned n = 0; n < 64 && GuestPointer(actor, 0x1f8); ++n) {
            const auto params = Get(m, actor + Live::ActorParams, 2).value_or(0xffff);
            if (params != 0xffff && ((add_chest >> (params & 0x1f)) & 1)) {
                if (const auto flags = m.Read(actor + Live::ActorFlags)) m.Write(actor + Live::ActorFlags, *flags & ~1u);
                m.Write(actor + Live::ActorUpdate, 0);
                m.Write(actor + Live::ActorDraw, 0);
                ++hidden;
            }
            actor = m.Read(actor + Live::ActorNext).value_or(0);
        }
        LOG_INFO(Core_ARM11, "Co-op live flags: scene {:02X} chest +{:08X} collect +{:08X} from the partner, {} chest(s) removed",
                 local.scene, add_chest, add_collect, hidden);
        if (add_chest) Notify(hidden ? "Your partner opened a chest here" : "Your partner opened a chest in this area");
    }

    unsigned ticks = 0, settled = 0, merges = 0, dumps = 0;
    std::uint16_t scene = 0xffff;
    bool merge_due = false, arrived = false, keys_known = false;
    std::array<int, Progress::Temples> keys{};
    std::vector<Events::Keys> pending_keys;
    std::vector<Events::Warp> warps;
    std::vector<Events::Enemy> enemies;
    std::optional<Events::Live> remote_live;
    Events::Live sent_live{};
    Live::Finder finder;
    std::optional<Progress::Snapshot> previous, sent, remote, remote_base;
    Progress::Consumed consumed = Progress::NoneConsumed();
};
// M5: the host's clock is the clock. Pure decision (tests) and its driver.
namespace TimeRules {
enum class Action { None, Snap, HostAhead, HostReset, OwnReset };
struct Decision {
    Action action = Action::None;
    int drift = 0; // game minutes, host minus me, same day
};
inline constexpr int SnapMinutes = 3; // a few minutes behind or ahead: put the client on the host's time

// Signed game minutes from a to b on the 24 h dial (midnight wraps).
inline int DialMinutes(std::uint16_t a, std::uint16_t b) {
    return int(static_cast<std::int16_t>(static_cast<std::uint16_t>(b - a))) * 1440 / 0x10000;
}

// last_day: my day at the previous check (detects my own Song of Time).
inline Decision Decide(const PlayerState& me, const PlayerState& host, std::optional<std::uint32_t> last_day) {
    Decision d;
    if (last_day && me.day < *last_day && host.day >= *last_day) return {Action::OwnReset, 0};
    if (host.day < me.day) return {Action::HostReset, 0};
    if (host.day > me.day) return {Action::HostAhead, 0};
    d.drift = DialMinutes(me.time, host.time);
    // Not while either game is paused, nor across dawn / dusk (night flag) where
    // the game runs its own day and night changes.
    if (me.paused || host.paused || me.night != host.night) return d;
    if (std::abs(d.drift) >= SnapMinutes) d.action = Action::Snap;
    return d;
}
} // namespace TimeRules

class TimeSync {
public:
    static constexpr unsigned Period = 15; // about twice per second
    static constexpr std::uint32_t TimeWord = 0x7751d8 + 0x20;  // CommonData time, low half
    static constexpr std::uint32_t SpeedWord = 0x7751d8 + 0x10; // extra time speed (s32)

    template <class M> void Tick(M& m, const PlayerState& local) {
        if (++ticks % Period) return;
        const auto host = HostClock();
        if (!host || !local.in_game || !host->in_game) {
            if (!host || !local.in_game) last_day.reset();
            return;
        }
        const auto d = TimeRules::Decide(local, *host, last_day);
        last_day = local.day;
        // Inverted Song of Time: the host's time speed, on the same day.
        if (local.day == host->day && host->time_speed != local.time_speed && !local.paused) {
            m.Write(SpeedWord, static_cast<std::uint32_t>(static_cast<std::int32_t>(host->time_speed)));
            if (++speed_writes <= 10)
                LOG_INFO(Core_ARM11, "Co-op clock: time speed {} -> {} (host)", local.time_speed, host->time_speed);
        }
        switch (d.action) {
        case TimeRules::Action::OwnReset:
            own_reset = true;
            ResyncWithHost("Only the host can play the Song of Time: return to the title screen to load the host's save");
            return;
        case TimeRules::Action::HostReset:
            ResyncWithHost("The host went back to the Dawn of the First Day: return to the title screen to load "
                           "the host's save");
            return;
        case TimeRules::Action::HostAhead:
            if (own_reset || ++ahead < 10) return; // already told to reload / dawn crossing
            ClockNotice(fmt::format("The host is on day {}: play the Song of Double Time to catch up", host->day));
            noticed = true;
            return;
        case TimeRules::Action::Snap:
            if (const auto old = m.Read(TimeWord)) {
                m.Write(TimeWord, (*old & 0xffff0000u) | host->time);
                if (++snaps <= 20 || snaps % 100 == 0)
                    LOG_INFO(Core_ARM11, "Co-op clock: {:+} min to the host's time (day {} {:#06x}), snap #{}",
                             d.drift, host->day, host->time, snaps);
            }
            [[fallthrough]];
        case TimeRules::Action::None:
            ahead = 0;
            if (noticed) {
                ClockNotice("");
                noticed = false;
            }
            own_reset = false;
            return;
        }
    }

private:
    unsigned ticks = 0, snaps = 0, ahead = 0, speed_writes = 0;
    bool noticed = false, own_reset = false;
    std::optional<std::uint32_t> last_day;
};
} // namespace MM3D::Coop
