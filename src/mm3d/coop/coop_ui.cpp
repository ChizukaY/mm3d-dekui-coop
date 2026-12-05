// Copyright 2026 Dekui co-op contributors
// SPDX-License-Identifier: GPL-2.0-or-later
#include "mm3d/coop/coop_ui.h"

#include <algorithm>
#include <cfloat>
#include <cstdio>
#include <cstring>
#include <string>
#include <imgui.h>

#include "mm3d/coop/coop.h"

namespace MM3D::Coop {
namespace {
struct Draft {
    bool ready = false;
    int panel = 0; // 0 off, 1 host, 2 join
    char name[NameLimit + 1] = {};
    char address[128] = {};
    int port = 27500;
};

Draft& TheDraft() {
    static Draft draft;
    if (!draft.ready) {
        const auto c = CurrentConfig();
        draft.ready = true;
        draft.panel = c.mode == Mode::Host ? 1 : c.mode == Mode::Client ? 2 : 0;
        std::snprintf(draft.name, sizeof(draft.name), "%s", c.name.c_str());
        std::snprintf(draft.address, sizeof(draft.address), "%s", c.host.c_str());
        draft.port = c.port;
    }
    return draft;
}

void Help(const char* text) {
    if (ImGui::IsItemHovered()) {
        ImGui::BeginTooltip();
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 32.f);
        ImGui::TextUnformatted(text);
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
}

ImVec4 StateColour(State state) {
    switch (state) {
    case State::Connected: return {0.45f, 0.9f, 0.45f, 1.f};
    case State::Error: return {1.f, 0.45f, 0.4f, 1.f};
    case State::Off: return {0.65f, 0.65f, 0.65f, 1.f};
    default: return {1.f, 0.85f, 0.35f, 1.f};
    }
}

const char* StateLabel(State state) {
    switch (state) {
    case State::Off: return "Off";
    case State::Waiting: return "Hosting";
    case State::Connecting: return "Connecting";
    case State::Handshake: return "Checking";
    case State::Connected: return "Connected";
    case State::Retrying: return "Retrying";
    case State::Error: return "Error";
    }
    return "?";
}

std::uint16_t DraftPort(const Draft& d) {
    return static_cast<std::uint16_t>(std::clamp(d.port, 1, 65535));
}

Config FromDraft(const Draft& d, Mode mode) {
    Config c = CurrentConfig();
    c.mode = mode;
    c.name = Detail::CleanName(d.name);
    c.port = DraftPort(d);
    std::string address = Detail::Trim(d.address);
    if (!address.empty()) c.host = address;
    return c;
}

void Option(const char* label, bool Config::*field, const char* help) {
    auto c = CurrentConfig();
    if (ImGui::Checkbox(label, &(c.*field))) Apply(c, false);
    Help(help);
}
} // namespace

void DrawSettingsTab() {
    auto& d = TheDraft();
    const auto status = CurrentStatus();
    const auto live = CurrentConfig();

    // Status line.
    ImGui::TextUnformatted("Status:");
    ImGui::SameLine();
    ImGui::TextColored(StateColour(status.state), "%s", StateLabel(status.state));
    if (status.state != State::Off) {
        std::string line = status.text;
        if (status.state == State::Connected) line += " - ping " + std::to_string(status.ping) + " ms";
        ImGui::PushStyleColor(ImGuiCol_Text, StateColour(status.state));
        ImGui::TextWrapped("%s", line.c_str());
        ImGui::PopStyleColor();
    } else {
        ImGui::TextWrapped("Co-op is off. Host a game, or join your partner's.");
    }
    ImGui::Separator();

    ImGui::InputText("Your name", d.name, sizeof(d.name));
    if (ImGui::IsItemDeactivatedAfterEdit()) {
        auto c = live;
        c.name = Detail::CleanName(d.name);
        std::snprintf(d.name, sizeof(d.name), "%s", c.name.c_str());
        if (c.name != live.name) Apply(c, false); // reconnects if a session is running
    }
    Help("Shown to your partner. Letters, digits and spaces, up to 32 characters.");

    ImGui::RadioButton("Off##mode", &d.panel, 0);
    ImGui::SameLine();
    ImGui::RadioButton("Host##mode", &d.panel, 1);
    Help("You start the game session; your partner joins you.");
    ImGui::SameLine();
    ImGui::RadioButton("Join##mode", &d.panel, 2);
    Help("Connect to a partner who is hosting.");

    if (d.panel == 1) {
        ImGui::InputInt("Port", &d.port, 0, 0);
        d.port = std::clamp(d.port, 1, 65535);
        Help("UDP port to listen on. 27500 unless it is busy.");
        const bool hosting = live.mode == Mode::Host && status.state != State::Error;
        if (ImGui::Button(hosting ? "Restart hosting" : "Start hosting")) {
            Apply(FromDraft(d, Mode::Host), true);
        }
        Help("Starts listening for your partner. Settings are saved.");
        ImGui::Spacing();
        ImGui::TextUnformatted("Give your partner one of these:");
        const auto addresses = LocalAddresses();
        if (addresses.empty()) ImGui::TextDisabled("No network address found.");
        for (std::size_t i = 0; i < addresses.size(); ++i) {
            const auto& ip = addresses[i];
            const auto code = EncodeJoinCode(ip, DraftPort(d)).value_or("?");
            ImGui::PushID(int(i));
            ImGui::Text("%s:%d", ip.c_str(), DraftPort(d));
            ImGui::SameLine();
            ImGui::TextColored({0.6f, 0.85f, 1.f, 1.f}, "code %s", code.c_str());
            ImGui::SameLine();
            if (ImGui::SmallButton("Copy code")) ImGui::SetClipboardText(code.c_str());
            ImGui::SameLine();
            if (ImGui::SmallButton("Copy IP")) {
                const auto text = ip + ":" + std::to_string(DraftPort(d));
                ImGui::SetClipboardText(text.c_str());
            }
            ImGui::PopID();
        }
        ImGui::TextDisabled("(?) Same network or internet?");
        Help("Same home network: give the first address or its code.\n"
             "Over the internet: forward UDP port to this PC on your router and give your "
             "public IP, or both install a VPN such as Tailscale, ZeroTier or Radmin VPN; "
             "its address then appears in this list.\n"
             "Allow Dekui in the Windows firewall when asked.");
    } else if (d.panel == 2) {
        ImGui::InputText("Address or code", d.address, sizeof(d.address));
        Help("The host's join code (XXXXX-XXXXX), IP address or IP:port.");
        ImGui::SameLine();
        if (ImGui::SmallButton("Paste")) {
            if (const char* clip = ImGui::GetClipboardText())
                std::snprintf(d.address, sizeof(d.address), "%s", Detail::Trim(clip).c_str());
        }
        ImGui::InputInt("Port", &d.port, 0, 0);
        d.port = std::clamp(d.port, 1, 65535);
        Help("Used when the address has no :port. Join codes include the port.");
        const auto target = ParseJoinTarget(d.address, DraftPort(d));
        if (target) ImGui::TextDisabled("Will connect to %s:%u", target->host.c_str(), unsigned(target->port));
        else if (d.address[0]) ImGui::TextColored({1.f, 0.45f, 0.4f, 1.f}, "Not an address or join code");
        ImGui::BeginDisabled(!target);
        if (ImGui::Button(live.mode == Mode::Client ? "Reconnect" : "Connect")) Apply(FromDraft(d, Mode::Client), true);
        ImGui::EndDisabled();
        Help("Connects to the host. Settings are saved; if the connection drops, Dekui retries on its own.");
    }

    if (live.mode != Mode::Off) {
        if (d.panel != 0) ImGui::SameLine();
        if (ImGui::Button("Disconnect")) {
            auto c = live;
            c.mode = Mode::Off;
            Apply(c, true);
            d.panel = 0;
        }
        Help("Stops co-op. Your game keeps running.");
    }

    ImGui::Separator();
    Option("Show partner in the world", &Config::puppet,
           "Your partner appears as a statue of their current form when you are in the same scene.");
    Option("Share story progress", &Config::sync_progress,
           "Items, masks, upgrades, songs and heart pieces one of you gets are given to the other.\n"
           "Your saves are backed up to user/coop/ before the first change.");
    Option("Show co-op status box", &Config::show_status,
           "The small box in the bottom-left corner. Short notifications still appear when hidden.");
    Option("Compare clocks with host (preview)", &Config::sync_time,
           "Joining player only: logs how far your three-day clock is from the host's. Changes nothing in game.");
    ImGui::TextDisabled("Saved in user/config/coop.ini. Use the same Dekui build on both PCs.");
}

void DrawToasts(float width, float height) {
    const auto toasts = Toasts();
    if (toasts.empty()) return;
    auto* draw = ImGui::GetForegroundDrawList();
    const float scale = std::clamp(height / 720.f, .8f, 3.f);
    const float font = 18.f * scale, pad = 8.f * scale;
    float y = 12.f * scale;
    for (const auto& text : toasts) {
        const auto size = ImGui::GetFont()->CalcTextSizeA(font, FLT_MAX, 0, text.c_str());
        const ImVec2 at{(width - size.x) * .5f, y + pad};
        draw->AddRectFilled({at.x - pad, at.y - pad}, {at.x + size.x + pad, at.y + size.y + pad},
                            IM_COL32(0, 0, 0, 170), 5.f * scale);
        draw->AddText(ImGui::GetFont(), font, at, IM_COL32(255, 255, 255, 255), text.c_str());
        y += size.y + pad * 3.f;
    }
}
} // namespace MM3D::Coop
