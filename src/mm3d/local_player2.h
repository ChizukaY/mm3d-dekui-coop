// Copyright 2026 Dekui co-op contributors
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
// Local player 2 (experimental, F1 > Co-op, off by default): a second Link in
// player 1's own game. Player 1 is kept on the keyboard; player 2 plays on the
// first connected controller, or the numeric keypad without one.
//
// How it works (USA v1.1 + Restoration code, found with a code dump):
//  - A second Player actor (actor id 0) is spawned with the game's SpawnActor
//    next to Link. SpawnActor puts the new actor first in the Player list; it is
//    moved behind Link at once, so the game's "the player" (first of the list,
//    GlobalContext+0x20DC) stays player 1.
//  - Player_Update (0x1F9E80) copies the pad into a global buffer only for the
//    first Player and clears it for any other, then calls Player_UpdateCommon
//    (0x204640; GlobalContext+0xC430 holds it) with that buffer in r2 at
//    0x1FA0B0. That BL is replaced by an SVC: for the second Player the buffer
//    is filled with player 2's pad before the call.
// Everything is logged ("Local player 2: ...").
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>

namespace MM3D::LocalPlayer2 {
using U32 = std::uint32_t;
inline std::atomic<bool> enabled{false};
inline std::atomic<bool> own_wallet{true}; // rupees and item counts of its own (coop_wallet.h)
inline std::mutex path_mutex;
inline std::string wallet_path; // user/coop/p2_wallet.txt
inline void SetWalletPath(std::string p) {
    std::scoped_lock lock{path_mutex};
    wallet_path = std::move(p);
}
inline std::string WalletPath() {
    std::scoped_lock lock{path_mutex};
    return wallet_path;
}

// Player 2's pad: the numeric keypad (keys carrying Qt's KeypadModifier, with
// NumLock on or off), taken away from player 1 while the option is on.
//   8 / 5 or 2 / 4 / 6  move          Enter  A        0  B
//   9  X      7  Y      +  R (shield)  /  L (target)  1  ZL   3  ZR
//   -  Start  *  Select
enum PadButton : U32 { A = 1, B = 2, Select = 4, Start = 8, R = 0x100, L = 0x200, X = 0x400, Y = 0x800, ZL = 0x4000, ZR = 0x8000 };
enum Direction : U32 { Up = 1u << 16, Down = 1u << 17, Left = 1u << 18, Right = 1u << 19 };
inline std::atomic<U32> keys{0}; // PadButton | Direction bits currently held

// Qt key codes (no Qt include here).
inline U32 KeypadBit(int key) {
    switch (key) {
    case 0x38: case 0x01000013: return Up;                  // 8 / Up
    case 0x35: case 0x0100000b: case 0x32: case 0x01000015: return Down; // 5 / Clear, 2 / Down
    case 0x34: case 0x01000012: return Left;                // 4 / Left
    case 0x36: case 0x01000014: return Right;               // 6 / Right
    case 0x01000005: return A;                              // Enter
    case 0x30: case 0x01000006: return B;                   // 0 / Insert
    case 0x39: case 0x01000016: return X;                   // 9 / PageUp
    case 0x37: case 0x01000010: return Y;                   // 7 / Home
    case 0x2b: return R;                                    // +
    case 0x2f: return L;                                    // /
    case 0x31: case 0x01000011: return ZL;                  // 1 / End
    case 0x33: case 0x01000017: return ZR;                  // 3 / PageDown
    case 0x2d: return Start;                                // -
    case 0x2a: return Select;                               // *
    default: return 0;
    }
}
// A key event; true when it belongs to player 2 (then player 1 does not see it).
// The keyboard's C: player 1 joins player 2 (Select opens the item menu in this game).
inline constexpr int JoinKey = 0x43;
inline std::atomic<bool> p1_join{false};
inline bool Key(int key, bool keypad, bool down) {
    if (!keypad && key == JoinKey && enabled.load()) {
        if (down) p1_join = true;
        return true;
    }
    if (!keypad || !enabled.load()) {
        if (!enabled.load()) keys = 0;
        return false;
    }
    const U32 bit = KeypadBit(key);
    if (!bit) return false;
    if (down) keys |= bit;
    else keys &= ~bit;
    return true;
}
inline U32 Buttons(U32 k) { return k & 0xffff; }
inline float StickX(U32 k) { return (k & Right ? 1.f : 0.f) - (k & Left ? 1.f : 0.f); }
inline float StickY(U32 k) { return (k & Up ? 1.f : 0.f) - (k & Down ? 1.f : 0.f); }

// Player 2's controller: the first connected gamepad, chosen by the frontend
// (player 1 is then kept on the keyboard). Read by the HID update.
inline constexpr std::array<U32, 10> ControllerButtons{A, B, X, Y, L, R, ZL, ZR, Start, Select};
struct ControllerBinding {
    std::array<std::string, 10> buttons; // input device params, same order as ControllerButtons
    std::string stick, name;
    bool operator==(const ControllerBinding&) const = default;
};
inline std::mutex controller_mutex;
inline ControllerBinding controller;
inline std::atomic<unsigned> controller_generation{0};
inline void SetController(ControllerBinding b) {
    std::scoped_lock lock{controller_mutex};
    if (b == controller) return;
    controller = std::move(b);
    ++controller_generation;
}
inline ControllerBinding Controller() {
    std::scoped_lock lock{controller_mutex};
    return controller;
}
// Camera pulled back while the two Links are apart: their horizontal distance
// (0 = no second Link), applied to the free camera's orbit radius.
inline std::atomic<float> apart{0};
inline std::atomic<float> zoom_extra{0}; // shown on screen
struct Zoom {
    float base = 0;
    bool active = false;
    static float Extra(float distance) {
        if (!std::isfinite(distance) || distance <= 120.f) return 0.f;
        return std::min((distance - 120.f) * 0.9f, 500.f);
    }
    // The game's radius this frame -> the one to use (nothing when unchanged).
    std::optional<float> Apply(float radius, float distance) {
        const float extra = Extra(distance);
        zoom_extra = extra;
        if (!std::isfinite(radius) || radius < 10.f || radius > 3000.f || extra <= 0.f) {
            active = false;
            return {};
        }
        if (!active) base = radius; // the game's own radius, before ours feeds back
        active = true;
        base = std::min(base, radius);
        return base + extra;
    }
};inline std::atomic<U32> pad_buttons{0};
inline std::atomic<float> pad_x{0}, pad_y{0};

// What player 2 presses this frame: the controller, else the keypad.
struct Input {
    U32 buttons = 0;
    float x = 0, y = 0;
};
// Player 2's pad from the network (online), kept while fresh.
inline std::atomic<U32> remote_buttons{0};
inline std::atomic<float> remote_x{0}, remote_y{0};
inline std::atomic<long long> remote_ms{0};
inline long long NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch()).count();
}
inline bool RemoteFresh() { return NowMs() - remote_ms.load() < 500; }
inline void SetRemote(U32 buttons, float x, float y) {
    remote_buttons = buttons;
    remote_x = x;
    remote_y = y;
    remote_ms = NowMs();
}
inline Input Current() {
    const U32 k = keys.load();
    Input in{pad_buttons.load() | Buttons(k), pad_x.load(), pad_y.load()};
    if (RemoteFresh()) {
        in.buttons |= remote_buttons.load();
        if (std::abs(in.x) < .2f && std::abs(in.y) < .2f) in.x = remote_x.load(), in.y = remote_y.load();
    }
    if (std::abs(in.x) < .2f && std::abs(in.y) < .2f) {
        in.x = StickX(k);
        in.y = StickY(k);
    }
    return in;
}

// Player 2's pad as of the last 3DS input update (lockstep.h latches it): what
// the game side reads, so player 2 is in step with player 1's pad.
inline std::atomic<U32> frame_buttons{0};
inline std::atomic<float> frame_x{0}, frame_y{0};
inline std::atomic<U32> frame_joins{0}; // player 1's join presses so far
inline void Latch(const Input& in, U32 joins) {
    frame_buttons = in.buttons;
    frame_x = in.x;
    frame_y = in.y;
    frame_joins = joins;
}
inline Input Frame() { return {frame_buttons.load(), frame_x.load(), frame_y.load()}; }

// One line on screen while the option is on.
inline std::mutex status_mutex;
inline std::string status = "P2: waiting for a scene";
inline void SetStatus(std::string s) {
    std::scoped_lock lock{status_mutex};
    status = std::move(s);
}
inline std::string wallet_text;
inline void SetWalletText(std::string s) {
    std::scoped_lock lock{status_mutex};
    wallet_text = std::move(s);
}
inline std::string team_text; // hearts, down, revive (coop_team.h)
inline void SetTeamText(std::string s) {
    std::scoped_lock lock{status_mutex};
    team_text = std::move(s);
}
inline std::string Status() {
    std::scoped_lock lock{status_mutex};
    std::string s = status;
    if (!wallet_text.empty() && own_wallet.load()) s += "\nP2 wallet: " + wallet_text;
    if (!team_text.empty()) s += "\n" + team_text;
    return s;
}

// Player_UpdateCommon call in Player_Update.
inline constexpr U32 CallPC = 0x1fa0b0, CallWord = 0xeb002962, UpdateCommon = 0x204640, CallSVC = 0xfffb3c;
inline U32 Instruction(U32 pc, U32 word) { return pc == CallPC && word == CallWord ? 0xef000000 | CallSVC : word; }

// pad::State (0x6C bytes): Input input (sticks s16 x4, buttons, new, released, 4 bytes),
// Input input_last, AnalogInput main_stick (x, y, x_raw, y_raw, x_raw_last, y_raw_last),
// AnalogInput c_stick, 3 words.
inline constexpr U32 PadSize = 0x6c;
inline constexpr U32 StickRight = 0x10000000, StickLeft = 0x20000000, StickUp = 0x40000000, StickDown = 0x80000000;

struct PadBuilder {
    std::array<U32, PadSize / 4> last_input{}; // previous input words (6)
    float last_raw_x = 0, last_raw_y = 0;
    U32 last_buttons = 0;

    // Words of the pad state for this frame.
    std::array<U32, PadSize / 4> Build(U32 buttons, float x, float y) {
        x = std::isfinite(x) ? std::clamp(x, -1.f, 1.f) : 0.f;
        y = std::isfinite(y) ? std::clamp(y, -1.f, 1.f) : 0.f;
        if (const float length = std::hypot(x, y); length > 1.f) {
            x /= length;
            y /= length;
        }
        if (x > .5f) buttons |= StickRight;
        if (x < -.5f) buttons |= StickLeft;
        if (y > .5f) buttons |= StickUp;
        if (y < -.5f) buttons |= StickDown;
        std::array<U32, PadSize / 4> w{};
        const auto s16 = [](float v) { return static_cast<U32>(static_cast<std::uint16_t>(static_cast<std::int16_t>(std::lround(v * 60.f)))); };
        w[0] = s16(x) | (s16(y) << 16);
        w[1] = 0;
        w[2] = buttons;
        w[3] = buttons & ~last_buttons;
        w[4] = last_buttons & ~buttons;
        w[5] = 0;
        for (unsigned i = 0; i < 6; ++i) w[6 + i] = last_input[i];
        const float rx = x * 60.f, ry = y * 60.f;
        w[12] = std::bit_cast<U32>(x);
        w[13] = std::bit_cast<U32>(y);
        w[14] = std::bit_cast<U32>(rx);
        w[15] = std::bit_cast<U32>(ry);
        w[16] = std::bit_cast<U32>(last_raw_x);
        w[17] = std::bit_cast<U32>(last_raw_y);
        // c_stick (18..23) and the last three words stay 0.
        for (unsigned i = 0; i < 6; ++i) last_input[i] = w[i];
        last_raw_x = rx;
        last_raw_y = ry;
        last_buttons = buttons;
        return w;
    }
};
} // namespace MM3D::LocalPlayer2
