// Copyright 2026 Dekui co-op contributors
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <array>
#include <chrono>
#include <optional>
#include <string>
#include <vector>
#include "mm3d/coop/coop_clone.h"
#include "mm3d/coop/coop_config.h"
#include "mm3d/coop/coop_events.h"
#include "mm3d/coop/coop_progress.h"
#include "mm3d/coop/coop_pose.h"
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
// Joining player, once connected: the host's progress sharing, which applies
// to both players. Empty when hosting or not yet known.
std::optional<bool> HostSyncProgress();
// Joining player: always plays on the host's save (user/coop/host-save/); the
// player's own save is used again once co-op is off, at the title screen.
struct HostSaveInfo {
    bool active = false;   // the game's save archive is redirected to the host's copy
    bool in_game = false;  // a file is loaded (switching saves needs the title screen)
    bool waiting = false;  // received during play, installed at the title screen
    bool joining = false;  // joining a host: always on the host's save
    bool blocked = false;  // joining but still on the file loaded before: no co-op play
    std::string text;      // whose save, when received
};
HostSaveInfo HostSave();
// Installs a host save that is waiting for the title screen, now.
void ApplyHostSaveNow();
// Animated partner (emulator thread): the local Link's bone matrices of a frame.
void PublishPose(const std::vector<std::array<float, 12>>& bones, std::uint64_t frame);
// The partner's latest pose while connected and newer than max_age.
std::optional<PoseWire::Pose> PartnerPose(std::chrono::milliseconds max_age);
// Emulator thread: the partner's world pose to draw as Link, when it can be.
std::optional<CoopClone::WorldPose> CloneSource(const PlayerState& me);
// Events (coop_events.h), emulator thread: sent reliably while connected
// (dropped otherwise); received ones are taken once.
void SendEvent(const Events::Event& event);
std::vector<Events::Event> TakeEvents();
// This player joined a host (the host's game is the reference).
bool Joining();
// Follow the partner to story cutscenes, temples and bosses (follow_partner).
bool FollowPartner();
// Share enemy kills and damage in the same room (sync_enemies).
bool SyncEnemies();
// A short message on screen.
void Notify(std::string text);
// M5 (emulator thread). Joining player, connected: the host's latest state.
std::optional<PlayerState> HostClock();
// A message kept on screen until replaced; empty clears it.
void ClockNotice(std::string text);
// Out of step with the host's cycle (Song of Time): no co-op play until the
// host's save, asked for again, is loaded at the title screen.
void ResyncWithHost(std::string text);
// Emulator: the host path for the game's save archive root, redirected to the
// host's copy while a joining player plays on it. Other archives unchanged.
std::string SaveArchiveRoot(const std::string& mount_point);
// Pure mapping used by SaveArchiveRoot (tests).
std::string RedirectMount(const std::string& mount_point, bool active, const std::string& coop_root);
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
