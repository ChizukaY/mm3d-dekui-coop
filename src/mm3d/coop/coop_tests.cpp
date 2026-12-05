// Copyright 2026 Dekui co-op contributors
// SPDX-License-Identifier: GPL-2.0-or-later
#include <bit>
#include <cctype>
#include <cmath>
#include <utility>
#include <vector>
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
    Require(ParseConfig(FormatConfig(c)) == c, "config round trip");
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

    // Scene flag table (SaveData+0x24C + scene*0x20): chests and collectibles
    // are merged, switches and visited rooms are not, nor the scene in play.
    {
        P::Snapshot x{}, y{};
        for (U32 i = 0; i < 55; ++i) x[P::Items + i] = y[P::Items + i] = P::NoItem;
        Require(P::SceneEntry(0x07, P::SceneCollectibles) == 0x33c, "grotto collectible word (logged s06+18)");
        Require(P::SceneEntry(0x07, 0x18) == 0x344, "grotto rooms word (logged s07+00)");
        Require(P::SceneFlags + P::SceneCount * P::SceneStride <= P::SaveSize, "table inside the save");
        const auto put = [](P::Snapshot& s, U32 at, U32 v) { P::Store(s, at, 4, v); };
        put(y, P::SceneEntry(0x07, P::SceneCollectibles), 0x80); // grotto chest
        put(y, P::SceneEntry(0x1a, P::SceneChests), 0x01);
        put(y, P::SceneEntry(0x1a, 0x04), 0x05);                 // switches: local only
        put(y, P::SceneEntry(0x1a, 0x18), 0x03);                 // rooms: local only
        put(x, P::SceneEntry(0x1a, P::SceneChests), 0x10);
        const auto text = P::DescribeDifferences(x, y);
        Require(text.find("s07.collect:0>80") != std::string::npos && text.find("s1A.rooms:0>3") != std::string::npos,
                "scene words described: " + text);

        auto z = x;
        const auto changes = P::Merge(z, y);
        Require(changes.size() == 2, "two scene words merged");
        Require(P::Load(z, P::SceneEntry(0x07, P::SceneCollectibles), 4) == 0x80, "grotto chest merged");
        Require(P::Load(z, P::SceneEntry(0x1a, P::SceneChests), 4) == 0x11, "chest bits ORed");
        Require(P::Load(z, P::SceneEntry(0x1a, 0x04), 4) == 0 && P::Load(z, P::SceneEntry(0x1a, 0x18), 4) == 0,
                "switches and rooms stay local");
        Require(P::Merge(z, y).empty(), "merge is idempotent");

        // Not into the scene being played: the game rewrites it on exit.
        auto in_grotto = x;
        const auto skipped = P::Merge(in_grotto, y, P::NoneConsumed(), 0x07u);
        Require(P::Load(in_grotto, P::SceneEntry(0x07, P::SceneCollectibles), 4) == 0 && skipped.size() == 1,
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

int main() {
    try {
        Protocol();
        ConfigParsing();
        JoinCodes();
        VersionCheck();
        ProbeMemory();
        PuppetLifecycle();
        ProgressMerge();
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
