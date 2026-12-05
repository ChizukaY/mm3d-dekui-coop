// Copyright 2026 Dekui co-op contributors
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
// M4 driver, called once per game update from the emulator thread.
#include <optional>
#include "common/logging/log.h"
#include "mm3d/coop/coop.h"
#include "mm3d/coop/coop_progress.h"

namespace MM3D::Coop {

class ProgressSync {
public:
    static constexpr unsigned Period = 30;       // about once per second
    static constexpr unsigned SettleUpdates = 60; // same scene for ~2 s before merging

    template <class M> void Tick(M& m, const PlayerState& local) {
        if (!Active()) return;
        if (local.scene != scene) { scene = local.scene; settled = 0; }
        else if (settled < SettleUpdates) ++settled;
        if (++ticks % Period) return;
        if (!local.in_game) return;
        const auto now = Progress::Capture(m);
        if (!now) return;
        if (previous) Progress::TrackConsumed(consumed, *previous, *now);
        previous = now;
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
        if (!merge_due || !remote || !SyncProgressEnabled()) return;
        // Safe moment: playing, not paused, settled in the scene (not mid-transition).
        if (local.paused || settled < SettleUpdates) return;
        auto merged = *now;
        const auto changes = Progress::Merge(merged, *remote, consumed, std::optional<Progress::U32>(local.scene));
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

private:
    unsigned ticks = 0, settled = 0, merges = 0;
    std::uint16_t scene = 0xffff;
    bool merge_due = false;
    std::optional<Progress::Snapshot> previous, sent, remote;
    Progress::Consumed consumed = Progress::NoneConsumed();
};

} // namespace MM3D::Coop
