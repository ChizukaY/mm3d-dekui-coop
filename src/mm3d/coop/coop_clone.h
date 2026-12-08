// Copyright 2026 Dekui co-op contributors
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
// Animated partner (M3 step 2): the renderer draws Link's model a second time
// with the partner's skeleton pose.
//
// Link's bone matrices (LinkPoseCapture) are in view space: world = camera x
// bone, camera = vertex uniforms 70-72. The renderer recognizes the local
// Link's skinned draws (palette slot matrices equal bone or bone x bind), so it
// knows the camera of that frame. It publishes the local pose in world space
// (sent to the partner) and, for each of those draws, submits a copy whose
// palette is inverse(camera) x partner_world_bone [x bind].
//
// Header-only shared state between the renderer, the emulator thread and the
// co-op session; no dependency on either.
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <optional>
#include <vector>

namespace MM3D::CoopClone {
using Matrix12 = std::array<float, 12>; // 3x4 row-major, translation in column 3

struct WorldPose {
    std::uint64_t frame = 0;
    std::vector<Matrix12> bones;
};

inline std::mutex mutex;
inline std::optional<WorldPose> local;  // renderer -> emulator thread (sent to the partner)
inline std::optional<WorldPose> remote; // emulator thread -> renderer (drawn)
inline std::atomic<std::int64_t> drawn_ms{0};
inline std::atomic<unsigned> draws{0};          // native frames
inline std::atomic<unsigned> midpoint_draws{0}; // 60 FPS in-between frames

inline std::int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

inline void SetLocal(WorldPose pose) {
    std::scoped_lock lock{mutex};
    local = std::move(pose);
}
inline std::optional<WorldPose> TakeLocal() {
    std::scoped_lock lock{mutex};
    auto pose = std::move(local);
    local.reset();
    return pose;
}
inline void SetRemote(std::optional<WorldPose> pose) {
    std::scoped_lock lock{mutex};
    remote = std::move(pose);
}
inline std::optional<WorldPose> Remote() {
    std::scoped_lock lock{mutex};
    return remote;
}
// The renderer drew the partner recently: the statue stand-in stays hidden.
// A full second, so a short gap in poses does not swap statue and Link.
inline bool Showing() { return NowMs() - drawn_ms.load() < 1000; }
} // namespace MM3D::CoopClone
