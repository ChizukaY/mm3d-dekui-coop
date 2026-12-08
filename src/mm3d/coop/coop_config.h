// Copyright 2026 Dekui co-op contributors
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
// user/config/coop.ini (written by the F1 > Co-op page), for example:
//   [coop]
//   mode=host          ; off, host or client (join)
//   host=127.0.0.1     ; address or join code to connect to (client only)
//   port=27500
//   name=Player
//   puppet=1           ; show the partner in the same scene
//   animated_partner=1 ; as an animated Link (else, or when it cannot be drawn, a statue)
//   follow_partner=1   ; be taken to the partner's story cutscene, temple or boss
//   sync_enemies=1     ; enemies killed or hurt by one player are for both
//   local_player2=0    ; experimental: a second Link in this game, on the numeric keypad
//   local_player2_wallet=1 ; player 2 has its own rupees and item counts
//   local_player2_hearts=1 ; player 2 has its own hearts; down instead of dead, revive
//   local_player2_enemies=1 ; enemies fight the nearer Link
//   local_player2_camera=1 ; the view moves between the two Links
//   offscreen_arrow=1  ; an arrow on the screen's edge toward the other Link
//   lockstep=0         ; experimental online play in one game: both PCs run it from power-on,
//                      ; only pads travel (host = player 1, joining = player 2), see coop_lockstep.h
//   lockstep_own_view=1 ; lockstep: each PC's view follows its own Link (set on the joining PC);
//                       ; any desync: the host resyncs the joining PC (coop_resync.h)
//   sync_progress=0    ; 1 = merge the partner's items/upgrades/quest status
//   show_status=1      ; 0 = hide the in-game co-op box, keep short notifications
//   sync_time=0        ; M5 preview: client logs its day/time drift from the host
#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>

namespace MM3D::Coop {

enum class Mode { Off, Host, Client };

struct Config {
    Mode mode = Mode::Off;
    std::string host = "127.0.0.1";
    std::uint16_t port = 27500;
    std::string name = "Player";
    bool puppet = true;          // M3: show the partner in the world
    bool animated_partner = true; // drawn as Link with the partner's pose (statue otherwise)
    bool follow_partner = true;   // warp to the partner's story cutscene, temple or boss
    bool sync_enemies = true;     // same enemies in the same room: kills and damage shared
    bool local_player2 = false;   // experimental: second Link in this game (numeric keypad)
    bool local_player2_wallet = true; // its own rupees and item counts
    bool local_player2_hearts = true; // its own hearts, revive
    bool local_player2_enemies = true; // enemies fight the nearer Link
    bool local_player2_camera = true;  // the view between the two Links
    bool offscreen_arrow = true;      // arrow toward the other Link
    bool lockstep = false;            // online: one game on both PCs, pads exchanged
    bool lockstep_own_view = true;    // lockstep: each PC's view follows its own Link (resync on drift)
    bool sync_progress = false;  // M4: merge the partner's story progress
    bool show_status = true;     // in-game status box
    bool sync_time = false;      // M5 preview (log only)
    bool operator==(const Config&) const = default;
};

inline constexpr std::size_t NameLimit = 32; // same as the Hello packet

namespace Detail {
inline std::string Trim(std::string s) {
    auto space = [](unsigned char c) { return std::isspace(c) != 0; };
    s.erase(s.begin(), std::find_if_not(s.begin(), s.end(), space));
    s.erase(std::find_if_not(s.rbegin(), s.rend(), space).base(), s.end());
    return s;
}
inline std::string Lower(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}
inline bool Truthy(const std::string& value) {
    const auto v = Lower(value);
    return !(v == "0" || v == "false" || v == "no" || v == "off" || v.empty());
}
// Names are written to an ini file and the overlay: printable ASCII, no ';' '#'.
inline std::string CleanName(std::string_view name) {
    std::string out;
    for (char c : name)
        if (c >= 0x20 && c < 0x7f && c != ';' && c != '#' && out.size() < NameLimit) out.push_back(c);
    out = Trim(out);
    return out.empty() ? "Player" : out;
}
} // namespace Detail

inline const char* ModeKey(Mode mode) {
    return mode == Mode::Host ? "host" : mode == Mode::Client ? "client" : "off";
}

inline Config ParseConfig(const std::string& text) {
    Config config;
    bool enabled = true;
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        if (const auto comment = line.find_first_of(";#"); comment != std::string::npos)
            line.resize(comment);
        line = Detail::Trim(line);
        if (line.empty() || line.front() == '[') continue;
        const auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        const auto key = Detail::Lower(Detail::Trim(line.substr(0, eq)));
        const auto value = Detail::Trim(line.substr(eq + 1));
        if (key == "mode") {
            const auto v = Detail::Lower(value);
            config.mode = v == "host" ? Mode::Host
                        : (v == "client" || v == "join") ? Mode::Client : Mode::Off;
        } else if (key == "enabled") {
            enabled = Detail::Truthy(value);
        } else if (key == "host" && !value.empty()) {
            config.host = value;
        } else if (key == "port") {
            try {
                const long port = std::stol(value);
                if (port > 0 && port < 65536) config.port = static_cast<std::uint16_t>(port);
            } catch (...) {
            }
        } else if (key == "sync_progress") {
            config.sync_progress = Detail::Truthy(value);
        } else if (key == "puppet") {
            config.puppet = Detail::Truthy(value);
        } else if (key == "animated_partner") {
            config.animated_partner = Detail::Truthy(value);
        } else if (key == "follow_partner") {
            config.follow_partner = Detail::Truthy(value);
        } else if (key == "sync_enemies") {
            config.sync_enemies = Detail::Truthy(value);
        } else if (key == "local_player2") {
            config.local_player2 = Detail::Truthy(value);
        } else if (key == "local_player2_wallet") {
            config.local_player2_wallet = Detail::Truthy(value);
        } else if (key == "local_player2_hearts") {
            config.local_player2_hearts = Detail::Truthy(value);
        } else if (key == "local_player2_enemies") {
            config.local_player2_enemies = Detail::Truthy(value);
        } else if (key == "local_player2_camera") {
            config.local_player2_camera = Detail::Truthy(value);
        } else if (key == "offscreen_arrow") {
            config.offscreen_arrow = Detail::Truthy(value);
        } else if (key == "lockstep") {
            config.lockstep = Detail::Truthy(value);
        } else if (key == "lockstep_own_view") {
            config.lockstep_own_view = Detail::Truthy(value);
        } else if (key == "show_status") {
            config.show_status = Detail::Truthy(value);
        } else if (key == "sync_time") {
            config.sync_time = Detail::Truthy(value);
        } else if (key == "name" && !value.empty()) {
            config.name = Detail::CleanName(value);
        }
    }
    if (!enabled) config.mode = Mode::Off;
    return config;
}

inline std::string FormatConfig(const Config& c) {
    std::ostringstream out;
    out << "[coop]\n"
        << "mode=" << ModeKey(c.mode) << "\n"
        << "host=" << c.host << "\n"
        << "port=" << c.port << "\n"
        << "name=" << Detail::CleanName(c.name) << "\n"
        << "puppet=" << (c.puppet ? 1 : 0) << "\n"
        << "animated_partner=" << (c.animated_partner ? 1 : 0) << "\n"
        << "follow_partner=" << (c.follow_partner ? 1 : 0) << "\n"
        << "sync_enemies=" << (c.sync_enemies ? 1 : 0) << "\n"
        << "local_player2=" << (c.local_player2 ? 1 : 0) << "\n"
        << "local_player2_wallet=" << (c.local_player2_wallet ? 1 : 0) << "\n"
        << "local_player2_hearts=" << (c.local_player2_hearts ? 1 : 0) << "\n"
        << "local_player2_enemies=" << (c.local_player2_enemies ? 1 : 0) << "\n"
        << "local_player2_camera=" << (c.local_player2_camera ? 1 : 0) << "\n"
        << "offscreen_arrow=" << (c.offscreen_arrow ? 1 : 0) << "\n"
        << "lockstep=" << (c.lockstep ? 1 : 0) << "\n"
        << "lockstep_own_view=" << (c.lockstep_own_view ? 1 : 0) << "\n"
        << "sync_progress=" << (c.sync_progress ? 1 : 0) << "\n"
        << "show_status=" << (c.show_status ? 1 : 0) << "\n"
        << "sync_time=" << (c.sync_time ? 1 : 0) << "\n";
    return out.str();
}

// ---- Join codes -------------------------------------------------------------
// A host's IPv4 address and port (6 bytes) in Crockford base32: 10 characters,
// shown as XXXXX-XXXXX. Easy to read aloud; I/L/O/U are never produced and are
// read as 1/1/0/V when typed.
struct Target {
    std::string host;
    std::uint16_t port = 27500;
    bool operator==(const Target&) const = default;
};

namespace Detail {
inline constexpr std::string_view Base32 = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";
inline std::optional<std::array<std::uint8_t, 4>> ParseIPv4(std::string_view text) {
    std::array<std::uint8_t, 4> ip{};
    std::size_t part = 0, digits = 0;
    unsigned value = 0;
    for (char c : text) {
        if (c >= '0' && c <= '9') {
            value = value * 10 + unsigned(c - '0');
            if (++digits > 3 || value > 255) return {};
        } else if (c == '.') {
            if (!digits || part >= 3) return {};
            ip[part++] = std::uint8_t(value);
            value = digits = 0;
        } else {
            return {};
        }
    }
    if (!digits || part != 3) return {};
    ip[3] = std::uint8_t(value);
    return ip;
}
inline int Base32Value(char c) {
    c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    if (c == 'O') c = '0';
    if (c == 'I' || c == 'L') c = '1';
    if (c == 'U') c = 'V';
    const auto at = Base32.find(c);
    return at == std::string_view::npos ? -1 : int(at);
}
} // namespace Detail

inline std::optional<std::string> EncodeJoinCode(std::string_view ipv4, std::uint16_t port) {
    const auto ip = Detail::ParseIPv4(ipv4);
    if (!ip) return {};
    std::uint64_t bits = 0;
    for (auto b : *ip) bits = (bits << 8) | b;
    bits = (bits << 16) | port;
    std::string code(10, '0');
    for (int i = 9; i >= 0; --i, bits >>= 5) code[i] = Detail::Base32[bits & 31];
    return code.substr(0, 5) + "-" + code.substr(5);
}

inline std::optional<Target> DecodeJoinCode(std::string_view text) {
    std::uint64_t bits = 0;
    unsigned count = 0;
    for (char c : text) {
        if (c == '-' || c == ' ') continue;
        const int v = Detail::Base32Value(c);
        if (v < 0 || ++count > 10) return {};
        bits = (bits << 5) | unsigned(v);
    }
    if (count != 10 || (bits >> 48)) return {};
    Target t;
    t.port = static_cast<std::uint16_t>(bits & 0xffff);
    bits >>= 16;
    t.host = std::to_string((bits >> 24) & 255) + "." + std::to_string((bits >> 16) & 255) + "." +
             std::to_string((bits >> 8) & 255) + "." + std::to_string(bits & 255);
    if (!t.port) return {};
    return t;
}

// What a player may type in "Join": a join code, an IP, IP:port, a host name
// or name:port. The default port applies when none is given.
inline std::optional<Target> ParseJoinTarget(std::string_view raw, std::uint16_t default_port) {
    const auto text = Detail::Trim(std::string(raw));
    if (text.empty()) return {};
    if (auto code = DecodeJoinCode(text)) return code;
    Target t;
    t.port = default_port;
    std::string host = text;
    if (const auto colon = text.rfind(':'); colon != std::string::npos) {
        if (text.find(':') != colon) return {}; // IPv6 is not supported by ENet here
        host = text.substr(0, colon);
        try {
            std::size_t used = 0;
            const long port = std::stol(text.substr(colon + 1), &used);
            if (used != text.size() - colon - 1 || port <= 0 || port > 65535) return {};
            t.port = static_cast<std::uint16_t>(port);
        } catch (...) {
            return {};
        }
    }
    host = Detail::Trim(host);
    if (host.empty() || host.size() > 253) return {};
    for (char c : host)
        if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '-')) return {};
    t.host = host;
    return t;
}

} // namespace MM3D::Coop
