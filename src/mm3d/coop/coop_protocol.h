// Copyright 2026 Dekui co-op contributors
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
// Wire format for the co-op player snapshot. Header-only and free of emulator
// dependencies so it can be unit tested. All fields are little-endian.
#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace MM3D::Coop {

// One observation of the local player, taken once per game update.
struct PlayerState {
    std::uint32_t sequence = 0;  // sender's update counter (wraps)
    std::uint16_t scene = 0xffff;
    std::uint8_t room = 0xff;
    std::uint8_t form = 0xff;     // act::Player::Form: 0 FD, 1 Goron, 2 Zora, 3 Deku, 4 Human
    std::uint8_t in_game = 0;     // 1 while the Play state owns a valid player actor
    std::uint8_t paused = 0;      // GlobalContext pause flags (calc|draw)
    std::uint8_t day = 0;
    std::uint8_t night = 0;
    std::uint16_t time = 0;       // 0x0000 midnight, 0x4000 6am, 0x8000 noon
    std::uint16_t health = 0;     // quarter hearts (16 per heart)
    std::array<float, 3> pos{};
    std::array<std::int16_t, 3> rot{};
    std::uint16_t facing = 0;     // shape yaw (Actor+0xC2): the way the model faces
    std::int8_t time_speed = 0;   // SaveData extra_time_speed (Inverted Song of Time: -2)

    bool operator==(const PlayerState&) const = default;
};

inline constexpr std::uint32_t Magic = 0x504f4f43; // "COOP"
// 3: handshake checks versions (2 had no check). 4: Hello carries the
// sender's session flags. 5: the host sends its save files (SaveFiles). 6: the
// joining player can ask for them again (SaveRequest) and the host resends on change;
// State carries the time speed; Pose carries Link's skeleton (coop_pose.h). 7: Event
// (coop_events.h): small keys, live scene flags, warps. 8: Inputs (coop_lockstep.h):
// lockstep pads and game hashes.
// Bump on any wire change.
inline constexpr std::uint8_t Version = 8;
// Hello flags. The host's HelloSyncProgress decides progress sharing for both.
inline constexpr std::uint8_t HelloSyncProgress = 1;
enum class PacketType : std::uint8_t { Hello = 1, State = 2, Progress = 3, SaveFiles = 4, SaveRequest = 5, Pose = 6,
                                       Event = 7, Inputs = 8 };
inline constexpr std::size_t StateSize = 4 + 1 + 1 + 4 + 2 + 1 + 1 + 1 + 1 + 1 + 1 + 2 + 2 + 12 + 6 + 2 + 1;
inline constexpr std::size_t MaxName = 32;

namespace Detail {
struct Writer {
    std::string bytes;
    void U8(std::uint8_t v) { bytes.push_back(static_cast<char>(v)); }
    void U16(std::uint16_t v) { U8(v & 255); U8(v >> 8); }
    void U32(std::uint32_t v) { U16(v & 0xffff); U16(v >> 16); }
    void F32(float v) { U32(std::bit_cast<std::uint32_t>(v)); }
};
struct Reader {
    std::string_view bytes;
    std::size_t at = 0;
    bool ok = true;
    std::uint8_t U8() {
        if (at >= bytes.size()) { ok = false; return 0; }
        return static_cast<std::uint8_t>(bytes[at++]);
    }
    std::uint16_t U16() { const std::uint16_t lo = U8(); return lo | (std::uint16_t(U8()) << 8); }
    std::uint32_t U32() { const std::uint32_t lo = U16(); return lo | (std::uint32_t(U16()) << 16); }
    float F32() { return std::bit_cast<float>(U32()); }
};
inline void Header(Writer& w, PacketType type) { w.U32(Magic); w.U8(Version); w.U8(std::uint8_t(type)); }
inline bool Header(Reader& r, PacketType type) {
    return r.U32() == Magic && r.U8() == Version && r.U8() == std::uint8_t(type) && r.ok;
}
} // namespace Detail

inline std::string SerializeState(const PlayerState& s) {
    Detail::Writer w;
    Detail::Header(w, PacketType::State);
    w.U32(s.sequence); w.U16(s.scene); w.U8(s.room); w.U8(s.form); w.U8(s.in_game);
    w.U8(s.paused); w.U8(s.day); w.U8(s.night); w.U16(s.time); w.U16(s.health);
    for (float v : s.pos) w.F32(v);
    for (auto v : s.rot) w.U16(static_cast<std::uint16_t>(v));
    w.U16(s.facing);
    w.U8(static_cast<std::uint8_t>(s.time_speed));
    return std::move(w.bytes);
}

inline std::optional<PlayerState> DeserializeState(std::string_view bytes) {
    if (bytes.size() != StateSize) return {};
    Detail::Reader r{bytes};
    if (!Detail::Header(r, PacketType::State)) return {};
    PlayerState s;
    s.sequence = r.U32(); s.scene = r.U16(); s.room = r.U8(); s.form = r.U8(); s.in_game = r.U8();
    s.paused = r.U8(); s.day = r.U8(); s.night = r.U8(); s.time = r.U16(); s.health = r.U16();
    for (float& v : s.pos) v = r.F32();
    for (auto& v : s.rot) v = static_cast<std::int16_t>(r.U16());
    s.facing = r.U16();
    s.time_speed = static_cast<std::int8_t>(r.U8());
    if (!r.ok || r.at != bytes.size()) return {};
    return s;
}

struct Hello {
    std::string name;
    std::uint8_t flags = 0;
    bool operator==(const Hello&) const = default;
};

inline std::string SerializeHello(std::string_view name, std::uint8_t flags = 0) {
    Detail::Writer w;
    Detail::Header(w, PacketType::Hello);
    name = name.substr(0, MaxName);
    w.U8(static_cast<std::uint8_t>(name.size()));
    for (char c : name) w.U8(static_cast<std::uint8_t>(c));
    w.U8(flags);
    return std::move(w.bytes);
}

inline std::optional<Hello> DeserializeHello(std::string_view bytes) {
    Detail::Reader r{bytes};
    if (!Detail::Header(r, PacketType::Hello)) return {};
    const std::size_t size = r.U8();
    if (!r.ok || size > MaxName || bytes.size() != r.at + size + 1) return {};
    Hello hello;
    for (std::size_t i = 0; i < size; ++i) {
        const char c = static_cast<char>(r.U8());
        hello.name.push_back((c >= 0x20 && c < 0x7f) ? c : '?'); // printable ASCII only
    }
    hello.flags = r.U8();
    return hello;
}

// Progress: header followed by an opaque payload (the SaveData snapshot).
inline std::string SerializePayload(PacketType type, std::string_view payload) {
    Detail::Writer w;
    Detail::Header(w, type);
    w.bytes.append(payload);
    return std::move(w.bytes);
}
inline std::optional<std::string_view> DeserializePayload(PacketType type, std::string_view bytes) {
    Detail::Reader r{bytes};
    if (!Detail::Header(r, type)) return {};
    return bytes.substr(r.at);
}

inline std::optional<PacketType> PeekType(std::string_view bytes) {
    Detail::Reader r{bytes};
    if (r.U32() != Magic || r.U8() != Version) return {};
    const auto type = r.U8();
    if (!r.ok || type < std::uint8_t(PacketType::Hello) || type > std::uint8_t(PacketType::Inputs))
        return {};
    return PacketType(type);
}

// Version of any packet carrying the co-op magic, including other versions:
// used to report a mismatch instead of silently ignoring the partner.
inline std::optional<std::uint8_t> PeekVersion(std::string_view bytes) {
    Detail::Reader r{bytes};
    if (r.U32() != Magic) return {};
    const auto version = r.U8();
    if (!r.ok) return {};
    return version;
}

// Host save transfer: the files of the game's save archive, with a hash of
// the whole payload. ENet fragments and reassembles the reliable packet.
struct SaveFile {
    std::string path; // relative to the archive root, '/' separated
    std::string data;
    bool operator==(const SaveFile&) const = default;
};
inline constexpr std::size_t MaxSaveFiles = 64, MaxSaveBytes = 16u << 20;

inline std::uint64_t Fnv1a(std::string_view bytes, std::uint64_t hash = 0xcbf29ce484222325ull) {
    for (unsigned char c : bytes) { hash ^= c; hash *= 0x100000001b3ull; }
    return hash;
}

// Relative path inside the archive: no root, drive, "..", "." or odd characters.
inline bool SafeSavePath(std::string_view path) {
    if (path.empty() || path.size() > 128 || path.front() == '/' || path.back() == '/') return false;
    std::size_t start = 0;
    while (start <= path.size()) {
        const auto end = std::min(path.find('/', start), path.size());
        const auto part = path.substr(start, end - start);
        if (part.empty() || part == "." || part == "..") return false;
        for (char c : part)
            if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                  c == '.' || c == '_' || c == '-'))
                return false;
        start = end + 1;
    }
    return true;
}

inline std::string SerializeSaveFiles(const std::vector<SaveFile>& files) {
    Detail::Writer body;
    body.U16(static_cast<std::uint16_t>(files.size()));
    for (const auto& f : files) {
        body.U16(static_cast<std::uint16_t>(f.path.size()));
        body.bytes.append(f.path);
        body.U32(static_cast<std::uint32_t>(f.data.size()));
        body.bytes.append(f.data);
    }
    const auto hash = Fnv1a(body.bytes);
    body.U32(static_cast<std::uint32_t>(hash));
    body.U32(static_cast<std::uint32_t>(hash >> 32));
    return SerializePayload(PacketType::SaveFiles, body.bytes);
}

// Empty optional when the packet is damaged, unsafe or too large.
inline std::optional<std::vector<SaveFile>> DeserializeSaveFiles(std::string_view bytes) {
    const auto payload = DeserializePayload(PacketType::SaveFiles, bytes);
    if (!payload || payload->size() < 10) return {};
    const auto body = payload->substr(0, payload->size() - 8);
    Detail::Reader tail{payload->substr(payload->size() - 8)};
    const std::uint64_t lo = tail.U32(), hi = tail.U32();
    if ((lo | (hi << 32)) != Fnv1a(body)) return {};
    Detail::Reader r{body};
    const std::size_t count = r.U16();
    if (count > MaxSaveFiles) return {};
    std::vector<SaveFile> files;
    std::size_t total = 0;
    for (std::size_t i = 0; i < count; ++i) {
        SaveFile f;
        const std::size_t path_size = r.U16();
        if (!r.ok || r.at + path_size > body.size()) return {};
        f.path = std::string(body.substr(r.at, path_size));
        r.at += path_size;
        const std::size_t size = r.U32();
        if (!r.ok || r.at + size > body.size() || (total += size) > MaxSaveBytes) return {};
        f.data = std::string(body.substr(r.at, size));
        r.at += size;
        if (!SafeSavePath(f.path)) return {};
        files.push_back(std::move(f));
    }
    if (!r.ok || r.at != body.size()) return {};
    return files;
}

inline const char* FormName(std::uint8_t form) {
    switch (form) {
    case 0: return "Fierce Deity";
    case 1: return "Goron";
    case 2: return "Zora";
    case 3: return "Deku";
    case 4: return "Human";
    default: return "?";
    }
}

} // namespace MM3D::Coop
