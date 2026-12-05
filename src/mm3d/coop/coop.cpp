// Copyright 2026 Dekui co-op contributors
// SPDX-License-Identifier: GPL-2.0-or-later
#include "mm3d/coop/coop.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <sstream>
#include <thread>
#include <enet/enet.h>
#include <fmt/format.h>

#include "common/file_util.h"
#include "common/logging/log.h"
#include "mm3d/coop/coop_config.h"

namespace MM3D::Coop {
namespace {
using Clock = std::chrono::steady_clock;
constexpr enet_uint8 ReliableChannel = 0, StateChannel = 1;

bool TraceEnabled() {
    const char* v = std::getenv("DEKUI_COOP_TRACE");
    return v && *v && *v != '0';
}

std::string ConfigPath() {
    return FileUtil::GetUserPath(FileUtil::UserPath::ConfigDir) + "coop.ini";
}

Config LoadConfig() {
    std::ifstream file(ConfigPath());
    if (!file) return {};
    std::stringstream text;
    text << file.rdbuf();
    return ParseConfig(text.str());
}

class Session {
public:
    ~Session() { Stop(); }

    void Begin(const Config& c) {
        loaded = true;
        config = c;
        if (config.mode != Mode::Off) {
            Start();
            active = true;
        }
    }

    std::optional<PlayerState> Remote() {
        std::scoped_lock lock{mutex};
        return remote_valid ? std::optional<PlayerState>(remote) : std::nullopt;
    }

    // Remote state for the puppet: only while connected and recently updated.
    std::optional<PlayerState> FreshRemote() {
        if (!active || !config.puppet) return {};
        std::scoped_lock lock{mutex};
        if (!remote_valid || Clock::now() - remote_time > std::chrono::seconds(2)) return {};
        return remote;
    }

    void SetPuppet(std::uint32_t actor, unsigned spawns, unsigned failures) {
        std::scoped_lock lock{mutex};
        puppet_actor = actor; puppet_spawns = spawns; puppet_failures = failures;
    }

    void Update(const PlayerState& state) {
        if (!loaded) {
            trace = TraceEnabled();
            const auto c = LoadConfig();
            LOG_INFO(Core_ARM11, "Co-op: config {} mode={} host={} port={} name={} trace={}",
                     ConfigPath(), ModeName(c.mode), c.host, c.port, c.name, trace);
            Begin(c);
        }
        PlayerState local = state;
        local.sequence = ++sequence;
        {
            std::scoped_lock lock{mutex};
            this->local = local;
            local_valid = true;
        }
        if (trace) Trace(local);
    }

    std::string Text() {
        if (!active) return {};
        std::scoped_lock lock{mutex};
        std::string text = fmt::format("Co-op {} {}:{} - {}", ModeName(config.mode),
            config.mode == Mode::Host ? std::string("port") : config.host, config.port, status);
        if (local_valid) text += "\nMe: " + Describe(config.name, local);
        if (remote_valid) {
            const auto age = std::chrono::duration<double>(Clock::now() - remote_time).count();
            text += "\n" + Describe(remote_name.empty() ? "Partner" : remote_name, remote);
            if (age > 1.0) text += fmt::format(" (stale {:.0f}s)", age);
            else if (local.in_game && remote.in_game && local.scene == remote.scene) {
                const float dx = local.pos[0] - remote.pos[0], dy = local.pos[1] - remote.pos[1],
                            dz = local.pos[2] - remote.pos[2];
                text += fmt::format("\nSame scene, distance {:.0f}", std::sqrt(dx * dx + dy * dy + dz * dz));
            }
        }
        if (puppet_actor || puppet_spawns || puppet_failures) {
            text += puppet_actor ? fmt::format("\nPuppet: actor {:08X}", puppet_actor) : std::string("\nPuppet: none");
            text += fmt::format(" (spawned {}, failed {})", puppet_spawns, puppet_failures);
        }
        return text;
    }

private:
    static const char* ModeName(Mode mode) {
        return mode == Mode::Host ? "host" : mode == Mode::Client ? "client" : "off";
    }

    static std::string Describe(const std::string& who, const PlayerState& s) {
        if (!s.in_game)
            return fmt::format("{}: not in game ({})", who, ClockText(s));
        return fmt::format("{}: scene {:02X} room {} {} ({:.0f}, {:.0f}, {:.0f}) {}{}", who, s.scene,
                           s.room, FormName(s.form), s.pos[0], s.pos[1], s.pos[2], ClockText(s),
                           s.paused ? " paused" : "");
    }

    void Trace(const PlayerState& s) {
        const bool changed = s.scene != traced.scene || s.in_game != traced.in_game ||
                             s.form != traced.form || s.room != traced.room;
        const auto now = Clock::now();
        if (!changed && now - trace_time < std::chrono::seconds(1)) return;
        trace_time = now;
        traced = s;
        LOG_INFO(Core_ARM11,
                 "Co-op probe: seq={} in_game={} scene={:#06x} room={} form={} pos=({:.1f},{:.1f},{:.1f}) rot=({},{},{}) day={} night={} time={:#06x} health={} paused={}",
                 s.sequence, s.in_game, s.scene, s.room, s.form, s.pos[0], s.pos[1], s.pos[2],
                 s.rot[0], s.rot[1], s.rot[2], s.day, s.night, s.time, s.health, s.paused);
    }

    void SetStatus(std::string text) {
        LOG_INFO(Core_ARM11, "Co-op: {}", text);
        std::scoped_lock lock{mutex};
        status = std::move(text);
    }

    void Start() {
        running = true;
        thread = std::thread([this] { Run(); });
    }

    void Stop() {
        running = false;
        if (thread.joinable()) thread.join();
    }

    void Send(ENetPeer* peer, const std::string& bytes, enet_uint8 channel, enet_uint32 flags) {
        if (ENetPacket* packet = enet_packet_create(bytes.data(), bytes.size(), flags))
            if (enet_peer_send(peer, channel, packet) < 0) enet_packet_destroy(packet);
    }

    void Receive(const ENetPacket& packet) {
        const std::string_view bytes(reinterpret_cast<const char*>(packet.data), packet.dataLength);
        const auto type = PeekType(bytes);
        if (!type) return;
        if (*type == PacketType::Hello) {
            if (auto name = DeserializeHello(bytes)) {
                SetStatus("connected to " + *name);
                std::scoped_lock lock{mutex};
                remote_name = *name;
            }
        } else if (auto state = DeserializeState(bytes)) {
            std::scoped_lock lock{mutex};
            remote = *state;
            remote_valid = true;
            remote_time = Clock::now();
        }
    }

    void Run() {
        if (enet_initialize() != 0) {
            SetStatus("ENet initialisation failed");
            return;
        }
        ENetAddress address{};
        address.port = config.port;
        ENetHost* host = nullptr;
        if (config.mode == Mode::Host) {
            address.host = ENET_HOST_ANY;
            host = enet_host_create(&address, 1, 2, 0, 0);
            SetStatus(host ? "waiting for partner" : fmt::format("cannot listen on port {}", config.port));
        } else {
            host = enet_host_create(nullptr, 1, 2, 0, 0);
            if (!host) SetStatus("cannot create client socket");
            else if (enet_address_set_host(&address, config.host.c_str()) != 0) {
                SetStatus("cannot resolve " + config.host);
                enet_host_destroy(host);
                host = nullptr;
            }
        }
        if (!host) {
            enet_deinitialize();
            return;
        }
        ENetPeer* peer = nullptr;
        bool connected = false;
        auto next_connect = Clock::now();
        std::uint32_t sent_sequence = 0;
        while (running) {
            if (config.mode == Mode::Client && !peer && Clock::now() >= next_connect) {
                peer = enet_host_connect(host, &address, 2, 0);
                SetStatus(fmt::format("connecting to {}:{}", config.host, config.port));
                next_connect = Clock::now() + std::chrono::seconds(3);
            }
            ENetEvent event;
            while (enet_host_service(host, &event, 4) > 0) {
                switch (event.type) {
                case ENET_EVENT_TYPE_CONNECT:
                    peer = event.peer;
                    connected = true;
                    SetStatus("connected, waiting for hello");
                    Send(peer, SerializeHello(config.name), ReliableChannel, ENET_PACKET_FLAG_RELIABLE);
                    break;
                case ENET_EVENT_TYPE_RECEIVE:
                    Receive(*event.packet);
                    enet_packet_destroy(event.packet);
                    break;
                case ENET_EVENT_TYPE_DISCONNECT:
                    if (event.peer == peer) {
                        peer = nullptr;
                        connected = false;
                        next_connect = Clock::now() + std::chrono::seconds(2);
                        SetStatus(config.mode == Mode::Host ? "partner left, waiting" : "disconnected, retrying");
                        std::scoped_lock lock{mutex};
                        remote_valid = false;
                    }
                    break;
                default:
                    break;
                }
            }
            if (connected && peer) {
                PlayerState state;
                bool fresh = false;
                {
                    std::scoped_lock lock{mutex};
                    if (local_valid && local.sequence != sent_sequence) {
                        state = local;
                        fresh = true;
                    }
                }
                if (fresh) {
                    sent_sequence = state.sequence;
                    Send(peer, SerializeState(state), StateChannel, 0); // unreliable, sequenced
                }
                SetPing(peer->roundTripTime);
            }
        }
        if (peer && connected) {
            enet_peer_disconnect_now(peer, 0);
        }
        enet_host_flush(host);
        enet_host_destroy(host);
        enet_deinitialize();
    }

    void SetPing(enet_uint32 ping) {
        std::scoped_lock lock{mutex};
        if (status.rfind("connected to ", 0) == 0) {
            const auto cut = status.find(" (ping");
            status = status.substr(0, cut) + fmt::format(" (ping {} ms)", ping);
        }
    }

    bool loaded = false, trace = false;
    Config config;
    std::uint32_t sequence = 0;
    PlayerState traced{};
    Clock::time_point trace_time{};

    std::mutex mutex;
    std::string status = "starting", remote_name;
    PlayerState local{}, remote{};
    bool local_valid = false, remote_valid = false;
    std::uint32_t puppet_actor = 0;
    unsigned puppet_spawns = 0, puppet_failures = 0;
    Clock::time_point remote_time{};
    std::atomic<bool> running{false}, active{false};
    std::thread thread;
};

Session& Instance() {
    static Session session;
    return session;
}
} // namespace

void OnGameUpdate(const PlayerState& local) {
    Instance().Update(local);
}

std::optional<PlayerState> RemoteForPuppet() {
    return Instance().FreshRemote();
}

void ReportPuppet(std::uint32_t actor, unsigned spawns, unsigned failures) {
    Instance().SetPuppet(actor, spawns, failures);
}

std::string OverlayText() {
    return Instance().Text();
}

std::string LoopbackSelfTest(std::uint16_t port) {
    Session host, client;
    host.Begin({Mode::Host, "127.0.0.1", port, "HostPlayer"});
    client.Begin({Mode::Client, "127.0.0.1", port, "ClientPlayer"});
    PlayerState a, b;
    a.scene = 0x6f; a.in_game = 1; a.form = 4; a.pos = {1.f, 2.f, 3.f};
    b.scene = 0x2a; b.in_game = 1; b.form = 3; b.pos = {-4.f, 5.f, -6.f};
    const auto deadline = Clock::now() + std::chrono::seconds(8);
    while (Clock::now() < deadline) {
        host.Update(a);
        client.Update(b);
        const auto at_host = host.Remote(), at_client = client.Remote();
        if (at_host && at_client) {
            if (at_host->scene != b.scene || at_host->pos != b.pos || at_host->form != b.form)
                return "host received wrong state";
            if (at_client->scene != a.scene || at_client->pos != a.pos || at_client->form != a.form)
                return "client received wrong state";
            if (client.Text().find("HostPlayer") != std::string::npos &&
                host.Text().find("ClientPlayer") != std::string::npos)
                return {};
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(16));
    }
    return "timeout; host: " + host.Text() + " | client: " + client.Text();
}

std::string ClockText(const PlayerState& s) {
    const unsigned minutes = static_cast<unsigned>(s.time) * 24u * 60u / 0x10000u;
    return fmt::format("Day {} {:02}:{:02}", s.day, minutes / 60, minutes % 60);
}

} // namespace MM3D::Coop
