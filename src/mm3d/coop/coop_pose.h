// Copyright 2026 Dekui co-op contributors
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
// M3 step 2, part 1: the local Link's skeleton pose on the wire.
//
// A pose is the bone matrices the game builds for Link's skinned model
// (LinkPoseCapture: 3x4 row-major, translation in column 3), one set per game
// frame. Each bone is sent as a rotation (quaternion, 4 x int16), the scale of
// its three axes relative to the first bone's (3 x u16, 1/4096) and its
// translation relative to the first bone (3 x float). About 26 bytes a bone,
// 0.7 KB a frame for human Link.
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include "mm3d/coop/coop_protocol.h"

namespace MM3D::Coop::PoseWire {
using Matrix = std::array<float, 12>;
inline constexpr std::size_t MaxBones = 64;
inline constexpr std::uint8_t HumanBones = 26;

// The partner is drawn with the local Link's own model: only when both play
// the same form (Fierce Deity 0, Goron 1, Zora 2, Deku 3, human 4).
inline bool SameFormClone(std::uint8_t partner, std::uint8_t mine, std::size_t bones) {
    if (partner > 4 || partner != mine || bones == 0 || bones > MaxBones) return false;
    return partner != 4 || bones == HumanBones;
}

struct Pose {
    std::uint8_t form = 0xff;  // the sender's Player form
    std::uint32_t frame = 0;   // the sender's game frame
    std::vector<Matrix> bones;
};

namespace Detail {
inline float At(const Matrix& m, unsigned row, unsigned col) { return m[row * 4 + col]; }
inline std::array<float, 4> ToQuaternion(const std::array<std::array<float, 3>, 3>& r) {
    // r[row][col], a rotation matrix. Returns (w, x, y, z), w >= 0.
    std::array<float, 4> q{};
    const float trace = r[0][0] + r[1][1] + r[2][2];
    if (trace > 0) {
        const float s = std::sqrt(trace + 1.f) * 2.f;
        q = {s / 4.f, (r[2][1] - r[1][2]) / s, (r[0][2] - r[2][0]) / s, (r[1][0] - r[0][1]) / s};
    } else if (r[0][0] > r[1][1] && r[0][0] > r[2][2]) {
        const float s = std::sqrt(1.f + r[0][0] - r[1][1] - r[2][2]) * 2.f;
        q = {(r[2][1] - r[1][2]) / s, s / 4.f, (r[0][1] + r[1][0]) / s, (r[0][2] + r[2][0]) / s};
    } else if (r[1][1] > r[2][2]) {
        const float s = std::sqrt(1.f + r[1][1] - r[0][0] - r[2][2]) * 2.f;
        q = {(r[0][2] - r[2][0]) / s, (r[0][1] + r[1][0]) / s, s / 4.f, (r[1][2] + r[2][1]) / s};
    } else {
        const float s = std::sqrt(1.f + r[2][2] - r[0][0] - r[1][1]) * 2.f;
        q = {(r[1][0] - r[0][1]) / s, (r[0][2] + r[2][0]) / s, (r[1][2] + r[2][1]) / s, s / 4.f};
    }
    const float n = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    const float sign = q[0] < 0 ? -1.f : 1.f;
    for (auto& v : q) v = n > 0 ? v * sign / n : 0.f;
    if (n == 0) q[0] = 1.f;
    return q;
}
inline std::array<std::array<float, 3>, 3> FromQuaternion(std::array<float, 4> q) {
    const float n = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    if (n > 0) for (auto& v : q) v /= n;
    const float w = q[0], x = q[1], y = q[2], z = q[3];
    return {{{1 - 2 * (y * y + z * z), 2 * (x * y - w * z), 2 * (x * z + w * y)},
             {2 * (x * y + w * z), 1 - 2 * (x * x + z * z), 2 * (y * z - w * x)},
             {2 * (x * z - w * y), 2 * (y * z + w * x), 1 - 2 * (x * x + y * y)}}};
}
inline std::int16_t Unit(float v) {
    return static_cast<std::int16_t>(std::lround(std::clamp(v, -1.f, 1.f) * 32767.f));
}
} // namespace Detail

// Packet body (the caller frames it with SerializePayload(PacketType::Pose)).
// Empty when the pose cannot be sent (too many bones, not finite, no scale).
inline std::string Encode(const Pose& pose) {
    using namespace Detail;
    if (pose.bones.empty() || pose.bones.size() > MaxBones) return {};
    for (const auto& m : pose.bones)
        for (float v : m)
            if (!std::isfinite(v)) return {};
    MM3D::Coop::Detail::Writer w;
    w.U8(pose.form);
    w.U32(pose.frame);
    w.U8(static_cast<std::uint8_t>(pose.bones.size()));
    const auto& root = pose.bones[0];
    float base = 0;
    for (unsigned row = 0; row < 3; ++row) base += At(root, row, 0) * At(root, row, 0);
    base = std::sqrt(base);
    if (!(base > 1e-6f)) return {};
    w.F32(base);
    for (unsigned row = 0; row < 3; ++row) w.F32(At(root, row, 3));
    for (const auto& m : pose.bones) {
        std::array<std::array<float, 3>, 3> r{};
        std::array<float, 3> scale{};
        for (unsigned col = 0; col < 3; ++col) {
            float s = 0;
            for (unsigned row = 0; row < 3; ++row) s += At(m, row, col) * At(m, row, col);
            s = std::sqrt(s);
            scale[col] = s;
            for (unsigned row = 0; row < 3; ++row) r[row][col] = s > 0 ? At(m, row, col) / s : 0.f;
        }
        for (float v : ToQuaternion(r)) w.U16(static_cast<std::uint16_t>(Unit(v)));
        for (float s : scale)
            w.U16(static_cast<std::uint16_t>(std::clamp(std::lround(s / base * 4096.f), 0l, 65535l)));
        for (unsigned row = 0; row < 3; ++row) w.F32(At(m, row, 3) - At(root, row, 3));
    }
    return std::move(w.bytes);
}

inline std::optional<Pose> Decode(std::string_view body) {
    using namespace Detail;
    MM3D::Coop::Detail::Reader r{body};
    Pose pose;
    pose.form = r.U8();
    pose.frame = r.U32();
    const std::size_t count = r.U8();
    const float base = r.F32();
    std::array<float, 3> root{};
    for (auto& v : root) v = r.F32();
    if (!r.ok || count == 0 || count > MaxBones || !std::isfinite(base) || base <= 0 ||
        body.size() != 1 + 4 + 1 + 16 + count * 26)
        return {};
    pose.bones.resize(count);
    for (auto& m : pose.bones) {
        std::array<float, 4> q{};
        for (auto& v : q) v = static_cast<std::int16_t>(r.U16()) / 32767.f;
        std::array<float, 3> scale{};
        for (auto& s : scale) s = r.U16() / 4096.f * base;
        const auto rot = FromQuaternion(q);
        for (unsigned row = 0; row < 3; ++row) {
            for (unsigned col = 0; col < 3; ++col) m[row * 4 + col] = rot[row][col] * scale[col];
            m[row * 4 + 3] = root[row] + r.F32();
        }
        for (float v : m)
            if (!std::isfinite(v)) return {};
    }
    if (!r.ok || r.at != body.size()) return {};
    return pose;
}
} // namespace MM3D::Coop::PoseWire
