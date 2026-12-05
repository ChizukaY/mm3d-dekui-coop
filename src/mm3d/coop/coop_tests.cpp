// Copyright 2026 Dekui co-op contributors
// SPDX-License-Identifier: GPL-2.0-or-later
#include <bit>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <unordered_map>
#include "mm3d/coop/coop.h"
#include "mm3d/coop/coop_config.h"
#include "mm3d/coop/coop_probe.h"
#include "mm3d/coop/coop_protocol.h"
#include "mm3d/coop/coop_puppet.h"

using namespace MM3D::Coop;

static void Require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

static PlayerState Sample() {
    PlayerState s;
    s.sequence = 0x01020304;
    s.scene = 0x6f;
    s.room = 2;
    s.form = 3;
    s.in_game = 1;
    s.paused = 0;
    s.day = 2;
    s.night = 1;
    s.time = 0xc000;
    s.health = 48;
    s.pos = {-123.5f, 40.25f, 1e5f};
    s.rot = {-32768, 0, 32767};
    s.facing = 0x8001;
    return s;
}

static void Protocol() {
    const auto s = Sample();
    const auto bytes = SerializeState(s);
    Require(bytes.size() == StateSize, "state size");
    Require(bytes.substr(0, 4) == "COOP", "magic is little-endian ASCII");
    Require(PeekType(bytes) == PacketType::State, "peek state");
    const auto back = DeserializeState(bytes);
    Require(back && *back == s, "state round trip");

    Require(!DeserializeState(bytes.substr(0, bytes.size() - 1)), "truncated state rejected");
    Require(!DeserializeState(bytes + "x"), "oversized state rejected");
    auto bad = bytes;
    bad[0] = 'X';
    Require(!DeserializeState(bad) && !PeekType(bad), "bad magic rejected");
    bad = bytes;
    bad[4] = char(Version + 1);
    Require(!DeserializeState(bad), "other version rejected");

    const auto hello = SerializeHello("Mehdi");
    Require(PeekType(hello) == PacketType::Hello, "peek hello");
    Require(DeserializeHello(hello) == std::optional<std::string>("Mehdi"), "hello round trip");
    Require(!DeserializeState(hello), "hello is not a state");
    Require(!DeserializeHello(bytes), "state is not a hello");
    const auto longer = SerializeHello(std::string(100, 'a'));
    Require(DeserializeHello(longer)->size() == MaxName, "name truncated");
    auto control = SerializeHello("a\nb");
    Require(DeserializeHello(control) == std::optional<std::string>("a?b"), "control chars replaced");
    control.pop_back();
    Require(!DeserializeHello(control), "truncated hello rejected");
    Require(!PeekType(std::string_view{}), "empty packet rejected");
}

static void ConfigParsing() {
    Require(ParseConfig("").mode == Mode::Off, "default off");
    const auto host = ParseConfig("[coop]\nmode = Host ; comment\nport=28000\nname= Link \n");
    Require(host.mode == Mode::Host && host.port == 28000 && host.name == "Link", "host config");
    const auto client = ParseConfig("mode=client\r\nhost=192.168.1.20\r\n");
    Require(client.mode == Mode::Client && client.host == "192.168.1.20" && client.port == 27500,
            "client config with CRLF");
    Require(ParseConfig("mode=client\nenabled=0\n").mode == Mode::Off, "disabled");
    Require(ParseConfig("mode=host\nport=99999\n").port == 27500, "invalid port ignored");
    Require(ParseConfig("mode=host\nport=abc\n").port == 27500, "non-numeric port ignored");
    Require(ParseConfig("mode=elsewhere\n").mode == Mode::Off, "unknown mode off");
}

struct Memory {
    std::unordered_map<U32, U32> words;
    std::optional<U32> Read(U32 at) const {
        const auto it = words.find(at);
        return it == words.end() ? std::nullopt : std::optional<U32>(it->second);
    }
    void Write(U32 at, U32 value) { words[at] = value; }
};

static void ProbeMemory() {
    constexpr U32 owner = 0x08100000, game = 0x08200000, player = 0x08400000;
    Memory m;
    m.words[Common + 0x0c] = 1;          // night
    m.words[Common + 0x14] = 3;          // day
    m.words[Common + 0x20] = 0x12348000; // time 0x8000 (noon) in the low half
    m.words[Common + 0x24] = 0x00040000; // save form Human at +0x26
    m.words[Health] = 48;                // 3 hearts
    auto off = Probe(m);
    Require(!off.in_game && off.day == 3 && off.night == 1 && off.time == 0x8000, "clock without play");
    Require(off.form == 4 && off.scene == 0xffff, "save form without play");
    Require(ClockText(off) == "Day 3 12:00" && off.health == 48, "clock text and health");

    m.words[StateOwner] = owner;
    m.words[owner + CurrentState] = game;
    m.words[game + StateType] = 0x0401; // another state
    Require(!Probe(m).in_game, "non-play state rejected");
    m.words[game + StateType] = 0xabcd0402;
    m.words[game + SceneOffset] = 0x0000006f;
    m.words[game + (PauseOffset & ~3u)] = 0x00000003;
    Require(!Probe(m).in_game, "missing player rejected");
    m.words[game + PlayerOffset] = player;
    m.words[player] = 0x05020000; // room 5, type 2, id 0
    m.words[player + 0x24] = std::bit_cast<U32>(1.5f);
    m.words[player + 0x28] = std::bit_cast<U32>(-2.0f);
    m.words[player + 0x2c] = std::bit_cast<U32>(300.f);
    m.words[player + 0x30] = 0x4000ffff;
    m.words[player + 0x34] = 0x00000010;
    m.words[player + 0x1fc] = 0x03000000; // Deku
    const auto s = Probe(m);
    Require(s.in_game && s.scene == 0x6f && s.room == 5 && s.form == 3 && s.paused == 3, "player fields");
    Require(s.pos[0] == 1.5f && s.pos[1] == -2.f && s.pos[2] == 300.f, "position");
    Require(s.rot[0] == -1 && s.rot[1] == 0x4000 && s.rot[2] == 0x10, "rotation");

    m.words[player] = 0x05030000; // not a Player actor
    Require(!Probe(m).in_game, "non-player actor rejected");
    m.words[player] = 0x05020000;
    m.words[player + 0x28] = std::bit_cast<U32>(std::numeric_limits<float>::quiet_NaN());
    Require(!Probe(m).in_game, "non-finite position rejected");
    m.words[game + PlayerOffset] = 0x08400002;
    Require(!Probe(m).in_game, "misaligned player rejected");
}

static void PuppetLifecycle() {
    constexpr U32 owner = 0x08100000, game = 0x08200000, player = 0x08400000, statue = 0x08500000;
    Memory m;
    m.words[StateOwner] = owner;
    m.words[owner + CurrentState] = game;
    m.words[game + StateType] = 0x0402;
    m.words[game + SceneOffset] = 0x6f;
    m.words[game + PlayerOffset] = player;
    m.words[player] = 0x00020000;
    PlayerState local = Probe(m);
    Require(local.in_game, "puppet fixture in game");
    PlayerState remote = local;
    remote.pos = {10.f, 20.f, 30.f};
    remote.facing = 0x4000;
    remote.form = 3;

    Puppet puppet;
    Require(!puppet.Update(m, local, std::nullopt), "no partner, no spawn");
    auto other = remote;
    other.scene = 0x10;
    Require(!puppet.Update(m, local, other), "other scene, no spawn");
    auto request = puppet.Update(m, local, remote);
    Require(request && request->lists == game + 0x20b0 && request->game == game &&
            request->id == 0x1f && request->param == 3 && request->ry == 0x4000 &&
            request->pos == remote.pos, "spawn request arguments");

    puppet.Spawned(m, *request, 0); // SpawnActor failed
    Require(!puppet.Actor() && puppet.Failures() == 1, "failed spawn recorded");
    for (int i = 0; i < 90; ++i) Require(!puppet.Update(m, local, remote), "cooldown after failure");
    request = puppet.Update(m, local, remote);
    Require(request.has_value(), "retry after cooldown");

    m.words[statue] = 0x0306001f; // room 3, type 6, id 0x1f
    m.words[statue + ActorFlags] = 0x11;
    m.words[statue + ActorUpdate] = 0x00300000;
    m.words[statue + ActorDraw] = 0x00300100;
    m.words[statue + 0x30] = 0;
    m.words[statue + 0xc0] = 0;
    puppet.Spawned(m, *request, statue);
    Require(puppet.Actor() == statue && puppet.Spawns() == 1, "spawn accepted");
    Require((m.words[statue] >> 24) == 0xff && m.words[statue + ActorFlags] == 0x10, "room kept, not targetable");

    remote.pos = {-5.f, 6.f, 7.5f};
    remote.facing = 0x8000;
    m.words[statue + ActorVelocity + 4] = std::bit_cast<U32>(-3.f);
    Require(!puppet.Update(m, local, remote), "no respawn while alive");
    Require(std::bit_cast<float>(m.words[statue + 0x24]) == -5.f &&
            std::bit_cast<float>(m.words[statue + 0x2c]) == 7.5f, "puppet moved");
    Require((m.words[statue + 0x30] >> 16) == 0x8000 && (m.words[statue + 0xc0] >> 16) == 0x8000, "puppet faces");
    Require(m.words[statue + ActorVelocity + 4] == 0, "velocity cleared");

    remote.form = 2; // partner changed form: replace the shell
    request = puppet.Update(m, local, remote);
    Require(m.words[statue + ActorUpdate] == 0 && m.words[statue + ActorDraw] == 0 && !puppet.Actor(), "killed");
    Require(request && request->param == 2, "respawn with new form");
    m.words[statue + ActorUpdate] = 0x00300000;
    m.words[statue + ActorDraw] = 0x00300100;
    puppet.Spawned(m, *request, statue);

    // Scene change frees all actors: forget without writing to the old pointer.
    local.scene = 0x20;
    m.words[game + SceneOffset] = 0x20;
    m.words[statue + ActorUpdate] = 0x00300000;
    Require(!puppet.Update(m, local, remote) && !puppet.Actor(), "forgotten on scene change");
    Require(m.words[statue + ActorUpdate] == 0x00300000, "old scene actor untouched");

    // Partner disconnects while visible: killed.
    local.scene = remote.scene = 0x20;
    request = puppet.Update(m, local, remote);
    m.words[statue] = 0x0306001f;
    puppet.Spawned(m, *request, statue);
    Require(puppet.Actor() == statue, "visible again");
    puppet.Update(m, local, std::nullopt);
    Require(!puppet.Actor() && m.words[statue + ActorUpdate] == 0, "killed on disconnect");
    Require(ShellParam(0) == 4 && ShellParam(1) == 1 && ShellParam(4) == 4, "fierce deity shown as human");
}

int main() {
    try {
        Protocol();
        ConfigParsing();
        ProbeMemory();
        PuppetLifecycle();
        if (const auto error = LoopbackSelfTest(27591); !error.empty())
            throw std::runtime_error("ENet loopback: " + error);
    } catch (const std::exception& e) {
        std::cerr << "FAIL: " << e.what() << '\n';
        return 1;
    }
    std::cout << "co-op tests passed\n";
    return 0;
}
