// Copyright 2026 Dekui co-op contributors
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <string>
#include "mm3d/coop/coop_protocol.h"

namespace MM3D::Coop {
// Emulator thread, once per game update (Restoration's pad-update hook).
// Loads user/config/coop.ini on first call and starts networking if enabled.
void OnGameUpdate(const PlayerState& local);
// Emulator thread: partner state while connected and fresh (for the puppet).
std::optional<PlayerState> RemoteForPuppet();
void ReportPuppet(std::uint32_t actor, unsigned spawns, unsigned failures);
// Presentation thread: debug lines for the overlay; empty when co-op is off.
std::string OverlayText();
// Formats "Day 1 06:00" from the guest clock.
std::string ClockText(const PlayerState& s);
// Test only: host and client sessions over ENet on 127.0.0.1:port.
// Returns an empty string on success, otherwise the failure.
std::string LoopbackSelfTest(std::uint16_t port);
} // namespace MM3D::Coop
