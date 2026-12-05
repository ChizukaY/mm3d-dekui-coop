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

static void ProgressMerge() {
    namespace P = MM3D::Coop::Progress;
    P::Snapshot a{}, b{};
    for (U32 i = 0; i < 55; ++i) a[P::Items + i] = b[P::Items + i] = P::NoItem;
    a[P::Items + 1] = 1;                        // bow on A
    b[P::Items + 2] = 2;                        // fire arrows on B
    b[P::Items + 1] = 1;
    b[P::Masks + 0] = 0x32;                     // a mask on B
    b[P::Bottles + 3] = 0x20;                   // B has a bottle with something in it
    P::Store(a, P::Upgrades, 4, (1u << 0) | (2u << 3) | (1u << 12));
    P::Store(b, P::Upgrades, 4, (3u << 0) | (1u << 3) | (1u << 20) | (1u << 6)); // pad bit ignored
    P::Store(a, P::Quest, 4, (1u << 6) | (2u << 28));                 // sonata, 2 pieces
    P::Store(b, P::Quest, 4, (1u << 0) | (1u << 11) | (1u << 28));    // Odolwa, Saria (ignored), 1 piece
    P::Store(a, P::HealthMax, 2, 0x50);
    P::Store(b, P::HealthMax, 2, 0x50);
    a[P::SwordShield] = 0x11; b[P::SwordShield] = 0x02; P::Store(b, P::RazorHp, 2, 100);
    P::Store(b, P::OwlStatues, 2, 0x0101);
    b[P::MagicUnlocked] = 1; b[P::Defence] = 1;
    b[P::DungeonItems + 0] = 0x06; a[P::DungeonItems + 0] = 0x01; b[P::DungeonItems + 1] = 0x80;
    b[P::SmallKeys] = 5; b[P::Rupees] = 99; b[P::ItemCounts] = 30;

    auto merged = a;
    const auto changes = P::Merge(merged, b);
    Require(!changes.empty(), "merge produced changes");
    Require(merged[P::Items + 1] == 1 && merged[P::Items + 2] == 2, "item filled, existing kept");
    Require(merged[P::Masks] == 0x32, "mask filled");
    Require(merged[P::Bottles + 3] == P::EmptyBottle, "bottle granted empty");
    const U32 up = P::Load(merged, P::Upgrades, 4);
    Require((up & 7) == 3 && ((up >> 3) & 7) == 2 && ((up >> 12) & 3) == 1 && ((up >> 20) & 7) == 1 &&
            !(up & (1u << 6)), "upgrades max per field");
    const U32 quest = P::Load(merged, P::Quest, 4);
    Require((quest & 0x41) == 0x41 && !(quest & (1u << 11)) && (quest >> 28) == 2, "quest OR, pieces kept");
    Require(merged[P::SwordShield] == 0x12 && P::Load(merged, P::RazorHp, 2) == 100, "best sword+shield, razor hp");
    Require(P::Load(merged, P::OwlStatues, 2) == 0x0101 && merged[P::MagicUnlocked] == 1 && merged[P::Defence] == 1,
            "owls, magic, defence");
    Require(merged[P::DungeonItems] == 0x07 && merged[P::DungeonItems + 1] == 0, "map/compass/boss key OR only");
    Require(merged[P::SmallKeys] == 0 && merged[P::Rupees] == 0 && merged[P::ItemCounts] == 0, "local-only fields untouched");
    auto again = merged;
    Require(P::Merge(again, b).empty(), "merge is idempotent");
    auto reverse = b;
    P::Merge(reverse, a);
    Require(reverse[P::Items + 1] == 1 && (P::Load(reverse, P::Quest, 4) & 0x41) == 0x41, "merge is symmetric for union");

    // Heart containers: more containers wins and brings its piece count.
    P::Store(b, P::HealthMax, 2, 0x60);
    merged = a;
    P::Merge(merged, b);
    Require(P::Load(merged, P::HealthMax, 2) == 0x60 && (P::Load(merged, P::Quest, 4) >> 28) == 1, "health max + pieces");
    // Never lowers.
    auto low = b;
    P::Store(low, P::HealthMax, 2, 0x30);
    low[P::SwordShield] = 0;
    merged = a;
    P::Merge(merged, low);
    Require(P::Load(merged, P::HealthMax, 2) == 0x50 && merged[P::SwordShield] == 0x11, "nothing lowered");

    // Consumed items are not handed back by the partner.
    auto before = a, after = a;
    after[P::Items + 1] = P::NoItem;
    auto consumed = P::NoneConsumed();
    P::TrackConsumed(consumed, before, after);
    merged = after;
    P::Merge(merged, b, consumed);
    Require(merged[P::Items + 1] == P::NoItem, "consumed item not refilled");
    after[P::Items + 1] = 1;
    P::TrackConsumed(consumed, merged, after);
    Require(consumed[1] == P::NoItem, "tombstone cleared when slot refilled");

    // Diff logging ignores volatile bytes.
    auto c = a;
    c[0x20] ^= 0xff; c[P::HealthNow] ^= 1; c[P::Rupees] ^= 1; c[P::ItemCounts] ^= 1;
    Require(P::Differences(a, c).empty(), "volatile bytes ignored");
    c[0x1000] = 1; c[0x1002] = 1; c[0x1010] = 1;
    const auto ranges = P::Differences(a, c);
    Require(ranges.size() == 2 && ranges[0] == std::pair<U32, U32>{0x1000, 0x1003}, "nearby bytes grouped");
    Require(P::DescribeDifferences(a, c).find("2 differing") == 0, "description");

    // Chest flags per scene (SaveData+0x264 + scene*0x20): OR, unless locally reset.
    {
        P::Snapshot x{}, y{};
        for (U32 i = 0; i < 55; ++i) x[P::Items + i] = y[P::Items + i] = P::NoItem;
        Require(P::SceneFlags + 0x1a * P::SceneStride == 0x5a4, "chest seen in play maps to scene 0x1a");
        x[0x5a4] = 0x01; y[0x5a4] = 0x03; y[0x1044] = 0x10; y[0x1048] = 0xff; // +4 is not merged
        auto z = x;
        const auto chest = P::Merge(z, y);
        Require(z[0x5a4] == 0x03 && z[0x1044] == 0x10 && z[0x1048] == 0, "chest words OR-merged only");
        Require(chest.size() == 2 && chest[0].field == "scene 0x1a opened chests", "chest change named");
        auto reset = P::NoneConsumed();
        auto after_song = z;
        after_song[0x5a4] = 0x01; // Song of Time closed the chest again
        P::TrackConsumed(reset, z, after_song);
        auto w = after_song;
        P::Merge(w, y, reset);
        Require(w[0x5a4] == 0x01, "reset chest not reopened by partner");
        after_song[0x5a4] = 0x03;  // opened again locally
        P::TrackConsumed(reset, w, after_song);
        Require(reset.chests[0x1a] == 0, "tombstone cleared when reopened");
        auto noisy = x;
        noisy[0x124] ^= 1; noisy[0x140] ^= 1; noisy[0x1a84] ^= 1;
        Require(P::Differences(x, noisy).empty(), "frame counters ignored");
        Require(P::DescribeDifferences(x, y).find("[scene 0x1a +0x00]") != std::string::npos, "scene annotated");
    }

    // Wire format and guest write-back.
    const auto wire = SerializePayload(PacketType::Progress, P::Bytes(b));
    Require(PeekType(wire) == PacketType::Progress, "progress packet type");
    const auto payload = DeserializePayload(PacketType::Progress, wire);
    Require(payload && P::FromBytes(*payload) == b, "progress round trip");
    Require(!P::FromBytes(payload->substr(1)), "short snapshot rejected");
    Memory m;
    for (U32 i = 0; i < P::SaveSize; i += 4) m.words[P::SaveBase + i] = 0;
    m.words[P::SaveBase + P::Items] = 0xffffffff;
    auto captured = P::Capture(m);
    Require(captured && (*captured)[P::Items] == 0xff, "capture");
    merged = *captured;
    P::Snapshot give = merged;
    give[P::Items + 2] = 2;
    const auto writes = P::Merge(merged, give);
    P::Apply(m, writes);
    Require(m.words[P::SaveBase + P::Items] == 0xff02ffffu, "apply writes only the changed byte");
}

int main() {
    try {
        Protocol();
        ConfigParsing();
        ProbeMemory();
        PuppetLifecycle();
        ProgressMerge();
        if (const auto error = LoopbackSelfTest(27591); !error.empty())
            throw std::runtime_error("ENet loopback: " + error);
    } catch (const std::exception& e) {
        std::cerr << "FAIL: " << e.what() << '\n';
        return 1;
    }
    std::cout << "co-op tests passed\n";
    return 0;
}
