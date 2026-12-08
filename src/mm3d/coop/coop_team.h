// Copyright 2026 Dekui co-op contributors
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
// Local player 2, playing as a team (each part has its own option):
//  - Hearts: player 2 has hearts of its own. A player at 0 hearts goes down
//    instead of dying; the other one has 10 s to come close and hold A for
//    2 s to bring them back with 3 hearts. Player 2 left down comes back beside
//    player 1; player 1 left down (or both down) is a normal game over.
//    How: around each Player's update (the hooked Player_UpdateCommon call)
//    the save's health is "shadowed": the game sees at least 3 hearts, so it
//    never starts its death, and the change it made is applied to the real
//    value afterwards.
//  - Enemies: enemies and bosses fight the nearer Link. Actor_UpdateAll calls
//    each actor's update with BLX r2 at 0x174DB4; for an enemy nearer to
//    player 2, the Player list's head (what the game calls "the player") is
//    player 2 for that one call, and the actor's distance/yaw-to-player fields
//    (+0x96 yaw, +0x98 distance squared, +0x9C XZ distance, +0xA0 height) are
//    player 2's. Restored at the next instruction (0x174DB8).
//  - Off-screen arrow: where the other Link is when the camera cannot see it.
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include "mm3d/coop/coop_probe.h"
#include "mm3d/coop/coop_puppet.h"

namespace MM3D::Coop {
inline std::atomic<bool> team_hearts{true}, team_enemies{true}, team_arrow{true}, team_camera{true};

using Vec3 = std::array<float, 3>;
template <class M> std::optional<Vec3> ActorPosition(M& m, U32 actor) {
    if (!GuestPointer(actor, 0x30)) return {};
    Vec3 p{};
    for (unsigned i = 0; i < 3; ++i) {
        const auto w = m.Read(actor + 0x24 + i * 4);
        if (!w) return {};
        p[i] = std::bit_cast<float>(*w);
        if (!std::isfinite(p[i]) || std::abs(p[i]) > 1e6f) return {};
    }
    return p;
}
inline float Distance(const Vec3& a, const Vec3& b) {
    return std::sqrt((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2]));
}

class Hearts {
public:
    static constexpr U32 HealthAt = 0x775314, MaxAt = 0x775312;
    static constexpr int Floor = 0x30, Revived = 0x30; // 3 hearts (16 per heart)
    static constexpr unsigned DownTicks = 300, HoldTicks = 60; // 10 s, 2 s at 30 updates a second
    static constexpr float Range = 130.f;
    // Bottles (SaveData+0x1A8, seven slots): a fairy (item 0x16) becomes an empty bottle (0x12).
    static constexpr U32 BottlesAt = 0x7751dc + 0x1a8, BottleCount = 7;
    static constexpr std::uint8_t Fairy = 0x16, EmptyBottle = 0x12;
    static constexpr int FairyHealth = 0x80; // 8 hearts
    template <class M> bool UseFairy(M& m) {
        if (!fairies) return false;
        for (U32 i = 0; i < BottleCount; ++i)
            if (Get(m, BottlesAt + i, 1) == std::optional<U32>(Fairy)) {
                Set(m, BottlesAt + i, EmptyBottle, 1);
                ++fairies_used;
                return true;
            }
        return false;
    }
    bool fairies = true;
    unsigned fairies_used = 0;
    enum class Outcome { None, RespawnPlayer2, GameOver, Revived };

    // Around player 1's update (only while player 2 can revive it, or it is down).
    template <class M> void BeginPlayer1(M& m, bool player2_here) {
        if (in) return;
        const int real = Health(m);
        if (let_die) {
            if (real > 0) let_die = false;
            else return;
        }
        if (!p1_down && (!player2_here || p2_down)) return; // nobody to help: the game's own rules
        p1_real = p1_down ? 1 : real;
        written = Shadow(m, p1_real);
        Write(m, written);
        in = 1;
    }
    template <class M> void EndPlayer1(M& m) {
        if (in != 1) return;
        in = 0;
        int real = std::clamp(p1_real + (Health(m) - written), 0, Max(m));
        if (p1_down) real = 1;
        else if (real <= 0 && UseFairy(m)) {
            real = std::min(FairyHealth, Max(m)); // a bottled fairy, as in the game
        } else if (real <= 0) {
            p1_down = true;
            timer = DownTicks;
            hold = 0;
            real = 1; // shown as an almost empty heart while down
        }
        Write(m, real);
    }
    // Around player 2's update: its own hearts.
    template <class M> void BeginPlayer2(M& m) {
        if (in) return;
        if (let_die && Health(m) > 0) let_die = false;
        if (let_die) return; // player 1's game over: leave the hearts alone
        mine = Health(m);
        if (!p2) p2 = std::clamp(mine, 1, Max(m)); // starts with player 1's hearts
        written = Shadow(m, *p2);
        Write(m, written);
        in = 2;
    }
    template <class M> void EndPlayer2(M& m) {
        if (in != 2) return;
        in = 0;
        if (!p2_down) {
            const int v = std::clamp(*p2 + (Health(m) - written), 0, Max(m));
            p2 = v;
            if (v <= 0 && UseFairy(m)) {
                p2 = std::min(FairyHealth, Max(m));
            } else if (v <= 0) {
                p2_down = true;
                timer = DownTicks;
                hold = 0;
            }
        }
        Write(m, mine);
    }
    template <class M> void End(M& m) {
        if (in == 1) EndPlayer1(m);
        if (in == 2) EndPlayer2(m);
    }

    // Once per game update, after the updates.
    template <class M>
    Outcome Tick(M& m, std::optional<Vec3> p1, std::optional<Vec3> p2_at, bool p1_a, bool p2_a, bool player2_here) {
        if (!player2_here) p2_down = false;
        if (!p1_down && !p2_down) {
            hold = 0;
            return Outcome::None;
        }
        if (p1_down && p2_down) return GameOver(m);
        const bool close = p1 && p2_at && Distance(*p1, *p2_at) < Range;
        const bool pressing = p1_down ? p2_a : p1_a;
        hold = close && pressing ? hold + 1 : 0;
        if (hold >= int(HoldTicks)) {
            hold = 0;
            if (p1_down) {
                p1_down = false;
                Write(m, std::min(Revived, Max(m)));
            } else {
                p2_down = false;
                p2 = std::min(Revived, Max(m));
            }
            return Outcome::Revived;
        }
        if (timer) --timer;
        if (timer) return Outcome::None;
        if (p2_down) {
            p2_down = false;
            p2 = std::min(Revived, Max(m));
            return Outcome::RespawnPlayer2;
        }
        return GameOver(m);
    }
    void Reset() {
        if (!in) p2.reset(); // a copy of player 1's hearts again in the next game
        p1_down = p2_down = false;
        hold = 0;
        timer = 0;
    }

    bool Player1Down() const { return p1_down; }
    bool Player2Down() const { return p2_down; }
    std::optional<int> Player2Health() const { return p2; }
    void SetPlayer2Health(int v) { p2 = v; }
    unsigned SecondsLeft() const { return (timer + 29) / 30; }
    int Hold() const { return hold; }
    std::string Text() const {
        std::string s;
        if (p2) s = "P2 hearts " + std::to_string(*p2 / 16) + (*p2 % 16 ? "+" : "");
        if (p1_down)
            s += "\nP1 DOWN! " + std::to_string(SecondsLeft()) + " s - P2: come close and hold A" +
                 (hold ? " (" + std::to_string(hold * 100 / HoldTicks) + "%)" : "");
        if (p2_down)
            s += "\nP2 DOWN! " + std::to_string(SecondsLeft()) + " s - P1: come close and hold A" +
                 (hold ? " (" + std::to_string(hold * 100 / HoldTicks) + "%)" : "");
        return s;
    }

private:
    template <class M> Outcome GameOver(M& m) {
        p1_down = p2_down = false;
        hold = 0;
        timer = 0;
        let_die = true;
        Write(m, 0); // the game's own death and game over, at player 1's next update
        p2 = std::min(Revived, Max(m));
        return Outcome::GameOver;
    }
    template <class M> static int Health(M& m) { return static_cast<std::int16_t>(Get(m, HealthAt, 2).value_or(0)); }
    template <class M> static int Max(M& m) { return std::max<int>(16, static_cast<int>(Get(m, MaxAt, 2).value_or(0x30))); }
    template <class M> static void Write(M& m, int v) { Set(m, HealthAt, static_cast<U32>(std::max(v, 0)) & 0xffff, 2); }
    template <class M> static int Shadow(M& m, int real) { return std::max({real, std::min(Max(m), Floor), 1}); }

    std::optional<int> p2;
    int mine = 0, written = 0, p1_real = 0, hold = 0, in = 0;
    unsigned timer = 0;
    bool p1_down = false, p2_down = false, let_die = false;
};

class Aggro {
public:
    static constexpr U32 CallPC = 0x174db4, CallWord = 0xe12fff32, BackPC = 0x174db8, BackWord = 0xe1a02004;
    static constexpr U32 CallSVC = 0xfffb3e, BackSVC = 0xfffb3f, PlayerHead = 0x20dc;
    static constexpr U32 ItemActor = 0x0e; // En_Item00
    static U32 Instruction(U32 pc, U32 word) {
        if (pc == CallPC && word == CallWord) return 0xef000000 | CallSVC;
        if (pc == BackPC && word == BackWord) return 0xef000000 | BackSVC;
        return word;
    }
    // Before an actor's update: player 2 is "the player" for an enemy nearer to it.
    template <class M> void Before(M& m, U32 actor, U32 game, U32 player2, bool p1_down, bool p2_down) {
        swapped = false;
        if (!player2 || p2_down || !GuestPointer(actor, 0x150) || !GuestPointer(game, 0x2100)) return;
        const U32 category = Get(m, actor + 2, 1).value_or(0);
        const bool enemy = category == 5 || category == 9; // enemies, bosses
        const bool item = Get(m, actor, 2) == std::optional<U32>(ItemActor); // rupees, hearts, ammo on the ground
        if (!enemy && !item) return;
        const U32 player1 = m.Read(game + PlayerHead).value_or(0);
        if (!GuestPointer(player1, 0x150) || player1 == player2) return;
        const auto a = ActorPosition(m, actor), p1 = ActorPosition(m, player1), p2 = ActorPosition(m, player2);
        if (!a || !p1 || !p2) return;
        if (!p1_down && Distance(*a, *p2) >= Distance(*a, *p1)) return;
        m.Write(game + PlayerHead, player2);
        swapped = true;
        pickup = item;
        at = game;
        from = player1;
        to = player2;
        if (enemy) ++retargeted;
        const float dx = (*p2)[0] - (*a)[0], dy = (*p2)[1] - (*a)[1], dz = (*p2)[2] - (*a)[2];
        const float xz = std::sqrt(dx * dx + dz * dz);
        const int yaw = static_cast<int>(std::lround(std::atan2(dx, dz) * 32768.0 / 3.14159265358979323846));
        Set(m, actor + 0x96, static_cast<U32>(yaw) & 0xffff, 2);
        m.Write(actor + 0x98, std::bit_cast<U32>(xz * xz + dy * dy));
        m.Write(actor + 0x9c, std::bit_cast<U32>(xz));
        m.Write(actor + 0xa0, std::bit_cast<U32>(dy));
    }
    template <class M> void After(M& m) {
        if (!swapped) return;
        swapped = false;
        if (m.Read(at + PlayerHead) == std::optional<U32>(to)) m.Write(at + PlayerHead, from);
    }
    // Enemies that fought player 2 in the last finished frame (call Frame() once a frame).
    unsigned Retargeted() const { return shown; }
    void Frame() { shown = retargeted; retargeted = 0; }
    // Right after Before: an item on the ground nearer to player 2 (it takes it, into its wallet and hearts).
    bool Pickup() const { return swapped && pickup; }

private:
    bool swapped = false, pickup = false;
    U32 at = 0, from = 0, to = 0;
    unsigned retargeted = 0, shown = 0;
};

// The other Link's place on the top screen: x, y in -1..1 when visible;
// otherwise the direction to put an arrow on the screen's edge.
struct ScreenSpot {
    bool visible = false, front = false;
    float x = 0, y = 0, distance = 0;
};
inline std::atomic<bool> arrow_shown{false}, arrow_front{false};
// The view moved toward player 2 (world units), applied when the view's matrices are built.
inline std::array<std::atomic<float>, 3> camera_target{};
inline std::atomic<bool> camera_pull{true}; // the eye also backs away (both Links in sight)
inline std::atomic<float> arrow_x{0}, arrow_y{0}, arrow_distance{0};

// The live projection object (CameraLive's): fov +0x18, eye +0x28, target +0x34.
template <class M> std::optional<ScreenSpot> Project(M& m, const Vec3& point, const Vec3& from) {
    const auto object = m.Read(0x656b5c);
    if (!object || *object < 0x08000000 || *object > 0x3ffffd00 || (*object & 3)) return {};
    if (m.Read(*object + 8) != std::optional<U32>(400) || m.Read(*object + 16) != std::optional<U32>(240)) return {};
    const auto f = [&](U32 o) { return std::bit_cast<float>(m.Read(*object + o).value_or(0)); };
    const float fov = f(0x18);
    if (!std::isfinite(fov) || fov <= 1.f || fov >= 170.f) return {};
    Vec3 eye{f(0x28), f(0x2c), f(0x30)}, target{f(0x34), f(0x38), f(0x3c)};
    Vec3 fw{target[0] - eye[0], target[1] - eye[1], target[2] - eye[2]};
    const float fl = std::sqrt(fw[0] * fw[0] + fw[1] * fw[1] + fw[2] * fw[2]);
    if (!std::isfinite(fl) || fl < 1e-3f) return {};
    for (auto& v : fw) v /= fl;
    Vec3 right{-fw[2], 0, fw[0]}; // forward x up(0,1,0)
    const float rl = std::sqrt(right[0] * right[0] + right[2] * right[2]);
    if (rl < 1e-3f) return {};
    right[0] /= rl;
    right[2] /= rl;
    const Vec3 up{right[1] * fw[2] - right[2] * fw[1], right[2] * fw[0] - right[0] * fw[2],
                  right[0] * fw[1] - right[1] * fw[0]};
    const Vec3 v{point[0] - eye[0], point[1] - eye[1], point[2] - eye[2]};
    const float z = v[0] * fw[0] + v[1] * fw[1] + v[2] * fw[2];
    const float x = v[0] * right[0] + v[1] * right[1] + v[2] * right[2];
    const float y = v[0] * up[0] + v[1] * up[1] + v[2] * up[2];
    // The projection matrix (+0xBC, row-major 4x4) as the game built it, with
    // any FOV widening and the wide-screen aspect: [0] = 1/tan(h/2), [5] = 1/tan(v/2).
    float tv = std::tan(fov * 3.14159265f / 360.f), th = tv * 400.f / 240.f;
    // The 3DS matrix may be rotated a quarter turn: take each row's larger term.
    const float p0 = std::max(std::abs(f(0xbc)), std::abs(f(0xc0))), p5 = std::max(std::abs(f(0xcc)), std::abs(f(0xd0)));
    if (std::isfinite(p0) && std::isfinite(p5) && p0 > .05f && p5 > .05f && p0 < 20.f && p5 < 20.f) {
        th = 1.f / p0;
        tv = 1.f / p5;
        if (th < tv) std::swap(th, tv); // the wider one is horizontal
    }
    ScreenSpot s;
    s.distance = Distance(point, from);
    // x and y in units of the vertical half-height: the window's own aspect
    // (Dekui's wide screen shows more than the game's 5:3) decides what is visible.
    if (z > 1.f) {
        s.front = true;
        s.x = x / (z * tv);
        s.y = y / (z * tv);
        s.visible = std::abs(s.x) < .95f * th / tv && std::abs(s.y) < .95f;
    } else {
        // Behind the camera: point the arrow the way to turn.
        s.x = x >= 0 ? 100.f : -100.f;
        s.y = 100.f * y / (std::abs(x) + std::abs(z) + 1.f);
    }
    return s;
}
} // namespace MM3D::Coop
