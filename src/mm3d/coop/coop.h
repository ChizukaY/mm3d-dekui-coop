// Copyright 2026 Dekui co-op contributors
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <optional>
#include <string>
#include <vector>
#include "mm3d/coop/coop_config.h"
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

// ---- Settings page (presentation thread) -----------------------------------
enum class State { Off, Waiting, Connecting, Handshake, Connected, Retrying, Error };
struct Status {
    State state = State::Off;
    std::string text;      // human readable, e.g. "Connected to Link (ping 23 ms)"
    std::string partner;   // partner's name once the handshake is done
    unsigned ping = 0;     // ms, while connected
};
// The saved settings (loads coop.ini on first use).
Config CurrentConfig();
// Saves the settings to coop.ini. Networking restarts when restart is true or
// when the mode, address, port or name changed; the toggles apply live.
void Apply(const Config& config, bool restart);
Status CurrentStatus();
// Short messages (connected, partner left...) from the last few seconds.
std::vector<std::string> Toasts();
// This PC's IPv4 addresses, LAN and VPN adapters first, loopback excluded.
std::vector<std::string> LocalAddresses();

// Presentation thread: lines for the in-game box; empty when off or hidden.
std::string OverlayText();
// Formats "Day 1 06:00" from the guest clock.
std::string ClockText(const PlayerState& s);
// Signed minutes from b to a on the three-day clock (M5 drift log).
int ClockMinutes(const PlayerState& s);

// Test only: host and client sessions over ENet on 127.0.0.1:port.
// Returns an empty string on success, otherwise the failure.
std::string LoopbackSelfTest(std::uint16_t port);
// Test only: reconfigure, reconnect with backoff, busy port and version
// mismatch, on ports base..base+9. Empty string on success.
std::string SessionSelfTest(std::uint16_t base_port);
} // namespace MM3D::Coop
