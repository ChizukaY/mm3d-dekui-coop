// Copyright 2026 Dekui co-op contributors
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
// user/config/coop.ini, for example:
//   [coop]
//   enabled=1
//   mode=host          ; host or client
//   host=127.0.0.1     ; address to connect to (client only)
//   port=27500
//   name=Player
//   puppet=1          ; show the partner as a statue in the same scene
//   sync_progress=0   ; 1 = merge the partner's items/upgrades/quest status
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <sstream>
#include <string>

namespace MM3D::Coop {

enum class Mode { Off, Host, Client };

struct Config {
    Mode mode = Mode::Off;
    std::string host = "127.0.0.1";
    std::uint16_t port = 27500;
    std::string name = "Player";
    bool puppet = true; // M3: show the partner in the world
    bool sync_progress = false; // M4 phase 2: merge the partner's story progress
};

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
} // namespace Detail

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
            config.mode = v == "host" ? Mode::Host : v == "client" ? Mode::Client : Mode::Off;
        } else if (key == "enabled") {
            const auto v = Detail::Lower(value);
            enabled = !(v == "0" || v == "false" || v == "no" || v == "off");
        } else if (key == "host" && !value.empty()) {
            config.host = value;
        } else if (key == "port") {
            try {
                const long port = std::stol(value);
                if (port > 0 && port < 65536) config.port = static_cast<std::uint16_t>(port);
            } catch (...) {
            }
        } else if (key == "sync_progress") {
            const auto v = Detail::Lower(value);
            config.sync_progress = v == "1" || v == "true" || v == "yes" || v == "on";
        } else if (key == "puppet") {
            const auto v = Detail::Lower(value);
            config.puppet = !(v == "0" || v == "false" || v == "no" || v == "off");
        } else if (key == "name" && !value.empty()) {
            config.name = value.substr(0, 32);
        }
    }
    if (!enabled) config.mode = Mode::Off;
    return config;
}

} // namespace MM3D::Coop
