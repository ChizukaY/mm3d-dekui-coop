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

    // Joining player: always on the host's save.
    if (const auto save = HostSave(); save.joining || save.active) {
        ImGui::Separator();
        if (save.blocked) {
            ImGui::TextColored({1.f, 0.8f, 0.35f, 1.f}, "Return to the title screen to play on the host's save.");
            ImGui::TextWrapped("The file loaded now is your own: your partner and shared progress appear once "
                               "you load the host's file.");
            if (save.waiting && ImGui::Button("Use the host's save now")) ApplyHostSaveNow();
        } else if (save.active && save.joining) {
            ImGui::TextColored({0.55f, 0.9f, 0.55f, 1.f}, "Playing on the host's save");
            if (save.text.empty())
                ImGui::TextWrapped("Receiving the host's save...");
            else
                ImGui::TextWrapped("%s. Saving in game writes to the co-op copy (user/coop/host-save/); "
                                   "your own save is untouched.",
                                   save.text.c_str());
            if (save.waiting)
                ImGui::TextColored({1.f, 0.8f, 0.35f, 1.f}, "A newer save from the host is installed at the title screen.");
        } else if (save.active) {
            ImGui::TextColored({1.f, 0.8f, 0.35f, 1.f},
                               "Co-op is off: return to the title screen to get your own save back.");
        }
        Help("When you join, you always play on the host's save. Your own save is never changed and comes "
             "back when co-op is off, at the title screen.");
    }

    ImGui::Separator();    Option("Show partner in the world", &Config::puppet,
           "Your partner appears when you are both in the same scene.");
    if (live.puppet)
        Option("Animated partner (Link)", &Config::animated_partner,
               "Your partner is drawn as Link with their real movements (both in human form, and your own Link "
               "on screen). Otherwise, or when that is not possible, a statue of their form stands in.");
    Option("Follow your partner (cutscenes, temples, bosses)", &Config::follow_partner,
           "When your partner enters a temple or a boss lair, or arrives somewhere a story cutscene plays, you are "
           "taken to the same entrance after a 3 second notice. Not during a cutscene, a conversation or a pause.");
    Option("Share enemies (kills and damage)", &Config::sync_enemies,
           "In the same room, an enemy your partner kills disappears in your game too (its drop stays in theirs), "
           "and damage dealt by either of you lowers the enemy's and the boss's health in both games.");
    Option("Local player 2 (experimental)", &Config::local_player2,
           "A second Link in your own game. Player 1 plays on the keyboard, player 2 on the first connected "
           "controller (without one, on the numeric keypad: 8 5 4 6 move, Enter A, 0 B, 9 X, 7 Y, + R, / L, "
           "1 ZL, 3 ZR, - Start, * Select). The camera follows player 1. A line at the top left says what the "
           "second Link is doing. Experimental: the game may crash; turn it off if it does.");
    if (live.local_player2)
        Option("Player 2 has its own rupees and item counts", &Config::local_player2_wallet,
               "Items, masks, songs and upgrades stay shared (one save). Rupees, arrows, bombs, bombchus, sticks, "
               "nuts, beans and powder kegs are player 2's own: it starts with a copy of yours. "
               "Kept in user/coop/p2_wallet.txt. Rupees and ammo on the ground nearer to player 2 are player 2's.");
    if (live.local_player2) {
        Option("Own hearts and revive", &Config::local_player2_hearts,
               "Player 2 has hearts of its own (a copy of yours at first). At 0 hearts a player goes down instead "
               "of dying: the other one has 10 seconds to come close and hold A for 2 seconds to bring them back "
               "with 3 hearts. Player 2 left down comes back next to player 1; player 1 left down, or both down, "
               "is a normal game over.");
        Option("Enemies fight the nearer Link", &Config::local_player2_enemies,
               "Enemies and bosses go after whichever Link is nearer, and can hurt player 2. Rupees, hearts and "
               "ammo on the ground nearer to player 2 go to player 2.");
        Option("Camera between the two Links", &Config::local_player2_camera,
               "The view looks between the two Links and pulls back as you part. Player 2 holds Select for 1 second "
               "to join player 1 (player 2: its controller's Select, or * on the keypad); player 1 presses C on the "
               "keyboard to join player 2. Player 2 is hidden and still during cutscenes, conversations and doors.");
    }
    Option("Play in one game (lockstep, experimental)", &Config::lockstep,
           "Instead of two games side by side, both PCs run the same game: the host is player 1, the joining "
           "player is player 2 (local player 2 turns on). Only the pads travel, so both see the full game with "
           "sound at full quality. Both need the same Dekui build, game, settings and save (the joining player "
           "gets the host's save when connecting). Turn it on on both PCs, then restart Dekui on both: the game "
           "waits at power-on (up to 2 minutes) until the partner is connected. A pad is used 8 input updates "
           "(about 34 ms) after it is pressed; a slow connection slows both games. The co-op box says whether "
           "the two games are still identical (checked every second).");
    Option("Lockstep: each PC's view follows its own Link", &Config::lockstep_own_view,
           "In lockstep the game's camera follows player 1 (the host's Link). With this on, the joining PC's "
           "picture is that camera carried over to player 2, same direction; the host's view stays on player 1. "
           "What the game reads from the picture is made from its own camera on both PCs, and an actor in sight "
           "of either Link counts as in sight on both, so the games stay identical. If they ever differ, the "
           "hash checks see it and the host sends the joining PC the game memory that differs (a pause of about "
           "0.1 s on both PCs; the co-op box counts the resyncs). Off on the joining PC: both PCs show the "
           "host's view.");
    Option("Arrow toward the other Link when off screen", &Config::offscreen_arrow,
           "A blue arrow on the edge of the screen, with the distance, points to player 2 (or your online "
           "partner) when the camera cannot see them.");
    if (const auto host = HostSyncProgress(); host && live.mode == Mode::Client) {
        bool shared = *host;
        ImGui::BeginDisabled();
        ImGui::Checkbox("Share story progress (set by the host)##sync", &shared);
        ImGui::EndDisabled();
        Help("The host decides this for both players. Ask the host to change it in their Co-op page.");
    } else {
        Option(live.mode == Mode::Host ? "Share story progress (both players)" : "Share story progress",
               &Config::sync_progress,
               "Items, masks, upgrades, songs, heart pieces, opened chests and collected pieces one of you "
               "gets are given to the other. When you host, this choice applies to both players.\n"
               "Your saves are backed up to user/coop/ before the first change.");
    }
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
