// Copyright 2026 Dekui co-op contributors
// SPDX-License-Identifier: GPL-2.0-or-later
#include "mm3d/coop/coop.h"

#include <enet/enet.h>
#ifdef _WIN32
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netdb.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <ctime>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <sstream>
#include <thread>
#include <fmt/format.h>

#include "common/file_util.h"
#include "common/logging/log.h"
#include "mm3d/coop/coop_config.h"
#include "mm3d/coop/coop_progress.h"

namespace MM3D::Coop {
namespace {
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
constexpr enet_uint8 ReliableChannel = 0, StateChannel = 1;
constexpr auto HandshakeTimeout = 5s;
constexpr auto ToastLife = 5s;

bool TraceEnabled() {
    const char* v = std::getenv("DEKUI_COOP_TRACE");
    return v && *v && *v != '0';
}

std::filesystem::path PathOf(const std::string& utf8) {
    return std::filesystem::path(std::u8string(utf8.begin(), utf8.end()));
}

std::string ConfigPath() {
    return FileUtil::GetUserPath(FileUtil::UserPath::ConfigDir) + "coop.ini";
}

Config LoadConfig() {
    std::ifstream file(PathOf(ConfigPath()));
    if (!file) return {};
    std::stringstream text;
    text << file.rdbuf();
    return ParseConfig(text.str());
}

bool SaveConfig(const Config& config) {
    std::error_code ec;
    std::filesystem::create_directories(PathOf(ConfigPath()).parent_path(), ec);
    std::ofstream file(PathOf(ConfigPath()), std::ios::trunc);
    file << "; Dekui co-op settings, written by F1 > Co-op\n" << FormatConfig(config);
    return static_cast<bool>(file);
}

// Client reconnect delays after a failed attempt or a dropped connection.
std::chrono::seconds Backoff(unsigned attempt) {
    static constexpr int delays[] = {2, 4, 8, 16, 30};
    return std::chrono::seconds(delays[std::min<unsigned>(attempt, 4)]);
}

class Session {
public:
    explicit Session(bool persist) : persist(persist) {}
    ~Session() { StopThread(); }

    // Tests and first use: take a configuration without saving it.
    void Begin(const Config& c) {
        std::scoped_lock control{control_mutex};
        loaded = true;
        Restart(c, false);
    }

    Config CurrentConfig() {
        EnsureLoaded();
        std::scoped_lock lock{mutex};
        return config;
    }

    void Apply(Config c, bool restart) {
        std::scoped_lock control{control_mutex};
        EnsureLoadedLocked();
        c.name = Detail::CleanName(c.name);
        Config old;
        {
            std::scoped_lock lock{mutex};
            old = config;
        }
        const bool network = restart || c.mode != old.mode || c.host != old.host ||
                             c.port != old.port || c.name != old.name;
        if (persist && !(c == old)) {
            const bool saved = SaveConfig(c);
            LOG_INFO(Core_ARM11, "Co-op: settings {} to {}", saved ? "saved" : "NOT saved", ConfigPath());
        }
        if (network) {
            Restart(c, old.mode != Mode::Off);
        } else {
            std::scoped_lock lock{mutex};
            config = c;
            SetFlags(c);
        }
    }

    Status CurrentStatus() {
        std::scoped_lock lock{mutex};
        return status;
    }

    std::vector<std::string> Toasts() {
        std::scoped_lock lock{mutex};
        const auto now = Clock::now();
        while (!toasts.empty() && now - toasts.front().first > ToastLife) toasts.pop_front();
        std::vector<std::string> out;
        for (const auto& t : toasts) out.push_back(t.second);
        return out;
    }

    std::optional<PlayerState> Remote() {
        std::scoped_lock lock{mutex};
        return remote_valid ? std::optional<PlayerState>(remote) : std::nullopt;
    }

    // Remote state for the puppet: only while connected and recently updated.
    std::optional<PlayerState> FreshRemote() {
        if (!active || !puppet) return {};
        std::scoped_lock lock{mutex};
        if (!remote_valid || Clock::now() - remote_time > 2s) return {};
        return remote;
    }

    bool SyncProgress() const { return active && sync_progress; }
    bool IsActive() const { return active; }
    bool ShowStatus() const { return show_status; }

    void PublishProgress(const Progress::Snapshot& snapshot) {
        std::scoped_lock lock{mutex};
        outgoing_progress = snapshot;
        progress_pending = true;
    }

    std::optional<Progress::Snapshot> TakeRemoteProgress() {
        std::scoped_lock lock{mutex};
        if (!remote_progress_new) return {};
        remote_progress_new = false;
        return remote_progress;
    }

    void SetProgressStatus(std::string text) {
        std::scoped_lock lock{mutex};
        progress_status = std::move(text);
    }

    void SetPuppet(std::uint32_t actor, unsigned spawns, unsigned failures) {
        std::scoped_lock lock{mutex};
        puppet_actor = actor; puppet_spawns = spawns; puppet_failures = failures;
    }

    void Update(const PlayerState& state) {
        EnsureLoaded();
        PlayerState local = state;
        local.sequence = ++sequence;
        {
            std::scoped_lock lock{mutex};
            this->local = local;
            local_valid = true;
        }
        if (trace) Trace(local);
        if (sync_time) CheckClock(local);
    }

    std::string Text() {
        if (!active) return {};
        std::scoped_lock lock{mutex};
        std::string text = fmt::format("Co-op {} ({}) - {}", ModeKey(config.mode), config.name, status.text);
        if (status.state == State::Connected) text += fmt::format(" (ping {} ms)", status.ping);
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
        if (!progress_status.empty())
            text += fmt::format("\nProgress ({}): {}", config.sync_progress ? "sync on" : "compare only",
                                progress_status);
        if (config.sync_time && clock_drift)
            text += fmt::format("\nClock vs host: {:+} min (log only)", *clock_drift);
        if (config.puppet && (puppet_actor || puppet_spawns || puppet_failures)) {
            text += puppet_actor ? fmt::format("\nPuppet: actor {:08X}", puppet_actor) : std::string("\nPuppet: none");
            text += fmt::format(" (spawned {}, failed {})", puppet_spawns, puppet_failures);
        }
        return text;
    }

private:
    void EnsureLoaded() {
        if (loaded) return;
        std::scoped_lock control{control_mutex};
        EnsureLoadedLocked();
    }

    void EnsureLoadedLocked() {
        if (loaded) return;
        trace = TraceEnabled();
        const auto c = LoadConfig();
        LOG_INFO(Core_ARM11, "Co-op: config {} mode={} host={} port={} name={} trace={}", ConfigPath(),
                 ModeKey(c.mode), c.host, c.port, c.name, trace);
        Restart(c, false);
        loaded = true;
    }

    void SetFlags(const Config& c) {
        puppet = c.puppet;
        sync_progress = c.sync_progress;
        show_status = c.show_status;
        sync_time = c.sync_time;
    }

    // control_mutex held. Tears the network thread down and starts a new one.
    void Restart(const Config& c, bool was_on) {
        StopThread();
        {
            std::scoped_lock lock{mutex};
            config = c;
            SetFlags(c);
            remote_valid = false;
            remote_progress_new = false;
            remote_name.clear();
            clock_drift.reset();
            status = {};
            status.state = c.mode == Mode::Off ? State::Off : c.mode == Mode::Host ? State::Waiting : State::Connecting;
            status.text = c.mode == Mode::Off ? "Off" : "Starting";
            // Resend our progress to whoever we meet next.
            progress_pending = outgoing_progress.has_value();
        }
        active = c.mode != Mode::Off;
        if (c.mode == Mode::Off) {
            if (was_on) Toast("Co-op disconnected");
            LOG_INFO(Core_ARM11, "Co-op: off");
            return;
        }
        running = true;
        thread = std::thread([this, c] { Run(c); });
    }

    void StopThread() {
        running = false;
        if (thread.joinable()) thread.join();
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
        if (!changed && now - trace_time < 1s) return;
        trace_time = now;
        traced = s;
        LOG_INFO(Core_ARM11,
                 "Co-op probe: seq={} in_game={} scene={:#06x} room={} form={} pos=({:.1f},{:.1f},{:.1f}) rot=({},{},{}) day={} night={} time={:#06x} health={} paused={}",
                 s.sequence, s.in_game, s.scene, s.room, s.form, s.pos[0], s.pos[1], s.pos[2],
                 s.rot[0], s.rot[1], s.rot[2], s.day, s.night, s.time, s.health, s.paused);
    }

    // M5 preview: the host owns the three-day clock. For now the client only
    // measures how far its clock is from the host's; nothing is written.
    void CheckClock(const PlayerState& mine) {
        const auto now = Clock::now();
        if (now - clock_checked < 10s) return;
        std::optional<PlayerState> host;
        {
            std::scoped_lock lock{mutex};
            if (config.mode != Mode::Client || status.state != State::Connected || !remote_valid ||
                now - remote_time > 2s)
                return;
            host = remote;
        }
        clock_checked = now;
        if (!mine.in_game || !host->in_game) return;
        const int drift = ClockMinutes(mine) - ClockMinutes(*host);
        {
            std::scoped_lock lock{mutex};
            clock_drift = drift;
        }
        LOG_INFO(Core_ARM11, "Co-op clock: me {} host {} drift {:+} min (log only, sync_time preview)",
                 ClockText(mine), ClockText(*host), drift);
    }

    void Toast(std::string text) {
        std::scoped_lock lock{mutex};
        toasts.emplace_back(Clock::now(), std::move(text));
        while (toasts.size() > 4) toasts.pop_front();
    }

    void SetState(State state, std::string text) {
        LOG_INFO(Core_ARM11, "Co-op: {}", text);
        std::scoped_lock lock{mutex};
        status.state = state;
        status.text = std::move(text);
        if (state != State::Connected) {
            status.partner.clear();
            status.ping = 0;
        }
    }

    void Send(ENetPeer* peer, const std::string& bytes, enet_uint8 channel, enet_uint32 flags) {
        if (ENetPacket* packet = enet_packet_create(bytes.data(), bytes.size(), flags))
            if (enet_peer_send(peer, channel, packet) < 0) enet_packet_destroy(packet);
    }

    enum class Received { Nothing, Hello, Mismatch };

    Received Receive(const ENetPacket& packet, std::uint8_t& their_version) {
        const std::string_view bytes(reinterpret_cast<const char*>(packet.data), packet.dataLength);
        if (const auto version = PeekVersion(bytes); version && *version != Version) {
            their_version = *version;
            return Received::Mismatch;
        }
        const auto type = PeekType(bytes);
        if (!type) return Received::Nothing;
        if (*type == PacketType::Hello) {
            if (auto name = DeserializeHello(bytes)) {
                std::scoped_lock lock{mutex};
                remote_name = name->empty() ? "Partner" : *name;
                return Received::Hello;
            }
        } else if (*type == PacketType::Progress) {
            const auto payload = DeserializePayload(PacketType::Progress, bytes);
            if (auto snapshot = payload ? Progress::FromBytes(*payload) : std::nullopt) {
                std::scoped_lock lock{mutex};
                remote_progress = *snapshot;
                remote_progress_new = true;
            }
        } else if (auto state = DeserializeState(bytes)) {
            std::scoped_lock lock{mutex};
            remote = *state;
            remote_valid = true;
            remote_time = Clock::now();
        }
        return Received::Nothing;
    }

    std::string Partner() {
        std::scoped_lock lock{mutex};
        return remote_name.empty() ? "your partner" : remote_name;
    }

    void Run(const Config cfg) {
        if (enet_initialize() != 0) {
            SetState(State::Error, "Network initialisation failed");
            return;
        }
        const bool hosting = cfg.mode == Mode::Host;
        // The address field takes an IP, IP:port, a host name or a join code.
        const auto target = hosting ? std::optional<Target>(Target{"", cfg.port}) : ParseJoinTarget(cfg.host, cfg.port);
        const std::string where = target ? fmt::format("{}:{}", target->host, target->port) : cfg.host;
        ENetAddress address{};
        address.port = target ? target->port : cfg.port;
        ENetHost* host = nullptr;
        if (hosting) {
            address.host = ENET_HOST_ANY;
            host = enet_host_create(&address, 1, 2, 0, 0);
            if (host) SetState(State::Waiting, fmt::format("Waiting for a partner on port {}", cfg.port));
            else SetState(State::Error, fmt::format("Port {} is already in use (another Dekui hosting?). "
                                                    "Close it or choose another port.", cfg.port));
        } else {
            host = enet_host_create(nullptr, 1, 2, 0, 0);
            if (!target) {
                SetState(State::Error, fmt::format("'{}' is not an address (IP or IP:port) or a join code.", cfg.host));
                if (host) enet_host_destroy(host);
                host = nullptr;
            } else if (!host) {
                SetState(State::Error, "Cannot open a network socket");
            } else if (enet_address_set_host(&address, target->host.c_str()) != 0) {
                SetState(State::Error, fmt::format("Cannot find '{}'. Check the address or join code.", target->host));
                enet_host_destroy(host);
                host = nullptr;
            }
        }
        if (!host) {
            enet_deinitialize();
            return;
        }
        if (hosting) Toast(fmt::format("Hosting on port {}", cfg.port));

        ENetPeer* peer = nullptr;
        bool connected = false, greeted = false, rejected = false, give_up = false;
        unsigned attempt = 0;
        auto next_connect = Clock::now(), hello_deadline = Clock::now();
        std::uint32_t sent_sequence = 0;

        const auto reject = [&](const std::string& why) {
            // The partner cannot play with us: say why and stop retrying.
            rejected = true;
            Toast(why);
            if (hosting) SetState(State::Waiting, fmt::format("Rejected a partner: {}. Waiting on port {}", why, cfg.port));
            else {
                give_up = true;
                SetState(State::Error, why);
            }
            enet_peer_disconnect(peer, 0);
        };

        while (running) {
            const auto now = Clock::now();
            if (!hosting && !peer && !give_up && now >= next_connect) {
                peer = enet_host_connect(host, &address, 2, 0);
                if (peer) {
                    // Give up on an unanswered attempt after ~7 s (4 sends) instead of ~15 s.
                    enet_peer_timeout(peer, 8, 4000, 8000);
                    SetState(State::Connecting, attempt ? fmt::format("Connecting to {} (attempt {})", where, attempt + 1)
                                                        : fmt::format("Connecting to {}", where));
                } else {
                    next_connect = now + Backoff(attempt++);
                }
            }
            ENetEvent event;
            while (enet_host_service(host, &event, 4) > 0) {
                switch (event.type) {
                case ENET_EVENT_TYPE_CONNECT:
                    peer = event.peer;
                    enet_peer_timeout(peer, 32, 5000, 15000); // ENet defaults minus the 30 s worst case
                    connected = true;
                    greeted = rejected = false;
                    hello_deadline = Clock::now() + HandshakeTimeout;
                    SetState(State::Handshake, "Connected, checking versions");
                    Send(peer, SerializeHello(cfg.name), ReliableChannel, ENET_PACKET_FLAG_RELIABLE);
                    {
                        std::scoped_lock lock{mutex};
                        progress_pending = outgoing_progress.has_value();
                    }
                    break;
                case ENET_EVENT_TYPE_RECEIVE: {
                    std::uint8_t their_version = 0;
                    const auto what = rejected ? Received::Nothing : Receive(*event.packet, their_version);
                    enet_packet_destroy(event.packet);
                    if (what == Received::Mismatch) {
                        reject(fmt::format("Version mismatch: partner uses co-op v{}, you use v{}. "
                                           "Both players need the same Dekui build", their_version, Version));
                    } else if (what == Received::Hello && !greeted) {
                        greeted = true;
                        attempt = 0;
                        const auto name = Partner();
                        SetState(State::Connected, "Connected to " + name);
                        {
                            std::scoped_lock lock{mutex};
                            status.partner = name;
                        }
                        Toast(name + " joined");
                    }
                    break;
                }
                case ENET_EVENT_TYPE_DISCONNECT:
                    if (event.peer != peer) break;
                    {
                        const bool was_greeted = greeted;
                        const auto name = Partner();
                        peer = nullptr;
                        connected = greeted = false;
                        {
                            std::scoped_lock lock{mutex};
                            remote_valid = false;
                            remote_name.clear();
                        }
                        if (rejected) break; // keep the reason on screen
                        if (was_greeted) Toast(hosting ? name + " left" : "Connection to " + name + " lost");
                        if (hosting) {
                            SetState(State::Waiting, was_greeted
                                ? fmt::format("{} left. Waiting on port {}", name, cfg.port)
                                : fmt::format("Waiting for a partner on port {}", cfg.port));
                        } else {
                            const auto delay = Backoff(was_greeted ? 0 : attempt);
                            attempt = was_greeted ? 1 : attempt + 1;
                            next_connect = Clock::now() + delay;
                            SetState(State::Retrying, was_greeted
                                ? fmt::format("Connection lost, reconnecting in {} s", delay.count())
                                : fmt::format("No answer from {} (is the host waiting? port open?), retrying in {} s",
                                              where, delay.count()));
                        }
                    }
                    break;
                default:
                    break;
                }
            }
            if (connected && !greeted && !rejected && Clock::now() > hello_deadline)
                reject("The partner did not answer the version check (older Dekui build?)");
            if (connected && greeted && peer) {
                PlayerState state;
                bool fresh = false;
                std::optional<Progress::Snapshot> progress;
                {
                    std::scoped_lock lock{mutex};
                    if (local_valid && local.sequence != sent_sequence) {
                        state = local;
                        fresh = true;
                    }
                    if (progress_pending && outgoing_progress) {
                        progress = outgoing_progress;
                        progress_pending = false;
                    }
                    status.ping = peer->roundTripTime;
                }
                if (progress)
                    Send(peer, SerializePayload(PacketType::Progress, Progress::Bytes(*progress)),
                         ReliableChannel, ENET_PACKET_FLAG_RELIABLE);
                if (fresh) {
                    sent_sequence = state.sequence;
                    Send(peer, SerializeState(state), StateChannel, 0); // unreliable, sequenced
                }
            }
        }
        if (peer) enet_peer_disconnect_now(peer, 0);
        enet_host_flush(host);
        enet_host_destroy(host);
        enet_deinitialize();
    }

    const bool persist;
    std::atomic<bool> loaded{false};
    bool trace = false;
    std::mutex control_mutex; // Begin/Apply/first load: one restart at a time
    std::uint32_t sequence = 0;
    PlayerState traced{};
    Clock::time_point trace_time{}, clock_checked{};

    std::mutex mutex;
    Config config;
    Status status;
    std::deque<std::pair<Clock::time_point, std::string>> toasts;
    std::string remote_name;
    PlayerState local{}, remote{};
    bool local_valid = false, remote_valid = false;
    std::uint32_t puppet_actor = 0;
    std::optional<Progress::Snapshot> outgoing_progress, remote_progress;
    bool progress_pending = false, remote_progress_new = false;
    std::string progress_status;
    std::optional<int> clock_drift;
    unsigned puppet_spawns = 0, puppet_failures = 0;
    Clock::time_point remote_time{};
    std::atomic<bool> running{false}, active{false};
    std::atomic<bool> puppet{true}, sync_progress{false}, show_status{true}, sync_time{false};
    std::thread thread;
};

Session& Instance() {
    static Session session{true};
    return session;
}

bool PrivateLan(const std::string& ip) {
    return ip.rfind("192.168.", 0) == 0 || ip.rfind("10.", 0) == 0 ||
           (ip.rfind("172.", 0) == 0 && [&] {
               const int second = std::atoi(ip.c_str() + 4);
               return second >= 16 && second <= 31;
           }());
}
} // namespace

void OnGameUpdate(const PlayerState& local) { Instance().Update(local); }
std::optional<PlayerState> RemoteForPuppet() { return Instance().FreshRemote(); }
void ReportPuppet(std::uint32_t actor, unsigned spawns, unsigned failures) {
    Instance().SetPuppet(actor, spawns, failures);
}
bool SyncProgressEnabled() { return Instance().SyncProgress(); }
bool Active() { return Instance().IsActive(); }
void PublishProgress(const Progress::Snapshot& s) { Instance().PublishProgress(s); }
std::optional<Progress::Snapshot> TakeRemoteProgress() { return Instance().TakeRemoteProgress(); }
void ProgressStatus(std::string text) { Instance().SetProgressStatus(std::move(text)); }

Config CurrentConfig() { return Instance().CurrentConfig(); }
void Apply(const Config& config, bool restart) { Instance().Apply(config, restart); }
Status CurrentStatus() { return Instance().CurrentStatus(); }
std::vector<std::string> Toasts() { return Instance().Toasts(); }

std::vector<std::string> LocalAddresses() {
    static std::mutex cache_mutex;
    static std::vector<std::string> cached;
    static Clock::time_point when{};
    std::scoped_lock lock{cache_mutex};
    if (when != Clock::time_point{} && Clock::now() - when < 10s) return cached;
    when = Clock::now();
    std::vector<std::string> found;
    if (enet_initialize() == 0) {
        char name[256] = {};
        addrinfo hints{}, *list = nullptr;
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_DGRAM;
        if (gethostname(name, sizeof(name) - 1) == 0 && getaddrinfo(name, nullptr, &hints, &list) == 0) {
            for (auto* at = list; at; at = at->ai_next) {
                char text[INET_ADDRSTRLEN] = {};
                const auto* in = reinterpret_cast<const sockaddr_in*>(at->ai_addr);
                if (!inet_ntop(AF_INET, &in->sin_addr, text, sizeof(text))) continue;
                const std::string ip = text;
                if (ip.rfind("127.", 0) == 0 || ip.rfind("169.254.", 0) == 0) continue;
                if (std::find(found.begin(), found.end(), ip) == found.end()) found.push_back(ip);
            }
            freeaddrinfo(list);
        }
        enet_deinitialize();
    }
    std::stable_partition(found.begin(), found.end(), PrivateLan);
    cached = found;
    return cached;
}

namespace {
std::string Stamp() {
    const std::time_t now = std::time(nullptr);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &now);
#else
    localtime_r(&now, &tm);
#endif
    char text[32];
    std::strftime(text, sizeof(text), "%Y%m%d-%H%M%S", &tm);
    return text;
}
std::filesystem::path CoopDir() {
    return PathOf(FileUtil::GetUserPath(FileUtil::UserPath::UserDir)) / "coop";
}
const std::string& SessionStamp() {
    static const std::string stamp = Stamp();
    return stamp;
}
} // namespace

bool BackupSavesOnce() {
    static int done = -1;
    if (done >= 0) return done == 1;
    namespace fs = std::filesystem;
    std::error_code ec;
    const auto source = PathOf(FileUtil::GetUserPath(FileUtil::UserPath::SDMCDir));
    const auto target = CoopDir() / ("backup-" + SessionStamp()) / "sdmc";
    fs::create_directories(target, ec);
    if (!ec && fs::exists(source, ec))
        fs::copy(source, target, fs::copy_options::recursive | fs::copy_options::skip_existing, ec);
    done = ec ? 0 : 1;
    if (ec) LOG_ERROR(Core_ARM11, "Co-op: save backup to {} failed: {}", target.string(), ec.message());
    else LOG_INFO(Core_ARM11, "Co-op: saves backed up to {}", target.string());
    return done == 1;
}

void JournalMerge(const std::vector<Progress::Change>& changes, const std::string& note) {
    std::error_code ec;
    std::filesystem::create_directories(CoopDir(), ec);
    std::ofstream out(CoopDir() / ("journal-" + SessionStamp() + ".txt"), std::ios::app);
    out << Stamp() << " " << note << " (" << changes.size() << " change(s))\n";
    for (const auto& c : changes)
        out << fmt::format("  {:<48} @{:08X} {:0{}X} -> {:0{}X}\n", c.field,
                           Progress::SaveBase + c.offset, c.before, c.size * 2, c.after, c.size * 2);
    for (const auto& c : changes)
        LOG_INFO(Core_ARM11, "Co-op merge: {} @{:08X} {:X} -> {:X}", c.field,
                 Progress::SaveBase + c.offset, c.before, c.after);
}

std::string OverlayText() {
    auto& session = Instance();
    return session.ShowStatus() ? session.Text() : std::string();
}

std::string ClockText(const PlayerState& s) {
    const unsigned minutes = static_cast<unsigned>(s.time) * 24u * 60u / 0x10000u;
    return fmt::format("Day {} {:02}:{:02}", s.day, minutes / 60, minutes % 60);
}

int ClockMinutes(const PlayerState& s) {
    return int(s.day) * 24 * 60 + int(static_cast<unsigned>(s.time) * 24u * 60u / 0x10000u);
}

// ---- Self tests (run by mm3d_coop_tests) -----------------------------------
namespace {
template <typename F>
bool WaitFor(F&& done, std::chrono::milliseconds limit, const std::function<void()>& tick = {}) {
    const auto deadline = Clock::now() + limit;
    while (Clock::now() < deadline) {
        if (tick) tick();
        if (done()) return true;
        std::this_thread::sleep_for(16ms);
    }
    return done();
}

Config TestConfig(Mode mode, std::uint16_t port, const char* name) {
    Config c;
    c.mode = mode;
    c.port = port;
    c.name = name;
    return c;
}

// A bare ENet endpoint speaking co-op v2, as an older Dekui build would.
std::string OldHello() {
    std::string bytes = SerializeHello("Old");
    bytes[4] = 2;
    return bytes;
}
} // namespace

std::string LoopbackSelfTest(std::uint16_t port) {
    Session host{false}, client{false};
    host.Begin(TestConfig(Mode::Host, port, "HostPlayer"));
    client.Begin(TestConfig(Mode::Client, port, "ClientPlayer"));
    PlayerState a, b;
    a.scene = 0x6f; a.in_game = 1; a.form = 4; a.pos = {1.f, 2.f, 3.f};
    b.scene = 0x2a; b.in_game = 1; b.form = 3; b.pos = {-4.f, 5.f, -6.f};
    const auto deadline = Clock::now() + 8s;
    while (Clock::now() < deadline) {
        host.Update(a);
        client.Update(b);
        const auto at_host = host.Remote(), at_client = client.Remote();
        if (at_host && at_client) {
            if (at_host->scene != b.scene || at_host->pos != b.pos || at_host->form != b.form)
                return "host received wrong state";
            if (at_client->scene != a.scene || at_client->pos != a.pos || at_client->form != a.form)
                return "client received wrong state";
            const auto hs = host.CurrentStatus(), cs = client.CurrentStatus();
            if (hs.state == State::Connected && cs.state == State::Connected &&
                cs.partner == "HostPlayer" && hs.partner == "ClientPlayer" &&
                client.Text().find("HostPlayer") != std::string::npos &&
                client.Text().find("(ClientPlayer)") != std::string::npos)
                return {};
        }
        std::this_thread::sleep_for(16ms);
    }
    return "timeout; host: " + host.Text() + " | client: " + client.Text();
}

std::string SessionSelfTest(std::uint16_t base) {
    // 1. Off -> client on a wrong port -> reconfigure to the right port.
    {
        Session host{false}, client{false};
        if (client.CurrentStatus().state != State::Off) return "fresh session not off";
        host.Begin(TestConfig(Mode::Host, base, "H"));
        if (!WaitFor([&] { return host.CurrentStatus().state == State::Waiting &&
                                  host.CurrentStatus().text.find("Waiting") != std::string::npos; }, 2s))
            return "host not waiting: " + host.CurrentStatus().text;
        client.Begin(TestConfig(Mode::Client, base + 1, "C"));
        if (!WaitFor([&] { return client.CurrentStatus().state == State::Retrying; }, 15s))
            return "client never reported no answer: " + client.CurrentStatus().text;
        if (client.CurrentStatus().text.find("No answer") == std::string::npos)
            return "unclear timeout text: " + client.CurrentStatus().text;
        client.Apply(TestConfig(Mode::Client, base, "C"), false);
        if (!WaitFor([&] { return client.CurrentStatus().state == State::Connected; }, 6s))
            return "reconfigured client did not connect: " + client.CurrentStatus().text;
        if (client.CurrentStatus().partner != "H") return "wrong partner name";

        // 2. Host goes away: client reports the drop and reconnects with backoff.
        host.Apply(TestConfig(Mode::Off, base, "H"), false);
        if (host.CurrentStatus().state != State::Off || host.IsActive()) return "host not off";
        if (!WaitFor([&] { return client.CurrentStatus().state == State::Retrying ||
                                  client.CurrentStatus().state == State::Connecting; }, 12s))
            return "client did not notice the drop: " + client.CurrentStatus().text;
        const auto toasts = client.Toasts();
        if (std::none_of(toasts.begin(), toasts.end(), [](const auto& t) { return t.find("lost") != std::string::npos; }))
            return "no connection lost toast";
        host.Apply(TestConfig(Mode::Host, base, "H2"), false);
        if (!WaitFor([&] { return client.CurrentStatus().state == State::Connected &&
                                  client.CurrentStatus().partner == "H2"; }, 12s))
            return "client did not reconnect: " + client.CurrentStatus().text;
        // Toggles apply live without dropping the connection.
        auto c = TestConfig(Mode::Client, base, "C");
        c.puppet = false;
        c.show_status = false;
        client.Apply(c, false);
        if (client.ShowStatus() || client.FreshRemote()) return "toggles not applied";
        if (client.CurrentStatus().state != State::Connected) return "toggle restarted the session";
    }
    // 3. Busy port.
    {
        Session first{false}, second{false};
        first.Begin(TestConfig(Mode::Host, base + 2, "A"));
        if (!WaitFor([&] { return first.CurrentStatus().state == State::Waiting &&
                                  first.CurrentStatus().text.find("Waiting") != std::string::npos; }, 2s))
            return "first host not waiting";
        second.Begin(TestConfig(Mode::Host, base + 2, "B"));
        if (!WaitFor([&] { return second.CurrentStatus().state == State::Error; }, 2s))
            return "busy port not reported: " + second.CurrentStatus().text;
        if (second.CurrentStatus().text.find("already in use") == std::string::npos)
            return "unclear busy text: " + second.CurrentStatus().text;
    }
    // 4. Version mismatch, both directions.
    if (enet_initialize() != 0) return "enet init";
    std::string failure;
    {
        Session host{false};
        host.Begin(TestConfig(Mode::Host, base + 3, "H"));
        ENetHost* old = enet_host_create(nullptr, 1, 2, 0, 0);
        ENetAddress to{};
        enet_address_set_host(&to, "127.0.0.1");
        to.port = base + 3;
        ENetPeer* peer = old ? enet_host_connect(old, &to, 2, 0) : nullptr;
        const bool seen = WaitFor([&] {
            return host.CurrentStatus().text.find("Version mismatch") != std::string::npos;
        }, 5s, [&] {
            ENetEvent e;
            while (old && enet_host_service(old, &e, 0) > 0) {
                if (e.type == ENET_EVENT_TYPE_CONNECT) {
                    const auto bytes = OldHello();
                    enet_peer_send(peer, 0, enet_packet_create(bytes.data(), bytes.size(), ENET_PACKET_FLAG_RELIABLE));
                }
                if (e.type == ENET_EVENT_TYPE_RECEIVE) enet_packet_destroy(e.packet);
            }
        });
        if (!seen) failure = "host did not report version mismatch: " + host.CurrentStatus().text;
        else if (host.CurrentStatus().state != State::Waiting) failure = "host stopped listening after mismatch";
        if (old) enet_host_destroy(old);
    }
    if (failure.empty()) {
        ENetAddress at{};
        at.host = ENET_HOST_ANY;
        at.port = base + 4;
        ENetHost* old = enet_host_create(&at, 1, 2, 0, 0);
        Session client{false};
        client.Begin(TestConfig(Mode::Client, base + 4, "C"));
        const bool seen = WaitFor([&] { return client.CurrentStatus().state == State::Error; }, 5s, [&] {
            ENetEvent e;
            while (old && enet_host_service(old, &e, 0) > 0) {
                if (e.type == ENET_EVENT_TYPE_CONNECT) {
                    const auto bytes = OldHello();
                    enet_peer_send(e.peer, 0, enet_packet_create(bytes.data(), bytes.size(), ENET_PACKET_FLAG_RELIABLE));
                }
                if (e.type == ENET_EVENT_TYPE_RECEIVE) enet_packet_destroy(e.packet);
            }
        });
        if (!seen || client.CurrentStatus().text.find("v2, you use v3") == std::string::npos)
            failure = "client did not report version mismatch: " + client.CurrentStatus().text;
        if (old) enet_host_destroy(old);
    }
    enet_deinitialize();
    return failure;
}

} // namespace MM3D::Coop
