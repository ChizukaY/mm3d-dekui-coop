// Copyright 2026 Dekui co-op contributors
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <optional>
#include <string>
#include <vector>
#include "mm3d/coop/coop_progress.h"
#include "mm3d/coop/coop_protocol.h"

namespace MM3D::Coop {
// Emulator thread, once per game update (Restoration's pad-update hook).
// Loads user/config/coop.ini on first call and starts networking if enabled.
void OnGameUpdate(const PlayerState& local);
// Emulator thread: partner state while connected and fresh (for the puppet).
std::optional<PlayerState> RemoteForPuppet();
void ReportPuppet(std::uint32_t actor, unsigned spawns, unsigned failures);
// M4 progress (emulator thread).
bool Active();
bool SyncProgressEnabled();
void PublishProgress(const Progress::Snapshot& snapshot);
std::optional<Progress::Snapshot> TakeRemoteProgress();
void ProgressStatus(std::string text);
// Copies user/sdmc to user/coop/backup-<session>/ once per session; true on success.
bool BackupSavesOnce();
// Appends to user/coop/journal-<session>.txt and the log.
void JournalMerge(const std::vector<Progress::Change>& changes, const std::string& note);
// Presentation thread: debug lines for the overlay; empty when co-op is off.
std::string OverlayText();
// Formats "Day 1 06:00" from the guest clock.
std::string ClockText(const PlayerState& s);
// Test only: host and client sessions over ENet on 127.0.0.1:port.
// Returns an empty string on success, otherwise the failure.
std::string LoopbackSelfTest(std::uint16_t port);
} // namespace MM3D::Coop
