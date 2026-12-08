// Copyright 2026 Dekui co-op contributors
// SPDX-License-Identifier: GPL-2.0-or-later
#include <algorithm>
#include <bit>
#include <cctype>
#include <cmath>
#include <utility>
#include <vector>
#include <thread>
#include <atomic>
#include <chrono>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <unordered_map>
#include "mm3d/coop/coop.h"
#include "mm3d/coop/coop_config.h"
#include "mm3d/coop/coop_probe.h"
#include "mm3d/coop/coop_protocol.h"
#include "mm3d/coop/coop_puppet.h"
#include "mm3d/coop/coop_player2.h"
#include "mm3d/coop/coop_wallet.h"
#include "mm3d/coop/coop_team.h"
#include "mm3d/coop/coop_sync.h"
#include "mm3d/coop/coop_enemies.h"
#include "mm3d/coop/coop_skeleton.h"
#include "mm3d/coop/coop_warp.h"
#include "mm3d/lockstep.h"
#include "mm3d/coop/coop_resync.h"
#include "mm3d/simple_cheats.h"

using namespace MM3D::Coop;

static void Require(bool value, const std::string& message) {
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
    s.time_speed = -2;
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
    Require(DeserializeHello(hello) == Hello{"Mehdi", 0}, "hello round trip");
    Require(DeserializeHello(SerializeHello("Host", HelloSyncProgress))->flags == HelloSyncProgress, "hello flags");
    Require(!DeserializeState(hello), "hello is not a state");
    Require(!DeserializeHello(bytes), "state is not a hello");
    const auto longer = SerializeHello(std::string(100, 'a'));
    Require(DeserializeHello(longer)->name.size() == MaxName, "name truncated");
    auto control = SerializeHello("a\nb");
    Require(DeserializeHello(control)->name == "a?b", "control chars replaced");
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
    Require(ParseConfig("mode=join\n").mode == Mode::Client, "join is client");
    const auto defaults = ParseConfig("");
    Require(defaults.puppet && !defaults.sync_progress && defaults.show_status && !defaults.sync_time,
            "default toggles");

    // Round trip of everything the Co-op page saves.
    Config c;
    c.mode = Mode::Client;
    c.host = "ABCDE-FGHJK";
    c.port = 31000;
    c.name = "Tatl & Tael";
    c.puppet = false;
    c.sync_progress = true;
    c.show_status = false;
    c.sync_time = true;
    c.lockstep = true;
    c.lockstep_own_view = false;
    Require(ParseConfig(FormatConfig(c)) == c, "config round trip");
    Require(!defaults.lockstep && defaults.lockstep_own_view, "lockstep off, own view on by default");
    for (Mode mode : {Mode::Off, Mode::Host, Mode::Client}) {
        c.mode = mode;
        Require(ParseConfig(FormatConfig(c)).mode == mode, "mode round trip");
    }
    // Names that would break the ini file are cleaned.
    c.name = "  Bad;name#x\t";
    Require(ParseConfig(FormatConfig(c)).name == "Badnamex", "name cleaned");
    c.name = std::string(50, 'a');
    Require(ParseConfig(FormatConfig(c)).name.size() == 32, "name limited");
    c.name = ";;;";
    Require(ParseConfig(FormatConfig(c)).name == "Player", "empty name becomes Player");
}

static void JoinCodes() {
    const auto code = EncodeJoinCode("192.168.1.20", 27500);
    Require(code && code->size() == 11 && (*code)[5] == '-', "code shape");
    const auto back = DecodeJoinCode(*code);
    Require(back && back->host == "192.168.1.20" && back->port == 27500, "code round trip");
    // Fixed vector so the format never changes silently between builds.
    Require(*EncodeJoinCode("0.0.0.1", 1) == "00000-02001", "known vector " + *EncodeJoinCode("0.0.0.1", 1));
    Require(*EncodeJoinCode("255.255.255.255", 65535) == "7ZZZZ-ZZZZZ", "all ones");
    Require(!DecodeJoinCode("ZZZZZ-ZZZZZ"), "more than 48 bits rejected");
    for (const auto& [ip, port] : std::vector<std::pair<std::string, std::uint16_t>>{
             {"10.0.0.2", 27500}, {"100.64.12.7", 1}, {"26.1.2.3", 65535}, {"172.16.254.1", 28001}}) {
        const auto t = DecodeJoinCode(*EncodeJoinCode(ip, port));
        Require(t && t->host == ip && t->port == port, "round trip " + ip);
    }
    // Typing is forgiving: case, missing dash, spaces, O/I/L look-alikes.
    std::string lower = *code;
    for (auto& ch : lower) ch = char(std::tolower((unsigned char)ch));
    Require(DecodeJoinCode(lower) == back, "lower case");
    std::string nodash = code->substr(0, 5) + " " + code->substr(6);
    Require(DecodeJoinCode(nodash) == back, "space instead of dash");
    const auto zero = *EncodeJoinCode("0.0.0.1", 1);
    Require(DecodeJoinCode("OOOOO-O2OO1") == DecodeJoinCode(zero), "O read as 0");
    Require(!DecodeJoinCode("ABCD"), "short code");
    Require(!DecodeJoinCode("ABCDE-FGHJK-1"), "long code");
    Require(!DecodeJoinCode("ABCDE-FGH*K"), "bad char");
    Require(!DecodeJoinCode("00000-00000"), "port 0 rejected");
    Require(!EncodeJoinCode("192.168.1", 1) && !EncodeJoinCode("1.2.3.256", 1) && !EncodeJoinCode("a.b.c.d", 1),
            "bad IPs not encoded");

    // What the Join field accepts.
    Require(ParseJoinTarget(*code, 1) == back, "join target code");
    const auto ip = ParseJoinTarget(" 192.168.1.20 ", 27500);
    Require(ip && ip->host == "192.168.1.20" && ip->port == 27500, "join target ip");
    const auto ip_port = ParseJoinTarget("192.168.1.20:28000", 27500);
    Require(ip_port && ip_port->port == 28000, "join target ip:port");
    const auto name = ParseJoinTarget("my-pc.local", 27500);
    Require(name && name->host == "my-pc.local", "join target host name");
    Require(!ParseJoinTarget("", 1) && !ParseJoinTarget("1.2.3.4:0", 1) && !ParseJoinTarget("1.2.3.4:x", 1) &&
            !ParseJoinTarget("1.2.3.4:70000", 1) && !ParseJoinTarget("::1", 1) && !ParseJoinTarget("a b", 1),
            "bad join targets");
}

static void VersionCheck() {
    std::string old = SerializeHello("Old");
    old[4] = 2;
    Require(PeekVersion(old) == std::uint8_t(2), "old version seen");
    Require(!PeekType(old), "old packet not parsed");
    Require(PeekVersion(SerializeHello("New")) == Version, "current version");
    Require(!PeekVersion("hello"), "not a co-op packet");
    PlayerState s;
    s.day = 2; s.time = 0x4000;
    Require(ClockMinutes(s) == 2 * 1440 + 360, "clock minutes");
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
    m.words[MM3D::Coop::Common + 0x0c] = 1;          // night
    m.words[MM3D::Coop::Common + 0x14] = 3;          // day
    m.words[MM3D::Coop::Common + 0x20] = 0x12348000; // time 0x8000 (noon) in the low half
    m.words[MM3D::Coop::Common + 0x24] = 0x00040000; // save form Human at +0x26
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
    m.words[game + ActorListHeads + 6 * ActorListStride + 4] = statue; // first of its category
    m.words[statue + ActorNext] = 0;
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

    // The game deleted the shell itself: unlinked, its memory left as it was.
    m.words[game + ActorListHeads + 6 * ActorListStride + 4] = 0;
    m.words[statue + 0x24] = 0x12345678;
    request = puppet.Update(m, local, remote);
    Require(!puppet.Actor() && m.words[statue + 0x24] == 0x12345678 && m.words[statue + ActorUpdate] != 0,
            "deleted shell forgotten without writing to it");
    Require(request && request->param == 2, "respawned after the game deleted it");
    m.words[game + ActorListHeads + 6 * ActorListStride + 4] = statue;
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

    // Story events (weekEventReg at SaveData+0x1248): ORed, lost bits kept out,
    // only on the same day of the same cycle.
    {
        P::Snapshot x{}, y{};
        for (U32 i = 0; i < 55; ++i) x[P::Items + i] = y[P::Items + i] = P::NoItem;
        Require(P::WeekEvents + P::WeekEventCount <= P::SceneFlags + 0x1100 && P::WeekEvents > 0x1210,
                "event flags after the skulltula counter");
        y[0x124e] = 0x08; y[0x1287] = 0x04; x[0x1287] = 0x01;
        auto z = x;
        const auto changes = P::Merge(z, y);
        Require(changes.size() == 2 && z[0x124e] == 0x08 && z[0x1287] == 0x05, "story events ORed");
        auto consumed = P::NoneConsumed();
        auto before = x;
        before[0x124e] = 0x08;
        P::TrackConsumed(consumed, before, x); // e.g. cleared by the game
        auto kept = x;
        P::Merge(kept, y, consumed);
        Require(kept[0x124e] == 0 && kept[0x1287] == 0x05, "lost event bit not put back");
        P::Store(x, P::Day, 4, 2); P::Store(y, P::Day, 4, 2);
        P::Store(x, P::TotalDay, 4, 5); P::Store(y, P::TotalDay, 4, 5);
        Require(P::SameCycle(x, y), "same day, same cycle");
        P::Store(y, P::Day, 4, 1); P::Store(y, P::TotalDay, 4, 6);
        Require(!P::SameCycle(x, y), "partner reset the cycle");
    }
    // Scene flag table (SaveData+0x24C + scene*0x20): chests, switches, cleared
    // rooms and collectibles are merged, visited rooms are not, nor the scene in play.
    {
        P::Snapshot x{}, y{};
        for (U32 i = 0; i < 55; ++i) x[P::Items + i] = y[P::Items + i] = P::NoItem;
        Require(P::SceneEntry(0x07, P::SceneCollectibles) == 0x33c, "grotto collectible word (logged s06+18)");
        Require(P::SceneEntry(0x07, 0x18) == 0x344, "grotto rooms word (logged s07+00)");
        Require(P::SceneFlags + P::SceneCount * P::SceneStride <= P::SaveSize, "table inside the save");
        const auto put = [](P::Snapshot& s, U32 at, U32 v) { P::Store(s, at, 4, v); };
        put(y, P::SceneEntry(0x07, P::SceneCollectibles), 0x80); // grotto chest
        put(y, P::SceneEntry(0x1a, P::SceneChests), 0x01);
        put(y, P::SceneEntry(0x1a, 0x04), 0x05);                 // switches: merged
        put(y, P::SceneEntry(0x1a, 0x18), 0x03);                 // rooms: local only
        put(x, P::SceneEntry(0x1a, P::SceneChests), 0x10);
        const auto text = P::DescribeDifferences(x, y);
        Require(text.find("s07.collect:0>80") != std::string::npos && text.find("s1A.rooms:0>3") != std::string::npos,
                "scene words described: " + text);

        auto z = x;
        const auto changes = P::Merge(z, y);
        Require(changes.size() == 3, "three scene words merged");
        Require(P::Load(z, P::SceneEntry(0x07, P::SceneCollectibles), 4) == 0x80, "grotto chest merged");
        Require(P::Load(z, P::SceneEntry(0x1a, P::SceneChests), 4) == 0x11, "chest bits ORed");
        Require(P::Load(z, P::SceneEntry(0x1a, 0x04), 4) == 5 && P::Load(z, P::SceneEntry(0x1a, 0x18), 4) == 0,
                "switches merged, rooms stay local");
        Require(P::Merge(z, y).empty(), "merge is idempotent");

        // Not into the scene being played: the game rewrites it on exit.
        auto in_grotto = x;
        const auto skipped = P::Merge(in_grotto, y, P::NoneConsumed(), 0x07u);
        Require(P::Load(in_grotto, P::SceneEntry(0x07, P::SceneCollectibles), 4) == 0 && skipped.size() == 2,
                "current scene left alone");

        // A chest this player lost (Song of Time) is not put back...
        auto consumed = P::NoneConsumed();
        auto before = x, after = x;
        put(before, P::SceneEntry(0x07, P::SceneCollectibles), 0x80);
        P::TrackConsumed(consumed, before, after);
        auto reset = x;
        P::Merge(reset, y, consumed);
        Require(P::Load(reset, P::SceneEntry(0x07, P::SceneCollectibles), 4) == 0, "reset chest not refilled");
        // ...until the partner has lost it too and earns it again.
        auto partner_reset = y;
        put(partner_reset, P::SceneEntry(0x07, P::SceneCollectibles), 0);
        P::ForgetConsumed(consumed, partner_reset);
        auto again = x;
        P::Merge(again, y, consumed);
        Require(P::Load(again, P::SceneEntry(0x07, P::SceneCollectibles), 4) == 0x80, "earned again, merged");

        auto noisy = x;
        noisy[0x124] ^= 1; noisy[0x140] ^= 1; noisy[0x1a84] ^= 1;
        Require(P::Differences(x, noisy).empty(), "frame counters ignored");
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

static void HostSaveTransfer() {
    std::string save0(79384, '\0');
    for (std::size_t i = 0; i < save0.size(); ++i) save0[i] = char(i * 31 + 1);
    const std::vector<SaveFile> files{{"save0.bin", save0}, {"sub/x-1_2.bin", ""}};
    const auto bytes = SerializeSaveFiles(files);
    Require(PeekType(bytes) == PacketType::SaveFiles, "peek save files");
    Require(DeserializeSaveFiles(bytes) == files, "save files round trip");
    Require(DeserializeSaveFiles(SerializeSaveFiles({})) == std::vector<SaveFile>{}, "empty save list");
    for (const std::size_t at : {std::size_t(12), bytes.size() / 2, bytes.size() - 1}) {
        auto bad = bytes;
        bad[at] ^= 0x40;
        Require(!DeserializeSaveFiles(bad), "damaged save rejected at " + std::to_string(at));
    }
    Require(!DeserializeSaveFiles(bytes.substr(0, bytes.size() - 3)), "truncated save rejected");
    Require(!DeserializeSaveFiles(SerializeHello("x")), "hello is not a save");
    for (const char* path : {"../save0.bin", "a/../../b", "/abs", "C:/x", "a\\b", "", "a//b", "./a", "a/", "s p"})
        Require(!SafeSavePath(path) && !DeserializeSaveFiles(SerializeSaveFiles({{path, "x"}})),
                std::string("unsafe path accepted: ") + path);
    Require(SafeSavePath("save0.bin") && SafeSavePath("dir/sub/file-1.dat"), "safe paths");
    std::vector<SaveFile> many(MaxSaveFiles + 1, SaveFile{"f", "x"});
    Require(!DeserializeSaveFiles(SerializeSaveFiles(many)), "too many files rejected");
    Require(!DeserializeSaveFiles(SerializeSaveFiles({{"big", std::string(MaxSaveBytes + 1, 'a')}})),
            "too large save rejected");

    // Only the game's own save archive is redirected, and only while active.
    const std::string sd = "C:/Users/x/dekui/user/sdmc/Nintendo 3DS/00000000000000000000000000000000/"
                           "00000000000000000000000000000000/title/00040000/00125500/data/00000001/";
    const std::string coop = "C:/Users/x/dekui/user/coop/host-save/00000001/";
    Require(RedirectMount(sd, true, coop) == coop, "game save redirected");
    Require(RedirectMount(sd, false, coop) == sd, "own save when inactive");
    auto windows = sd;
    std::replace(windows.begin(), windows.end(), '/', '\\');
    Require(RedirectMount(windows, true, coop) == coop, "backslash path redirected");
    const std::string other = "C:/sdmc/Nintendo 3DS/0/0/title/00040000/00055d00/data/00000001/";
    Require(RedirectMount(other, true, coop) == other, "other game untouched");
    const std::string ext = "C:/sdmc/Nintendo 3DS/0/0/extdata/00000000/00125500/";
    Require(RedirectMount(ext, true, coop) == ext, "extdata untouched");
}
static void ClockRules() {
    namespace T = TimeRules;
    PlayerState me, host;
    me.in_game = host.in_game = 1;
    me.day = host.day = 2;
    me.time = 0x8000; // 12:00
    host.time = 0x8000 + 0x10000 / 1440 * 10; // 12:10
    auto d = T::Decide(me, host, 2u);
    Require(d.action == T::Action::Snap && (d.drift == 9 || d.drift == 10), "ten minutes behind: snap");
    host.time = 0x8000 + 0x10000 / 1440 * 1;
    Require(T::Decide(me, host, 2u).action == T::Action::None, "a minute apart: left alone");
    host.time = 0x8000 - 0x10000 / 1440 * 30;
    Require(T::Decide(me, host, 2u).action == T::Action::Snap && T::Decide(me, host, 2u).drift < 0, "ahead: snap back");
    me.time = 0xfff0; host.time = 0x0020; // across midnight, same day
    d = T::Decide(me, host, 2u);
    Require(d.action == T::Action::None && d.drift >= 0 && d.drift < 3, "midnight wraps");
    host.paused = 1;
    me.time = 0x4000; host.time = 0x6000;
    Require(T::Decide(me, host, 2u).action == T::Action::None, "not while paused");
    host.paused = 0;
    host.night = 1;
    Require(T::Decide(me, host, 2u).action == T::Action::None, "not across dawn or dusk");
    host.night = 0;
    host.day = 1;
    Require(T::Decide(me, host, 2u).action == T::Action::HostReset, "host played the Song of Time");
    host.day = 3;
    Require(T::Decide(me, host, 2u).action == T::Action::HostAhead, "host ahead");
    me.day = 1; host.day = 2;
    Require(T::Decide(me, host, 2u).action == T::Action::OwnReset, "my Song of Time");
    Require(T::Decide(me, host, std::nullopt).action == T::Action::HostAhead, "no history: host ahead");
}
static void PoseWireFormat() {
    namespace W = PoseWire;
    W::Pose pose;
    pose.form = 4;
    pose.frame = 123456;
    for (unsigned i = 0; i < W::HumanBones; ++i) {
        // A rotation about a tilted axis, scale 0.01 like Link's model, spread translations.
        const float a = 0.3f * i - 2.f, c = std::cos(a), s = std::sin(a);
        const float k = 0.01f * (i == 7 ? 1.5f : 1.f);
        W::Matrix m{c * k, -s * k, 0, 100.f + i * 3.5f,
                    s * k * 0.6f, c * k * 0.6f, -0.8f * k, -20.f + i,
                    s * k * 0.8f, c * k * 0.8f, 0.6f * k, 3000.f - i * 0.25f};
        pose.bones.push_back(m);
    }
    const auto body = W::Encode(pose);
    Require(body.size() == 22 + 26u * 26, "pose size");
    const auto back = W::Decode(body);
    Require(back && back->form == 4 && back->frame == 123456 && back->bones.size() == 26, "pose round trip");
    for (unsigned i = 0; i < 26; ++i)
        for (unsigned j = 0; j < 12; ++j) {
            const float want = pose.bones[i][j], got = back->bones[i][j];
            const float tolerance = j % 4 == 3 ? 1e-3f : 0.01f * 2e-3f;
            Require(std::abs(want - got) <= tolerance,
                    "pose bone " + std::to_string(i) + " value " + std::to_string(j) + ": " +
                        std::to_string(want) + " vs " + std::to_string(got));
        }
    Require(!W::Decode(body.substr(0, body.size() - 1)) && !W::Decode(body + "x"), "truncated pose rejected");
    auto nan = pose;
    nan.bones[3][5] = std::numeric_limits<float>::quiet_NaN();
    Require(W::Encode(nan).empty(), "pose with NaN not sent");
    Require(W::Encode(W::Pose{}).empty(), "empty pose not sent");
    const auto framed = SerializePayload(PacketType::Pose, body);
    Require(PeekType(framed) == PacketType::Pose, "pose packet type");
}
static void EventsAndAuthority() {
    namespace E = MM3D::Coop::Events;
    namespace P = MM3D::Coop::Progress;
    // Wire format.
    const E::Cycle cycle{2, 5};
    for (const E::Event& e : {E::Event{E::Keys{cycle, 3, -1}}, E::Event{E::Live{cycle, 0x1b, 0x80000001u, 0x40}},
                              E::Event{E::Warp{cycle, 0x8610, 0x1b, 0xfff0, E::WarpReason::Temple}}}) {
        const auto bytes = E::Encode(e);
        Require(E::Decode(bytes) == e, "event round trip");
        Require(!E::Decode(bytes.substr(0, bytes.size() - 1)), "short event rejected");
        Require(!E::Decode(bytes + "x"), "long event rejected");
    }
    Require(!E::Decode(E::Encode(E::Keys{cycle, 4, 1})), "fifth temple rejected");
    Require(!E::Decode(E::Encode(E::Keys{cycle, 0, 0})), "empty key change rejected");
    Require(!E::Decode(E::Encode(E::Live{cycle, 120, 1, 0})), "scene out of the table rejected");
    Require(PeekType(SerializePayload(PacketType::Event, E::Encode(E::Keys{cycle, 0, 1}))) == PacketType::Event,
            "event packet type");

    // Slots: the host's change wins on the joining side.
    P::Snapshot base{}, host{}, client{};
    for (auto* s : {&base, &host, &client}) for (P::U32 i = 0; i < 48; ++i) (*s)[P::Items + i] = P::NoItem;
    base[P::Items + 5] = 0x2a;   // both had a trade item
    host = base;
    client = base;
    host[P::Items + 5] = 0x2b;   // host traded it
    client[P::Items + 6] = 0x10; // client found something (left to Merge)
    auto joined = client;
    auto c = P::AdoptSlots(joined, host, base, true);
    Require(c.size() == 1 && joined[P::Items + 5] == 0x2b && joined[P::Items + 6] == 0x10, "joining side takes the host's slot");
    // Host side: the joining player's change is taken only where the host had not changed the slot.
    auto client2 = base;
    client2[P::Items + 5] = P::NoItem; // client handed the item over
    auto hosted = base;
    c = P::AdoptSlots(hosted, client2, base, false);
    Require(c.size() == 1 && hosted[P::Items + 5] == P::NoItem, "host takes the partner's change");
    hosted = host; // host traded meanwhile: the host keeps its own
    c = P::AdoptSlots(hosted, client2, base, false);
    Require(c.empty() && hosted[P::Items + 5] == 0x2b, "host keeps its own change");
    joined = client2; // and the joining side then follows the host
    P::AdoptSlots(joined, host, base, true);
    Require(joined[P::Items + 5] == 0x2b, "joining side follows the host after a conflict");

    // Keys: -1 counts as none.
    P::Snapshot keys{};
    keys[P::SmallKeys + 1] = 0xff;
    keys[P::SmallKeys + 2] = 3;
    Require(P::KeyCount(keys, 1) == 0 && P::KeyCount(keys, 2) == 3, "key counts");
    Require(P::KeyByte(-2) == 0 && P::KeyByte(150) == 99, "key byte clamped");

    // Live flags finder: the copy at +0x40 holds the saved bits (and more).
    namespace L = MM3D::Coop::Live;
    std::unordered_map<U32, U32> live;
    const auto reader = [&](U32 off) -> std::optional<U32> {
        const auto it = live.find(off);
        return it == live.end() ? 0u : it->second;
    };
    const U32 at = L::SearchBegin + 0x40;
    for (U32 o = L::SearchBegin; o < L::SearchEnd; o += 4) live[o] = 0xffffffffu; // never-matching noise elsewhere
    for (U32 o = L::SearchBegin + 0x80; o < L::SearchEnd; o += 4) live[o] = 0;
    live[at + L::Chest] = 0x5; live[at + L::Switch0] = 0x30; live[at + L::Switch1] = 0; live[at + L::Collect] = 0x2;
    live[at + 0x0c] = live[at + 0x10] = live[at + 0x14] = live[at + 0x18] = 0;
    L::Finder finder;
    const L::Reader read = reader;
    finder.Observe(read, {0x5, 0x30, 0, 0x2}, true);
    Require(!finder.Offset() || *finder.Offset() == at, "no wrong offset after one scene");
    live[at + L::Chest] = 0x1; live[at + L::Collect] = 0; live[at + L::Switch0] = 0x7;
    finder.Observe(read, {0x1, 0x7, 0, 0}, true);
    Require(finder.Offset() == at, "live flags found");
    live[at + L::Chest] = 0x3; // a chest opened while there: still the same copy
    finder.Observe(read, {0x1, 0x7, 0, 0}, false);
    Require(finder.Offset() == at, "kept while playing");
}

static void WarpDecisions() {
    namespace R = MM3D::Coop::WarpRules;
    using E = MM3D::Coop::Events::WarpReason;
    Require(R::Reason(0x46, 0x1b, 0) == E::Temple, "entering Woodfall Temple calls the partner");
    Require(!R::Reason(0x1b, 0x1b, 0), "moving inside a temple does not");
    Require(!R::Reason(0x16, 0x18, 0), "Stone Tower Temple turned over does not");
    Require(R::Reason(0x1b, 0x1f, 0) == E::Boss, "boss lair calls the partner");
    Require(R::Reason(0x6f, 0x6c, 0xfff1) == E::Cutscene, "entrance cutscene calls the partner");
    Require(!R::Reason(0x6f, 0x6c, 0), "plain scene change does not");
    MM3D::Coop::Events::Warp w;
    w.scene = 0x1b;
    R::Moment m;
    m.in_game = true;
    m.scene = 0x46;
    Require(!R::Blocked(m, w), "free to warp");
    for (auto change : {+[](R::Moment& x) { x.paused = true; }, +[](R::Moment& x) { x.busy = true; },
                        +[](R::Moment& x) { x.transition = true; }, +[](R::Moment& x) { x.dead = true; },
                        +[](R::Moment& x) { x.follow = false; }, +[](R::Moment& x) { x.scene = 0x1b; }}) {
        auto blocked = m;
        change(blocked);
        Require(R::Blocked(blocked, w).has_value(), "unsafe moment blocks the warp");
    }
}

static void PartnerForms() {
    using MM3D::Coop::PoseWire::SameFormClone;
    Require(SameFormClone(4, 4, 26) && !SameFormClone(4, 4, 28), "human partner needs human Link's 26 bones");
    Require(SameFormClone(3, 3, 19) && SameFormClone(1, 1, 30) && SameFormClone(2, 2, 28), "same form drawn");
    Require(!SameFormClone(3, 4, 26) && !SameFormClone(4, 1, 26), "other form keeps the statue");
    Require(!SameFormClone(0xff, 0xff, 26) && !SameFormClone(2, 2, 0) && !SameFormClone(2, 2, 65), "unknown rejected");

    using MM3D::Coop::PlayerSkeleton;
    constexpr U32 owner = 0x08100000, game = 0x08200000, player = 0x08400000, instance = 0x08600040;
    Memory m;
    m.words[MM3D::Coop::StateOwner] = owner;
    m.words[owner + MM3D::Coop::CurrentState] = game;
    m.words[game + MM3D::Coop::StateType] = 0x0402;
    m.words[game + MM3D::Coop::PlayerOffset] = player;
    m.words[player] = 0x00020000;
    m.words[player + 0x1234] = instance;
    Require(PlayerSkeleton::Find(m, player, instance) == PlayerSkeleton::Place{PlayerSkeleton::Kind::Pointer, 0x1234}, "pointer field found");
    Require(PlayerSkeleton::Find(m, player, player + 0x800) == PlayerSkeleton::Place{PlayerSkeleton::Kind::Inside, 0x800}, "inside the actor");
    Require(!PlayerSkeleton::Find(m, player, 0x08700000), "other skeleton not the Player's");
    m.words[0x08710010] = player;
    Require(PlayerSkeleton::Find(m, player, 0x08710000) == PlayerSkeleton::Place{PlayerSkeleton::Kind::Back, 0x10},
            "instance pointing back to the Player");
    m.words[player + 0x2000] = 0x08720000;
    m.words[0x08720008] = 0x08730000;
    Require(PlayerSkeleton::Find(m, player, 0x08730000) ==
                PlayerSkeleton::Place{PlayerSkeleton::Kind::Indirect, 0x2000, 8}, "pointer to a pointer");
    Require(PlayerSkeleton::Instance(m, player, {PlayerSkeleton::Kind::Indirect, 0x2000, 8}) == 0x08730000,
            "indirect instance read");

    for (auto& slot : MM3D::LinkPoseCapture::human_instances) slot = 0;
    MM3D::LinkPoseCapture::human_instances[0] = 0x08700000; // the human statue, say
    MM3D::LinkPoseCapture::human_instances[1] = instance;
    MM3D::Coop::PlayerState local;
    local.in_game = 1;
    local.form = 4;
    PlayerSkeleton skeleton;
    for (unsigned i = 0; i < 2 * PlayerSkeleton::ScanEvery + 2; ++i) skeleton.Tick(m, local, true);
    Require(skeleton.Found() == PlayerSkeleton::Place{PlayerSkeleton::Kind::Pointer, 0x1234}, "learned while human");
    Require(MM3D::LinkPoseCapture::player_instance.load() == instance, "human instance shared");
    local.form = 3; // Deku: a new skeleton in the same place
    m.words[player + 0x1234] = 0x08680000;
    Require(skeleton.Tick(m, local, true) == 0x08680000, "Deku skeleton followed");
    Require(skeleton.Tick(m, local, false) == 0 && MM3D::LinkPoseCapture::player_instance.load() == 0,
            "nothing shared when off");
    for (auto& slot : MM3D::LinkPoseCapture::human_instances) slot = 0;
}

static void OcarinaCheat() {
    namespace C = MM3D::SimpleCheats;
    Memory m;
    m.words[0x775354] = 0x030201ff; // no ocarina, bow, fire and ice arrows
    m.words[0x7753d0] = 0x0000000f; // four remains
    C::Apply(m, C::Ocarina);
    Require(m.words[0x775354] == 0x03020100 && m.words[0x7753d0] == 0xf, "ocarina only");
    m.words[0x775354] = 0x030201ff;
    C::Apply(m, C::OcarinaSongs);
    Require(m.words[0x775354] == 0x03020100 && m.words[0x7753d0] == 0x300f, "ocarina, Song of Time and Healing");
    Require(std::string(C::Labels[C::Ocarina]) == "Ocarina of Time", "cheat label");
}
static void LocalSecondPlayer() {
    namespace P = MM3D::LocalPlayer2;
    Require(P::Instruction(P::CallPC, P::CallWord) == (0xef000000u | P::CallSVC), "Player_UpdateCommon call hooked");
    Require(P::Instruction(P::CallPC, 0xe1a00000) == 0xe1a00000 && P::Instruction(P::CallPC + 4, P::CallWord) == P::CallWord,
            "other code untouched");
    P::enabled = false;
    Require(!P::Key(0x38, true, true) && P::keys.load() == 0, "keypad is player 1's when off");
    P::enabled = true;
    Require(!P::Key(0x38, false, true), "main-row 8 stays player 1's");
    Require(P::Key(0x38, true, true) && P::Key(0x36, true, true) && P::Key(0x01000005, true, true), "keypad 8, 6, Enter");
    const U32 k = P::keys.load();
    Require(P::Buttons(k) == P::A && P::StickX(k) == 1.f && P::StickY(k) == 1.f, "A held, moving up-right");
    P::PadBuilder pad;
    auto w = pad.Build(P::Buttons(k), P::StickX(k), P::StickY(k));
    const float x = std::bit_cast<float>(w[12]);
    Require(std::abs(x - 0.70710677f) < 1e-4f && std::bit_cast<float>(w[14]) > 42.f, "diagonal normalised");
    Require((w[2] & 0xffff) == P::A && (w[2] & P::StickRight) && (w[2] & P::StickUp) && w[3] == w[2] && w[4] == 0,
            "buttons held and newly pressed");
    Require((w[0] & 0xffff) == 42 && (w[0] >> 16) == 42, "s16 stick");
    Require(P::Key(0x01000005, true, false) && P::Key(0x38, true, false) && P::Key(0x36, true, false), "released");
    auto w2 = pad.Build(P::Buttons(P::keys.load()), 0, 0);
    Require(w2[2] == 0 && w2[3] == 0 && (w2[4] & P::A) && w2[6] == w[0] && w2[8] == w[2] &&
                std::bit_cast<float>(w2[16]) > 42.f, "released bits and last frame kept");
    P::Key(0x38, true, true);
    P::pad_buttons = P::B;
    P::pad_x = -0.8f;
    P::pad_y = 0.1f;
    auto in = P::Current();
    Require(in.buttons == P::B && in.x == -0.8f && in.y == 0.1f, "controller stick and buttons");
    P::pad_x = 0;
    P::pad_y = 0;
    in = P::Current();
    Require(in.buttons == P::B && in.y == 1.f, "keypad stick when the controller's is idle");
    P::pad_buttons = 0;
    P::enabled = false;
    P::Key(0x41, false, true);
    Require(P::keys.load() == 0, "keys cleared when off");
    P::SetController({});
    const unsigned generation = P::controller_generation.load();
    P::ControllerBinding gamepad;
    gamepad.stick = "engine:sdl";
    P::SetController(gamepad);
    P::SetController(gamepad);
    Require(P::controller_generation.load() == generation + 1 && P::Controller().stick == "engine:sdl",
            "controller change published once");

    {
        // Clone pose: a bone 10 in front (+z) of Link at (100,0,0) facing 0, moved to
        // (0,5,0) facing 0x4000 (a quarter turn): 10 along +x there.
        MM3D::CoopClone::WorldPose pose{7, {{1, 0, 0, 100, 0, 1, 0, 2, 0, 0, 1, 10}}};
        const auto moved = MM3D::Coop::SecondPlayer::Move(pose, {100, 0, 0}, 0, {0, 5, 0}, 0x4000);
        const auto& b = moved.bones[0];
        Require(moved.frame == 7 && std::abs(b[3] - 10) < 1e-3f && std::abs(b[7] - 7) < 1e-3f && std::abs(b[11]) < 1e-3f,
                "clone bone moved and turned");
        Require(std::abs(b[0]) < 1e-3f && std::abs(b[2] - 1) < 1e-3f && std::abs(b[8] + 1) < 1e-3f, "clone bone rotated");
    }
    {
        P::Zoom zoom;
        Require(!zoom.Apply(250, 100), "camera untouched when close");
        Require(zoom.Apply(250, 320) == std::optional<float>(430), "camera pulled back when apart");
        Require(zoom.Apply(430, 320) == std::optional<float>(430), "no feedback growth");
        Require(zoom.Apply(250, 9000) == std::optional<float>(750), "pull back capped");
        Require(!zoom.Apply(600, 50) && !zoom.active, "released when close again");
    }
    // Second Player: spawned once settled, then kept behind Link in the Player list.
    constexpr U32 owner = 0x08100000, game = 0x08200000, player = 0x08400000, second = 0x08600000;
    const U32 head = game + MM3D::Coop::ActorListHeads + 2 * MM3D::Coop::ActorListStride + 4;
    Memory m;
    m.words[StateOwner] = owner;
    m.words[owner + CurrentState] = game;
    m.words[game + StateType] = 0x0402;
    m.words[game + SceneOffset] = 0x6f;
    m.words[head] = player; // = PlayerOffset (0x20DC)
    m.words[player] = 0x00020000;
    m.words[player + 0x1c] = 0x0fff;
    m.words[game + 0xc528] = 0; // no scene change
    m.words[player + MM3D::Coop::ActorUpdate] = 0x1f9e80;
    PlayerState local = Probe(m);
    Require(local.in_game && head == game + PlayerOffset, "player 2 fixture");
    MM3D::Coop::SecondPlayer p2;
    Require(!p2.Update(m, local), "off: nothing spawned");
    P::enabled = true;
    std::optional<MM3D::Coop::SpawnRequest> r;
    for (unsigned i = 0; i < 200 && !r; ++i) r = p2.Update(m, local);
    Require(r && r->id == 0 && r->param == 0x0fff && r->game == game, "second Player requested with Link's params");
    // SpawnActor put it first.
    m.words[second] = 0x00020000;
    m.words[second + MM3D::Coop::ActorUpdate] = 0x1f9e80;
    m.words[second + MM3D::Coop::ActorNext] = player;
    m.words[player + 0x130] = second;
    m.words[head] = second;
    p2.Spawned(m, *r, second);
    Require(p2.Actor() == second && m.words[head] == player && m.words[player + 0x130] == 0 &&
                m.words[player + MM3D::Coop::ActorNext] == second && m.words[second + 0x130] == player &&
                m.words[second + MM3D::Coop::ActorNext] == 0, "second Link moved behind Link");
    Require(!p2.Update(m, local) && p2.Actor() == second, "kept while alive");
    P::enabled = false;
    p2.Update(m, local);
    Require(p2.Actor() == 0 && m.words[second + MM3D::Coop::ActorUpdate] == 0, "removed when turned off");
    p2.Spawned(m, *r, 0);
    Require(p2.Actor() == 0, "bad spawn result ignored");
}
static void SharedEnemies() {
    namespace E = MM3D::Coop::Events;
    namespace R = MM3D::Coop::EnemyRules;
    E::Enemy hit{{2, 5}, {0x1b, 0x0151, 0xff03, 4, {-120, 40, 3001}}, 3, false};
    for (const E::Event ev : {E::Event{hit}, E::Event{E::Enemy{{2, 5}, hit.key, 0, true}}}) {
        const auto back = E::Decode(E::Encode(ev));
        Require(back && *back == ev, "enemy event round trip");
    }
    auto bad = E::Encode(E::Event{hit});
    bad.back() = 2;
    Require(!E::Decode(bad), "enemy event with a bad killed byte rejected");

    Require(R::Decide(8, hit, false).life == std::optional<std::int8_t>(3) && !R::Decide(8, hit, false).remove,
            "partner's hit lowers health");
    Require(!R::Decide(2, hit, false).life, "health never raised");
    Require(!R::Decide(0, hit, false).life && !R::Decide(0, hit, false).remove, "dead or no health: untouched");
    E::Enemy kill{{2, 5}, hit.key, 0, true};
    Require(R::Decide(5, kill, false).remove && R::Decide(5, kill, false).life == std::optional<std::int8_t>(0),
            "killed enemy removed");
    Require(!R::Decide(40, kill, true).remove && R::Decide(40, kill, true).life == std::optional<std::int8_t>(0),
            "boss only lowered, never removed");
    E::Enemy below{{2, 5}, hit.key, -3, true};
    Require(R::Decide(5, below, false).life == std::optional<std::int8_t>(0), "negative health counts as 0");

    Memory m;
    constexpr U32 actor = 0x08900000;
    m.words[actor] = 0x04050151;             // room 4, category 5, id 0x151
    m.words[actor + 0x08] = std::bit_cast<U32>(-120.4f);
    m.words[actor + 0x0c] = std::bit_cast<U32>(39.6f);
    m.words[actor + 0x10] = std::bit_cast<U32>(3001.f);
    m.words[actor + 0x1c] = 0x0000ff03;     // params
    m.words[actor + 0xb8] = 0x08000000;     // life 8 at +0xBB
    m.words[actor + MM3D::Coop::ActorUpdate] = 0x00300000;
    MM3D::Coop::EnemySync sync;
    auto s = sync.Read(m, actor, false);
    Require(s && s->key.id == 0x151 && s->key.room == 4 && s->key.params == 0xff03 && s->life == 8 &&
                s->key.home == std::array<std::int16_t, 3>{-120, 40, 3001}, "enemy read from its actor");
    m.words[actor + MM3D::Coop::ActorUpdate] = 0;
    Require(!sync.Read(m, actor, false), "removed actor not read");
}
static void TeamPlay() {
    using namespace MM3D::Coop;
    using H = Hearts;
    Memory m;
    const auto health = [&] { return int(Get(m, H::HealthAt, 2).value_or(0)); };
    m.words[0x775310] = m.words[0x775314] = 0;
    Set(m, H::MaxAt, 0x50, 2); // 5 hearts
    Set(m, H::HealthAt, 0x50, 2);
    H h;
    // Player 2 starts with player 1's hearts; its damage is its own.
    h.BeginPlayer2(m);
    Require(health() == 0x50, "p2 sees its hearts");
    Set(m, H::HealthAt, 0x50 - 0x10, 2); // hit for a heart
    h.EndPlayer2(m);
    Require(health() == 0x50 && h.Player2Health() == 0x40, "p2 hurt, p1 not");
    // Player 1 at low health is shadowed: the game never sees less than 3 hearts.
    Set(m, H::HealthAt, 0x08, 2);
    h.BeginPlayer1(m, true);
    Require(health() == 0x30, "p1 shadowed");
    Set(m, H::HealthAt, 0x30 - 0x10, 2); // a lethal hit
    h.EndPlayer1(m);
    Require(h.Player1Down() && health() == 1, "p1 down, not dead");
    // Player 2 comes close and holds A for 2 s.
    const Vec3 a{0, 0, 0}, b{50, 0, 0}, far{900, 0, 0};
    for (unsigned i = 0; i + 1 < H::HoldTicks; ++i) h.Tick(m, a, b, false, true, true);
    Require(h.Player1Down(), "not yet");
    Require(h.Tick(m, a, b, false, true, true) == H::Outcome::Revived && !h.Player1Down() && health() == 0x30,
            "p1 revived with 3 hearts");
    // Too far: the hold does not count; the timer ends in a game over for player 1.
    Set(m, H::HealthAt, 0x10, 2);
    h.BeginPlayer1(m, true);
    Set(m, H::HealthAt, 0x30 - 0x20, 2);
    h.EndPlayer1(m);
    Require(h.Player1Down(), "down again");
    H::Outcome last = H::Outcome::None;
    for (unsigned i = 0; i < H::DownTicks && last == H::Outcome::None; ++i) last = h.Tick(m, a, far, false, true, true);
    Require(last == H::Outcome::GameOver && health() == 0, "game over when not revived");
    h.BeginPlayer1(m, true);
    Require(health() == 0, "the game's own death after a game over");
    h.EndPlayer1(m);
    // Player 2 down: back beside player 1 when the timer ends.
    Set(m, H::HealthAt, 0x50, 2);
    h.SetPlayer2Health(0x10);
    h.BeginPlayer2(m);
    Set(m, H::HealthAt, 0x30 - 0x10, 2);
    h.EndPlayer2(m);
    Require(h.Player2Down() && health() == 0x50, "p2 down, p1's hearts kept");
    last = H::Outcome::None;
    for (unsigned i = 0; i < H::DownTicks && last == H::Outcome::None; ++i) last = h.Tick(m, a, far, false, false, true);
    Require(last == H::Outcome::RespawnPlayer2 && h.Player2Health() == 0x30, "p2 back with 3 hearts");

    // A bottled fairy saves a player at 0 hearts.
    h.Reset();
    m.words[0x775384] = 0x16ff1212; // bottles 0..3 at +0x1A8: empty, empty, none, fairy
    m.words[0x775388] = 0xffffffff;
    Set(m, H::HealthAt, 0x10, 2);
    h.BeginPlayer1(m, true);
    Set(m, H::HealthAt, 0x30 - 0x20, 2);
    h.EndPlayer1(m);
    Require(!h.Player1Down() && health() == 0x50 && Get(m, 0x775387, 1) == std::optional<U32>(0x12),
            "fairy used: back with 8 hearts (5 max here)");

    // Enemies: the nearer Link is "the player" for one update.
    constexpr U32 game = 0x08200000, enemy = 0x08300000, p1 = 0x08400000, p2 = 0x08500000;
    const auto place = [&](U32 actor, float x, float z) {
        m.Write(actor + 0x24, std::bit_cast<U32>(x));
        m.Write(actor + 0x28, 0);
        m.Write(actor + 0x2c, std::bit_cast<U32>(z));
    };
    m.Write(enemy, 5 << 16); // category 5 in byte 2
    m.Write(enemy + 0x94, 0x12345678);
    place(enemy, 0, 0);
    place(p1, 300, 0);
    place(p2, 0, 100);
    m.Write(game + Aggro::PlayerHead, p1);
    Aggro aggro;
    aggro.Before(m, enemy, game, p2, false, false);
    Require(m.Read(game + Aggro::PlayerHead) == std::optional<U32>(p2), "enemy targets nearer p2");
    Require(std::bit_cast<float>(*m.Read(enemy + 0x9c)) == 100.f && Get(m, enemy + 0x96, 2) == std::optional<U32>(0),
            "distance and yaw to p2");
    aggro.After(m);
    Require(m.Read(game + Aggro::PlayerHead) == std::optional<U32>(p1), "player 1 back");
    aggro.Before(m, enemy, game, p2, false, true);
    Require(m.Read(game + Aggro::PlayerHead) == std::optional<U32>(p1), "down p2 ignored");
    aggro.After(m);
    m.Write(enemy, 0x0e | (8 << 16)); // a rupee on the ground nearer to player 2
    aggro.Before(m, enemy, game, p2, false, false);
    Require(aggro.Pickup() && m.Read(game + Aggro::PlayerHead) == std::optional<U32>(p2), "p2 picks it up");
    aggro.After(m);
    m.Write(enemy, 4 << 16); // an NPC
    aggro.Before(m, enemy, game, p2, false, false);
    Require(m.Read(game + Aggro::PlayerHead) == std::optional<U32>(p1), "not an enemy");
    Require(Aggro::Instruction(Aggro::CallPC, Aggro::CallWord) == (0xef000000 | Aggro::CallSVC) &&
                Aggro::Instruction(Aggro::BackPC, 0) == 0,
            "aggro hooks");

    // Wallet text round trip.
    Wallet w;
    w.rupees = 123;
    w.counts[1] = 30;
    Require(Wallet::Parse(w.Serialize()) == std::optional<Wallet>(w) && !Wallet::Parse("1 2 3"), "wallet file");
    std::cout << "PASS team play (hearts, revive, enemies, wallet)\n";
}
void LockstepReplay() {
    namespace P = MM3D::LocalPlayer2;
    namespace L = MM3D::Lockstep;
    P::enabled = true;
    L::Entry a{0x1, 10, -20, P::B, 0.5f, -1.f, 0}, b{0x2, 0, 0, P::Select, 0, 0, 1};
    L::Instance().ReplayFrom({a, b});
    std::uint32_t hex = 0x800; std::int16_t x = 99, y = 99;
    P::p1_join = true; // live input is ignored while replaying
    L::Pad(hex, x, y);
    Require(hex == 1 && x == 10 && y == -20 && P::Frame().buttons == P::B && P::Frame().x == 0.5f &&
                P::frame_joins.load() == 0, "replayed update 1");
    L::Pad(hex, x, y);
    Require(hex == 2 && P::Frame().buttons == P::Select && P::frame_joins.load() == 1, "replayed update 2");
    L::Pad(hex, x, y);
    Require(hex == 0 && P::Frame().buttons == 0 && L::Instance().Updates() == 3, "no input after the replay");
    P::enabled = false;
    P::p1_join = false;
    std::cout << "PASS lockstep input replay\n";
}
void LockstepResyncFlow() {
    namespace L = MM3D::Lockstep;
    namespace R = MM3D::Lockstep::Resync;
    // Messages.
    const std::vector<R::Region> regions{{0x00600000, 0x2000}, {0x08000000, 0x3000}};
    Require(R::Pages(regions) == 5 && R::Address(regions, 1) == std::optional<std::uint32_t>(0x00601000) &&
                R::Address(regions, 2) == std::optional<std::uint32_t>(0x08000000) && !R::Address(regions, 5),
            "page numbers");
    Require(!R::Wanted(0x00000000, 0x1000) && !R::Wanted(0x08000800, 0x1000) && R::Wanted(0x0FFFC000, 0x4000) &&
                R::Wanted(0x30000000, 0x1000) && !R::Wanted(0x40000000, 0x1000),
            "regions: whole pages of the game's address space");
    const R::Hashes h{77, regions, {1, 2, 3, 4, 5}};
    const auto back = R::DecodeHashes(R::Encode(h));
    Require(back && back->update == 77 && back->regions == regions && back->pages == h.pages, "hash list round trip");
    Require(!R::DecodeHashes(R::Encode(h).substr(0, 30)), "short hash list rejected");
    const auto need = R::Differing(h.pages, {1, 9, 3, 4, 8});
    Require(need == std::vector<std::uint32_t>{1, 4}, "differing pages");
    const auto need_back = R::DecodeNeed(R::EncodeNeed(77, need));
    Require(need_back && need_back->first == 77 && need_back->second == need, "page list round trip");
    std::vector<std::uint8_t> memory(5 * R::PageSize);
    for (std::size_t i = 0; i < memory.size(); ++i) memory[i] = static_cast<std::uint8_t>(i / R::PageSize + 1);
    std::vector<std::pair<std::uint32_t, char>> seen;
    Require(R::ForEachPage(R::PagesRaw(need, memory), [&](std::uint32_t p, std::string_view b) {
                seen.push_back({p, b.size() == R::PageSize ? b[0] : char(0)});
            }) && seen == std::vector<std::pair<std::uint32_t, char>>{{1, 2}, {4, 5}},
            "pages carried");
    Require(!R::ForEachPage(std::string("xyz"), [](std::uint32_t, std::string_view) {}), "damaged pages rejected");

    // The host's request reaches both PCs at the same input update.
    L::Net host, client;
    host.Want(true);
    client.Want(true);
    host.Start(true, 3);
    client.Start(false, 3);
    std::atomic<bool> pumping{true};
    std::thread pump([&] {
        while (pumping) {
            for (const auto& b : host.TakeOutgoing()) client.Receive(b);
            for (const auto& b : client.TakeOutgoing()) host.Receive(b);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    });
    std::vector<std::uint64_t> due_host, due_client;
    std::vector<L::Entry> on_host, on_client;
    std::thread joining([&] {
        for (std::uint64_t u = 1; u <= 40; ++u) {
            on_client.push_back(*client.Exchange(u, L::Half{}));
            if (client.TakeResyncDue()) due_client.push_back(u);
        }
    });
    for (std::uint64_t u = 1; u <= 40; ++u) {
        if (u == 10) {
            host.LocalHash(60, 1);
            client.LocalHash(60, 2); // a desync: the host asks for a resync
        }
        on_host.push_back(*host.Exchange(u, L::Half{8, 0, 0, 0}));
        if (host.TakeResyncDue()) due_host.push_back(u);
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    joining.join();
    Require(!due_host.empty() && due_host == due_client && due_host.size() == 1, "resync at one update on both PCs");
    Require(on_host == on_client && on_host[due_host[0] - 1].hex == 8, "the request bit is not a button");
    // The game threads exchange the pages.
    std::thread client_side([&] {
        const auto s = client.WaitFor('S', std::chrono::milliseconds(2000));
        Require(s && R::DecodeHashes(*s), "page hashes received");
        client.Post(R::EncodeNeed(60, {0}));
        Require(client.WaitFor('P', std::chrono::milliseconds(2000)).has_value(), "pages received");
        client.ResyncDone(60, 5, true);
    });
    host.Post(R::Encode(R::Hashes{60, {{0x00600000, 0x1000}}, {42}}));
    const auto n = host.WaitFor('N', std::chrono::milliseconds(2000));
    Require(n && R::DecodeNeed(*n) && R::DecodeNeed(*n)->second.size() == 1, "page list received");
    host.Post(R::EncodePages(60, "packed"));
    client_side.join();
    host.ResyncDone(60, 5, true);
    pumping = false;
    pump.join();
    Require(host.Resyncs() == 1 && client.Resyncs() == 1 && host.Status().find("1 resync (last 5 ms)") != std::string::npos,
            "resync counted");
    std::cout << "PASS lockstep resync (request in the pads, page messages)\n";
}

void LockstepExchange() {
    namespace L = MM3D::Lockstep;
    L::Net host, client;
    host.Want(true);
    client.Want(true);
    host.Start(true, 3);
    client.Start(false, 3);
    std::atomic<bool> pumping{true};
    std::thread pump([&] {
        while (pumping) {
            for (const auto& b : host.TakeOutgoing()) client.Receive(b);
            for (const auto& b : client.TakeOutgoing()) host.Receive(b);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    });
    std::vector<L::Entry> on_host, on_client;
    std::thread joining([&] {
        for (std::uint64_t u = 1; u <= 200; ++u) {
            const L::Half pad{(u % 7 == 0) ? 1u : 0u, static_cast<std::int16_t>(-int(u % 100)), 5, 0};
            on_client.push_back(*client.Exchange(u, pad));
        }
    });
    for (std::uint64_t u = 1; u <= 200; ++u) {
        const L::Half pad{(u % 5 == 0) ? 2u : 0u, static_cast<std::int16_t>(u % 150), 0, std::uint32_t(u / 50)};
        on_host.push_back(*host.Exchange(u, pad));
    }
    joining.join();
    for (std::uint64_t g = 60; g <= 300; g += 60) {
        host.LocalHash(g, g * 3);
        client.LocalHash(g, g == 240 ? 1 : g * 3);
    }
    for (int i = 0; i < 3; ++i) {
        for (const auto& b : host.TakeOutgoing()) client.Receive(b);
        for (const auto& b : client.TakeOutgoing()) host.Receive(b);
    }
    pumping = false;
    pump.join();
    Require(on_host == on_client, "both PCs use the same pads");
    Require(on_host[2] == L::Entry{} && on_host[3].hex == 0 && on_host[7].hex == 2 && on_host[9].p2 == 1 &&
                on_host[3].x == 1 && on_host[3].p2x == -1 / L::StickRange,
            "pads are used 3 updates later, host as player 1, joining as player 2");
    Require(host.Matched() == 4 && host.FirstDesync() == std::optional<std::uint64_t>(240) &&
                client.FirstDesync() == std::optional<std::uint64_t>(240),
            "hash checks find the desync");
    Require(host.Status().find("back in step after a desync at game update 240 (1 checks differ)") != std::string::npos,
            "status: in step again, desync remembered");
    // Rand_Seed's new seed comes from the old one (the game's own generator step).
    Require(L::NextSeed(0) == 0x3c6ef35f && L::NextSeed(1) == 0x3c6ef35f + 0x19660d, "seed from the old seed");
    std::cout << "PASS lockstep exchange (pads, delay, desync check)\n";
}
void RemotePlayer2Pad() {
    namespace P = MM3D::LocalPlayer2;
    P::SetRemote(P::B, -1.f, 0.5f);
    const auto in = P::Current();
    Require((in.buttons & P::B) && in.x == -1.f && in.y == 0.5f, "remote pad drives player 2");
    P::remote_ms = 0;
    Require(!(P::Current().buttons & P::B), "stale remote pad ignored");
    std::cout << "PASS remote pad for player 2\n";
}
int main() {    try {
        EventsAndAuthority();
        WarpDecisions();
        PartnerForms();
        OcarinaCheat();
        SharedEnemies();
        LocalSecondPlayer();
        TeamPlay();
        RemotePlayer2Pad();
        LockstepReplay();
        LockstepExchange();
        LockstepResyncFlow();
        Protocol();
        ConfigParsing();
        JoinCodes();
        VersionCheck();
        ProbeMemory();
        PuppetLifecycle();
        ProgressMerge();
        HostSaveTransfer();
        ClockRules();
        PoseWireFormat();
        if (const auto error = LoopbackSelfTest(27591); !error.empty())
            throw std::runtime_error("ENet loopback: " + error);
        if (const auto error = SessionSelfTest(27600); !error.empty())
            throw std::runtime_error("Session: " + error);
    } catch (const std::exception& e) {
        std::cerr << "FAIL: " << e.what() << '\n';
        return 1;
    }
    std::cout << "co-op tests passed\n";
    return 0;
}
