// Copyright 2026 Dekui co-op contributors
// SPDX-License-Identifier: GPL-2.0-or-later
#include "mm3d/coop/coop.h"
#include "mm3d/coop/coop_pose.h"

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
#include <utility>
#include <fmt/format.h>

#include "common/file_util.h"
#include "common/settings.h"
#include "common/logging/log.h"
#include "mm3d/coop/coop_config.h"
#include "mm3d/coop/coop_progress.h"
#include "mm3d/local_player2.h"
#include "mm3d/coop/coop_team.h"
#include "mm3d/coop/coop_lockstep.h"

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

// The game's SD save archive root as Azahar builds it (USA title only).
constexpr std::string_view SaveArchiveSuffix = "/title/00040000/00125500/data/00000001/";
std::mutex save_root_mutex;
std::string seen_save_root; // last real root the emulator opened

std::string DefaultSaveRoot() {
    {
        std::scoped_lock lock{save_root_mutex};
        if (!seen_save_root.empty()) return seen_save_root;
    }
    return FileUtil::GetUserPath(FileUtil::UserPath::SDMCDir) +
           "Nintendo 3DS/00000000000000000000000000000000/00000000000000000000000000000000"
           "/title/00040000/00125500/data/00000001/";
}

std::string DefaultCoopSaveRoot() {
    return FileUtil::GetUserPath(FileUtil::UserPath::UserDir) + "coop/host-save/00000001/";
}

// Every regular file under root, with '/' separated relative paths.
std::vector<SaveFile> ReadSaveFiles(const std::string& root) {
    namespace fs = std::filesystem;
    std::vector<SaveFile> files;
    std::error_code ec;
    const auto base = PathOf(root);
    if (!fs::is_directory(base, ec)) return files;
    for (auto it = fs::recursive_directory_iterator(base, ec); !ec && it != fs::recursive_directory_iterator();
         it.increment(ec)) {
        if (!it->is_regular_file(ec)) continue;
        const auto rel = fs::relative(it->path(), base, ec).generic_u8string();
        SaveFile f{std::string(rel.begin(), rel.end()), {}};
        std::ifstream in(it->path(), std::ios::binary);
        std::ostringstream data;
        data << in.rdbuf();
        f.data = data.str();
        if (SafeSavePath(f.path) && files.size() < MaxSaveFiles) files.push_back(std::move(f));
    }
    std::sort(files.begin(), files.end(), [](const auto& a, const auto& b) { return a.path < b.path; });
    return files;
}

// Replaces root's contents with files; false if anything failed.
bool WriteSaveFiles(const std::string& root, const std::vector<SaveFile>& files) {
    namespace fs = std::filesystem;
    std::error_code ec;
    const auto base = PathOf(root);
    fs::remove_all(base, ec);
    fs::create_directories(base, ec);
    if (ec) return false;
    for (const auto& f : files) {
        if (!SafeSavePath(f.path)) return false;
        const auto path = base / PathOf(f.path);
        fs::create_directories(path.parent_path(), ec);
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out.write(f.data.data(), std::streamsize(f.data.size()));
        if (!out) return false;
    }
    return true;
}

// Sizes and write times of the save files, to notice the game saving.
std::string SaveStamp(const std::string& root) {
    namespace fs = std::filesystem;
    std::string stamp;
    std::error_code ec;
    const auto base = PathOf(root);
    if (!fs::is_directory(base, ec)) return stamp;
    for (auto it = fs::recursive_directory_iterator(base, ec); !ec && it != fs::recursive_directory_iterator();
         it.increment(ec)) {
        if (!it->is_regular_file(ec)) continue;
        const auto size = it->file_size(ec);
        const auto time = it->last_write_time(ec).time_since_epoch().count();
        stamp += fmt::format("{}:{}:{};", it->path().generic_string(), size, time);
    }
    return stamp;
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
    ~Session() {
        StopThread();
        std::error_code ec;
        if (!persist && coop_root_override.empty()) std::filesystem::remove_all(PathOf(TestRoot("coop")), ec);
    }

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
                             c.port != old.port || c.name != old.name || c.lockstep != old.lockstep;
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
        if (active && !notice.empty())
            out.insert(out.begin(), notice);
        else if (active && OwnSaveWhileJoining() && in_game)
            out.insert(out.begin(), "Co-op: return to the title screen to play on the host's save");
        return out;
    }

    std::optional<PlayerState> Remote() {
        std::scoped_lock lock{mutex};
        return remote_valid ? std::optional<PlayerState>(remote) : std::nullopt;
    }

    // Remote state for the puppet: only while connected and recently updated.
    std::optional<PlayerState> FreshRemote() {
        if (!active || !puppet || OwnSaveWhileJoining()) return {};
        if (animated && CoopClone::Showing()) return {}; // the animated Link stands in
        std::scoped_lock lock{mutex};
        if (!remote_valid || Clock::now() - remote_time > 2s) return {};
        return remote;
    }

    // The host decides progress sharing for both players; until the host's
    // choice is known (or when hosting) the local setting applies.
    bool SyncProgress() const {
        if (!active || OwnSaveWhileJoining()) return false;
        const int host = host_sync.load();
        return host >= 0 ? host == 1 : sync_progress.load();
    }
    std::optional<bool> HostSync() const {
        const int host = host_sync.load();
        return host >= 0 ? std::optional<bool>(host == 1) : std::nullopt;
    }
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
        in_game = state.in_game != 0;
        // A scene change also drops the player actor for a moment: only a
        // lasting absence (title screen, file menu) installs a waiting save.
        if (in_game) last_in_game = Clock::now().time_since_epoch().count();
        else if (AtTitle()) FollowSaveMode();
        PlayerState local = state;
        local.sequence = ++sequence;
        {
            std::scoped_lock lock{mutex};
            this->local = local;
            local_valid = true;
        }
        if (trace) Trace(local);
        if (sync_time) CheckClock(local);
        if (active && Clock::now() - clone_logged > 10s) {
            clone_logged = Clock::now();
            bool pose = false;
            unsigned bones = 0, form = 0xff;
            {
                std::scoped_lock lock{mutex};
                pose = remote_pose && Clock::now() - remote_pose_time < 1s;
                if (pose) bones = static_cast<unsigned>(remote_pose->bones.size()), form = remote_pose->form;
            }
            const unsigned draws = CoopClone::draws.exchange(0);
            const unsigned between = CoopClone::midpoint_draws.exchange(0);
            if (draws || between || pose)
                LOG_INFO(Core_ARM11,
                         "Co-op partner display: partner pose {} (form {}, {} bones; mine form {}), animated Link "
                         "draws in 10 s: {} (+{} on 60 FPS in-between frames)",
                         pose ? "received" : "missing", form, bones, local.form, draws, between);
        }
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
        if (const auto lockstep = Lockstep::Network().Status(); !lockstep.empty()) text += "\n" + lockstep;
        if (!progress_status.empty())
            text += fmt::format("\nProgress ({}): {}", SyncProgress() ? "sync on" : "compare only",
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
        // Lockstep: one game on both PCs. Nothing from the network may change it but the
        // pads, so the features that write the partner's state into the game are off.
        const bool lockstep = c.lockstep && c.mode != Mode::Off;
        Lockstep::Network().Want(lockstep);
        Lockstep::own_view = lockstep && c.lockstep_own_view;
        puppet = c.puppet && !lockstep;
        animated = c.animated_partner && !lockstep;
        follow = c.follow_partner && !lockstep;
        enemies = c.sync_enemies && !lockstep;
        LocalPlayer2::enabled = c.local_player2 || lockstep;
        LocalPlayer2::own_wallet = c.local_player2_wallet;
        team_hearts = c.local_player2_hearts;
        team_enemies = c.local_player2_enemies;
        team_arrow = c.offscreen_arrow;
        team_camera = c.local_player2_camera;
        if (LocalPlayer2::WalletPath().empty()) {
            const auto dir = FileUtil::GetUserPath(FileUtil::UserPath::UserDir) + "coop/";
            std::error_code ec;
            std::filesystem::create_directories(PathOf(dir), ec);
            LocalPlayer2::SetWalletPath(dir + "p2_wallet.txt");
        }
        sync_progress = c.sync_progress && !lockstep;
        show_status = c.show_status;
        sync_time = c.sync_time && !lockstep;
        // Lockstep: file operations finish in emulated time, not when the PC's disk answers.
        static std::optional<bool> async_fs;
        if (lockstep && !async_fs) {
            async_fs = Settings::values.async_fs_operations.GetValue();
            Settings::values.async_fs_operations.SetValue(false);
        } else if (!lockstep && async_fs) {
            Settings::values.async_fs_operations.SetValue(*async_fs);
            async_fs.reset();
        }
        if (lockstep) {
            // Player 2's wallet starts as a copy of player 1's on both PCs (no file kept).
            const auto dir = FileUtil::GetUserPath(FileUtil::UserPath::UserDir) + "coop/";
            const auto path = dir + "p2_wallet_lockstep.txt";
            std::error_code ec;
            std::filesystem::remove(PathOf(path), ec);
            LocalPlayer2::SetWalletPath(path);
        }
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
            outgoing_events.clear();
            incoming_events.clear();
            remote_name.clear();
            clock_drift.reset();
            host_sync = -1;
            status = {};
            status.state = c.mode == Mode::Off ? State::Off : c.mode == Mode::Host ? State::Waiting : State::Connecting;
            status.text = c.mode == Mode::Off ? "Off" : "Starting";
            // Resend our progress to whoever we meet next.
            progress_pending = outgoing_progress.has_value();
        }
        active = c.mode != Mode::Off;
        joining = c.mode == Mode::Client;
        if (AtTitle()) FollowSaveMode();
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

    enum class Received { Nothing, Hello, Mismatch, SaveFiles, DamagedSave, SaveRequest };

    Received Receive(const ENetPacket& packet, std::uint8_t& their_version) {
        const std::string_view bytes(reinterpret_cast<const char*>(packet.data), packet.dataLength);
        if (const auto version = PeekVersion(bytes); version && *version != Version) {
            their_version = *version;
            return Received::Mismatch;
        }
        const auto type = PeekType(bytes);
        if (!type) return Received::Nothing;
        if (*type == PacketType::Hello) {
            if (auto hello = DeserializeHello(bytes)) {
                std::scoped_lock lock{mutex};
                remote_name = hello->name.empty() ? "Partner" : hello->name;
                remote_flags = hello->flags;
                return Received::Hello;
            }
        } else if (*type == PacketType::SaveFiles) {
            auto files = DeserializeSaveFiles(bytes);
            if (!files) return Received::DamagedSave;
            std::scoped_lock lock{mutex};
            incoming_save = std::move(*files);
            return Received::SaveFiles;
        } else if (*type == PacketType::SaveRequest) {
            return Received::SaveRequest;
        } else if (*type == PacketType::Pose) {
            const auto payload = DeserializePayload(PacketType::Pose, bytes);
            if (auto pose = payload ? PoseWire::Decode(*payload) : std::nullopt) {
                std::scoped_lock lock{mutex};
                remote_pose = std::move(*pose);
                remote_pose_time = Clock::now();
            }
        } else if (*type == PacketType::Inputs) {
            if (const auto payload = DeserializePayload(PacketType::Inputs, bytes))
                Lockstep::Network().Receive(*payload);
        } else if (*type == PacketType::Event) {
            const auto payload = DeserializePayload(PacketType::Event, bytes);
            if (auto event = payload ? Events::Decode(*payload) : std::nullopt) {
                std::scoped_lock lock{mutex};
                if (incoming_events.size() < 512) incoming_events.push_back(std::move(*event));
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

    std::uint8_t Flags() const { return sync_progress ? HelloSyncProgress : 0; }

    void SendSave(ENetPeer* peer) {
        const auto root = HostSaveRoot();
        const auto files = ReadSaveFiles(root);
        sent_stamp = seen_stamp = SaveStamp(root);
        // Sent even when empty: the joining player then starts on a blank file menu.
        if (files.empty()) LOG_WARNING(Core_ARM11, "Co-op: no save files in {}, sending an empty save", root);
        std::size_t bytes = 0;
        for (const auto& f : files) bytes += f.data.size();
        Send(peer, SerializeSaveFiles(files), ReliableChannel, ENET_PACKET_FLAG_RELIABLE);
        LOG_INFO(Core_ARM11, "Co-op: sent host save, {} file(s), {} bytes from {}", files.size(), bytes, root);
    }

    // Joining player still on the file it loaded before connecting: no puppet
    // and no progress sharing until it plays on the host's save.
    bool OwnSaveWhileJoining() const { return joining && (!redirect || resync); }

    // At the title screen: a joining player is always on the host's copy
    // (even before the host's save arrives), anyone else on their own save.
    void FollowSaveMode() {
        if (joining) {
            if (!redirect.exchange(true)) {
                std::error_code ec;
                std::filesystem::create_directories(PathOf(CoopSaveRoot()), ec);
                LOG_INFO(Core_ARM11, "Co-op: joining, save archive on the host's copy {}", CoopSaveRoot());
            }
            ApplyPendingSave();
        } else if (redirect.exchange(false)) {
            LOG_INFO(Core_ARM11, "Co-op: save archive back to the player's own save");
            Toast("Co-op off: your own save is back");
            std::scoped_lock lock{mutex};
            host_save_text.clear();
        }
    }
    // Joining player: the host's save goes to user/coop/host-save/ and the
    // game's save archive is redirected there for the rest of this run. The
    // player's own save is never written while the redirect is on. A save that
    // arrives during play waits for the title screen: the loaded file stays
    // where it came from until then.
    void InstallHostSave(const std::string& host_name) {
        {
            std::scoped_lock lock{mutex};
            pending_save = std::move(incoming_save);
            incoming_save.clear();
            pending_host = host_name;
            has_pending = true;
        }
        if (!AtTitle()) {
            Toast("Host's save received: return to the title screen to play on it");
            return;
        }
        ApplyPendingSave();
    }

    // Network thread when idle at the title, emulator thread once a file is closed.
    void ApplyPendingSave() {
        std::vector<SaveFile> files;
        std::string host_name;
        {
            std::scoped_lock lock{mutex};
            if (!has_pending.exchange(false)) return;
            files = std::move(pending_save);
            pending_save.clear();
            host_name = pending_host;
        }
        std::size_t bytes = 0;
        for (const auto& f : files) bytes += f.data.size();
        const auto root = CoopSaveRoot();
        if (!WriteSaveFiles(root, files)) {
            LOG_ERROR(Core_ARM11, "Co-op: could not install the host save in {}", root);
            Toast("Could not install the host's save (see log)");
            return;
        }
        redirect = true;
        resync = false;
        {
            std::scoped_lock lock{mutex};
            notice.clear();
        }
        const auto when = std::time(nullptr);
        std::tm tm{};
#ifdef _WIN32
        localtime_s(&tm, &when);
#else
        localtime_r(&when, &tm);
#endif
        {
            std::scoped_lock lock{mutex};
            host_save_text = fmt::format("{}'s save, received at {:02}:{:02} ({} KB)", host_name, tm.tm_hour,
                                         tm.tm_min, (bytes + 1023) / 1024);
        }
        LOG_INFO(Core_ARM11, "Co-op: host save installed in {} ({} file(s), {} bytes); save archive redirected",
                 root, files.size(), bytes);
        Toast("Playing on " + host_name + "'s save: pick it in the file menu");
    }
    std::string HostSaveRoot() const {
        if (!host_root_override.empty()) return host_root_override;
        return persist ? DefaultSaveRoot() : TestRoot("host");
    }
    // Test sessions never touch the real saves.
    std::string TestRoot(const char* what) const {
        return (std::filesystem::temp_directory_path() / fmt::format("dekui-coop-{}-{}", what, static_cast<const void*>(this)))
                   .generic_string() + "/";
    }

public:
    std::string CoopSaveRoot() const {
        if (!coop_root_override.empty()) return coop_root_override;
        return persist ? DefaultCoopSaveRoot() : TestRoot("coop");
    }
    // Emulator thread: the local Link's pose of this frame, sent when connected.
    void PublishPose(PoseWire::Pose pose) {
        if (!active) return;
        {
            std::scoped_lock lock{mutex};
            if (status.state != State::Connected) return;
            pose.form = local.form;
        }
        auto bytes = PoseWire::Encode(pose);
        std::scoped_lock lock{mutex};
        outgoing_pose = std::move(bytes);
    }
    // The partner's latest pose while connected, if newer than max_age.
    std::optional<PoseWire::Pose> PartnerPose(std::chrono::milliseconds max_age) {
        std::scoped_lock lock{mutex};
        if (!active || status.state != State::Connected || !remote_pose ||
            Clock::now() - remote_pose_time > max_age)
            return {};
        return remote_pose;
    }

    // Emulator thread: the partner's pose for the animated Link, in the same
    // scene, in the same form: the partner is drawn with the local Link's model,
    // so a partner in another form keeps the statue of that form.
    std::optional<CoopClone::WorldPose> CloneSource(const PlayerState& me) {
        if (!active || !puppet || !animated || OwnSaveWhileJoining()) return {};
        std::scoped_lock lock{mutex};
        const auto now = Clock::now();
        if (status.state != State::Connected || !remote_valid || now - remote_time > 1s || !remote_pose ||
            now - remote_pose_time > 1s) // a late packet keeps the last pose rather than blinking
            return {};
        if (!me.in_game || !remote.in_game || me.scene != remote.scene) return {};
        if (!PoseWire::SameFormClone(remote_pose->form, me.form, remote_pose->bones.size())) return {};
        return CoopClone::WorldPose{remote_pose->frame, remote_pose->bones};
    }

    // Emulator thread: queued for the network thread, only while connected.
    void SendEvent(const Events::Event& event) {
        if (!active) return;
        std::scoped_lock lock{mutex};
        if (status.state != State::Connected || outgoing_events.size() >= 512) return;
        outgoing_events.push_back(Events::Encode(event));
    }
    std::vector<Events::Event> TakeEvents() {
        std::scoped_lock lock{mutex};
        return std::exchange(incoming_events, {});
    }
    bool IsJoining() const { return joining; }
    bool Follow() const { return active && follow && !OwnSaveWhileJoining(); }
    bool Enemies() const { return active && enemies && !OwnSaveWhileJoining(); }
    void Notify(std::string text) { Toast(std::move(text)); }

    // Joining player, connected: the host's latest state for the clock.
    std::optional<PlayerState> HostClock() {
        if (!joining || !active) return {};
        std::scoped_lock lock{mutex};
        if (status.state != State::Connected || !remote_valid || Clock::now() - remote_time > 1s) return {};
        return remote;
    }
    void Notice(std::string text) {
        std::scoped_lock lock{mutex};
        notice = std::move(text);
    }
    // The joining player's cycle no longer matches the host's: stop sharing
    // and load the host's save at the title screen.
    void Resync(std::string text) {
        if (!resync.exchange(true)) {
            want_save = true;
            LOG_INFO(Core_ARM11, "Co-op: out of step with the host ({}), asking for its save", text);
        }
        Notice(std::move(text));
    }
    bool Resyncing() const { return resync; }    bool Redirected() const { return redirect; }
    // Tests: what Update records from the game.
    void SetInGame(bool value) {
        in_game = value;
        if (value) last_in_game = Clock::now().time_since_epoch().count();
        if (!value) FollowSaveMode();
    }
    void SetSaveRoots(std::string host_root, std::string coop_root) {
        host_root_override = std::move(host_root);
        coop_root_override = std::move(coop_root);
    }
    HostSaveInfo HostSave() {
        HostSaveInfo info;
        info.active = redirect;
        info.in_game = in_game;
        std::scoped_lock lock{mutex};
        info.text = host_save_text;
        info.waiting = has_pending;
        info.joining = joining;
        info.blocked = OwnSaveWhileJoining();
        return info;
    }
    // Back to the player's own save; only outside a game, where nothing from
    // the host's save is held in memory.
    void ApplyHostSaveNow() { ApplyPendingSave(); }
    // No player actor for a few seconds: title screen or file menu.
    bool AtTitle() const {
        const Clock::time_point seen{Clock::duration{last_in_game.load()}};
        return !in_game && Clock::now() - seen > 4s;
    }

private:

    // Joining player: adopt the host's progress sharing, saying so when it
    // differs from this player's own setting.
    void FollowHost(bool hosting) {
        if (hosting) return;
        std::uint8_t flags;
        {
            std::scoped_lock lock{mutex};
            flags = remote_flags;
        }
        const int host = (flags & HelloSyncProgress) ? 1 : 0;
        const int before = host_sync.exchange(host);
        if (before == host) return;
        LOG_INFO(Core_ARM11, "Co-op: host sets story progress sharing {}", host ? "on" : "off");
        if (bool(host) != sync_progress.load() || before >= 0)
            Toast(host ? "Story progress shared (set by the host)" : "Story progress not shared (set by the host)");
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
        std::uint8_t sent_flags = 0;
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
            while (enet_host_service(host, &event, cfg.lockstep ? 1 : 4) > 0) {
                switch (event.type) {
                case ENET_EVENT_TYPE_CONNECT:
                    peer = event.peer;
                    enet_peer_timeout(peer, 32, 5000, 15000); // ENet defaults minus the 30 s worst case
                    connected = true;
                    greeted = rejected = false;
                    hello_deadline = Clock::now() + HandshakeTimeout;
                    SetState(State::Handshake, "Connected, checking versions");
                    sent_flags = Flags();
                    Send(peer, SerializeHello(cfg.name, sent_flags), ReliableChannel, ENET_PACKET_FLAG_RELIABLE);
                    {
                        std::scoped_lock lock{mutex};
                        progress_pending = outgoing_progress.has_value();
                    }
                    if (hosting) SendSave(peer);
                    break;
                case ENET_EVENT_TYPE_RECEIVE: {
                    std::uint8_t their_version = 0;
                    const auto what = rejected ? Received::Nothing : Receive(*event.packet, their_version);
                    enet_packet_destroy(event.packet);
                    if (what == Received::Mismatch) {
                        reject(fmt::format("Version mismatch: partner uses co-op v{}, you use v{}. "
                                           "Both players need the same Dekui build", their_version, Version));
                    } else if (what == Received::SaveFiles) {
                        if (!hosting) InstallHostSave(Partner());
                    } else if (what == Received::SaveRequest) {
                        if (hosting) SendSave(peer);
                    } else if (what == Received::DamagedSave) {
                        if (!hosting) Toast("The host's save arrived damaged; reconnect to try again");
                    } else if (what == Received::Hello && greeted) {
                        FollowHost(hosting); // the host changed a shared setting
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
                        FollowHost(hosting);
                        if (cfg.lockstep) {
                            Lockstep::Network().Start(hosting, LockstepDelay);
                            LOG_INFO(Core_ARM11, "Co-op lockstep: started with {} (delay {} input updates)", name,
                                     LockstepDelay);
                        }
                    }
                    break;
                }
                case ENET_EVENT_TYPE_DISCONNECT:
                    if (event.peer != peer) break;
                    {
                        const bool was_greeted = greeted;
                        const auto name = Partner();
                        if (cfg.lockstep && was_greeted) Lockstep::Network().Stop("connection lost; playing alone");
                        peer = nullptr;
                        connected = greeted = false;
                        {
                            std::scoped_lock lock{mutex};
                            remote_valid = false;
                            remote_name.clear();
                        }
                        host_sync = -1;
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
            if (connected && greeted && peer && hosting && Flags() != sent_flags) {
                // Tell the joining player the host's new choice.
                sent_flags = Flags();
                Send(peer, SerializeHello(cfg.name, sent_flags), ReliableChannel, ENET_PACKET_FLAG_RELIABLE);
            }
            if (connected && greeted && peer && hosting && Clock::now() - save_checked > 2s) {
                // Resend the save once it changed and stayed the same for one check
                // (owl save, Song of Time): the joining player gets it at the title.
                save_checked = Clock::now();
                const auto stamp = SaveStamp(HostSaveRoot());
                if (stamp != sent_stamp && stamp == seen_stamp) SendSave(peer);
                seen_stamp = stamp;
            }
            if (connected && greeted && peer && !hosting && want_save.exchange(false)) {
                Send(peer, SerializePayload(PacketType::SaveRequest, {}), ReliableChannel, ENET_PACKET_FLAG_RELIABLE);
                LOG_INFO(Core_ARM11, "Co-op: asked the host for its save");
            }
            if (connected && greeted && peer && cfg.lockstep) {
                for (const auto& bytes : Lockstep::Network().TakeOutgoing())
                    Send(peer, SerializePayload(PacketType::Inputs, bytes), ReliableChannel, ENET_PACKET_FLAG_RELIABLE);
                if (Clock::now() - lockstep_logged > 10s) {
                    lockstep_logged = Clock::now();
                    const auto& net = Lockstep::Network();
                    LOG_INFO(Core_ARM11, "Co-op lockstep: {} input updates exchanged, {}", net.Exchanged(),
                             net.Status());
                }
            }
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
                std::string pose_bytes;
                {
                    std::scoped_lock lock{mutex};
                    pose_bytes.swap(outgoing_pose);
                }
                std::vector<std::string> events;
                {
                    std::scoped_lock lock{mutex};
                    events.swap(outgoing_events);
                }
                for (const auto& e : events)
                    Send(peer, SerializePayload(PacketType::Event, e), ReliableChannel, ENET_PACKET_FLAG_RELIABLE);
                if (!pose_bytes.empty())
                    Send(peer, SerializePayload(PacketType::Pose, pose_bytes), StateChannel, 0); // unreliable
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
    Clock::time_point trace_time{}, clock_checked{}, save_checked{}, clone_logged{}, lockstep_logged{};
    static constexpr unsigned LockstepDelay = 8; // input updates (~34 ms) to hide the network trip
    std::string sent_stamp, seen_stamp; // network thread: host save sizes and times
    std::atomic<bool> want_save{false}, resync{false};
    std::string notice; // persistent message (time / Song of Time), under mutex
    std::string outgoing_pose;                 // encoded, under mutex
    std::vector<std::string> outgoing_events;  // encoded, under mutex
    std::vector<Events::Event> incoming_events; // under mutex
    std::optional<PoseWire::Pose> remote_pose; // under mutex
    Clock::time_point remote_pose_time{};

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
    std::atomic<bool> animated{true}, follow{true}, enemies{true};
    std::atomic<bool> puppet{true}, sync_progress{false}, show_status{true}, sync_time{false};
    std::atomic<int> host_sync{-1}; // joining player: host's progress sharing, -1 unknown
    std::atomic<bool> redirect{false}, in_game{false}, joining{false}, has_pending{false};
    std::vector<SaveFile> incoming_save;
    std::string host_save_text, pending_host;
    std::vector<SaveFile> pending_save;
    std::atomic<Clock::rep> last_in_game{0};
    std::string host_root_override, coop_root_override; // tests
    std::uint8_t remote_flags = 0;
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
std::optional<bool> HostSyncProgress() { return Instance().HostSync(); }
HostSaveInfo HostSave() { return Instance().HostSave(); }
void ApplyHostSaveNow() { Instance().ApplyHostSaveNow(); }
void PublishPose(const std::vector<std::array<float, 12>>& bones, std::uint64_t frame) {
    PoseWire::Pose pose;
    pose.frame = static_cast<std::uint32_t>(frame);
    pose.bones = bones;
    Instance().PublishPose(std::move(pose));
}
void SendEvent(const Events::Event& event) { Instance().SendEvent(event); }
std::vector<Events::Event> TakeEvents() { return Instance().TakeEvents(); }
bool Joining() { return Instance().IsJoining(); }
bool FollowPartner() { return Instance().Follow(); }
bool SyncEnemies() { return Instance().Enemies(); }
void Notify(std::string text) { Instance().Notify(std::move(text)); }
std::optional<PoseWire::Pose> PartnerPose(std::chrono::milliseconds max_age) {
    return Instance().PartnerPose(max_age);
}std::optional<PlayerState> HostClock() { return Instance().HostClock(); }
std::optional<CoopClone::WorldPose> CloneSource(const PlayerState& me) { return Instance().CloneSource(me); }
void ClockNotice(std::string text) { Instance().Notice(std::move(text)); }
void ResyncWithHost(std::string text) { Instance().Resync(std::move(text)); }

std::string RedirectMount(const std::string& mount_point, bool active, const std::string& coop_root) {
    std::string normal = mount_point;
    std::replace(normal.begin(), normal.end(), '\\', '/');
    if (normal.size() < SaveArchiveSuffix.size() ||
        normal.compare(normal.size() - SaveArchiveSuffix.size(), SaveArchiveSuffix.size(), SaveArchiveSuffix) != 0)
        return mount_point;
    return active ? coop_root : mount_point;
}

std::string SaveArchiveRoot(const std::string& mount_point) {
    auto& session = Instance();
    const auto root = RedirectMount(mount_point, session.Redirected(), session.CoopSaveRoot());
    if (root != mount_point || RedirectMount(mount_point, true, "") != mount_point) {
        std::scoped_lock lock{save_root_mutex};
        seen_save_root = mount_point; // the real one, to send when hosting
    }
    return root;
}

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

        // The host decides progress sharing for both players, live.
        auto h = TestConfig(Mode::Host, base, "H2");
        h.sync_progress = true;
        host.Apply(h, false);
        if (!WaitFor([&] { return client.SyncProgress() && client.HostSync() == true; }, 3s))
            return "client did not follow the host (on)";
        const auto shared = client.Toasts();
        if (std::none_of(shared.begin(), shared.end(), [](const auto& t) { return t.find("set by the host") != std::string::npos; }))
            return "no set-by-host toast";
        if (!host.SyncProgress() || host.HostSync()) return "host follows its own setting";
        h.sync_progress = false;
        host.Apply(h, false);
        if (!WaitFor([&] { return !client.SyncProgress() && client.HostSync() == false; }, 3s))
            return "client did not follow the host (off)";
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
    // 5. The joining player always plays on the host's save, never on its own.
    {
        namespace fs = std::filesystem;
        const auto dir = fs::temp_directory_path() / fmt::format("dekui-coop-save-{}", base);
        std::error_code ec;
        fs::remove_all(dir, ec);
        const auto host_root = (dir / "host").generic_string() + "/";
        const auto coop_root = (dir / "coop").generic_string() + "/";
        const auto empty_root = (dir / "empty").generic_string() + "/";
        const auto blank_root = (dir / "blank").generic_string() + "/";
        std::string save0(79384, '\0');
        for (std::size_t i = 0; i < save0.size(); ++i) save0[i] = char(i * 7 + 3);
        if (!WriteSaveFiles(host_root, {{"save0.bin", save0}, {"sub/extra.bin", "xyz"}}))
            return "could not write the host test save";
        WriteSaveFiles(coop_root, {{"stale.bin", "old"}});

        Session host{false}, client{false};
        host.SetSaveRoots(host_root, dir.generic_string() + "/unused/");
        client.SetSaveRoots(dir.generic_string() + "/unused/", coop_root);
        host.Begin(TestConfig(Mode::Host, base + 5, "H"));
        // Connecting during play, on the player's own file: no co-op play yet.
        client.SetInGame(true);
        client.Begin(TestConfig(Mode::Client, base + 5, "C"));
        if (!WaitFor([&] { return client.HostSave().waiting; }, 6s))
            return "host save not received: " + client.CurrentStatus().text;
        if (client.Redirected()) return "redirected while a file was loaded";
        if (!client.HostSave().blocked || client.SyncProgress() || client.FreshRemote())
            return "co-op play allowed on the player's own file";
        const auto toasts = client.Toasts();
        if (toasts.empty() || toasts.front().find("title screen") == std::string::npos)
            return "no return-to-title message";
        client.SetInGame(false);
        if (!client.Redirected() || client.HostSave().blocked) return "not on the host's save at the title screen";
        const auto got = ReadSaveFiles(coop_root);
        const auto sent = ReadSaveFiles(host_root);
        if (got.size() != 2 || got.size() != sent.size()) return "wrong file count in the co-op copy";
        for (std::size_t i = 0; i < got.size(); ++i)
            if (got[i].path != sent[i].path || got[i].data != sent[i].data) return "co-op copy differs: " + got[i].path;
        const auto info = client.HostSave();
        if (!info.active || !info.joining || info.waiting || info.text.find("H's save") == std::string::npos)
            return "wrong host save info: " + info.text;
        if (RedirectMount("C:\\x" + std::string(SaveArchiveSuffix), client.Redirected(), client.CoopSaveRoot()) != coop_root)
            return "archive not redirected";
        // The animated partner: a pose published by one side reaches the other.
        {
            PoseWire::Pose pose;
            pose.frame = 77;
            pose.bones.assign(PoseWire::HumanBones, PoseWire::Matrix{0.01f, 0, 0, 1, 0, 0.01f, 0, 2, 0, 0, 0.01f, 3});
            host.PublishPose(pose);
            if (!WaitFor([&] { return client.PartnerPose(1s).has_value(); }, 3s)) return "partner pose not received";
            const auto got = client.PartnerPose(1s);
            if (got->frame != 77 || got->bones.size() != PoseWire::HumanBones || std::abs(got->bones[5][7] - 2.f) > 1e-3f)
                return "partner pose damaged";
        }        // The host saves again (owl, Song of Time): the new save follows.
        client.SetInGame(true);
        if (!WriteSaveFiles(host_root, {{"save0.bin", save0 + "2"}})) return "could not rewrite the host save";
        if (!WaitFor([&] { return client.HostSave().waiting; }, 10s)) return "changed host save not resent";
        client.SetInGame(false);
        const auto again = ReadSaveFiles(coop_root);
        if (again.size() != 1 || again[0].data != save0 + "2") return "new host save not installed";
        // Out of step (Song of Time): blocked, the save is asked for again.
        client.SetInGame(true);
        client.Resync("test resync");
        if (!client.HostSave().blocked || client.SyncProgress()) return "co-op play allowed while out of step";
        if (client.Toasts().front() != "test resync") return "no resync message";
        if (!WaitFor([&] { return client.HostSave().waiting; }, 6s)) return "save request not answered";
        client.SetInGame(false);
        if (client.Resyncing() || client.HostSave().blocked) return "still out of step after reloading";        // Co-op off during play keeps the host's copy until the title screen.
        client.SetInGame(true);
        client.Apply(TestConfig(Mode::Off, base + 5, "C"), false);
        if (!client.Redirected()) return "switched saves during play";
        client.SetInGame(false);
        if (client.Redirected() || client.HostSave().active) return "own save not back after co-op off";

        // A host without a save: the joining player gets a blank file menu.
        Session bare{false}, fresh{false};
        bare.SetSaveRoots(empty_root, dir.generic_string() + "/unused/");
        fresh.SetSaveRoots(dir.generic_string() + "/unused/", blank_root);
        WriteSaveFiles(blank_root, {{"save0.bin", "previous host"}});
        bare.Begin(TestConfig(Mode::Host, base + 6, "E"));
        fresh.Begin(TestConfig(Mode::Client, base + 6, "F")); // at the title: on the copy at once
        if (!fresh.Redirected()) return "joining at the title not redirected";
        if (!WaitFor([&] { return fresh.HostSave().text.find("E's save") != std::string::npos; }, 6s))
            return "empty host save not installed";
        if (!ReadSaveFiles(blank_root).empty()) return "blank file menu expected";
        fs::remove_all(dir, ec);
    }    // 4. Version mismatch, both directions.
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
        if (!seen || client.CurrentStatus().text.find(fmt::format("v2, you use v{}", Version)) == std::string::npos)
            failure = "client did not report version mismatch: " + client.CurrentStatus().text;
        if (old) enet_host_destroy(old);
    }
    enet_deinitialize();
    return failure;
}

} // namespace MM3D::Coop
