// Copyright 2026 Dekui co-op contributors
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

namespace MM3D::Coop {
// Presentation thread, inside an ImGui frame.
// F1 > Co-op: name, host / join, join code, status and options.
void DrawSettingsTab();
// Short notifications (partner joined, connection lost...), top centre.
void DrawToasts(float width, float height);
} // namespace MM3D::Coop
