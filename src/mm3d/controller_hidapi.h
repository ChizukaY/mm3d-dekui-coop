// Copyright 2026 Dekui contributors
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
// SDL's HIDAPI controller drivers scan every HID device when SDL starts. On
// some Windows PCs that scan blocks: Dekui then stays in the background with
// no window, about one launch in two. Dekui keeps them off on Windows unless
// the player enables "Enhanced controller support" (F1 > Controls), which
// writes user/config/controller-hidapi-on. Applies at the next launch. An
// SDL_JOYSTICK_HIDAPI environment variable still wins over both.
#include <string>
#include "common/file_util.h"

namespace MM3D::ControllerHidapi {
inline std::string Marker() {
    return FileUtil::GetUserPath(FileUtil::UserPath::ConfigDir) + "controller-hidapi-on";
}
inline bool Enabled() {
#ifdef _WIN32
    return FileUtil::Exists(Marker());
#else
    return true; // SDL's default elsewhere
#endif
}
inline void SetEnabled(bool on) {
    if (on) FileUtil::CreateEmptyFile(Marker());
    else FileUtil::Delete(Marker());
}
// The value for SDL_HINT_JOYSTICK_HIDAPI, set before SDL starts; empty keeps SDL's default.
inline const char* HintValue() { return Enabled() ? "" : "0"; }
} // namespace MM3D::ControllerHidapi
