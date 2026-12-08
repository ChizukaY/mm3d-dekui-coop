#ifdef ENABLE_MM3D_PRESENTATION
#include "mm3d/interpolation_performance.h"
#endif
// Copyright 2016-2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv2 or any later version
// Refer to the license.txt file included.

#ifdef ENABLE_MM3D_PRESENTATION
#include "mm3d/classic_double_time.h"
#include "mm3d/notebook_inspector.h"
#include "mm3d/camera_instruction_probe.h"
#include "mm3d/form_camera.h"
#include "mm3d/fast_time.h"
#include "mm3d/camera_live.h"
#include "mm3d/camera_midpoint.h"
#include "mm3d/link_pose_capture.h"
#include "mm3d/diagnostics.h"
#include "mm3d/minimap.h"
#include "mm3d/native_minimap.h"
#include "mm3d/minimap_shortcut.h"
#include "mm3d/native_inventory.h"
#include "mm3d/dungeon_map.h"
#include "mm3d/effect_capture.h"
#include "mm3d/difficulty.h"
#include "mm3d/actor_draw_distance.h"
#include "mm3d/prop_draw_distance.h"
#include "mm3d/vegetation_draw_distance.h"
#include "mm3d/death_penalties.h"
#include "mm3d/classic_save_hooks.h"
#include "mm3d/bottle_healing.h"
#include "mm3d/inventory_shadow.h"
#include "mm3d/items_map_prompt.h"
#include "mm3d/menu_help.h"
#include "mm3d/world_map_prompt.h"
#include "mm3d/menu_tabs.h"
#include "mm3d/pause_capture.h"
#include "mm3d/photo_capture.h"
#include "mm3d/visibility_depth.h"
#include "mm3d/native_notebook.h"
#include "mm3d/native_file_select.h"
#include "mm3d/file_select_interpolation.h"
#include "mm3d/file_select_input.h"
#include "mm3d/file_select_prompt.h"
#include "mm3d/ocarina_prompt.h"
#include "mm3d/magic_border.h"
#include "mm3d/minigame_hud.h"
#include "mm3d/player_hud.h"
#include "mm3d/song_list.h"
#include "mm3d/double_time.h"
#include "mm3d/song_reset.h"
#include "mm3d/hud_buttons.h"
#include "mm3d/hud_item_background.h"
#include "mm3d/banners.h"
#include "mm3d/banner_interpolation.h"
#include "mm3d/song_effect.h"
#include "mm3d/native_item_present.h"
#include "mm3d/inventory_interpolation.h"
#include "mm3d/inventory_navigation.h"
#include "mm3d/menu_page_switch.h"
#include "mm3d/menu_memory.h"
#include "mm3d/menu_backdrop.h"
#include "mm3d/screen_shrink.h"
#include "mm3d/single_screen_text.h"
#include "mm3d/stick_controls.h"
#include "mm3d/simple_cheats.h"
#include "mm3d/prices.h"
#include "mm3d/menu_sound.h"
#include "mm3d/music.h"
#include "mm3d/tatl_reminders.h"
#include "mm3d/owl_sword.h"
#include "mm3d/owl_intro.h"
#include "mm3d/bomber_approach.h"
#include "mm3d/menu_close.h"
#include "mm3d/menu_shortcuts.h"
#include "mm3d/options_menu.h"
#include "mm3d/native_startup.h"
#include "mm3d/item_preview.h"
#include "mm3d/dialogue_scale.h"
#include "mm3d/message_layout.h"
#include "mm3d/cursor_interpolation.h"
#include "mm3d/classic_owl_draw.h"
#include "mm3d/classic_file_marker.h"
#include "mm3d/widescreen.h"
#include "mm3d/coop/coop.h"
#include "mm3d/coop/coop_clone.h"
#include "mm3d/coop/coop_probe.h"
#include "mm3d/coop/coop_puppet.h"
#include "mm3d/coop/coop_player2.h"
#include "mm3d/coop/coop_wallet.h"
#include "mm3d/coop/coop_team.h"
#include "mm3d/coop/coop_lockstep.h"
#include "mm3d/coop/coop_resync.h"
#include "common/hash.h"
#include "common/zstd_compression.h"
#include "core/hle/kernel/vm_manager.h"
#include "mm3d/coop/coop_sync.h"
#include "mm3d/coop/coop_warp.h"
#include "mm3d/coop/coop_skeleton.h"
#include "mm3d/coop/coop_enemies.h"
#include "core/hle/kernel/kernel.h"
#include "core/hle/kernel/process.h"
#endif
#include <csignal>
#include <cstring>
#include <dynarmic/interface/A32/a32.h>
#include <dynarmic/interface/optimization_flags.h>
#include "common/assert.h"
#include "common/microprofile.h"
#include "core/arm/dynarmic/arm_dynarmic.h"
#include "core/arm/dynarmic/arm_dynarmic_cp15.h"
#include "core/arm/dynarmic/arm_exclusive_monitor.h"
#include "core/arm/dynarmic/arm_tick_counts.h"
#include "core/arm/exception_handler.h"
#include "core/core.h"
#include "core/core_timing.h"
#ifdef ENABLE_GDBSTUB
#include "core/gdbstub/gdbstub.h"
#endif
#include "core/hle/kernel/svc.h"
#include "core/memory.h"

#ifndef SIGILL
constexpr u32 SIGILL = 4;
#endif

#ifndef SIGTRAP
constexpr u32 SIGTRAP = 5;
#endif

namespace Core {

class DynarmicUserCallbacks final : public Dynarmic::A32::UserCallbacks {
public:
    explicit DynarmicUserCallbacks(ARM_Dynarmic& parent)
        : parent(parent), svc_context(parent.system), memory(parent.memory) {}
    ~DynarmicUserCallbacks() = default;

#ifdef ENABLE_MM3D_PRESENTATION
    MM3D::FormCamera::Hook form_camera;
    MM3D::FormCamera::ArrivalLens arrival_lens;
    MM3D::FormCamera::OcarinaReturnLens ocarina_return_lens;
    MM3D::FormCamera::DekuFreeCamera deku_free_camera;
    MM3D::FormCamera::EntryRecoveryOrbit entry_recovery_orbit;
    unsigned form_trace_count=0,form_projection_count=0;
    float form_last_native=-1.f,form_last_output=-1.f,form_last_radius=-1.f;
    u32 form_last_mode=~0u;
    std::array<u32,6> form_last_pose{};
    bool form_trace_was_active=false;
    MM3D::NativeMinimap::Hook minimap_hook;
    MM3D::DungeonMap::Hook dungeon_map_hook;
    MM3D::InventoryShadow::Hook inventory_shadow_hook;
    MM3D::ItemsMapPrompt::Hook items_map_prompt_hook,map_items_prompt_hook;
    MM3D::MenuHelp::Hook menu_help_hook,select_help_hook;
    MM3D::WorldMapPrompt::Hook world_map_prompt_hook;
    MM3D::MenuTabs::Hook menu_tabs_hook;
    MM3D::NativeInventory::Hook inventory_hook;
    MM3D::OptionsMenu::Hook options_hook;
    MM3D::MenuPageSwitch::Hook menu_page_switch;
    MM3D::MenuMemory::Hook menu_memory;
    MM3D::MenuBackdrop::Hook menu_backdrop;
    // Temporary editor-only observation of pause ownership and capture lifetime.
    // Never stop the emulator or write guest state; log only bounded changes.
#if !defined(ENABLE_MM3D_GAME_FOLDER) && !defined(__ANDROID__)
    std::array<std::array<u32,18>,3> backdrop_trace_previous{};
    std::array<unsigned,3> backdrop_trace_count{};
#endif
    template<class M> void TraceMenuBackdrop(M& m,unsigned phase) {
#if !defined(ENABLE_MM3D_GAME_FOLDER) && !defined(__ANDROID__)
        if(phase>=backdrop_trace_count.size()||backdrop_trace_count[phase]>=128)return;
        using H=MM3D::MenuBackdrop::Hook;
        using MM3D::NativeInventory::Pointer;
        constexpr u32 ctx=MM3D::MenuBackdrop::ScreenContext;
        const u32 g=H::Game(m,ctx),current=m.Read(ctx+8).value_or(0);
        if(!g)return;
        const bool menu=H::Page(m,current)||m.Read(0x656b10)==current||m.Read(0x656b18)==current;
        if(!menu&&!menu_backdrop.owner)return;
        const u32 capture=m.Read(0x66889c).value_or(0),graphics=m.Read(g+0x100).value_or(0);
        const auto picture=H::Source(m,g,false);
        auto state=[&](u32 p){return Pointer(p,0x188)?MM3D::MenuPageSwitch::Byte(m,p+0x186).value_or(~0u):~0u;};
        const std::array<u32,18> now{
            g,current,m.Read(ctx+12).value_or(0),m.Read(g+0xaac).value_or(~0u),
            menu_backdrop.owner,menu_backdrop.page,capture,state(capture),graphics,state(graphics),
            m.Read(g+0x11018).value_or(0),u32(H::Ready(m,g)),u32(picture.has_value()),
            u32(menu_backdrop.Active(m)),
            picture?picture->geometry[0]:0,picture?picture->geometry[1]:0,
            picture?m.Read(picture->geometry[0]+0x10).value_or(0):0,
            picture?m.Read(picture->geometry[1]+0x10).value_or(0):0};
        if(backdrop_trace_count[phase]&&now==backdrop_trace_previous[phase])return;
        backdrop_trace_previous[phase]=now;++backdrop_trace_count[phase];
        LOG_INFO(Core_ARM11,"MM3D pause trace: phase={} frame={} game={:08X} current={:08X} pending={:08X} flags={:08X} owner={:08X} owned_page={:08X} capture={:08X}/{} graphics={:08X}/{} textures={:08X} ready={} source={} active={} geometry={:08X},{:08X} bound={:08X},{:08X}",
            phase,MM3D::guest_frames.load(),now[0],now[1],now[2],now[3],now[4],now[5],
            now[6],now[7],now[8],now[9],now[10],now[11],now[12],now[13],now[14],now[15],now[16],now[17]);
#endif
    }
    u32 menu_sound_context=0;
    MM3D::PauseCapture::Hook pause_capture_hook;
    MM3D::PhotoCapture::Hook photo_capture_hook;
    MM3D::VisibilityDepth::Hook visibility_depth_hook;
    MM3D::NativeNotebook::Hook notebook_hook;
    MM3D::NativeFileSelect::Hook file_select_hook;
    MM3D::FileSelectPrompt::Hook file_select_prompt_hook;
    MM3D::OcarinaPrompt::Hook ocarina_hook;
    MM3D::MagicBorder::Hook magic_hook;
    MM3D::MinigameHud::Hook minigame_hook;
    MM3D::PlayerHud::Hook player_hud_hook;
    MM3D::SongList::Hook song_hook;
    MM3D::DoubleTime::Hook double_time_hook;
    MM3D::ClassicDoubleTime::Hook classic_double_time_hook;
    MM3D::SongReset::Hook song_reset_hook;
    MM3D::HudButtons::Hook hud_buttons_hook;
    MM3D::HudItemBackground::Hook hud_item_background_hook;
    MM3D::Banners::Hook banner_hook;
    MM3D::NativeItemPresent::Hook item_present_hook;
    MM3D::NativeStartup::Hook startup_hook;
    MM3D::LinkPoseCapture::Hook link_pose_hook;
    MM3D::NativeStartup::PressHook press_hook;
    MM3D::NativeStartup::LoadingIconHook loading_icon_hook;
    MM3D::ItemPreview::Hook item_preview_hook;
    MM3D::StickControls::Hook stick_controls_hook;
    MM3D::Coop::Puppet coop_puppet;
    MM3D::Coop::ProgressSync coop_progress;
    MM3D::Coop::TimeSync coop_time;
    MM3D::Coop::WarpSync coop_warp;
    MM3D::Coop::PlayerSkeleton coop_skeleton;
    MM3D::Coop::EnemySync coop_enemies;
    MM3D::Coop::SecondPlayer coop_player2;      // local player 2 (experimental)
    MM3D::LocalPlayer2::PadBuilder player2_pad;
    MM3D::LocalPlayer2::Zoom player2_zoom;
    MM3D::Coop::WalletSwap player2_wallet;
    unsigned player2_ticks=0;
    MM3D::Coop::Hearts player2_hearts;
    MM3D::Coop::Aggro player2_aggro;
    u32 player1_buttons=0;
    bool player2_pickup=false,player1_busy=false;
    unsigned p1_select=0,p2_select=0;
    std::array<float,3> camera_shift{};
    std::array<float,3> camera_written{};
    std::array<float,3> at_written{},eye_before{},at_before{};u32 shifted_view=0,view_loads=0; // UnshiftView
    unsigned coop_call_kernel=0; // kernel calls during a co-op SpawnActor call
    std::optional<u32> draw_seed; // lockstep: the random seed when this frame's drawing began
    u64 hash_frame=0; // DEKUI_HASH_LOG
    u32 seen_joins=0;  // player 1's join presses handled
    bool hash_was_in_game=false,left_title=false; // lockstep hash checks after the title demo
    std::map<u32,u32> rand_callers;u32 rand_calls=0; // DEKUI_RAND_TRACE
    // Local player 2: the view's eye and target moved toward the second Link,
    // once per frame, as the view's matrices are built (the game copies its
    // camera into the view every frame, so nothing accumulates).
    void ShiftView(u32 view) {
        const auto rf=[&](u32 o){return std::bit_cast<float>(memory.Read32(view+o));};
        const std::array<float,3> eye{rf(0x28),rf(0x2c),rf(0x30)};
        ++view_loads;
        if(eye==camera_written)return; // this frame's already moved (second load), or not copied again
        float size=0;
        for(unsigned i=0;i<3;++i) {
            camera_shift[i]+=(MM3D::Coop::camera_target[i].load()-camera_shift[i])*.12f;
            size+=std::abs(camera_shift[i]);
        }
        if(!std::isfinite(size)) camera_shift={};
        if(size<.5f||!std::isfinite(size)) { camera_written=eye; return; }
        // The target moves toward the midpoint; the eye moves with it and backs
        // away along the view line, so both Links stay in sight even when player 2
        // is behind the camera.
        const std::array<float,3> at{rf(0x34),rf(0x38),rf(0x3c)};
        std::array<float,3> back{eye[0]-at[0],eye[1]-at[1],eye[2]-at[2]};
        const float len=std::sqrt(back[0]*back[0]+back[1]*back[1]+back[2]*back[2]);
        const float extra=!MM3D::Coop::camera_pull.load()?0.f:std::min(std::sqrt(camera_shift[0]*camera_shift[0]+camera_shift[2]*camera_shift[2])*1.5f,400.f);
        for(unsigned i=0;i<3;++i) {
            const float away=len>1.f&&std::isfinite(len)?back[i]/len*extra:0.f;
            memory.Write32(view+0x28+i*4,std::bit_cast<u32>(eye[i]+camera_shift[i]+away));
            memory.Write32(view+0x34+i*4,std::bit_cast<u32>(at[i]+camera_shift[i]));
            camera_written[i]=eye[i]+camera_shift[i]+away;
            at_written[i]=at[i]+camera_shift[i];
        }
        shifted_view=view;eye_before=eye;at_before=at;
    }
    // Online lockstep: the moved view is for this PC's picture only. At the next game
    // update the game's own eye and target are put back, so the game (the Links' stick
    // direction and the rest) reads the same camera on both PCs.
    void UnshiftView() {
        if(!shifted_view)return;
        const u32 view=shifted_view;shifted_view=0;
        const auto rf=[&](u32 o){return std::bit_cast<float>(memory.Read32(view+o));};
        static unsigned restored=0,skipped=0;
        if(std::array<float,3>{rf(0x28),rf(0x2c),rf(0x30)}!=camera_written||
           std::array<float,3>{rf(0x34),rf(0x38),rf(0x3c)}!=at_written) {++skipped;return;} // copied again by the game
        if(++restored%300==1)LOG_INFO(Core_ARM11,"Lockstep view: {} restored, {} already copied again (view {:08X}), {} view loads",restored,skipped,view,view_loads);
        for(unsigned i=0;i<3;++i) {
            memory.Write32(view+0x28+i*4,std::bit_cast<u32>(eye_before[i]));
            memory.Write32(view+0x34+i*4,std::bit_cast<u32>(at_before[i]));
        }
        camera_written={}; // the next view is moved again
    }
    // Lockstep own view (coop_lockstep.h): what the game reads from the picture (its 3x4
    // view matrix at play+0x374, its 4x4 view-projection at play+0xC474, which actors
    // are in sight) is made from the game's own camera with the same arithmetic on both
    // PCs, and an actor in sight of player 2's view counts as in sight on both.
    struct Sight {std::array<float,12> v{};std::array<float,16> vp{};};
    std::optional<Sight> sight;u64 sight_frame=~0ull;
    std::array<u32,16> sight_saved{};bool sight_swapped=false,sight_two=false;
    std::array<float,3> sight_d{};float sight_distance=0,sight_extent=0,sight_down=0;
    unsigned sight_frames=0,sight_promoted=0;
    std::optional<Sight> SightFrom(u32 game,const std::array<float,3>& eye,const std::array<float,3>& at,u32 view) {
        const auto rf=[&](u32 a){return std::bit_cast<float>(memory.Read32(a));};
        const std::array<float,3> up{rf(view+0x40),rf(view+0x44),rf(view+0x48)};
        const auto norm=[](std::array<float,3>& a){
            const float l=std::sqrt(a[0]*a[0]+a[1]*a[1]+a[2]*a[2]);
            if(!std::isfinite(l)||!(l>1e-6f))return false;
            for(auto& x:a)x/=l;
            return true;
        };
        const auto cross=[](const std::array<float,3>& a,const std::array<float,3>& b){
            return std::array<float,3>{a[1]*b[2]-a[2]*b[1],a[2]*b[0]-a[0]*b[2],a[0]*b[1]-a[1]*b[0]};
        };
        std::array<float,3> look{at[0]-eye[0],at[1]-eye[1],at[2]-eye[2]};
        if(!norm(look))return std::nullopt;
        auto right=cross(look,up);
        if(!norm(right))return std::nullopt;
        const std::array<float,3> back{-look[0],-look[1],-look[2]};
        const std::array<std::array<float,3>,3> r{right,cross(back,right),back};
        Sight s;
        for(unsigned i=0;i<3;++i) {
            for(unsigned j=0;j<3;++j)s.v[i*4+j]=r[i][j];
            s.v[i*4+3]=-(r[i][0]*eye[0]+r[i][1]*eye[1]+r[i][2]*eye[2]);
        }
        for(unsigned i=0;i<4;++i)
            for(unsigned j=0;j<4;++j) {
                float sum=j==3?rf(game+0x2b4+(i*4+3)*4):0.f; // projection (row major) times view
                for(unsigned k=0;k<3;++k)sum+=rf(game+0x2b4+(i*4+k)*4)*s.v[k*4+j];
                s.vp[i*4+j]=sum;
            }
        for(const float f:s.vp)if(!std::isfinite(f))return std::nullopt;
        return s;
    }
    // The game's eye and target (this PC's view may be moved while drawing).
    std::optional<std::pair<std::array<float,3>,std::array<float,3>>> GameCamera(u32 view) {
        if(shifted_view==view)return std::pair{eye_before,at_before};
        const auto rf=[&](u32 o){return std::bit_cast<float>(memory.Read32(view+o));};
        return std::pair{std::array<float,3>{rf(0x28),rf(0x2c),rf(0x30)},std::array<float,3>{rf(0x34),rf(0x38),rf(0x3c)}};
    }
    // Game update: the matrices the drawing left are replaced by the shared ones.
    void SightUpdate() {
        if(!MM3D::Lockstep::Network().ViewsDiffer())return;
        struct G{Memory::MemorySystem& memory;std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}} guest{memory};
        const auto game=MM3D::Coop::PlayContext(guest);
        const u32 view=memory.Read32(MM3D::CameraLive::CameraPointer);
        if(!game||!view)return;
        const auto cam=GameCamera(view);
        const auto s=cam?SightFrom(*game,cam->first,cam->second,view):std::nullopt;
        if(!s)return;
        for(unsigned i=0;i<12;++i)memory.Write32(*game+0x374+i*4,std::bit_cast<u32>(s->v[i]));
        for(unsigned i=0;i<16;++i)memory.Write32(*game+0xc474+i*4,std::bit_cast<u32>(s->vp[i]));
    }
    // Lockstep resync (coop_resync.h), game thread, at a game update both PCs reached:
    // the host sends the game memory pages that differ, the joining PC writes them.
    void LockstepResync() {
        namespace R=MM3D::Lockstep::Resync;
        auto& net=MM3D::Lockstep::Network();
        const auto start=std::chrono::steady_clock::now();
        const auto ms=[&]{return unsigned(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now()-start).count());};
        const auto process=parent.system.Kernel().GetCurrentProcess();
        const auto fail=[&](const char* why){LOG_WARNING(Core_ARM11,"Lockstep resync at update {} failed: {}",hash_frame,why);net.ResyncDone(hash_frame,ms(),false);};
        if(!process){fail("no process");return;}
        std::vector<R::Region> regions;
        static unsigned listed=0;
        for(const auto& [base,vma]:process->vm_manager.vma_map) {
            if(vma.type!=Kernel::VMAType::BackingMemory)continue;
            const auto state=vma.meminfo_state;
            const bool take=(u8(vma.permissions)&u8(Kernel::VMAPermission::Write))&&R::Wanted(base,vma.size)&&
                base+vma.size<=0x1F000000&& // not VRAM, thread-local storage or the shared pages
                (state==Kernel::MemoryState::Private||state==Kernel::MemoryState::Continuous||
                 state==Kernel::MemoryState::Aliased||state==Kernel::MemoryState::Locked);
            if(listed<2)LOG_INFO(Core_ARM11,"Lockstep resync: memory {:08X}+{:X} perm {} state {}{}",base,vma.size,
                                 u8(vma.permissions),u8(state),take?" (synced)":"");
            if(take)regions.push_back({base,vma.size});
        }
        ++listed;
        std::vector<u8> mem(R::Pages(regions)*R::PageSize);
        std::size_t off=0;
        for(const auto& r:regions){memory.ReadBlock(*process,r.base,mem.data()+off,r.size);off+=r.size;}
        std::vector<u64> hashes(R::Pages(regions));
        for(std::size_t i=0;i<hashes.size();++i)hashes[i]=Common::ComputeHash64(mem.data()+i*R::PageSize,R::PageSize);
        constexpr std::chrono::milliseconds wait{30000};
        if(net.Hosting()) {
            net.Post(R::Encode(R::Hashes{hash_frame,regions,hashes}));
            const auto need_bytes=net.WaitFor('N',wait);
            const auto need=need_bytes?R::DecodeNeed(*need_bytes):std::nullopt;
            if(!need||need->first!=hash_frame){fail("no page list from the joining PC");return;}
            const auto raw=R::PagesRaw(need->second,mem);
            const auto packed=Common::Compression::CompressDataZSTD(
                std::span<const u8>(reinterpret_cast<const u8*>(raw.data()),raw.size()),1);
            net.Post(R::EncodePages(hash_frame,std::string_view(reinterpret_cast<const char*>(packed.data()),packed.size())));
            LOG_INFO(Core_ARM11,"Lockstep resync at update {}: {} of {} pages ({} KiB in {} regions) sent, {} KiB packed, {} ms",
                     hash_frame,need->second.size(),hashes.size(),mem.size()/1024,regions.size(),packed.size()/1024,ms());
        } else {
            const auto host_bytes=net.WaitFor('S',wait);
            const auto host=host_bytes?R::DecodeHashes(*host_bytes):std::nullopt;
            if(!host||host->update!=hash_frame){fail(host?"the host is at another update":"no page hashes from the host");return;}
            if(host->regions!=regions){fail("the game memory is laid out differently");return;}
            const auto pages=R::Differing(host->pages,hashes);
            net.Post(R::EncodeNeed(hash_frame,pages));
            const auto data=net.WaitFor('P',wait);
            if(!data||data->size()<9||MM3D::Lockstep::Wire::Get(*data,1,8)!=hash_frame){fail("no pages from the host");return;}
            const auto raw=Common::Compression::DecompressDataZSTD(
                std::span<const u8>(reinterpret_cast<const u8*>(data->data())+9,data->size()-9));
            unsigned written=0;
            const bool ok=R::ForEachPage(std::string_view(reinterpret_cast<const char*>(raw.data()),raw.size()),
                [&](u32 page,std::string_view bytes){
                    if(const auto at=R::Address(regions,page)){memory.WriteBlock(*process,*at,bytes.data(),bytes.size());++written;}
                });
            if(!ok||written!=pages.size()){fail("damaged pages");return;}
            LOG_INFO(Core_ARM11,"Lockstep resync at update {}: {} of {} pages differed and were written, {} ms",
                     hash_frame,written,hashes.size(),ms());
        }
        net.ResyncDone(hash_frame,ms(),true);
        MM3D::LocalPlayer2::SetStatus(fmt::format("P2: resynced from the host ({} ms)",ms()));
    }
    // Local player 2 as a team (coop_team.h): revive and the off-screen arrow.
    template<class G> void TeamTick(G& guest,const MM3D::Coop::PlayerState& local) {
        namespace C=MM3D::Coop;
        const bool on=MM3D::LocalPlayer2::enabled.load();
        player2_aggro.Frame();
        const auto game=local.in_game?C::PlayContext(guest):std::nullopt;
        const u32 p1=game?guest.Read(*game+C::Aggro::PlayerHead).value_or(0):0;
        const u32 p2=on?coop_player2.Actor():0;
        const auto pos1=p1?C::ActorPosition(guest,p1):std::nullopt;
        const auto pos2=p2?C::ActorPosition(guest,p2):std::nullopt;
        // Lockstep research (DEKUI_HASH_LOG=1): every 60 game updates, a hash of the
        // save data in memory and the Links' places, to compare two runs of a movie.
        // Online lockstep sends the same hash to the partner to find a desync.
        static const bool hash_log=std::getenv("DEKUI_HASH_LOG")!=nullptr;
        auto& lockstep=MM3D::Lockstep::Network();
        if(hash_was_in_game&&!local.in_game)left_title=true;
        hash_was_in_game=local.in_game;
        if(++hash_frame%60==0&&(hash_log||lockstep.Active())) { // counted from power-on on both PCs
            u64 h=1469598103934665603ull;
            const auto mix=[&](u32 v){for(int i=0;i<4;++i){h^=(v>>(8*i))&0xff;h*=1099511628211ull;}};
            std::vector<u32> region;region.reserve(0x500);
            for(u32 a=0x7751dc;a<0x7751dc+0x1400;a+=4){region.push_back(guest.Read(a).value_or(0));mix(region.back());}
            // The game's random seed (Rand_Next at 0x14F55C), hashed; two more generator words,
            // only dumped: they follow what this PC's view shows (online each PC's view
            // follows its own Link) while the game itself stays the same.
            for(u32 a:{0x656b9cu,0x6b08f8u,0x6a0dd8u}){region.push_back(guest.Read(a).value_or(0));if(a==0x656b9cu)mix(region.back());}
            if(const char* dump=std::getenv("DEKUI_HASH_DUMP");dump&&hash_frame<=36000) {
                // Research: the hashed save data, to see which words differ between runs.
                if(std::FILE* out=std::fopen(fmt::format("{}/hash-{:05}.bin",dump,hash_frame).c_str(),"wb")) {
                    std::fwrite(region.data(),4,region.size(),out);std::fclose(out);
                }
                // DEKUI_HASH_DUMP_PLAY=1: the game's play state too (0x20000 bytes from GlobalContext).
                static const bool play_dump=std::getenv("DEKUI_HASH_DUMP_PLAY")!=nullptr;
                if(play_dump&&game)
                    if(std::FILE* out=std::fopen(fmt::format("{}/play-{:05}.bin",dump,hash_frame).c_str(),"wb")) {
                        std::vector<u32> words;words.reserve(0x8000);
                        for(u32 a=*game;a<*game+0x20000;a+=4)words.push_back(guest.Read(a).value_or(0));
                        std::fwrite(words.data(),4,words.size(),out);std::fclose(out);
                    }
            }
            const auto mix_pos=[&](const auto& p){if(p)for(float f:*p)mix(std::bit_cast<u32>(f));};
            mix_pos(pos1);mix_pos(pos2);
            // The title demo before the file select differs between runs (and is replaced
            // by the loaded file): checks start once a file is played.
            if(left_title&&local.in_game)lockstep.LocalHash(hash_frame,h);
            if(MM3D::Lockstep::RandTrace()) {
                // Research: who drew random numbers in these 60 updates (return addresses).
                std::string callers;
                for(const auto& [lr,n]:rand_callers)callers+=fmt::format(" {:X}x{}",lr,n);
                LOG_INFO(Core_ARM11,"Lockstep rand update {}: {} calls:{}",hash_frame,rand_calls,callers);
                rand_callers.clear();rand_calls=0;
            }
            if(hash_log)LOG_INFO(Core_ARM11,"Lockstep hash update {}: {:016X} seed {:08X} in_game {} scene {:02X} Link {} P2 {}",hash_frame,h,
                     region[0x500],local.in_game,local.scene,
                     pos1?fmt::format("{:.2f} {:.2f} {:.2f} [{:08X}{:08X}{:08X}]",(*pos1)[0],(*pos1)[1],(*pos1)[2],
                         std::bit_cast<u32>((*pos1)[0]),std::bit_cast<u32>((*pos1)[1]),std::bit_cast<u32>((*pos1)[2])):std::string("-"),
                     pos2?fmt::format("{:.2f} {:.2f} {:.2f} [{:08X}{:08X}{:08X}]",(*pos2)[0],(*pos2)[1],(*pos2)[2],
                         std::bit_cast<u32>((*pos2)[0]),std::bit_cast<u32>((*pos2)[1]),std::bit_cast<u32>((*pos2)[2])):std::string("-"));
        }
        std::string text;
        // Cutscene, talking, door (player 1 frozen): player 2 hidden and still.
        const bool was_busy=player1_busy;
        player1_busy=on&&p1&&p2&&(guest.Read(p1+0x11db0).value_or(0)&0x30000000u);
        if(was_busy&&!player1_busy&&pos1&&pos2&&C::Distance(*pos1,*pos2)>250.f) {
            coop_player2.Bring(guest,local);
            LOG_INFO(Core_ARM11,"Local player 2: back next to Link after a cutscene");
        }
        // Hold Select 1 s: player 2 to player 1 (pad Select or keypad *); keyboard C: player 1 to player 2.
        const u32 p2_buttons=MM3D::LocalPlayer2::Frame().buttons;
        p2_select=on&&p2&&!player1_busy&&(p2_buttons&MM3D::LocalPlayer2::Select)?p2_select+1:0;
        const u32 joins=MM3D::LocalPlayer2::frame_joins.load();
        const bool join=joins!=seen_joins;
        seen_joins=joins;
        p1_select=on&&p2&&!player1_busy&&join?30:0;
        if(p2_select==30) {
            coop_player2.Bring(guest,local);
            LOG_INFO(Core_ARM11,"Local player 2: teleported to player 1 (Select)");
        }
        if(p1_select==30&&pos2) {
            for(unsigned i=0;i<3;++i) {
                guest.Write(p1+0x24+i*4,std::bit_cast<u32>((*pos2)[i]+(i==0?40.f:0.f)));
                guest.Write(p1+0x64+i*4,0);
            }
            LOG_INFO(Core_ARM11,"Local player 2: player 1 teleported to player 2 (Select)");
        }
        // The view between the two (40% toward player 2), while they play.
        // Online lockstep: the game's camera follows player 1 on both PCs, with no pull-back.
        // With lockstep_own_view the joining PC's view is that camera carried over to player 2
        // (same direction, so player 2's stick means the same on both PCs), as the view is built.
        {
            std::array<float,3> shift{};
            const auto& net=MM3D::Lockstep::Network();
            const bool lockstep=net.Wanted();
            const bool follow_p2=lockstep&&net.Active()&&!net.Hosting()&&MM3D::Lockstep::own_view.load();
            if(follow_p2) {
                if(on&&p2&&!player1_busy&&pos1&&pos2&&!player2_hearts.Player2Down())
                    for(unsigned i=0;i<3;++i)shift[i]=(*pos2)[i]-(*pos1)[i];
            } else if(!lockstep&&on&&p2&&C::team_camera.load()&&!player1_busy&&pos1&&pos2&&!player2_hearts.Player2Down()&&
               C::Distance(*pos1,*pos2)<700.f)
                for(unsigned i=0;i<3;++i)shift[i]=((*pos2)[i]-(*pos1)[i])*.5f; // the midpoint
            C::camera_pull=!lockstep; // the view backs away to show both Links (local play only)
            for(unsigned i=0;i<3;++i)C::camera_target[i]=shift[i];
        }
        // Test aid: DEKUI_TEST_WARP=<entrance, hex> goes there 10 s into the game (after the file select).
        static bool left_game=false;static unsigned warp_ticks=0;
        if(!game){left_game=true;warp_ticks=0;} // the title demo plays before any file select
        if(const char* warp=std::getenv("DEKUI_TEST_WARP");warp&&left_game&&on&&p2&&game&&!player1_busy) {
            static bool warped=false; // once: a scene change also leaves the Play state for a moment
            if(!warped&&++warp_ticks==300) {
                warped=true;
                const u32 entrance=std::strtoul(warp,nullptr,16)&0xffff;
                C::Set(guest,*game+0xc52e,entrance,2);
                C::Set(guest,*game+0xc533,2,1);
                C::Set(guest,*game+0xc529,20,1);
                LOG_INFO(Core_ARM11,"Local player 2: test warp to entrance {:04X}",entrance);
            }
        }
        if(on&&C::team_hearts.load()&&game&&p2) {
            // Test aid: DEKUI_P2_KO=1 (player 1) or 2 (player 2) knocks that player
            // out 20 s after the second Link appears, once, to try reviving.
            static unsigned ko_ticks=0;static bool ko_done=false;
            if(const char* ko=std::getenv("DEKUI_P2_KO");ko&&!ko_done&&++ko_ticks==600) {
                ko_done=true;
                if(*ko=='1')C::Set(guest,C::Hearts::HealthAt,0,2);
                else player2_hearts.SetPlayer2Health(0);
                LOG_INFO(Core_ARM11,"Local player 2: test knock-out of player {}",*ko);
            }
        }
        if(on&&C::team_hearts.load()&&game) {
            const auto outcome=player2_hearts.Tick(guest,pos1,pos2,(player1_buttons&1)!=0,
                (MM3D::LocalPlayer2::Frame().buttons&MM3D::LocalPlayer2::A)!=0,p2!=0);
            if(outcome==C::Hearts::Outcome::RespawnPlayer2) {
                coop_player2.Bring(guest,local);
                LOG_INFO(Core_ARM11,"Local player 2: not revived in time, back next to Link with 3 hearts");
            } else if(outcome==C::Hearts::Outcome::GameOver) {
                LOG_INFO(Core_ARM11,"Local player 2: nobody revived player 1 (or both down): game over");
            } else if(outcome==C::Hearts::Outcome::Revived) {
                LOG_INFO(Core_ARM11,"Local player 2: revived");
            }
            static bool down1=false,down2=false;
            if(player2_hearts.Player1Down()!=down1||player2_hearts.Player2Down()!=down2) {
                down1=player2_hearts.Player1Down();down2=player2_hearts.Player2Down();
                LOG_INFO(Core_ARM11,"Local player 2: down P1={} P2={}",down1,down2);
            }
            if(static unsigned fairies=0;player2_hearts.fairies_used!=fairies) {
                fairies=player2_hearts.fairies_used;
                LOG_INFO(Core_ARM11,"Local player 2: a bottled fairy saved a player");
            }
            text=player2_hearts.Text();
        }
        if(!game) {
            player2_hearts.Reset();
            player2_wallet.Reset();
        }
        if(on&&C::team_enemies.load()&&p2)text+=(text.empty()?"":"\n")+fmt::format("enemies on P2: {}",player2_aggro.Retargeted());
        MM3D::LocalPlayer2::SetTeamText(text);
        // Off-screen arrow: local player 2, or the online partner's puppet.
        const u32 other=p2?p2:(C::Active()?coop_puppet.Actor():0);
        auto there=other?C::ActorPosition(guest,other):std::nullopt;
        bool shown=false;
        if(C::team_arrow.load()&&pos1&&there&&!player1_busy) {
            (*there)[1]+=35.f;
            if(static unsigned logged=0;logged<3&&++player2_ticks%300==0) {
                ++logged;std::string mtx;const u32 o=guest.Read(0x656b5c).value_or(0);
                for(u32 i=0;i<16&&o;++i)mtx+=fmt::format("{:.3f} ",std::bit_cast<float>(guest.Read(o+0xbc+i*4).value_or(0)));
                LOG_INFO(Core_ARM11,"Local player 2: projection fov {:.1f} matrix {}",std::bit_cast<float>(guest.Read(o+0x18).value_or(0)),mtx);
            }
            if(const auto s=C::Project(guest,*there,*pos1)) {
                shown=true;C::arrow_x=s->x;C::arrow_y=s->y;C::arrow_distance=s->distance;C::arrow_front=s->front;
            }
        }
        C::arrow_shown=shown;
    }
    struct CoopGuestCall {
        bool active=false,player2=false;
        MM3D::Coop::SpawnRequest request;
        std::array<u32,16> regs{};
        std::array<u32,64> ext{};
        u32 cpsr=0,fpscr=0,sp=0;
    } coop_call;
    MM3D::ClassicSaving::Hook classic_save_hook;
    MM3D::DeathPenalties::RespawnSound death_respawn_sound;
    MM3D::ClassicSaving::OwlDraw classic_owl_draw;
    MM3D::ClassicSaving::FileMarker classic_file_marker;
    // Bounded observation for the unresolved sword-activation movement hold.
    u32 owl_trace_actor=0,owl_trace_play=0,owl_trace_ticks=0;
    void TraceOwlState(const char* stage) {
        if(!owl_trace_actor||!owl_trace_play)return;
        const u32 player=memory.Read32OrNullopt(owl_trace_play+0x20dc).value_or(0);
        const auto read=[&](u32 at){return memory.Read32OrNullopt(at).value_or(0xffffffff);};
        LOG_INFO(Core_ARM11,"Owl activation trace: stage={} tick={} owl={:08x} play={:08x} player={:08x} owl_state={:08x} owl_action={:08x} actor_flags={:08x} player_action={:08x} talk_actor={:08x} talk_state={:08x} player_flags={:08x}/{:08x} cs={:08x}/{:08x}/{:08x} message={:08x}",
            stage,owl_trace_ticks,owl_trace_actor,owl_trace_play,player,
            read(owl_trace_actor+0x264),read(owl_trace_actor+0x268),read(owl_trace_actor+4),
            player?read(player+0x92c):0,player?read(player+0x930):0,player?read(player+0x950):0,
            player?read(player+0x11db0):0,player?read(player+0x11db4):0,
            read(0x687c14),read(0x687c18),read(0x687c20),read(owl_trace_play+0x825c));
    }

    MM3D::DialogueScale::Hook dialogue_hook;
    MM3D::CameraWriter::Instruction camera_instruction;
    void TraceCameraWrite(VAddr address, std::uint32_t value) {
        if(!parent.camera_tracing || !MM3D::CameraWriter::active.load() ||
           !MM3D::CameraWriter::Matches(value)) return;
        MM3D::CameraWriter::Hit hit;
        hit.instruction = camera_instruction; hit.address = address; hit.value = value;
        hit.core = parent.GetID();
        const auto process = parent.system.Kernel().GetCurrentProcess();
        if(!process) return;
        hit.process = process->process_id;
        hit.instruction_word = memory.Read32OrNullopt(hit.instruction.pc & ~3u).value_or(0);
        for(unsigned i=0; i<hit.stack.size(); ++i) {
            const std::uint64_t at = std::uint64_t(hit.instruction.sp) + i*4;
            if(at > 0xffffffffULL) break;
            const auto word = memory.Read32OrNullopt(static_cast<VAddr>(at));
            if(word) { hit.stack[i] = *word; hit.stack_valid |= 1u << i; }
        }
        MM3D::CameraWriter::Observe(hit);
    }
#endif
    std::optional<std::uint32_t> MemoryReadCode(VAddr vaddr) override {
        const auto instruction=memory.Read32OrNullopt(vaddr);
#ifdef ENABLE_MM3D_PRESENTATION
        if(instruction&&MM3D::ScreenShrink::Instruction(vaddr,*instruction)!=*instruction) {
            struct CodeMemory {Memory::MemorySystem& memory;std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}} code{memory};
            const auto process=parent.system.Kernel().GetCurrentProcess();
            if(process&&process->codeset&&process->codeset->program_id==0x0004000000125500ULL&&MM3D::ScreenShrink::CodeMatches(code))
                return MM3D::ScreenShrink::Instruction(vaddr,*instruction);
        }
        if(instruction&&MM3D::ClassicSaving::Instruction(vaddr,*instruction)!=*instruction) {
            struct CodeMemory {Memory::MemorySystem& memory;std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}} code{memory};
            const auto process=parent.system.Kernel().GetCurrentProcess();
            if(process&&process->codeset&&process->codeset->program_id==0x0004000000125500ULL&&MM3D::ClassicSaving::CodeMatches(code))
                return MM3D::ClassicSaving::Instruction(vaddr,*instruction);
        }
        if(instruction&&MM3D::Coop::Aggro::Instruction(vaddr,*instruction)!=*instruction) {
            const auto process=parent.system.Kernel().GetCurrentProcess();
            if(process&&process->codeset&&process->codeset->program_id==0x0004000000125500ULL)
                return MM3D::Coop::Aggro::Instruction(vaddr,*instruction);
        }
        if(instruction&&MM3D::Coop::Wallet::Instruction(vaddr,*instruction)!=*instruction) {
            const auto process=parent.system.Kernel().GetCurrentProcess();
            if(process&&process->codeset&&process->codeset->program_id==0x0004000000125500ULL)
                return MM3D::Coop::Wallet::Instruction(vaddr,*instruction);
        }
        if(instruction&&MM3D::Lockstep::RandTrace())
            for(std::size_t i=0;i<MM3D::Lockstep::RandHooks.size();++i)
                if(vaddr==MM3D::Lockstep::RandHooks[i].pc&&*instruction==MM3D::Lockstep::RandHooks[i].word)
                    return 0xef000000u|(MM3D::Lockstep::RandSVC+u32(i));
        // Lockstep: the game seeds its random numbers from the 3DS tick count, which differs
        // from PC to PC; Rand_Seed takes a seed made from the old one instead (coop_lockstep.h).
        if(instruction&&vaddr==MM3D::Lockstep::SeedPC&&*instruction==MM3D::Lockstep::SeedWord) {
            const auto process=parent.system.Kernel().GetCurrentProcess();
            if(process&&process->codeset&&process->codeset->program_id==0x0004000000125500ULL&&MM3D::Lockstep::FixedSeed()) {
                LOG_INFO(Core_ARM11,"Lockstep: random seed from the game, not the clock");
                return 0xef000000u|MM3D::Lockstep::SeedSVC;
            }
        }
        // Local player 2: the spawned second Player takes Link's object slot (coop_player2.h).
        if(instruction&&vaddr==MM3D::Coop::SecondPlayer::InitSlotPC&&*instruction==MM3D::Coop::SecondPlayer::InitSlotWord) {
            const auto process=parent.system.Kernel().GetCurrentProcess();
            if(process&&process->codeset&&process->codeset->program_id==0x0004000000125500ULL)
                return 0xef000000u|MM3D::Coop::SecondPlayer::InitSlotSVC;
        }
        // Lockstep own view: Actor_DrawAll's projection and in-sight test (coop_lockstep.h).
        if(instruction)
            for(std::size_t i=0;i<MM3D::Lockstep::SightHooks.size();++i)
                if(vaddr==MM3D::Lockstep::SightHooks[i].pc&&*instruction==MM3D::Lockstep::SightHooks[i].word) {
                    struct CodeMemory {Memory::MemorySystem& memory;std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}} code{memory};
                    const auto process=parent.system.Kernel().GetCurrentProcess();
                    if(process&&process->codeset&&process->codeset->program_id==0x0004000000125500ULL&&MM3D::Lockstep::FixedSeed()&&
                       MM3D::ActorDrawDistance::CodeMatches(code,MM3D::ActorDrawDistance::PC))
                        return 0xef000000u|(MM3D::Lockstep::SightSVC+u32(i));
                }
        if(instruction&&MM3D::LocalPlayer2::Instruction(vaddr,*instruction)!=*instruction) {
            const auto process=parent.system.Kernel().GetCurrentProcess();
            if(process&&process->codeset&&process->codeset->program_id==0x0004000000125500ULL)
                return MM3D::LocalPlayer2::Instruction(vaddr,*instruction);
        }
        if(instruction&&MM3D::StickControls::Instruction(vaddr,*instruction)!=*instruction) {
            struct CodeMemory {Memory::MemorySystem& memory;std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}} code{memory};
            const auto process=parent.system.Kernel().GetCurrentProcess();
            if(process&&process->codeset&&process->codeset->program_id==0x0004000000125500ULL&&MM3D::StickControls::CodeMatches(code,vaddr))
                return MM3D::StickControls::Instruction(vaddr,*instruction);
        }
        if(instruction&&MM3D::MinimapShortcut::Instruction(vaddr,*instruction)!=*instruction) {
            struct CodeMemory {Memory::MemorySystem& memory;std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}} code{memory};
            const auto process=parent.system.Kernel().GetCurrentProcess();
            if(process&&process->codeset&&process->codeset->program_id==0x0004000000125500ULL&&MM3D::MinimapShortcut::CodeMatches(code))
                return MM3D::MinimapShortcut::Instruction(vaddr,*instruction);
        }
        if(instruction&&MM3D::BottleHealing::Instruction(vaddr,*instruction)!=*instruction) {
            struct CodeMemory {Memory::MemorySystem& memory;std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}} code{memory};
            const auto process=parent.system.Kernel().GetCurrentProcess();
            if(process&&process->codeset&&process->codeset->program_id==0x0004000000125500ULL&&MM3D::BottleHealing::CodeMatches(code))
                return MM3D::BottleHealing::Instruction(vaddr,*instruction);
        }
        if(instruction&&MM3D::DeathPenalties::Instruction(vaddr,*instruction)!=*instruction) {
            struct CodeMemory {Memory::MemorySystem& memory;std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}} code{memory};
            const auto process=parent.system.Kernel().GetCurrentProcess();
            if(process&&process->codeset&&process->codeset->program_id==0x0004000000125500ULL&&MM3D::DeathPenalties::CodeMatches(code))
                return MM3D::DeathPenalties::Instruction(vaddr,*instruction);
        }
        if(instruction&&MM3D::Difficulty::SpawnInstruction(vaddr,*instruction)!=*instruction) {
            struct CodeMemory {Memory::MemorySystem& memory;std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}} code{memory};
            const auto process=parent.system.Kernel().GetCurrentProcess();
            if(process&&process->codeset&&process->codeset->program_id==0x0004000000125500ULL&&MM3D::Difficulty::SpawnCodeMatches(code,vaddr))
                return MM3D::Difficulty::SpawnInstruction(vaddr,*instruction);
        }
        if(instruction&&MM3D::PropDrawDistance::Instruction(vaddr,*instruction)!=*instruction) {
            struct CodeMemory {Memory::MemorySystem& memory;std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}} code{memory};
            const auto process=parent.system.Kernel().GetCurrentProcess();
            if(process&&process->codeset&&process->codeset->program_id==0x0004000000125500ULL&&MM3D::PropDrawDistance::CodeMatches(code,vaddr))
                return MM3D::PropDrawDistance::Instruction(vaddr,*instruction);
        }
        if(instruction&&MM3D::VegetationDrawDistance::Instruction(vaddr,*instruction)!=*instruction) {
            struct CodeMemory {Memory::MemorySystem& memory;std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}} code{memory};
            const auto process=parent.system.Kernel().GetCurrentProcess();
            if(process&&process->codeset&&process->codeset->program_id==0x0004000000125500ULL&&MM3D::VegetationDrawDistance::CodeMatches(code,vaddr))
                return MM3D::VegetationDrawDistance::Instruction(vaddr,*instruction);
        }
        if(instruction&&MM3D::ActorDrawDistance::Instruction(vaddr,*instruction)!=*instruction) {
            struct CodeMemory {Memory::MemorySystem& memory;std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}} code{memory};
            const auto process=parent.system.Kernel().GetCurrentProcess();
            if(process&&process->codeset&&process->codeset->program_id==0x0004000000125500ULL&&MM3D::ActorDrawDistance::CodeMatches(code,vaddr))
                return MM3D::ActorDrawDistance::Instruction(vaddr,*instruction);
        }
        if(instruction&&MM3D::Difficulty::Instruction(vaddr,*instruction)!=*instruction) {
            struct CodeMemory {Memory::MemorySystem& memory;std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}} code{memory};
            const auto process=parent.system.Kernel().GetCurrentProcess();
            if(process&&process->codeset&&process->codeset->program_id==0x0004000000125500ULL&&MM3D::Difficulty::CodeMatches(code,vaddr))
                return MM3D::Difficulty::Instruction(vaddr,*instruction);
        }
        if(instruction&&MM3D::FastTime::Instruction(vaddr,*instruction)!=*instruction) {
            struct CodeMemory {Memory::MemorySystem& memory;std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}} code{memory};
            const auto process=parent.system.Kernel().GetCurrentProcess();
            if(process&&process->codeset&&process->codeset->program_id==0x0004000000125500ULL&&MM3D::FastTime::CodeMatches(code))
                return MM3D::FastTime::Instruction(vaddr,*instruction);
        }
        if(instruction&&MM3D::NativeStartup::Instruction(vaddr,*instruction)!=*instruction) {
            struct CodeMemory {Memory::MemorySystem& memory;std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}} code{memory};
            const auto process=parent.system.Kernel().GetCurrentProcess();
            if(process&&process->codeset&&process->codeset->program_id==0x0004000000125500ULL&&MM3D::NativeStartup::CodeMatches(code))
                return MM3D::NativeStartup::Instruction(vaddr,*instruction);
        }
        if(instruction&&MM3D::ScheduleRows::Instruction(vaddr,*instruction)!=*instruction) {
            struct CodeMemory {Memory::MemorySystem& memory;std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}} code{memory};
            const auto process=parent.system.Kernel().GetCurrentProcess();
            if(process&&process->codeset&&process->codeset->program_id==0x0004000000125500ULL&&MM3D::ScheduleRows::CodeMatches(code))
                return MM3D::ScheduleRows::Instruction(vaddr,*instruction);
        }
        if(instruction&&MM3D::NotebookRows::Instruction(vaddr,*instruction)!=*instruction) {
            struct CodeMemory {Memory::MemorySystem& memory;std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}} code{memory};
            const auto process=parent.system.Kernel().GetCurrentProcess();
            if(process&&process->codeset&&process->codeset->program_id==0x0004000000125500ULL&&MM3D::NotebookRows::CodeMatches(code))
                return MM3D::NotebookRows::Instruction(vaddr,*instruction);
        }
        if(instruction && MM3D::NativeNotebook::MapInstruction(vaddr,*instruction)!=*instruction) {
            const auto process=parent.system.Kernel().GetCurrentProcess();
            struct CodeMemory { Memory::MemorySystem& memory;
                std::optional<u32> Read(u32 at) {return memory.Read32OrNullopt(at);} } code{memory};
            if(process&&process->codeset&&process->codeset->program_id==0x0004000000125500ULL&&MM3D::NativeNotebook::MapCodeMatches(code))
                return MM3D::NativeNotebook::MapInstruction(vaddr,*instruction);
        }
        if(instruction && MM3D::NativeNotebook::Instruction(vaddr,*instruction)!=*instruction) {
            const auto process=parent.system.Kernel().GetCurrentProcess();
            struct CodeMemory { Memory::MemorySystem& memory;
                std::optional<u32> Read(u32 at) {return memory.Read32OrNullopt(at);} } code{memory};
            if(process&&process->codeset&&process->codeset->program_id==0x0004000000125500ULL&&MM3D::NativeNotebook::CodeMatches(code))
                return MM3D::NativeNotebook::Instruction(vaddr,*instruction);
        }
        if(instruction && MM3D::ItemPreview::Instruction(vaddr,*instruction)!=*instruction) {
            const auto process=parent.system.Kernel().GetCurrentProcess();
            struct CodeMemory {
                Memory::MemorySystem& memory;
                std::optional<u32> Read(u32 at) { return memory.Read32OrNullopt(at); }
            } code{memory};
            if(process && process->codeset && process->codeset->program_id==0x0004000000125500ULL &&
               MM3D::ItemPreview::CodeMatches(code))
                return MM3D::ItemPreview::Instruction(vaddr,*instruction);
        }
        if(instruction&&MM3D::HudButtons::VisibilityInstruction(vaddr,*instruction)!=*instruction){
            struct ReadMemory {Memory::MemorySystem& memory;std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}} code{memory};
            const auto process=parent.system.Kernel().GetCurrentProcess();
            if(process&&process->codeset&&process->codeset->program_id==0x0004000000125500ULL&&MM3D::HudButtons::VisibilityCodeMatches(code))
                return MM3D::HudButtons::VisibilityInstruction(vaddr,*instruction);
        }
        if(instruction&&vaddr==MM3D::SongList::NavPC&&*instruction==MM3D::SongList::NavWord) {
            struct ReadMemory {Memory::MemorySystem& memory;std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}} code{memory};
            const auto process=parent.system.Kernel().GetCurrentProcess();
            if(process&&process->codeset&&process->codeset->program_id==0x0004000000125500ULL&&MM3D::SongList::CodeMatches(code))return 0xef000000|MM3D::SongList::NavSVC;
        }
        if(instruction&&MM3D::DungeonMap::Instruction(vaddr,*instruction)!=*instruction) {
            struct ReadMemory {Memory::MemorySystem& memory;std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}} code{memory};
            const auto process=parent.system.Kernel().GetCurrentProcess();
            if(process&&process->codeset&&process->codeset->program_id==0x0004000000125500ULL&&MM3D::DungeonMap::CodeMatches(code))
                return MM3D::DungeonMap::Instruction(vaddr,*instruction);
        }
        if(instruction&&MM3D::OptionsMenu::Instruction(vaddr,*instruction)!=*instruction) {
            const auto process=parent.system.Kernel().GetCurrentProcess();
            struct CodeMemory {Memory::MemorySystem& memory;std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}} code{memory};
            if(process&&process->codeset&&process->codeset->program_id==0x0004000000125500ULL&&MM3D::OptionsMenu::CodeMatches(code))
                return MM3D::OptionsMenu::Instruction(vaddr,*instruction);
        }
        if(instruction&&MM3D::MenuShortcuts::Instruction(vaddr,*instruction)!=*instruction) {
            const auto process=parent.system.Kernel().GetCurrentProcess();
            struct CodeMemory {Memory::MemorySystem& memory;std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}} code{memory};
            if(process&&process->codeset&&process->codeset->program_id==0x0004000000125500ULL&&MM3D::MenuShortcuts::CodeMatches(code))
                return MM3D::MenuShortcuts::Instruction(vaddr,*instruction);
        }
        if(instruction&&MM3D::MenuClose::Instruction(vaddr,*instruction)!=*instruction) {
            const auto process=parent.system.Kernel().GetCurrentProcess();
            struct CodeMemory {Memory::MemorySystem& memory;std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}} code{memory};
            if(process&&process->codeset&&process->codeset->program_id==0x0004000000125500ULL&&MM3D::MenuClose::CodeMatches(code))
                return MM3D::MenuClose::Instruction(vaddr,*instruction);
        }
        if(instruction&&MM3D::BomberApproach::Instruction(vaddr,*instruction)!=*instruction) {
            const auto process=parent.system.Kernel().GetCurrentProcess();
            struct CodeMemory {Memory::MemorySystem& memory;std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}} code{memory};
            if(process&&process->codeset&&process->codeset->program_id==0x0004000000125500ULL&&MM3D::BomberApproach::CodeMatches(code))
                return MM3D::BomberApproach::Instruction(vaddr,*instruction);
        }
        if(instruction&&MM3D::OwlIntro::Instruction(vaddr,*instruction)!=*instruction) {
            const auto process=parent.system.Kernel().GetCurrentProcess();
            struct CodeMemory {Memory::MemorySystem& memory;std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}} code{memory};
            if(process&&process->codeset&&process->codeset->program_id==0x0004000000125500ULL&&MM3D::OwlIntro::CodeMatches(code))
                return MM3D::OwlIntro::Instruction(vaddr,*instruction);
        }
        if(instruction&&MM3D::OwlSword::Instruction(vaddr,*instruction)!=*instruction) {
            const auto process=parent.system.Kernel().GetCurrentProcess();
            struct CodeMemory {Memory::MemorySystem& memory;std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}} code{memory};
            if(process&&process->codeset&&process->codeset->program_id==0x0004000000125500ULL&&MM3D::OwlSword::CodeMatches(code))
                return MM3D::OwlSword::Instruction(vaddr,*instruction);
        }
        if(instruction&&MM3D::TatlReminders::Instruction(vaddr,*instruction)!=*instruction) {
            const auto process=parent.system.Kernel().GetCurrentProcess();
            struct CodeMemory {Memory::MemorySystem& memory;std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}} code{memory};
            if(process&&process->codeset&&process->codeset->program_id==0x0004000000125500ULL&&MM3D::TatlReminders::CodeMatches(code))
                return MM3D::TatlReminders::Instruction(vaddr,*instruction);
        }
        if(instruction&&MM3D::Music::Instruction(vaddr,*instruction)!=*instruction) {
            const auto process=parent.system.Kernel().GetCurrentProcess();
            struct CodeMemory {Memory::MemorySystem& memory;std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}} code{memory};
            if(process&&process->codeset&&process->codeset->program_id==0x0004000000125500ULL&&MM3D::Music::CodeMatches(code))
                return MM3D::Music::Instruction(vaddr,*instruction);
        }
        if(instruction&&MM3D::MenuSound::Instruction(vaddr,*instruction)!=*instruction) {
            const auto process=parent.system.Kernel().GetCurrentProcess();
            struct CodeMemory {Memory::MemorySystem& memory;std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}} code{memory};
            if(process&&process->codeset&&process->codeset->program_id==0x0004000000125500ULL&&MM3D::MenuSound::CodeMatches(code))
                return MM3D::MenuSound::Instruction(vaddr,*instruction);
        }
        if(instruction&&MM3D::ClassicDoubleTime::Instruction(vaddr,*instruction)!=*instruction) {
            const auto process=parent.system.Kernel().GetCurrentProcess();
            struct CodeMemory {Memory::MemorySystem& memory;std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}} code{memory};
            if(process&&process->codeset&&process->codeset->program_id==0x0004000000125500ULL&&MM3D::ClassicDoubleTime::CodeMatches(code))
                return MM3D::ClassicDoubleTime::Instruction(vaddr,*instruction);
        }
        if(instruction&&MM3D::Prices::Instruction(vaddr,*instruction)!=*instruction) {
            const auto process=parent.system.Kernel().GetCurrentProcess();
            struct CodeMemory {Memory::MemorySystem& memory;std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}} code{memory};
            if(process&&process->codeset&&process->codeset->program_id==0x0004000000125500ULL&&MM3D::Prices::CodeMatches(code))
                return MM3D::Prices::Instruction(vaddr,*instruction);
        }
        if(instruction&&MM3D::SingleScreenText::Instruction(vaddr,*instruction)!=*instruction) {
            const auto process=parent.system.Kernel().GetCurrentProcess();
            struct CodeMemory {Memory::MemorySystem& memory;std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}} code{memory};
            if(process&&process->codeset&&process->codeset->program_id==0x0004000000125500ULL&&MM3D::SingleScreenText::CodeMatches(code))
                return MM3D::SingleScreenText::Instruction(vaddr,*instruction);
        }
        if(instruction&&MM3D::MenuBackdrop::Instruction(vaddr,*instruction)!=*instruction) {
            const auto process=parent.system.Kernel().GetCurrentProcess();
            struct CodeMemory {Memory::MemorySystem& memory;std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}} code{memory};
            if(process&&process->codeset&&process->codeset->program_id==0x0004000000125500ULL&&MM3D::MenuBackdrop::CodeMatches(code))
                return MM3D::MenuBackdrop::Instruction(vaddr,*instruction);
        }
        if(instruction&&MM3D::MenuMemory::Instruction(vaddr,*instruction)!=*instruction) {
            const auto process=parent.system.Kernel().GetCurrentProcess();
            struct CodeMemory {Memory::MemorySystem& memory;std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}} code{memory};
            if(process&&process->codeset&&process->codeset->program_id==0x0004000000125500ULL&&MM3D::MenuMemory::CodeMatches(code))
                return MM3D::MenuMemory::Instruction(vaddr,*instruction);
        }
        if(instruction&&MM3D::MenuPageSwitch::Instruction(vaddr,*instruction)!=*instruction) {
            const auto process=parent.system.Kernel().GetCurrentProcess();
            struct CodeMemory {Memory::MemorySystem& memory;std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}} code{memory};
            if(process&&process->codeset&&process->codeset->program_id==0x0004000000125500ULL&&MM3D::MenuPageSwitch::CodeMatches(code))
                return MM3D::MenuPageSwitch::Instruction(vaddr,*instruction);
        }
        if(instruction&&MM3D::InventoryNavigation::Instruction(vaddr,*instruction)!=*instruction) {
            const auto process=parent.system.Kernel().GetCurrentProcess();
            struct CodeMemory {Memory::MemorySystem& memory;std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}} code{memory};
            if(process&&process->codeset&&process->codeset->program_id==0x0004000000125500ULL&&MM3D::InventoryNavigation::CodeMatches(code))
                return MM3D::InventoryNavigation::Instruction(vaddr,*instruction);
        }
        if(instruction&&MM3D::NativeItemPresent::IntroInstruction(vaddr,*instruction)!=*instruction) {
            struct CodeMemory {Memory::MemorySystem& memory;std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}} code{memory};
            const auto process=parent.system.Kernel().GetCurrentProcess();
            if(process&&process->codeset&&process->codeset->program_id==0x0004000000125500ULL&&MM3D::NativeItemPresent::IntroCodeMatches(code))
                return MM3D::NativeItemPresent::IntroInstruction(vaddr,*instruction);
        }
        if (instruction && MM3D::VisibilityDepth::Instruction(vaddr, *instruction) != *instruction) {
            struct CodeMemory { Memory::MemorySystem& memory;
                std::optional<u32> Read(u32 at) { return memory.Read32OrNullopt(at); }
            } code{memory};
            const auto process = parent.system.Kernel().GetCurrentProcess();
            if (process && process->codeset && process->codeset->program_id == MM3D::VisibilityDepth::Title &&
                MM3D::VisibilityDepth::CodeMatches(code))
                return MM3D::VisibilityDepth::Instruction(vaddr, *instruction);
        }
        if(instruction&&MM3D::PhotoCapture::Instruction(vaddr,*instruction)!=*instruction) {
            struct CodeMemory {Memory::MemorySystem& memory;std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}} code{memory};
            const auto process=parent.system.Kernel().GetCurrentProcess();
            if(process&&process->codeset&&process->codeset->program_id==0x0004000000125500ULL&&MM3D::PhotoCapture::CodeMatches(code))
                return MM3D::PhotoCapture::Instruction(vaddr,*instruction);
        }
        if(instruction&&MM3D::PauseCapture::Instruction(vaddr,*instruction)!=*instruction) {
            struct CodeMemory {Memory::MemorySystem& memory;std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}} code{memory};
            const auto process=parent.system.Kernel().GetCurrentProcess();
            if(process&&process->codeset&&process->codeset->program_id==0x0004000000125500ULL&&MM3D::PauseCapture::CodeMatches(code))
                return MM3D::PauseCapture::Instruction(vaddr,*instruction);
        }
        if(instruction && MM3D::NativeInventory::Instruction(vaddr,*instruction)!=*instruction) {
            const auto process=parent.system.Kernel().GetCurrentProcess();
            struct CodeMemory {
                Memory::MemorySystem& memory;
                std::optional<u32> Read(u32 at) { return memory.Read32OrNullopt(at); }
            } code{memory};
            if(process && process->codeset && process->codeset->program_id==0x0004000000125500ULL &&
               MM3D::NativeInventory::CodeMatches(code))
                return MM3D::NativeInventory::Instruction(vaddr,*instruction);
        }
        if(instruction && MM3D::DialogueScale::Instruction(vaddr,*instruction)!=*instruction) {
            const auto process=parent.system.Kernel().GetCurrentProcess();
            struct CodeMemory {
                Memory::MemorySystem& memory;
                std::optional<u32> Read(u32 at) { return memory.Read32OrNullopt(at); }
            } code{memory};
            if(process && process->codeset && process->codeset->program_id==0x0004000000125500ULL &&
               MM3D::DialogueScale::CodeMatches(code))
                return MM3D::DialogueScale::Instruction(vaddr,*instruction);
        }
        if (instruction && MM3D::NativeMinimap::Instruction(vaddr,*instruction)!=*instruction) {
            const auto process=parent.system.Kernel().GetCurrentProcess();
            struct CodeMemory {
                Memory::MemorySystem& memory;
                std::optional<u32> Read(u32 at) { return memory.Read32OrNullopt(at); }
            } code{memory};
            if (process && process->codeset && process->codeset->program_id==0x0004000000125500ULL &&
                MM3D::NativeMinimap::CodeMatches(code))
                return MM3D::NativeMinimap::Instruction(vaddr,*instruction);
        }
        if(instruction&&MM3D::FormCamera::Instruction(vaddr,*instruction)!=*instruction) {
            struct CodeMemory {Memory::MemorySystem& memory;std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}} code{memory};
            const auto process=parent.system.Kernel().GetCurrentProcess();
            if(process&&process->codeset&&process->codeset->program_id==0x0004000000125500ULL&&MM3D::FormCamera::CodeMatches(code))
                return MM3D::FormCamera::Instruction(vaddr,*instruction);
        }
        if(instruction&&MM3D::CameraLive::ChangeModeInstruction(vaddr,*instruction)!=*instruction) {
            struct CodeMemory {Memory::MemorySystem& memory;std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}} code{memory};
            const auto process=parent.system.Kernel().GetCurrentProcess();
            if(process&&process->codeset&&process->codeset->program_id==0x0004000000125500ULL&&MM3D::CameraLive::ChangeModeCodeMatches(code))
                return MM3D::CameraLive::ChangeModeInstruction(vaddr,*instruction);
        }
        if(instruction&&MM3D::CameraLive::DialogueCameraInstruction(vaddr,*instruction)!=*instruction) {
            struct CodeMemory {Memory::MemorySystem& memory;std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}} code{memory};
            const auto process=parent.system.Kernel().GetCurrentProcess();
            if(process&&process->codeset&&process->codeset->program_id==0x0004000000125500ULL&&MM3D::CameraLive::DialogueCameraCodeMatches(code))
                return MM3D::CameraLive::DialogueCameraInstruction(vaddr,*instruction);
        }
        if(instruction&&MM3D::SongEffect::Instruction(vaddr,*instruction)!=*instruction) {
            struct CodeMemory {Memory::MemorySystem& memory;std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}} code{memory};
            const auto process=parent.system.Kernel().GetCurrentProcess();
            if(process&&process->codeset&&process->codeset->program_id==0x0004000000125500ULL&&MM3D::SongEffect::CodeMatches(code))
                return MM3D::SongEffect::Instruction(vaddr,*instruction);
        }
        if(instruction && MM3D::CameraLive::ProjectionInstruction(vaddr,*instruction)!=*instruction) {
            const auto process=parent.system.Kernel().GetCurrentProcess();
            struct CodeMemory {
                Memory::MemorySystem& memory;
                std::optional<u32> Read(u32 at) { return memory.Read32OrNullopt(at); }
            } code{memory};
            if(process && process->codeset && process->codeset->program_id==0x0004000000125500ULL &&
               MM3D::CameraLive::CodeMatches(code,vaddr))
                return MM3D::CameraLive::ProjectionInstruction(vaddr,*instruction);
        }
#endif
        return instruction;
    }

    std::uint8_t MemoryRead8(VAddr vaddr) override {
        return memory.Read8(vaddr);
    }
    std::uint16_t MemoryRead16(VAddr vaddr) override {
        return memory.Read16(vaddr);
    }
    std::uint32_t MemoryRead32(VAddr vaddr) override {
#ifdef ENABLE_MM3D_PRESENTATION
        if(vaddr>=Memory::VRAM_VADDR && vaddr<Memory::VRAM_VADDR_END &&
           MM3D::InterpolationPerformance::pending.load(std::memory_order_relaxed)) {
            const auto& regs=parent.jit->Regs();
            MM3D::InterpolationPerformance::GuestReadScope origin{vaddr,regs[15],regs[14]};
            return memory.Read32(vaddr);
        }
#endif
        return memory.Read32(vaddr);
    }
    std::uint64_t MemoryRead64(VAddr vaddr) override { return memory.Read64(vaddr); }

    void MemoryWrite8(VAddr vaddr, std::uint8_t value) override {
        memory.Write8(vaddr, value);
    }
    void MemoryWrite16(VAddr vaddr, std::uint16_t value) override {
        memory.Write16(vaddr, value);
    }
    void MemoryWrite32(VAddr vaddr, std::uint32_t value) override {
        memory.Write32(vaddr, value);
#ifdef ENABLE_MM3D_PRESENTATION
        TraceCameraWrite(vaddr, value);
#endif
    }
    void MemoryWrite64(VAddr vaddr, std::uint64_t value) override {
        memory.Write64(vaddr, value);
#ifdef ENABLE_MM3D_PRESENTATION
        TraceCameraWrite(vaddr, std::uint32_t(value));
        TraceCameraWrite(vaddr + 4, std::uint32_t(value >> 32));
#endif
    }

    bool MemoryWriteExclusive8(u32 vaddr, u8 value, u8 expected) override {
        return memory.WriteExclusive8(vaddr, value, expected);
    }
    bool MemoryWriteExclusive16(u32 vaddr, u16 value, u16 expected) override {
        return memory.WriteExclusive16(vaddr, value, expected);
    }
    bool MemoryWriteExclusive32(u32 vaddr, u32 value, u32 expected) override {
        const bool written = memory.WriteExclusive32(vaddr, value, expected);
#ifdef ENABLE_MM3D_PRESENTATION
        if(written) {
            TraceCameraWrite(vaddr, std::uint32_t(value));
        }
#endif
        return written;
    }
    bool MemoryWriteExclusive64(u32 vaddr, u64 value, u64 expected) override {
        const bool written = memory.WriteExclusive64(vaddr, value, expected);
#ifdef ENABLE_MM3D_PRESENTATION
        if(written) {
            TraceCameraWrite(vaddr, std::uint32_t(value));
            TraceCameraWrite(vaddr + 4, std::uint32_t(value >> 32));
        }
#endif
        return written;
    }

    void InterpreterFallback(VAddr pc, std::size_t num_instructions) override {
        // Should never happen.
        UNREACHABLE_MSG("InterpeterFallback reached with pc = 0x{:08x}, code = 0x{:08x}, num = {}",
                        pc, MemoryReadCode(pc).value(), num_instructions);
    }

    void CallSVC(std::uint32_t swi) override {
#ifdef ENABLE_MM3D_PRESENTATION
        if (swi == MM3D::VisibilityDepth::FirstSVC || swi == MM3D::VisibilityDepth::FirstSVC + 1) {
            auto& regs = parent.jit->Regs();
            const bool enabled = MM3D::CameraMidpoint::enabled.load();
            const auto generation = MM3D::CameraMidpoint::generation.load();
            if (swi == MM3D::VisibilityDepth::FirstSVC) {
                struct CodeMemory { Memory::MemorySystem& memory;
                    std::optional<u32> Read(u32 at) { return memory.Read32OrNullopt(at); }
                } code{memory};
                visibility_depth_hook.Begin(code, enabled, MM3D::guest_frames.load(), generation);
                regs[0] = 0; // displaced MOV r0,#0; flags unchanged
            } else {
                const auto cached = visibility_depth_hook.Read(regs[2], regs[0], enabled, generation);
                if (cached) regs[0] = *cached;
                else {
                    const u32 address = regs[2] + (regs[0] << 2);
                    MM3D::InterpolationPerformance::GuestReadScope origin{
                        address, MM3D::VisibilityDepth::LoadPC, regs[14]};
                    regs[0] = memory.Read32(address); // exact displaced LDR on every fallback
                }
            }
            return;
        }
        if(swi==MM3D::ScreenShrink::GuardSVC) {
            auto& regs=parent.jit->Regs();
            regs[15]=MM3D::ScreenShrink::Guard(regs[5],regs[0],parent.jit->Cpsr(),regs[3]);
            return;
        }
        if(swi==MM3D::ScreenShrink::SVC) {
            struct Guest {Memory::MemorySystem& memory;
                std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}
                void Write(u32 at,u32 value){memory.Write32(at,value);}
            } guest{memory};
            MM3D::ScreenShrink::Store(guest,parent.jit->Regs()[0],parent.jit->ExtRegs()[0],
                MM3D::Widescreen::supported_layout.load());
            return;
        }

        if(swi>=MM3D::ClassicSaving::FirstSVC&&swi<MM3D::ClassicSaving::FirstSVC+MM3D::ClassicSaving::Sites.size()) {
            struct GuestMemory {Memory::MemorySystem& memory;
                std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}
                void Write(u32 at,u32 value){memory.Write32(at,value);}} guest{memory};
            struct Service {
                bool Begin(unsigned slot,MM3D::ClassicSaving::Kind kind){return MM3D::ClassicSaving::BeginWrite(slot,kind);}
                bool Finish(unsigned slot,MM3D::ClassicSaving::Kind kind){return MM3D::ClassicSaving::FinishWrite(slot,kind);}
                void Load(unsigned slot,std::span<const std::uint8_t> bytes){MM3D::ClassicSaving::Resume(slot,bytes);}
            } service;
            const bool trace_owl=swi==MM3D::ClassicSaving::FirstSVC+15&&
                MM3D::OwlSword::QuietCompletion(guest,parent.jit->Regs()[4]);
            if(trace_owl) {
                owl_trace_actor=parent.jit->Regs()[4];owl_trace_play=parent.jit->Regs()[6];owl_trace_ticks=0;
                TraceOwlState("completion-before-release");
            }
            const bool trace_return=swi==MM3D::ClassicSaving::FirstSVC+17&&MM3D::ClassicSaving::ResumeNoticeArmed();
            const bool trace_return_finish=swi==MM3D::ClassicSaving::FirstSVC+16&&classic_save_hook.returning.player&&parent.jit->Regs()[0]==2;
            const bool trace_finish=swi==MM3D::ClassicSaving::FirstSVC+16&&classic_save_hook.quiet_player!=0;
            const u32 native_message_state=trace_finish?parent.jit->Regs()[0]:0;
            if(swi==MM3D::ClassicSaving::FirstSVC+19&&
               (MM3D::ClassicSaving::ResumeNoticeArmed()||classic_save_hook.returning.player)) {
                const auto& r=parent.jit->Regs();
                const u32 height=(guest.Read(r[0]).value_or(0)>>8)&255;
                const bool hidden=classic_save_hook.returning.HideFocusBars(guest);
                const u32 state=height|(hidden?0x100:0)|(MM3D::ClassicSaving::ResumeNoticeArmed()?0x200:0);
                static u32 last_state=~0u;
                if(state!=last_state) {
                    last_state=state;
                    LOG_INFO(Core_ARM11,"Classic owl return bars: height={} hidden={} pending={}",
                             height,hidden,MM3D::ClassicSaving::ResumeNoticeArmed());
                }
            }
            classic_save_hook.Handle(guest,parent.jit->Regs(),swi-MM3D::ClassicSaving::FirstSVC,service);
            if(trace_return&&!MM3D::ClassicSaving::ResumeNoticeArmed())
                LOG_INFO(Core_ARM11,"Classic owl return: {}",classic_save_hook.returning.player?"native conversation started before idle input":"unsupported message resource; notice skipped");
            if(trace_return_finish)LOG_INFO(Core_ARM11,"Classic owl return: native conversation finished; movement released");
            if(trace_finish)LOG_INFO(Core_ARM11,"Owl activation trace: conversation state native={} effective={}",native_message_state,parent.jit->Regs()[0]);
            if(trace_owl) {
                const auto& r=parent.jit->Regs();
                LOG_INFO(Core_ARM11,"Owl activation trace: quiet completion r0={:08x} r1={:08x} r2={} lr={:08x} pc={:08x}",r[0],r[1],r[2],r[14],r[15]);
            }
            if(MM3D::ClassicSaving::enabled && swi<=MM3D::ClassicSaving::FirstSVC+1) {
                const auto& regs=parent.jit->Regs();
                const u32 ctx=regs[swi==MM3D::ClassicSaving::FirstSVC?0:4];
                const u32 status=guest.Read(ctx+0x180).value_or(~0u);
                static u32 last_ctx=0,last_status=~0u;
                if(ctx!=last_ctx||status!=last_status) {
                    last_ctx=ctx;last_status=status;
                    LOG_INFO(Core_ARM11,"Classic cycle trace: ctx={:08x} state={:08x} status={} window={:08x} captured={:08x}",
                        ctx,guest.Read(ctx+0x13c).value_or(0),status,
                        guest.Read(ctx+0x174).value_or(0),classic_save_hook.cycle);
                }
            }
            return;
        }
        if(swi==MM3D::Coop::Wallet::ReturnSVC) {
            // After Player_UpdateCommon (local player 2): player 1's wallet back.
            auto& r=parent.jit->Regs();
            r[0]=39; // displaced MOV r0,#39
            struct GuestMemory {Memory::MemorySystem& memory;
                std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}
                void Write(u32 at,u32 value){memory.Write32(at,value);}} guest{memory};
            if(player2_wallet.Active())player2_wallet.End(guest);
            player2_hearts.End(guest); // the real hearts back (either player)
            return;
        }
        if(swi==MM3D::Coop::Aggro::CallSVC) {
            // Actor_UpdateAll's BLX r2 (the actor's update): an enemy nearer to
            // local player 2 sees it as "the player" for this update.
            auto& r=parent.jit->Regs();
            struct GuestMemory {Memory::MemorySystem& memory;
                std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}
                void Write(u32 at,u32 value){memory.Write32(at,value);}} guest{memory};
            if(MM3D::LocalPlayer2::enabled.load()&&MM3D::Coop::team_enemies.load()&&coop_player2.Actor())
                player2_aggro.Before(guest,r[4],r[7],coop_player2.Actor(),player2_hearts.Player1Down(),player2_hearts.Player2Down());
            player2_pickup=player2_aggro.Pickup();
            if(player2_pickup) {
                // An item on the ground nearer to player 2: its wallet and hearts for that update.
                if(MM3D::LocalPlayer2::own_wallet.load()) {
                    player2_wallet.SetPath(MM3D::LocalPlayer2::WalletPath());
                    player2_wallet.Begin(guest);
                }
                if(MM3D::Coop::team_hearts.load())player2_hearts.BeginPlayer2(guest);
            }
            const u32 target=r[2];
            r[14]=MM3D::Coop::Aggro::BackPC;
            r[15]=target&~1u;
            if(target&1)parent.jit->SetCpsr(parent.jit->Cpsr()|0x20u);
            return;
        }
        if(swi==MM3D::Coop::Aggro::BackSVC) {
            auto& r=parent.jit->Regs();
            r[2]=r[4]; // displaced MOV r2,r4
            struct GuestMemory {Memory::MemorySystem& memory;
                std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}
                void Write(u32 at,u32 value){memory.Write32(at,value);}} guest{memory};
            player2_aggro.After(guest);
            if(player2_pickup) {
                player2_pickup=false;
                if(player2_wallet.Active())player2_wallet.End(guest);
                player2_hearts.End(guest);
            }
            return;
        }
        if(swi==MM3D::LocalPlayer2::CallSVC) {
            // Player_Update's BL Player_UpdateCommon (local player 2): the second
            // Player gets player 2's pad in the buffer the game cleared for it.
            auto& r=parent.jit->Regs();
            struct HeartMemory {Memory::MemorySystem& memory;
                std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}
                void Write(u32 at,u32 value){memory.Write32(at,value);}} hearts_guest{memory};
            if(coop_player2.Actor()&&r[0]!=coop_player2.Actor()&&MM3D::LocalPlayer2::enabled.load()) {
                // Player 1's update (local player 2 present): its A for reviving,
                // its hearts shadowed, its pad cleared while down.
                const bool pad_ok=MM3D::Coop::GuestPointer(r[2],MM3D::LocalPlayer2::PadSize);
                player1_buttons=pad_ok?memory.Read32(r[2]+8):0;
                if(MM3D::Coop::team_hearts.load())player2_hearts.BeginPlayer1(hearts_guest,true);
                if(player2_hearts.Player1Down()&&pad_ok)
                    for(u32 i=0;i<MM3D::LocalPlayer2::PadSize/4;++i)memory.Write32(r[2]+i*4,0);
            } else if(MM3D::Coop::team_hearts.load()&&player2_hearts.Player1Down()) {
                player2_hearts.BeginPlayer1(hearts_guest,false); // down, player 2 gone: kept until the timer ends
            }
            if(coop_player2.Actor()&&r[0]==coop_player2.Actor()&&MM3D::LocalPlayer2::enabled.load()) {
                auto in=MM3D::LocalPlayer2::Frame(); // as of the last input update
                if(player2_hearts.Player2Down()||player1_busy)in={}; // down, or a cutscene/text: no input
                const u32 keys=in.buttons;
                const auto words=player2_pad.Build(in.buttons,in.x,in.y);
                if(MM3D::Coop::team_hearts.load())player2_hearts.BeginPlayer2(hearts_guest);
                if(MM3D::Coop::GuestPointer(r[2],MM3D::LocalPlayer2::PadSize))
                    for(u32 i=0;i<words.size();++i)memory.Write32(r[2]+i*4,words[i]);
                if(MM3D::LocalPlayer2::own_wallet.load()) {
                    struct GuestMemory {Memory::MemorySystem& memory;
                        std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}
                        void Write(u32 at,u32 value){memory.Write32(at,value);}} guest{memory};
                    player2_wallet.SetPath(MM3D::LocalPlayer2::WalletPath());
                    if(!player2_wallet.Player2()) {
                        // The save's item area (items, masks, ..., counts at +1B4) when the wallet starts.
std::string hex;
                        for(u32 o=0x178;o<0x1f0;++o)hex+=fmt::format("{:02X}{}",MM3D::Coop::Get(guest,0x7751dc+o,1).value_or(0),(o-0x177)%8?"":" ");
                        LOG_INFO(Core_ARM11,"Local player 2: save +178..+1EF: {}",hex);
                    }
                    player2_wallet.Begin(guest); // its own rupees and counts for this update
                }
                static unsigned logged=0;
                if(logged<3||(keys&&logged<20)) {
                    ++logged;
                    LOG_INFO(Core_ARM11,"Local player 2: second Link {:08X} updated with pad {:08X} (buffer {:08X})",r[0],keys,r[2]);
                }
            }
            r[14]=MM3D::LocalPlayer2::CallPC+4;
            r[15]=MM3D::LocalPlayer2::UpdateCommon;
            return;
        }
        if(swi==MM3D::StickControls::PadSVC||swi==MM3D::StickControls::MapSVC) {
            struct GuestMemory {Memory::MemorySystem& memory;
                std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}
                void Write(u32 at,u32 value){memory.Write32(at,value);}} guest{memory};
            auto& r=parent.jit->Regs();
            if(static bool dumped=false;!dumped&&swi==MM3D::StickControls::PadSVC) {
                // Research aid (local player 2): DEKUI_CODE_DUMP=<file> writes the
                // patched game code 0x100000-0x900000 once, for offline disassembly.
                dumped=true;
                if(const char* path=std::getenv("DEKUI_CODE_DUMP");path&&*path) {
                    std::vector<u32> words(0x200000);
                    for(u32 i=0;i<words.size();++i)words[i]=memory.Read32OrNullopt(0x100000+i*4).value_or(0);
                    if(std::FILE* f=std::fopen(path,"wb")) {
                        std::fwrite(words.data(),4,words.size(),f);std::fclose(f);
                        LOG_INFO(Core_ARM11,"Code dump written to {}",path);
                    }
                }
            }
            if(swi==MM3D::StickControls::PadSVC) {
                // Co-op M3: SpawnActor returns here (LR = PadPC). Hand back its
                // result, restore the interrupted pad update and run it normally.
                // A stale call (save state loaded mid-call) has a different stack.
                if(coop_call.active&&r[13]!=coop_call.sp)coop_call.active=false;
                if(coop_call.active) {
                    const u32 result=r[0];
                    r=coop_call.regs;parent.jit->ExtRegs()=coop_call.ext;
                    parent.jit->SetCpsr(coop_call.cpsr);parent.jit->SetFpscr(coop_call.fpscr);
                    coop_call.active=false;
                    if(coop_call.player2)coop_player2.Spawned(guest,coop_call.request,result);
                    else coop_puppet.Spawned(guest,coop_call.request,result);
                    LOG_INFO(Core_ARM11,"Co-op {}: SpawnActor(0x{:X}, param {}) returned {:08X}",
                             coop_call.player2?"local player 2":"puppet",
                             coop_call.request.id,coop_call.request.param,result);
                } else {
                    // Co-op M1: read-only player observation, once per game update.
                    if(MM3D::Lockstep::Network().Wanted()) {
                        UnshiftView(); // this PC's view, not the game's
                        // Drawing draws random numbers for what this PC's view shows; the
                        // game's seed goes back to where drawing began, on both PCs.
                        if(draw_seed){memory.Write32(MM3D::Lockstep::SeedAddress,*draw_seed);draw_seed.reset();}
                        SightUpdate();
                        if(MM3D::Lockstep::Network().TakeResyncDue())LockstepResync();
                        // Test aid: DEKUI_LOCKSTEP_FORCE_DESYNC=<game update> changes this PC's random
                        // seed at that game update (the next hash checks differ, the host resyncs).
                        static const u64 force_at=[]{const char* v=std::getenv("DEKUI_LOCKSTEP_FORCE_DESYNC");return v?std::strtoull(v,nullptr,10):0ull;}();
                        if(force_at&&hash_frame==force_at) {
                            memory.Write32(MM3D::Lockstep::SeedAddress,memory.Read32(MM3D::Lockstep::SeedAddress)^0x5a5a5a5a);
                            LOG_INFO(Core_ARM11,"Lockstep test: random seed changed at update {} (forced desync)",hash_frame);
                        }
                    }
                    if(player2_wallet.Active())player2_wallet.End(guest); // never left swapped
                    player2_hearts.End(guest);
                    player2_wallet.Save(MM3D::LocalPlayer2::WalletPath(),++player2_ticks);
                    if(const auto w=player2_wallet.Player2();w&&MM3D::LocalPlayer2::own_wallet.load())
                        MM3D::LocalPlayer2::SetWalletText(w->Text());
                    const auto local=MM3D::Coop::Probe(guest);
                    MM3D::Coop::OnGameUpdate(local);
                    TeamTick(guest,local); // revive, off-screen arrow
                    // Animated partner: share the local Link (world pose from the renderer)
                    // and hand the partner's pose to the renderer.
                    // Local player 2 uses the same clone, posed like Link at the second Link's place.
                    // Lockstep: player 2 is this game's second Link on both PCs, drawn the same way.
                    const bool lockstep=MM3D::Lockstep::Network().Wanted();
                    const bool partner=MM3D::Coop::Active()&&!lockstep;
                    const bool player2_clone=MM3D::LocalPlayer2::enabled.load()&&coop_player2.Actor()&&!partner;
                    MM3D::LinkPoseCapture::share=partner||player2_clone;
                    coop_skeleton.Tick(guest,local,MM3D::LinkPoseCapture::share.load()); // the Player's skeleton in any form
                    auto world=MM3D::CoopClone::TakeLocal();
                    if(world&&partner)MM3D::Coop::PublishPose(world->bones,world->frame);
                    if(player2_clone) {
                        // Lockstep: the game's own draw of the second Link is turned off at a game
                        // update on both PCs, not when this PC's renderer hands over a pose.
                        if(lockstep)coop_player2.HideNative(guest,local);
                        if(world) {
                            auto pose=coop_player2.Clone(guest,local,*world);
                            if(player1_busy)pose.reset(); // cutscene, talking, door: player 2 hidden
                            MM3D::CoopClone::SetRemote(std::move(pose));
                        }
                    } else MM3D::CoopClone::SetRemote(MM3D::Coop::CloneSource(local));
                    coop_progress.Tick(guest,local); // M4: compare / merge story progress
                    coop_time.Tick(guest,local);     // M5: the host's clock
                    coop_warp.Tick(guest,local,coop_progress.TakeWarps()); // follow to cutscenes, temples, bosses
                    coop_enemies.Tick(guest,local,coop_progress.TakeEnemies()); // shared kills and damage
                    auto spawn=coop_puppet.Update(guest,local,MM3D::Coop::RemoteForPuppet());
                    bool player2=false;
                    if(!spawn&&(spawn=coop_player2.Update(guest,local)))player2=true;
                    if(spawn) {
                        // Call the game's SpawnActor from this game-thread point:
                        // save every register, set up AAPCS (hard-float) arguments,
                        // return to PadPC so this handler resumes the pad update.
                        coop_call.active=true;coop_call.player2=player2;coop_call.request=*spawn;coop_call_kernel=0;
                        coop_call.regs=r;coop_call.ext=parent.jit->ExtRegs();
                        coop_call.cpsr=parent.jit->Cpsr();coop_call.fpscr=parent.jit->Fpscr();
                        const u32 sp=(r[13]-16)&~7u;
                        memory.Write32(sp,u32(u16(spawn->ry)));memory.Write32(sp+4,u32(u16(spawn->rz)));
                        memory.Write32(sp+8,spawn->param);memory.Write32(sp+12,0);
                        r[0]=spawn->lists;r[1]=spawn->game;r[2]=spawn->id;r[3]=u32(u16(spawn->rx));
                        r[13]=sp;coop_call.sp=sp;
                        for(unsigned i=0;i<3;++i)parent.jit->ExtRegs()[i]=std::bit_cast<u32>(spawn->pos[i]);
                        r[14]=MM3D::StickControls::PadPC;r[15]=MM3D::Coop::SpawnActorPC;
                        parent.jit->SetCpsr(parent.jit->Cpsr()&~0x20u); // ARM state
                        return;
                    }
                    MM3D::Coop::ReportPuppet(coop_puppet.Actor(),coop_puppet.Spawns(),coop_puppet.Failures());
                }
                stick_controls_hook.Pad(guest,r);
                MM3D::SimpleCheats::MoonJump(guest);
            }
            else stick_controls_hook.Map(guest,r);
            return;
        }
        if(swi==MM3D::MinimapShortcut::SVC) {
            struct GuestMemory {Memory::MemorySystem& memory;
                std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}} guest{memory};
            MM3D::MinimapShortcut::Handle(guest,parent.jit->Regs());
            return;
        }
        if(swi>=MM3D::BottleHealing::FirstSVC&&swi<MM3D::BottleHealing::FirstSVC+3) {
            struct GuestMemory {Memory::MemorySystem& memory;std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}} guest{memory};
            MM3D::BottleHealing::Apply(guest,parent.jit->Regs(),swi-MM3D::BottleHealing::FirstSVC,
                MM3D::BottleHealing::red_hearts.load(),MM3D::BottleHealing::blue_hearts.load(),
                MM3D::BottleHealing::fairy_hearts.load());
            return;
        }
        if(swi==MM3D::DeathPenalties::FirstSVC||swi==MM3D::DeathPenalties::FirstSVC+1||
           swi==MM3D::DeathPenalties::SceneSoundSVC) {
            struct GuestMemory {Memory::MemorySystem& memory;
                std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}
                void Write(u32 at,u32 value){memory.Write32(at,value);}} guest{memory};
            if(swi==MM3D::DeathPenalties::FirstSVC)
                MM3D::DeathPenalties::Death(guest,parent.jit->Regs(),MM3D::DeathPenalties::lose_rupees.load());
            else if(swi==MM3D::DeathPenalties::FirstSVC+1)
                MM3D::DeathPenalties::Continue(guest,parent.jit->Regs(),MM3D::DeathPenalties::world_ends.load(),
                    MM3D::DeathPenalties::advance_six_hours.load(),&death_respawn_sound);
            else
                death_respawn_sound.SceneInit(guest,parent.jit->Regs());
            return;
        }
        if(swi>=MM3D::FastTime::FirstSVC&&swi<MM3D::FastTime::FirstSVC+MM3D::FastTime::Hooks.size()) {
            struct Guest {Memory::MemorySystem& memory;
                std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}
                void Write(u32 at,u32 value){memory.Write32(at,value);}} guest{memory};
            MM3D::FastTime::Update(guest,parent.jit->Regs(),swi,MM3D::FastTime::enabled.load());
            return;
        }
        if(swi==MM3D::Difficulty::SpawnSVC) {
            struct GuestMemory {Memory::MemorySystem& memory;
                std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}
                void Write(u32 at,u32 value){memory.Write32(at,value);}} guest{memory};
            MM3D::Difficulty::Spawn(guest,parent.jit->Regs(),MM3D::Difficulty::disable_heart_drops.load(),
                                    MM3D::Difficulty::disable_rupee_drops.load(),
                                    MM3D::Difficulty::disable_fairy_drops.load(),
                                    MM3D::Difficulty::disable_magic_drops.load(),
                                    MM3D::Difficulty::disable_ammo_pickups.load());
            return;
        }
        if(swi>=MM3D::VegetationDrawDistance::FirstSVC&&swi<MM3D::VegetationDrawDistance::FirstSVC+MM3D::VegetationDrawDistance::Hooks.size()) {
            struct GuestMemory {Memory::MemorySystem& memory;std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}} guest{memory};
            MM3D::VegetationDrawDistance::Load(guest,swi-MM3D::VegetationDrawDistance::FirstSVC,
                parent.jit->Regs(),parent.jit->ExtRegs(),MM3D::PropDrawDistance::multiplier.load());
            return;
        }
        if(swi>=MM3D::PropDrawDistance::FirstSVC&&swi<MM3D::PropDrawDistance::FirstSVC+MM3D::PropDrawDistance::Hooks.size()) {
            MM3D::PropDrawDistance::Load(swi-MM3D::PropDrawDistance::FirstSVC,parent.jit->Regs(),
                parent.jit->ExtRegs(),MM3D::PropDrawDistance::multiplier.load());
            return;
        }
        if(swi==MM3D::Lockstep::SeedSVC) {
            // Rand_Seed's "ldr r1, =seed"; the seed it stores next is made from the old one.
            auto& regs=parent.jit->Regs();
            const u32 old=memory.Read32(MM3D::Lockstep::SeedAddress);
            const u32 seed=MM3D::Lockstep::NextSeed(old);
            static unsigned logged=0;
            if(logged<20){++logged;LOG_INFO(Core_ARM11,"Lockstep: Rand_Seed({:08X}) from {:08X} becomes {:08X} at update {}",regs[0],regs[14],seed,hash_frame);}
            regs[0]=seed;
            regs[1]=MM3D::Lockstep::SeedAddress;
            return;
        }
        if(swi>=MM3D::Lockstep::RandSVC&&swi<MM3D::Lockstep::RandSVC+MM3D::Lockstep::RandHooks.size()) {
            // Research: the replaced "ldr rN, =seed" of a random number function.
            auto& regs=parent.jit->Regs();
            const auto& hook=MM3D::Lockstep::RandHooks[swi-MM3D::Lockstep::RandSVC];
            regs[hook.reg]=0x656b9c;
            ++rand_callers[regs[14]|(draw_seed?0x80000000u:0u)];++rand_calls; // top bit: while drawing
            return;
        }
        if(swi==MM3D::ActorDrawDistance::SVC) {
            struct GuestMemory {Memory::MemorySystem& memory;std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}} guest{memory};
            auto& ext=parent.jit->ExtRegs();
            ext[0]=MM3D::ActorDrawDistance::Apply(guest,parent.jit->Regs()[4],ext[16],
                                               MM3D::ActorDrawDistance::multiplier.load());
            ext[0]=MM3D::PropDrawDistance::Apply(guest,parent.jit->Regs()[4],ext[0],
                                              MM3D::PropDrawDistance::multiplier.load());
            sight_distance=std::bit_cast<float>(ext[0]);sight_extent=std::bit_cast<float>(ext[1]);sight_down=std::bit_cast<float>(ext[2]);
            return;
        }
        if(swi==MM3D::Coop::SecondPlayer::InitSlotSVC) {
            // Actor_Init's "ldrsb r1, [r4, #30]" (the actor's object slot). The second Player
            // spawned by our call takes Link's slot, where Link's current form's model is.
            namespace C=MM3D::Coop;
            auto& regs=parent.jit->Regs();
            const u32 actor=regs[4];
            if(coop_call.active&&coop_call.player2&&memory.Read16(actor)==0) {
                u32 link=memory.Read32(coop_call.request.game+C::ActorListHeads+C::SecondPlayer::PlayerCategory*C::ActorListStride+4);
                if(link==actor)link=memory.Read32(actor+C::ActorNext);
                if(link&&link!=actor&&memory.Read16(link)==0) {
                    const u8 slot=memory.Read8(link+C::SecondPlayer::ObjectSlot),own=memory.Read8(actor+C::SecondPlayer::ObjectSlot);
                    if(slot!=own) {
                        memory.Write8(actor+C::SecondPlayer::ObjectSlot,slot);
                        LOG_INFO(Core_ARM11,"Local player 2: second Player takes Link's object slot {} (was {})",slot,own);
                    }
                }
            }
            regs[1]=u32(s32(s8(memory.Read8(actor+C::SecondPlayer::ObjectSlot))));
            return;
        }
        if(swi>=MM3D::Lockstep::SightSVC&&swi<MM3D::Lockstep::SightSVC+MM3D::Lockstep::SightHooks.size()) {
            auto& regs=parent.jit->Regs();
            auto& ext=parent.jit->ExtRegs();
            const bool on=MM3D::Lockstep::Network().ViewsDiffer();
            const auto rf=[&](u32 a){return std::bit_cast<float>(memory.Read32(a));};
            if(swi==MM3D::Lockstep::SightSVC) {
                regs[1]=regs[4]+36; // the replaced add
                if(!on)return;
                const u32 matrix=regs[0],game=regs[5];
                if(matrix!=game+0xc474)return;
                if(sight_frame!=hash_frame) {
                    // Once a drawing: the shared view-projection, and player 2's offset.
                    sight_frame=hash_frame;sight.reset();sight_two=false;
                    const u32 view=memory.Read32(MM3D::CameraLive::CameraPointer);
                    if(const auto cam=view?GameCamera(view):std::nullopt)sight=SightFrom(game,cam->first,cam->second,view);
                    struct G{Memory::MemorySystem& memory;std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}} guest{memory};
                    const u32 p1=guest.Read(game+MM3D::Coop::Aggro::PlayerHead).value_or(0);
                    const u32 p2=MM3D::LocalPlayer2::enabled.load()?coop_player2.Actor():0;
                    const auto pos1=p1?MM3D::Coop::ActorPosition(guest,p1):std::nullopt;
                    const auto pos2=p2?MM3D::Coop::ActorPosition(guest,p2):std::nullopt;
                    if(pos1&&pos2) {
                        for(unsigned i=0;i<3;++i)sight_d[i]=(*pos2)[i]-(*pos1)[i];
                        sight_two=std::isfinite(sight_d[0]+sight_d[1]+sight_d[2]);
                    }
                    if(sight&&++sight_frames<=3) {
                        float most=0;
                        for(unsigned i=0;i<16;++i)most=std::max(most,std::abs(sight->vp[i]-rf(matrix+i*4)));
                        LOG_INFO(Core_ARM11,"Lockstep sight: shared view-projection differs from this PC's picture by {} at most",most);
                    }
                }
                if(!sight)return;
                for(unsigned i=0;i<16;++i) {
                    sight_saved[i]=memory.Read32(matrix+i*4);
                    memory.Write32(matrix+i*4,std::bit_cast<u32>(sight->vp[i]));
                }
                sight_swapped=true;
                return;
            }
            if(swi==MM3D::Lockstep::SightSVC+1) {
                ext[0]=memory.Read32(regs[4]+248); // the replaced vldr
                if(sight_swapped) {
                    for(unsigned i=0;i<16;++i)memory.Write32(regs[5]+0xc474+i*4,sight_saved[i]);
                    sight_swapped=false;
                }
                return;
            }
            // The in-sight result: an actor out of the shared view but in sight of player 2's
            // view (the same eye moved by player 2's offset) counts as in sight.
            u32 result=regs[0]&0xff;
            if(result&&on&&sight&&sight_two) {
                const u32 actor=regs[4],game=regs[5];
                std::array<float,3> p{rf(actor+0xf0),rf(actor+0xf4),rf(actor+0xf8)};
                float w=rf(actor+0xfc);
                const auto& m=sight->vp;
                for(unsigned i=0;i<3;++i)p[i]-=m[i*4]*sight_d[0]+m[i*4+1]*sight_d[1]+m[i*4+2]*sight_d[2];
                w-=m[12]*sight_d[0]+m[13]*sight_d[1]+m[14]*sight_d[2];
                if(MM3D::Lockstep::SightTest(sight_distance,sight_extent,sight_down,p,w,memory.Read32(game+0x210),
                                             rf(game+0x2b4),rf(game+0x2c8))==0) {
                    result=0;
                    if(++sight_promoted%2000==1)LOG_INFO(Core_ARM11,"Lockstep sight: {} actors in sight of player 2 only",sight_promoted);
                }
            }
            regs[0]=result;
            u32 cpsr=parent.jit->Cpsr()&~0xc0000000u; // ands: N and Z from the result, C and V kept
            if(!result)cpsr|=0x40000000u;
            parent.jit->SetCpsr(cpsr);
            return;
        }
        if(swi==MM3D::Difficulty::DefenseSVC) {
            auto& regs=parent.jit->Regs();
            regs[4]=MM3D::Difficulty::DefenseDelta(regs[4],regs[1],parent.jit->Cpsr(),
                MM3D::Difficulty::weaker_enhanced_defense.load());
            return; // MOV without S: preserve CPSR and all other registers.
        }
        if(swi==MM3D::Difficulty::SVC) {
            auto& regs=parent.jit->Regs();
            regs[2]=MM3D::Difficulty::ApplyDamage(regs[2],regs[4],MM3D::Difficulty::damage_multiplier.load());
            return; // displaced ADD does not alter CPSR or the other registers
        }
        if(swi==MM3D::NativeStartup::FirstSVC||swi==MM3D::NativeStartup::FirstSVC+1) {
            struct TitleMemory {Memory::MemorySystem& memory;
                std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}
                void Write(u32 at,u32 value){memory.Write32(at,value);}} guest{memory};
            auto& regs=parent.jit->Regs();
            if(swi==MM3D::NativeStartup::FirstSVC) {
                startup_hook.Enter(guest,regs[0]);
                link_pose_hook.Enter(guest,regs[0]);regs[5]=regs[0];
            } else {
                startup_hook.Matrix(guest,regs[5],regs[4]);
                link_pose_hook.MatrixBuilt(guest,regs[5],regs[4],MM3D::guest_frames.load());
                regs[0]=memory.Read32(regs[5]+0xc);
            }
            return;
        }
        if(swi>=MM3D::ItemPreview::FirstSVC && swi<MM3D::ItemPreview::FirstSVC+MM3D::ItemPreview::PCs.size()) {
            struct PreviewMemory {
                Memory::MemorySystem& memory;
                std::optional<u32> Read(u32 at) { return memory.Read32OrNullopt(at); }
                void Write(u32 at,u32 value) { memory.Write32(at,value); }
            } guest{memory};
            auto& regs=parent.jit->Regs();
            switch(swi-MM3D::ItemPreview::FirstSVC) {
            case 0:
                item_preview_hook.Enter(guest,regs[0],regs[1]);
                // Shared Items/Masks entry runs after the complete icon array is built.
                inventory_hook.Capture(guest,regs[0]);
                regs[4]=regs[0]; break;
            case 1: item_preview_hook.Leave(regs[0]); regs[4]=regs[0]; break;
            case 2: item_preview_hook.ModelFrame(regs[0]); dungeon_map_hook.ModelFrame(guest,regs[0]); regs[4]=regs[0]; break;
            case 3: item_preview_hook.ModelBegin(guest,regs[4],regs[6]); dungeon_map_hook.preview.ModelBegin(guest,regs[4],regs[6]); regs[1]=regs[6]; break;
            case 4: dungeon_map_hook.preview.ModelEnd(guest); item_preview_hook.ModelEnd(guest); break; // displaced NOP
            case 5:
                item_preview_hook.EnterGear(guest,regs[0],regs[1]);
                inventory_hook.CaptureGear(guest,regs[0]);
                regs[4]=regs[0]; break;
            case 6:
                // This shared Gear Close instruction is dispatched through
                // ItemPreview first; release the backdrop's owned pause bit too.
                menu_backdrop.Release(guest);
                item_preview_hook.Leave(regs[0]);
                if(inventory_hook.gear_page==regs[0]) inventory_hook.Capture(guest,0);
                regs[5]=regs[0]; break;
            }
            return;
        }
        if(swi==MM3D::ScheduleRows::FirstSVC||swi==MM3D::ScheduleRows::FirstSVC+1) {
            struct RowMemory {Memory::MemorySystem& memory;
                std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}
                void Write(u32 at,u32 value){memory.Write32(at,value);}} guest{memory};
            auto& regs=parent.jit->Regs();
            if(swi==MM3D::ScheduleRows::FirstSVC) {
                notebook_hook.schedule_rows.Enter(guest,regs[0]);regs[4]=regs[0];
            } else {
                regs[1]=0; // Native stop/reset path for Schedule vertical scrolling.
                regs[2]=0; // Displaced MOV r2,#0.
            }
            return;
        }
        if(swi==MM3D::NotebookRows::SyncSVC) {
            struct RowMemory {Memory::MemorySystem& memory;
                std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}} guest{memory};
            auto& regs=parent.jit->Regs();
            if(notebook_hook.row_window.ImmediateScroll(guest,regs[0],regs[2],regs[3])) {
                regs[2]|=8; // Populate the changed window now.
                regs[3]=0; // Native reset path, without the deferred scroll animation.
            }
            regs[4]=regs[0];return;
        }
        if(swi==MM3D::NotebookRows::FirstSVC||swi==MM3D::NotebookRows::FirstSVC+1) {
            struct RowMemory {Memory::MemorySystem& memory;
                std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}
                void Write(u32 at,u32 value){memory.Write32(at,value);}} guest{memory};
            auto& regs=parent.jit->Regs();
            if(swi==MM3D::NotebookRows::FirstSVC){notebook_hook.row_window.Enter(guest,regs[0]);regs[4]=regs[0];}
            else {notebook_hook.row_window.Leave(guest);regs[0]=regs[4];}
            return;
        }
        if(swi==MM3D::NativeNotebook::MapInputSVC||swi==0xffffd3) {
            struct NotebookMemory {Memory::MemorySystem& memory;
                std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);} } guest{memory};
            const auto& regs=parent.jit->Regs();
            parent.jit->SetCpsr(swi==0xffffd3 ?
                MM3D::NativeNotebook::ScheduleInputFlags(guest,regs[4],regs[3],parent.jit->Cpsr()) :
                MM3D::NativeNotebook::MapInputFlags(guest,regs[4],regs[3],parent.jit->Cpsr()));
            return;
        }
        if(swi==MM3D::NativeNotebook::SVC) {
            struct NotebookMemory {Memory::MemorySystem& memory;
                std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);} } guest{memory};
            auto& regs=parent.jit->Regs();notebook_hook.Capture(guest,regs[0]);regs[4]=regs[0];return;
        }
        if(swi==MM3D::SongList::NavSVC){
            auto& r=parent.jit->Regs();
            if(MM3D::SongList::enabled&&song_hook.panel&&memory.Read32OrNullopt(r[4]+0x14)==std::optional<u32>(song_hook.panel)){
                auto context=memory.Read32OrNullopt(r[7]+4);
                auto input=context?memory.Read32OrNullopt(*context+0x16c):std::optional<u32>{};
                auto a=input?memory.Read32OrNullopt(*input+0x34):std::optional<u32>{};
                auto b=input?memory.Read32OrNullopt(*input+0x8c):std::optional<u32>{};
                auto flags=memory.Read32OrNullopt(r[5]+0x1f8),mask=memory.Read32OrNullopt(r[6]+0x1c);
                if(a&&b&&flags&&mask)r[2]=MM3D::SongList::Selection(r[1],*a|*b,(*flags&*mask)!=0);
            }
            const u32 a=r[1],b=r[2],d=a-b;
            const u32 flags=(d&0x80000000u)|(d==0?0x40000000u:0)|(a>=b?0x20000000u:0)|(((a^b)&(a^d)&0x80000000u)>>3);
            parent.jit->SetCpsr((parent.jit->Cpsr()&0x0fffffffu)|flags);return;
        }
        if(swi==MM3D::BomberApproach::FirstSVC||swi==MM3D::BomberApproach::FirstSVC+1) {
            struct Guest {Memory::MemorySystem& memory;
                std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}} guest{memory};
            auto& r=parent.jit->Regs();
            const bool suppress=MM3D::BomberApproach::Suppress(guest,r[4]);
            if(swi==MM3D::BomberApproach::FirstSVC) {
                const auto original=static_cast<u32>(static_cast<s32>(static_cast<s16>(memory.Read16(r[5]+0x8c))));
                r[0]=MM3D::BomberApproach::State(original,suppress);
            } else if(suppress)r[15]=MM3D::BomberApproach::ResetPC;
            else r[1]=0xf;
            return;
        }
        if(swi==MM3D::OwlIntro::FirstSVC||swi==MM3D::OwlIntro::FirstSVC+1) {
            auto& r=parent.jit->Regs();
            if(swi==MM3D::OwlIntro::FirstSVC)MM3D::OwlIntro::Enter(r);
            else r[0]=MM3D::OwlIntro::TatlFlags(memory.Read8(r[0]+0x2d3));
            return;
        }
        if(swi==MM3D::OwlSword::FirstSVC||swi==MM3D::OwlSword::FirstSVC+1||
           swi==MM3D::OwlSword::TriggerSVC) {
            struct Guest {Memory::MemorySystem& memory;
                std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}
                void Write(u32 at,u32 value){memory.Write32(at,value);}} guest{memory};
            auto& r=parent.jit->Regs();
            if(swi==MM3D::OwlSword::TriggerSVC) {
                MM3D::OwlSword::StrikeTrigger(guest,r);
            }
            else if(swi==MM3D::OwlSword::FirstSVC) {
                r[4]=r[0];
                const auto before=guest.Read(r[4]+0x268);
                MM3D::OwlSword::BlockFeatherAcceptance(guest,r[4],MM3D::ClassicSaving::enabled.load());
                MM3D::OwlSword::Update(guest,r[4]);
                if(before!=guest.Read(r[4]+0x268)&&guest.Read(r[4]+0x268)==MM3D::OwlSword::Activate) {
                    owl_trace_actor=r[4];owl_trace_play=r[1];owl_trace_ticks=0;
                    TraceOwlState("sword-hit");
                }
                if(owl_trace_actor==r[4]&&owl_trace_play==r[1]&&owl_trace_ticks<180) {
                    ++owl_trace_ticks;
                    if(owl_trace_ticks<=3||owl_trace_ticks%30==0)TraceOwlState("actor-update");
                }
            }
            else if(MM3D::OwlSword::Locked(guest,r[0]) ||
                    MM3D::OwlSword::FeatherBlocked(guest,r[0],MM3D::ClassicSaving::enabled.load()))r[0]=0;
            else {r[14]=MM3D::OwlSword::OfferPC+4;r[15]=0x3c322c;}
            return;
        }
        if(swi==MM3D::TatlReminders::SVC) {
            struct Guest {Memory::MemorySystem& memory;
                std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}
                void Write(u32 at,u32 value){memory.Write32(at,value);}} guest{memory};
            auto& r=parent.jit->Regs();
            r[4]=MM3D::TatlReminders::Request(guest,r[0],r[1]);return;
        }
        if(swi==MM3D::Music::SVC) {
            struct SoundMemory {Memory::MemorySystem& memory;
                std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}
                void Write(u32 at,u32 word){memory.Write32(at,word);}} guest{memory};
            const auto& regs=parent.jit->Regs();
            MM3D::Music::Store(guest,regs[4],regs[5],parent.jit->ExtRegs()[16]);return;
        }
        if(swi==MM3D::MenuSound::SVC) {
            struct SoundMemory {Memory::MemorySystem& memory;
                std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}
                void Write(u32 at,u32 value){memory.Write32(at,value);}} guest{memory};
            auto& r=parent.jit->Regs();
            MM3D::MenuSound::Store(guest,menu_sound_context,r[4],r[0]);return;
        }
        if(swi>=MM3D::ClassicDoubleTime::FirstSVC&&swi<MM3D::ClassicDoubleTime::FirstSVC+MM3D::ClassicDoubleTime::Sites.size()) {
            struct Guest {Memory::MemorySystem& memory;
                std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}
                void Write(u32 at,u32 value){memory.Write32(at,value);}} guest{memory};
            const auto site=swi-MM3D::ClassicDoubleTime::FirstSVC;
            const bool owned=classic_double_time_hook.target.has_value();
            auto& r=parent.jit->Regs();
            classic_double_time_hook.Handle(guest,r,site);
            if(site==0&&MM3D::ClassicDoubleTime::enabled.load())
                LOG_INFO(Core_ARM11,"Classic Double Time: dispatch PC={:08X}, question={}, message_data={:08X}",
                    r[15],classic_double_time_hook.target?int(classic_double_time_hook.target->question):-1,
                    classic_double_time_hook.message_data);
            else if(owned&&(site==2||site==3))
                LOG_INFO(Core_ARM11,"Classic Double Time: choice site={}, continuation={:08X}",site,r[15]);
            return;
        }
        if(swi>=MM3D::Prices::FirstSVC&&swi<MM3D::Prices::FirstSVC+MM3D::Prices::Sites.size()) {
            struct Guest {Memory::MemorySystem& memory;
                std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}} guest{memory};
            MM3D::Prices::Execute(guest,parent.jit->Regs(),swi-MM3D::Prices::FirstSVC,MM3D::Prices::multiplier.load());
            return;
        }
        if(swi==MM3D::SingleScreenText::SVC) {
            struct Guest {Memory::MemorySystem& memory;
                std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}
                void Write(u32 at,u32 value){memory.Write32(at,value);}} guest{memory};
            auto& r=parent.jit->Regs();
            classic_double_time_hook.Message(guest,r[0],r[1]);
            MM3D::ClassicSaving::ObserveMessage(r[1]);
            MM3D::SingleScreenText::Apply(guest,r[0],r[1]);
            if(MM3D::Prices::CodeMatches(guest))MM3D::Prices::Message(guest,r[0],r[1],MM3D::Prices::multiplier.load());
            r[3]=memory.Read32(r[0]+4); // original LDR r3,[r0,#4]
            return;
        }
        if(swi>=MM3D::MenuBackdrop::FirstSVC&&swi<MM3D::MenuBackdrop::FirstSVC+MM3D::MenuBackdrop::PCs.size()) {
            struct Guest {Memory::MemorySystem& memory;
                std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}
                void Write(u32 at,u32 value){memory.Write32(at,value);}} guest{memory};
            auto& r=parent.jit->Regs();
            switch(swi-MM3D::MenuBackdrop::FirstSVC) {
            case 0:
                menu_backdrop.Pause(guest,r[7],r[4],r[1],r[6]);
                LOG_INFO(Core_ARM11,"MM3D Gear backdrop: full_pause={} captured_scene={}",
                    (guest.Read(r[7]+0xaac).value_or(0)&0xffff)==3,menu_backdrop.Active(guest));
                break;
            case 1: case 2: menu_backdrop.Pause(guest,r[5],r[4],r[1],r[0]);break;
            case 3: menu_backdrop.Release(guest);r[5]=r[0];break;
            case 4: menu_backdrop.CloseMap(guest,r,menu_page_switch.KeepCapture(guest,MM3D::MenuBackdrop::Hook::Game(guest,r[1])+0x11010));break;
            case 5: menu_backdrop.GearImageImport(guest,r);break;
            case 6: menu_backdrop.FinishGearPhoto(guest,r);break;
            }
            return;
        }
        if(swi>=MM3D::MenuMemory::FirstSVC&&swi<MM3D::MenuMemory::FirstSVC+MM3D::MenuMemory::PCs.size()) {
            struct Guest {Memory::MemorySystem& memory;
                std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}
                void Write(u32 at,u32 value){memory.Write32(at,value);}} guest{memory};
            auto& r=parent.jit->Regs();
            if(swi==MM3D::MenuMemory::FirstSVC) {
                if(!menu_memory.Prepare(guest,r)&&
                   !(MM3D::MenuBackdrop::CodeMatches(guest)&&menu_backdrop.Prepare(guest,r))) {
                    r[15]=r[2]&~1u;
                    parent.jit->SetCpsr((parent.jit->Cpsr()&~0x20u)|((r[2]&1u)<<5));
                }
            } else if(swi==MM3D::MenuMemory::FirstSVC+1)menu_memory.Ready(guest,r[4],menu_backdrop.PreparedReady(guest,r[4],r[0]));
            else if(!(MM3D::MenuBackdrop::CodeMatches(guest)&&menu_backdrop.KeepGearCapture(guest,r[0],r[4],r[7])))
                menu_memory.GearOpenCapture(guest,r[0],r[6],r[4],r[7]);
            return;
        }
        if(swi>=MM3D::MenuPageSwitch::FirstSVC&&swi<MM3D::MenuPageSwitch::FirstSVC+MM3D::MenuPageSwitch::PCs.size()) {
            struct PageMemory {Memory::MemorySystem& memory;
                std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}
                void Write(u32 at,u32 value){memory.Write32(at,value);}} guest{memory};
            auto& r=parent.jit->Regs();
            switch(swi-MM3D::MenuPageSwitch::FirstSVC) {
            case 0:
                menu_sound_context=r[0];
                TraceMenuBackdrop(guest,0);
                menu_backdrop.Tick(guest);
                TraceMenuBackdrop(guest,1);
                if(MM3D::MenuMemory::CodeMatches(guest))menu_memory.Tick(guest,r[0]);
                menu_page_switch.Tick(guest,r[0],menu_backdrop.HasRetainedCapture()&&menu_backdrop.Active(guest));r[4]=r[0];break;
            case 1:
                r[14]=MM3D::MenuPageSwitch::PCs[1]+4;
                if(menu_page_switch.PairPending(guest,r[1]))r[0]=1;
                else {r[15]=r[2]&~1u;parent.jit->SetCpsr((parent.jit->Cpsr()&~0x20u)|((r[2]&1u)<<5));}
                break;
            case 2:
                if(menu_page_switch.FinishLayout(guest,r[0]))parent.jit->ExtRegs()[0]=std::bit_cast<u32>(10.f);
                r[4]=r[0];break;
            case 6: parent.jit->ExtRegs()[1]=MM3D::MenuBackdrop::CodeMatches(guest)&&menu_backdrop.Active(guest)?0:MM3D::MenuPageSwitch::GearBackdropAlpha();break;
            case 7: menu_page_switch.MapCloseSound(guest,r);break;
            default:
                if(swi==MM3D::MenuPageSwitch::FirstSVC+5&&
                   menu_backdrop.CloseGearPhoto(guest,r,menu_page_switch.KeepCapture(guest,r[0])))break;
                menu_page_switch.CaptureCall(guest,r,swi-MM3D::MenuPageSwitch::FirstSVC);break;
            }
            return;
        }
        if(swi>=MM3D::InventoryNavigation::FirstSVC&&swi<=MM3D::InventoryNavigation::FirstSVC+2) {
            struct NavMemory {Memory::MemorySystem& memory;
                std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}
                void Write(u32 at,u32 value){memory.Write32(at,value);}} guest{memory};
            auto& regs=parent.jit->Regs();const bool vertical=swi==MM3D::InventoryNavigation::FirstSVC;
            if(swi==MM3D::InventoryNavigation::FirstSVC+2) {
                regs[2]|=regs[12];
                if(auto next=MM3D::InventoryNavigation::GearMove(guest,regs[0],regs[2])) {
                    const auto current=memory.Read8(regs[0]+0x195);
                    regs[2]=*next;regs[15]=*next==current?0x5a56e0:0x5a574c;
                }
                return;
            }
            if(MM3D::InventoryNavigation::PresentMove(guest,regs[4],regs[13],vertical,regs[5])||
               MM3D::InventoryNavigation::Move(guest,regs[4],regs[13],vertical,regs[5]))
                regs[15]=vertical?0x5a0eb0:0x5a14c0;
            else regs[1]=memory.Read8(regs[4]+(vertical?0x19:0x18));
            return;
        }
        if(swi==MM3D::NativeItemPresent::IntroSVC) {
            struct ReadMemory {Memory::MemorySystem& memory;std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}} guest{memory};
            auto& regs=parent.jit->Regs();
            regs[14]=MM3D::NativeItemPresent::IntroPC+4;
            if(MM3D::NativeItemPresent::SkipIntro(guest,regs[5])) {
                regs[0]=1;regs[15]=regs[14]; // Native caller closes the message and advances focus.
            } else regs[15]=0x1adb90; // Replay the original BL for unsupported/disabled cases.
            return;
        }
        if(swi>=MM3D::PhotoCapture::FirstSVC&&swi<MM3D::PhotoCapture::FirstSVC+4) {
            struct ReadMemory {Memory::MemorySystem& memory;std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}} guest{memory};
            auto& r=parent.jit->Regs();
            switch(swi-MM3D::PhotoCapture::FirstSVC) {
            case 0: photo_capture_hook.Begin(r[6]);r[3]=memory.Read32(r[13]+4);break;
            case 1: photo_capture_hook.Keep(guest);r[0]=memory.Read32(r[13]+12);break;
            case 2: photo_capture_hook.Import(guest,r[4],r[5],r[6]);r[2]=r[4]+12;break;
            case 3: photo_capture_hook.Bind(guest,r[0],r[1],r[2]);r[5]=r[1];break;
            }
            return;
        }
        if(swi>=MM3D::PauseCapture::FirstSVC&&swi<MM3D::PauseCapture::FirstSVC+3) {
            struct ReadMemory {Memory::MemorySystem& memory;std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}} guest{memory};
            auto& regs=parent.jit->Regs();
            switch(swi-MM3D::PauseCapture::FirstSVC) {
            case 0: photo_capture_hook.Convert(guest,regs[7],regs[8],regs[4],regs[5]);if(!menu_backdrop.HasRetainedCapture())pause_capture_hook.Convert(guest,regs[7],regs[8],regs[4],regs[5]);regs[0]=regs[7]+(regs[8]<<2);break;
            case 1: if(!menu_backdrop.HasRetainedCapture())pause_capture_hook.Bind(guest,regs[3],regs[2]);regs[12]=regs[0]+0x1c;break;
            case 2: photo_capture_hook.Destroy(regs[0]);if(!menu_backdrop.HasRetainedCapture())pause_capture_hook.Reset();regs[4]=regs[0];break;
            }
            return;
        }
        if(swi>=MM3D::NativeInventory::FirstSVC && swi<MM3D::NativeInventory::FirstSVC+4) {
            struct InventoryMemory {
                Memory::MemorySystem& memory;
                std::optional<u32> Read(u32 at) { return memory.Read32OrNullopt(at); }
                void Write(u32 at,u32 value) { memory.Write32(at,value); }
            } guest{memory};
            auto& regs=parent.jit->Regs();
            switch(swi-MM3D::NativeInventory::FirstSVC) {
            case 0: inventory_hook.Capture(guest,regs[0]); regs[4]=regs[0]; break;
            case 1: MM3D::ScreenShrink::Update(guest); if(MM3D::MenuBackdrop::CodeMatches(guest))menu_backdrop.Pass(guest,regs[0],regs[1]);
                if(regs[1]==0)TraceMenuBackdrop(guest,2);
                options_hook.Pass(guest,regs[0],regs[1]); song_reset_hook.Pass(guest,regs[0],regs[1]); double_time_hook.Pass(guest,regs[0],regs[1]); dungeon_map_hook.Pass(guest,regs[0],regs[1]); song_hook.Pass(guest,regs[0],regs[1]); ocarina_hook.Pass(guest,regs[0],regs[1]); item_present_hook.Pass(guest,regs[0],regs[1]);
                if(regs[1]==4) MM3D::ItemSlideInterpolation::Publish({MM3D::guest_frames.load(),
                    MM3D::LinkPoseCapture::interpolation_generation.load(),item_present_hook.panel?item_present_hook.owner:0,
                    item_present_hook.transition_x,item_present_hook.transition_time,item_present_hook.transition_travel,
                    item_present_hook.transitioning,item_present_hook.transition_opening});
                press_hook.Pass(guest,regs[0],regs[1]); inventory_hook.Pass(guest,regs[0],regs[1]); notebook_hook.Pass(guest,regs[0],regs[1]); file_select_hook.Pass(guest,regs[0],regs[1]);
                if(regs[1]==5) {
                    // Inspect the submitted queues after routing. A stale page
                    // pointer alone cannot keep interpolation active after exit.
                    const u32 menu_owner=inventory_hook.SubmittedInterpolationOwner(guest,regs[0]);
                    MM3D::DungeonMapInterpolation::Ownership map_ownership{};
                    if(MM3D::EffectCapture::active.load())
                        map_ownership={dungeon_map_hook.owner,dungeon_map_hook.panel,menu_owner,dungeon_map_hook.controller,
                            guest.Read(0x6890f4).value_or(0),guest.Read(0x689148).value_or(0),
                            guest.Read(0x689150).value_or(0),guest.Read(0x7786f8).value_or(0)};
                    MM3D::DungeonMapInterpolation::Publish(MM3D::guest_frames.load(),
                        MM3D::LinkPoseCapture::interpolation_generation.load(),
                        dungeon_map_hook.InterpolationIdentity(guest,menu_owner),map_ownership);
                    MM3D::InventoryInterpolation::Publish(MM3D::guest_frames.load(),
                        MM3D::LinkPoseCapture::interpolation_generation.load(),menu_owner,
                        inventory_hook.SubmittedInterpolationOwner(guest,regs[0],true));
                }
                if(regs[1]==5) MM3D::FileSelectInput::Observe(file_select_hook.active &&
                    file_select_hook.entrance_pending);
                if(regs[1]==5) MM3D::FileSelectInterpolation::Publish({MM3D::guest_frames.load(),
                    MM3D::LinkPoseCapture::interpolation_generation.load(),
                    file_select_hook.active?file_select_hook.panel:options_hook.panel,
                    {file_select_hook.files_slide,file_select_hook.summary_slide,file_select_hook.actions_slide},
                    file_select_hook.presentation,file_select_hook.stone_slide});
                if(regs[1]==5&&file_select_hook.route_status!=file_select_hook.last_route_status) {
                    LOG_INFO(Core_ARM11,"MM3D FileSelect: active={} stage={} panel={:08x} summary={:08x} popup={:08x}",
                        file_select_hook.active,file_select_hook.route_status,file_select_hook.panel,file_select_hook.summary,file_select_hook.popup);
                    file_select_hook.last_route_status=file_select_hook.route_status;
                }
                banner_hook.Pass(guest,regs[0],regs[1]);
                if(regs[1]==0) MM3D::BannerInterpolation::Publish(MM3D::guest_frames.load(),
                    MM3D::LinkPoseCapture::interpolation_generation.load(),banner_hook.owner);
                regs[4]=regs[0]; break;
            case 2: classic_save_hook.BeginCycleDraw(guest,regs[4]); minigame_hook.Begin(guest,regs[4]); hud_buttons_hook.Begin(guest,regs[4]); song_reset_hook.Begin(guest,regs[4]); banner_hook.Begin(guest,regs[4],MM3D::Widescreen::Active()); double_time_hook.Begin(guest,regs[4]); dungeon_map_hook.Begin(guest,regs[4]); song_hook.Begin(guest,regs[4]); item_present_hook.Begin(guest,regs[4]); loading_icon_hook.Begin(guest,regs[4]); press_hook.Begin(guest,regs[4]); inventory_hook.Begin(guest,regs[4],MM3D::Widescreen::Active()); notebook_hook.Begin(guest,regs[4],MM3D::Widescreen::Active()); file_select_hook.Begin(guest,regs[4],MM3D::Widescreen::Active());
                if(MM3D::ClassicSaving::enabled && classic_save_hook.cycle) {
                    static std::vector<u32> traced_layouts;
                    static u32 traced_cycle=0;
                    if(traced_cycle!=classic_save_hook.cycle) {
                        traced_cycle=classic_save_hook.cycle;traced_layouts.clear();
                    }
                    if(traced_layouts.size()<32 && std::find(traced_layouts.begin(),traced_layouts.end(),regs[4])==traced_layouts.end()) {
                        traced_layouts.push_back(regs[4]);
                        const auto window=guest.Read(traced_cycle+0x174).value_or(0);
                        LOG_INFO(Core_ARM11,"Classic cycle draw: layout={:08x} message={} owned={:08x} inner={:08x} flags={:08x} hidden={}",
                            regs[4],MM3D::NativeInventory::LayoutNamed(guest,regs[4],"MessageWindow"),window,
                            window?guest.Read(window+0x358).value_or(0):0,
                            guest.Read(regs[4]+8+0xd4).value_or(0),
                            !classic_save_hook.cycle_draws.empty() && classic_save_hook.cycle_draws.back().address!=0);
                    }
                }
                options_hook.Begin(guest,regs[4]);
                player_hud_hook.Begin(guest,regs[4]);
                regs[2]=notebook_hook.PromptRoot(guest,regs[4],regs[13]);
                {const auto root=ocarina_hook.Root(guest,regs[4],regs[13],MM3D::Widescreen::Active());
                 if(root!=regs[4]+8)regs[2]=root;}
                {const auto root=magic_hook.Root(guest,regs[4],regs[13]);
                 if(root!=regs[4]+8)regs[2]=root;}
                {const auto root=song_hook.ShadowRoot(guest,regs[4],regs[13]);
                 if(root!=regs[4]+8)regs[2]=root;}
                {const auto content=regs[2];
                 regs[2]=song_hook.HeaderRoot(guest,regs[4],content,content!=regs[4]+8?content:regs[13]);}
                {const auto content=regs[2];
                 regs[2]=song_hook.PanelRoot(guest,regs[4],content,content!=regs[4]+8?content:regs[13]);}
                {const auto root=inventory_shadow_hook.Root(guest,inventory_hook,regs[4],regs[13],&item_present_hook);
                 if(root!=regs[4]+8)regs[2]=root;}
                items_map_prompt_hook.ResolveDescription(guest,item_preview_hook.owner,inventory_hook.panel);
                {const auto existing_root=regs[2];
                 const auto prompt_sp=existing_root!=regs[4]+8?existing_root:regs[13];
                 const auto root=items_map_prompt_hook.Root(guest,inventory_hook,regs[4],
                    prompt_sp,existing_root,MM3D::Widescreen::Active(),
                    parent.system.CoreTiming().GetGlobalTimeUs().count());
                 if(root!=regs[4]+8)regs[2]=root;}
                {const auto root=dungeon_map_hook.PromptRoot(guest,regs[4],regs[13],MM3D::Widescreen::Active());
                 if(root!=regs[4]+8)regs[2]=root;}
                {const auto content=regs[2];
                 regs[2]=dungeon_map_hook.PanelRoot(guest,regs[4],
                     content!=regs[4]+8?content:regs[13],content);}
                {const auto content=regs[2];
                 regs[2]=dungeon_map_hook.ShadowRoot(guest,regs[4],
                     content!=regs[4]+8?content:regs[13],content);
                 if(MM3D::EffectCapture::active.load()&&dungeon_map_hook.valid&&dungeon_map_hook.dungeon&&
                    regs[4]==dungeon_map_hook.backgrounds[1]&&(dungeon_map_hook.pass==1||dungeon_map_hook.pass==2)) {
                     const auto group=dungeon_map_hook.shadow_scratch.Child(guest,regs[4]+8,"backGround");
                     const auto pane=group?dungeon_map_hook.shadow_scratch.Child(guest,group,"map_base"):0;
                     const auto read=[&](u32 at){return guest.Read(at).value_or(0);};
                     MM3D::EffectCapture::MapShadow sample{MM3D::guest_frames.load(),{
                         dungeon_map_hook.pass,u32(dungeon_map_hook.border_overlay),u32(MM3D::HudAdjustments::hide_minimap.load()),
                         u32(regs[2]!=content),read(regs[2]+0x18),pane,
                         pane?read(pane+0xd4):0,pane?read(pane+0x134):0,pane?read(pane+0xe0):0,
                         pane?read(pane+0xf4):0,pane?read(pane+0xe4):0,pane?read(pane+0xf0):0,
                         pane?read(pane+0xec):0,pane?read(pane+0xfc):0,dungeon_map_hook.description_layout,
                         read(0x7786f8)}};
                     MM3D::EffectCapture::ObserveMapShadow(sample);
                 }}
                regs[2]=map_items_prompt_hook.MapRoot(guest,dungeon_map_hook,regs[4],
                    regs[2]!=regs[4]+8?regs[2]:regs[13],regs[2],MM3D::Widescreen::Active(),
                    parent.system.CoreTiming().GetGlobalTimeUs().count());
                regs[2]=world_map_prompt_hook.Root(guest,dungeon_map_hook,regs[4],
                    regs[2]!=regs[4]+8?regs[2]:regs[13],regs[2],MM3D::Widescreen::Active(),
                    parent.system.CoreTiming().GetGlobalTimeUs().count());
                regs[2]=menu_tabs_hook.Root(guest,inventory_hook,regs[4],
                    regs[2]!=regs[4]+8?regs[2]:regs[13],regs[2]);
                menu_help_hook.source.ResolveDescription(guest,item_preview_hook.owner,inventory_hook.panel);
                regs[2]=menu_help_hook.Root(guest,inventory_hook,regs[4],
                    regs[2]!=regs[4]+8?regs[2]:regs[13],regs[2]);
                if(!item_present_hook.IsDescription(guest,select_help_hook.source.description))select_help_hook.source.description=0;
                regs[2]=select_help_hook.Root(guest,inventory_hook,regs[4],
                    regs[2]!=regs[4]+8?regs[2]:regs[13],regs[2],&item_present_hook);
                regs[2]=file_select_prompt_hook.Root(guest,file_select_hook,options_hook,regs[4],
                    regs[2]!=regs[4]+8?regs[2]:regs[13],regs[2],MM3D::Widescreen::Active());
                regs[2]=classic_file_marker.Root(guest,file_select_hook,regs[4],regs[2],
                    regs[2]!=regs[4]+8?regs[2]:regs[13],
                    file_select_hook.active?MM3D::ClassicSaving::PendingMask():0,
                    parent.system.CoreTiming().GetGlobalTimeUs().count());
                regs[2]=classic_owl_draw.Root(guest,regs[4],regs[2],
                    regs[2]!=regs[4]+8?regs[2]:regs[13],
                    classic_save_hook.presentation.window,classic_save_hook.presentation.frames);
                {
                    static unsigned last_owl_draw_status=0;
                    const auto status=MM3D::ClassicSaving::owl_draw_status.load();
                    if(status!=last_owl_draw_status) {
                        LOG_INFO(Core_ARM11,"Classic owl draw: status={} (layout=1 labels=2 cursor=4 fade=8)",status);
                        last_owl_draw_status=status;
                    }
                }
                regs[2]=double_time_hook.ShadeRoot(guest,regs[4],regs[2],
                    regs[2]!=regs[4]+8?regs[2]:regs[13]);
                regs[2]=hud_item_background_hook.Root(guest,regs[4],regs[2],
                    regs[2]!=regs[4]+8?regs[2]:regs[13]);
                if(regs[2]!=regs[4]+8)regs[13]=regs[2];
                if(MM3D::CameraMidpoint::present_60.load()) {
                    MM3D::CursorInterpolation::Publish(MM3D::guest_frames.load(),
                        MM3D::LinkPoseCapture::interpolation_generation.load(),
                        MM3D::MessageLayout::ReadCursors(guest,regs[4]));
                    MM3D::MessageInterpolation::Publish(MM3D::guest_frames.load(),
                        MM3D::LinkPoseCapture::interpolation_generation.load(),
                        MM3D::MessageLayout::Read(guest,regs[4]));
                }
                break;
            case 3:
                if(const auto sp=hud_item_background_hook.scratch.End(guest))regs[13]=sp;
                if(const auto sp=double_time_hook.shade_scratch.End(guest))regs[13]=sp;
                classic_save_hook.EndCycleDraw(guest);
                if(const auto sp=classic_owl_draw.End(guest))regs[13]=sp;
                if(const auto sp=classic_file_marker.scratch.End(guest))regs[13]=sp;
                if(const auto sp=file_select_prompt_hook.End(guest))regs[13]=sp;
                if(const auto sp=select_help_hook.scratch.End(guest))regs[13]=sp;
                if(const auto sp=menu_help_hook.scratch.End(guest))regs[13]=sp;
                if(const auto sp=menu_tabs_hook.scratch.End(guest))regs[13]=sp;
                if(const auto sp=world_map_prompt_hook.End(guest))regs[13]=sp;
                if(const auto sp=map_items_prompt_hook.prompt.End(guest))regs[13]=sp;
                if(const auto sp=dungeon_map_hook.shadow_scratch.End(guest))regs[13]=sp;
                if(const auto sp=dungeon_map_hook.panel_scratch.End(guest))regs[13]=sp;
                if(const auto sp=dungeon_map_hook.map_prompts.scratch.End(guest))regs[13]=sp;
                if(const auto sp=items_map_prompt_hook.prompt.End(guest))regs[13]=sp;
                if(const auto sp=inventory_shadow_hook.scratch.End(guest))regs[13]=sp;
                if(const auto sp=song_hook.backdrop.scratch.End(guest))regs[13]=sp;
                if(const auto sp=song_hook.header.scratch.End(guest))regs[13]=sp;
                if(const auto sp=song_hook.shadow_scratch.End(guest))regs[13]=sp;
                if(const auto sp=magic_hook.End(guest))regs[13]=sp;
                if(const auto sp=ocarina_hook.End(guest))regs[13]=sp;
                if(const auto sp=notebook_hook.prompt_hook.End(guest))regs[13]=sp;
                player_hud_hook.End(guest);
                options_hook.End(guest);
                song_hook.End(guest); item_present_hook.End(guest); file_select_hook.End(guest); notebook_hook.End(guest); inventory_hook.End(guest); press_hook.End(guest); loading_icon_hook.End(guest); dungeon_map_hook.End(guest); double_time_hook.End(guest); banner_hook.End(guest); song_reset_hook.End(guest); hud_buttons_hook.End(guest); minigame_hook.End(guest); guest.Write(regs[6],regs[0]); break;
            }
            return;
        }
        if(swi==MM3D::DialogueScale::BeforeSVC || swi==MM3D::DialogueScale::AfterSVC) {
            struct PoseMemory {
                Memory::MemorySystem& memory;
                std::optional<u32> Read(u32 at) { return memory.Read32OrNullopt(at); }
                void Write(u32 at,u32 value) { memory.Write32(at,value); }
            } pose{memory};
            const auto layout=parent.jit->Regs()[4];
            if(swi==MM3D::DialogueScale::BeforeSVC) {
                const bool description=item_preview_hook.Description(pose,layout);
                const bool present_description=item_present_hook.IsDescription(pose,layout);
                if(present_description){select_help_hook.source.description=layout;
                    select_help_hook.source.description_panel=item_present_hook.panel;}
                const auto& setting=(item_present_hook.mask_menu?MM3D::NativeItemPresent::mask_poses:
                    MM3D::NativeItemPresent::poses)[MM3D::NativeItemPresent::Description];
                const MM3D::GearMenu::Pose description_pose{setting.x.load(),setting.y.load(),setting.scale.load()};
                const bool map_description=dungeon_map_hook.IsDescription(pose,layout);
                const auto& map_setting=MM3D::DungeonMap::poses[MM3D::DungeonMap::Description];
                const MM3D::GearMenu::Pose map_pose{map_setting.x.load(),map_setting.y.load(),map_setting.scale.load()};
                const bool reset_description=song_reset_hook.IsDescription(pose,layout);
                const auto& reset_setting=MM3D::SongReset::poses[MM3D::SongReset::Description];
                const MM3D::GearMenu::Pose reset_pose{reset_setting.x.load(),reset_setting.y.load(),reset_setting.scale.load()};
                const bool options_description=options_hook.IsDescription(pose,layout);
                dialogue_hook.Begin(pose,layout,description,description&&item_preview_hook.gear,
                    options_description?&options_hook.frame.description:reset_description?&reset_pose:map_description?&map_pose:present_description?&description_pose:nullptr);
                item_present_hook.BeginPromptPose(pose,layout);
                parent.jit->Regs()[0]=layout+8; // displaced ADD r0,r4,#8
            } else {
                dungeon_map_hook.RememberDescription(pose,layout);
                item_present_hook.EndPromptPose(pose);
                dialogue_hook.End(pose,layout);
                parent.jit->Regs()[13]+=8; // displaced ADD sp,sp,#8
            }
            return;
        }
        if(swi>=MM3D::DungeonMap::FirstSVC&&swi<MM3D::DungeonMap::FirstSVC+MM3D::DungeonMap::PCs.size()) {
            struct MapMemory {Memory::MemorySystem& memory;
                std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}
                void Write(u32 at,u32 value){memory.Write32(at,value);}} guest{memory};
            auto& regs=parent.jit->Regs();
            switch(swi-MM3D::DungeonMap::FirstSVC) {
            case 0: dungeon_map_hook.Capture(guest,regs[0],regs[1]);regs[4]=regs[0];break;
            case 1:
                dungeon_map_hook.BeforeMap(guest);
                regs[14]=MM3D::DungeonMap::PCs[1]+4;regs[15]=0x2a326c;break;
            case 2: dungeon_map_hook.AfterMap(guest);regs[0]=memory.Read8(regs[4]+0x74c);break;
            case 3:
                if(dungeon_map_hook.valid) MM3D::DungeonMap::LogInput(guest,regs[4],memory.Read8(regs[6]+0xc));
                regs[0]=memory.Read8(regs[6]+0xc);
                regs[0]=MM3D::DungeonMap::FilterA(guest,regs[4],regs[0]);
                break;
            case 4:
                regs[0]=memory.Read32(regs[4]+0x1c);
                if(dungeon_map_hook.SkipWorld(guest,regs[4]))regs[15]=MM3D::DungeonMap::WorldEnd;
                break;
            case 5:
                dungeon_map_hook.RememberZoom(guest,regs[4],regs[9],regs[0]);
                regs[14]=MM3D::DungeonMap::PCs[5]+4;regs[15]=MM3D::DungeonMap::SetZoom;
                break;
            case 6:
                regs[0]=dungeon_map_hook.EntryZoom(guest,regs[5]);
                break; // conditional MOVEQ; the following native BLEQ is preserved
            case 7:
                regs[0]=regs[5]+0x35c; // displaced ADD r0,r5,#860
                regs[15]=MM3D::DungeonMap::OverviewCursorNext(guest,regs[4]);
                break;
            }
            return;
        }
        if(swi==MM3D::OptionsMenu::DrawSVC||swi==MM3D::OptionsMenu::SelectSVC) {
            struct CodeMemory {Memory::MemorySystem& memory;std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}} guest{memory};
            auto& regs=parent.jit->Regs();
            if(swi==MM3D::OptionsMenu::DrawSVC)options_hook.Capture(guest,regs[0]);
            else regs[2]=MM3D::OptionsMenu::Selection(guest,regs[0],regs[2]);
            regs[4]=regs[0];return;
        }
        if (swi==MM3D::NativeMinimap::BeforeSVC || swi==MM3D::NativeMinimap::AfterSVC) {
            struct MapMemory {
                Memory::MemorySystem& memory;
                std::optional<u32> Read(u32 at) { return memory.Read32OrNullopt(at); }
                void Write(u32 at,u32 value) { memory.Write32(at,value); }
            } map_memory{memory};
            const auto screen=parent.jit->Regs()[4];
            if (swi==MM3D::NativeMinimap::BeforeSVC) {
                const auto game=parent.jit->Regs()[0];
                minimap_hook.Begin(map_memory,screen,MM3D::Minimap::enabled.load(),game,
                    MM3D::MenuBackdrop::Hook::HideGameplayMap(map_memory,game));
            } else {
                minimap_hook.End(map_memory,screen,MM3D::Minimap::enabled.load(),
                    MM3D::Minimap::scale.load(),MM3D::Minimap::opacity.load(),
                    MM3D::Widescreen::Active() ? 400.f+(240.f*16.f/9.f-400.f)/2.f : 400.f);
                // Emulate the displaced LDR r0,[r4,#0x38], including paths which skip map drawing.
                parent.jit->Regs()[0]=memory.Read32(screen+0x38);
            }
            return;
        }
        if(swi>=MM3D::SongEffect::FirstSVC&&swi<MM3D::SongEffect::FirstSVC+MM3D::SongEffect::Loads.size()) {
            struct EffectMemory {Memory::MemorySystem& memory;
                std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}
                void Write(u32 at,u32 value){memory.Write32(at,value);}} guest{memory};
            auto& regs=parent.jit->Regs();
            MM3D::SongEffect::Expand(guest,regs[13],MM3D::CameraLive::desired_fov.load(),
                MM3D::Widescreen::Active(),MM3D::Widescreen::camera_zoom_out.load());
            regs[1]=regs[13]; // displaced MOV, including guarded fallback
            return;
        }
        if(swi==MM3D::FormCamera::EntrySVC||swi==MM3D::FormCamera::RadiusSVC||swi==MM3D::FormCamera::LockSVC) {
            struct CameraMemory {Memory::MemorySystem& memory;
                std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}
                void Write(u32 at,u32 word){memory.Write32(at,word);}} guest{memory};
            auto& regs=parent.jit->Regs();
            if(swi==MM3D::FormCamera::EntrySVC) {
                const bool native_entry_orbit=entry_recovery_orbit.Native(guest,regs[0]);
                form_camera.Entry(guest,regs,native_entry_orbit);
                const auto deku_lens_before=guest.Read(regs[0]+0x110).value_or(0);
                deku_free_camera.Step(guest,regs[0]);
                if(MM3D::FormCamera::diagnostics.load()) {
                    const auto actor=guest.Read(regs[0]+0xa4).value_or(0);
                    LOG_INFO(Core_ARM11,"Deku free camera: armed={} recovering={} flags3={:08x} ground={:08x} lens_before={} lens_after={}",
                        deku_free_camera.armed,deku_free_camera.recovering,
                        actor?guest.Read(actor+0x11db8).value_or(0):0,
                        actor?guest.Read(actor+0x94).value_or(0):0,
                        std::bit_cast<float>(deku_lens_before),
                        std::bit_cast<float>(guest.Read(regs[0]+0x110).value_or(0)));
                }
                const bool ocarina_before=ocarina_return_lens.pending||ocarina_return_lens.active;
                const auto ocarina_bits=ocarina_before?guest.Read(regs[0]+0x110).value_or(0):0;
                ocarina_return_lens.Step(guest,regs[0]);
                if(ocarina_before&&MM3D::FormCamera::diagnostics.load())
                    LOG_INFO(Core_ARM11,"Ocarina return lens: cam={:08x} active={} before={} after={}",
                        regs[0],ocarina_return_lens.active,std::bit_cast<float>(ocarina_bits),
                        std::bit_cast<float>(guest.Read(regs[0]+0x110).value_or(0)));
                const bool arrival_before=arrival_lens.active;
                const auto arrival_bits=guest.Read(regs[0]+0x110).value_or(0);
                const auto expected_bits=arrival_lens.last_bits;
                arrival_lens.Step(guest,regs[0]);
                if((arrival_before||arrival_lens.active)&&MM3D::FormCamera::diagnostics.load())
                    LOG_INFO(Core_ARM11,"Arrival lens step: active={} setting={} normal={} before={} expected={} after={} rate={} orbit={} orbit_target={}",
                        arrival_lens.active,guest.Read(regs[0]+0x154).value_or(0)>>16,
                        arrival_lens.NormalFov(guest,guest.Read(regs[0]+0x154).value_or(0)>>16).value_or(-1.f),
                        std::bit_cast<float>(arrival_bits),std::bit_cast<float>(expected_bits),
                        std::bit_cast<float>(guest.Read(regs[0]+0x110).value_or(0)),
                        std::bit_cast<float>(guest.Read(regs[0]+0xe8).value_or(0)),
                        arrival_lens.radius,arrival_lens.radius_target);
                if(MM3D::FormCamera::diagnostics.load())
                    LOG_INFO(Core_ARM11,"Form camera entry: cam={:08x} phase={:08x} target={:08x} radius={} saved={} native_entry_orbit={}",
                        regs[4],guest.Read(regs[4]+0x170).value_or(0),guest.Read(regs[4]+0xbc).value_or(0),
                        form_camera.radius,form_camera.saved,native_entry_orbit);
            }
            else if(swi==MM3D::FormCamera::RadiusSVC) {
                const auto before=guest.Read(regs[13]);
                form_camera.Radius(guest,regs);
                arrival_lens.Radius(guest,regs,form_camera);
                // Local player 2: pull the free camera back while the two Links are apart
                // (local play only: online, each PC's view follows its own Link).
                if(const auto radius=guest.Read(regs[13])) {
                    const float apart=MM3D::Lockstep::Network().Wanted()?0.f:MM3D::LocalPlayer2::apart.load();
                    const auto out=player2_zoom.Apply(std::bit_cast<float>(*radius),apart);
                    if(out)guest.Write(regs[13],std::bit_cast<u32>(*out));
                }
                if(MM3D::FormCamera::diagnostics.load()) {
                    const auto after=guest.Read(regs[13]);
                    LOG_INFO(Core_ARM11,"Form camera orbit: cam={:08x} native={} applied={} saved={}",
                        regs[4],before?std::bit_cast<float>(*before):0.f,
                        after?std::bit_cast<float>(*after):0.f,form_camera.saved);
                }
            } else {
                const auto requested=regs[1];
                const auto cam=regs[0];
                form_camera.LockMode(guest,regs);
                if(MM3D::FormCamera::diagnostics.load()) {
                    const auto target=form_camera.Target(guest,cam,true);
                    const u32 player=target?(*target)[0]:0;
                    LOG_INFO(Core_ARM11,"Form camera lock request: cam={:08x} requested={} mode={} native_lock_allowed={} camera_flags={:08x} camera_target={:08x} player_flags={:08x} player_target={:08x}",
                        cam,requested,guest.Read(cam+0x158).value_or(0)&65535,
                        regs[15]==regs[14]&&regs[0]==0,
                        guest.Read(cam+0x170).value_or(0),guest.Read(cam+0xbc).value_or(0),
                        player?guest.Read(player+0x11db0).value_or(0):0,
                        player?guest.Read(player+0xdfc).value_or(0):0);
                }
            }
            return;
        }
        if(swi==MM3D::FormCamera::SVC) {
            struct CameraMemory {Memory::MemorySystem& memory;std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}} guest{memory};
            const auto cam=parent.jit->Regs()[4];
            const float before_s0=std::bit_cast<float>(parent.jit->ExtRegs()[0]);
            const float before_s1=std::bit_cast<float>(parent.jit->ExtRegs()[1]);
            const auto mode=guest.Read(cam+0x158),native=guest.Read(cam+0xf0);
            form_camera.Distance(guest,cam,parent.jit->ExtRegs());
            MM3D::FormCamera::DekuFreeCamera::Distance(guest,cam,parent.jit->ExtRegs());
            const bool capture=MM3D::FormCamera::diagnostics.load();
            if(capture&&!form_trace_was_active) {form_trace_count=form_projection_count=0;form_last_native=form_last_output=form_last_radius=-1.f;form_last_mode=~0u;}
            form_trace_was_active=capture;
            if(capture) {
                ++form_trace_count;
                LOG_INFO(Core_ARM11,"Form camera distance: cam={:08x} mode={} native_radius={} s0_before={} s1_before={} s0_after={} s1_after={} saved_radius={} saved={}",
                    cam,mode?(*mode&65535):999u,native?std::bit_cast<float>(*native):0.f,
                    before_s0,before_s1,std::bit_cast<float>(parent.jit->ExtRegs()[0]),
                    std::bit_cast<float>(parent.jit->ExtRegs()[1]),form_camera.radius,form_camera.saved);
            }
            return;
        }
        if(swi==MM3D::CameraLive::ChangeModeSVC) {
            struct CameraMemory {Memory::MemorySystem& memory;std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}} guest{memory};
            const auto cam=parent.jit->Regs()[0];
            const auto requested=parent.jit->Regs()[1];
            const auto mode_before=guest.Read(cam+0x158);
            const auto effective=form_camera.RequestedMode(guest,cam,requested);
            parent.jit->Regs()[1]=effective;
            const bool arrival_before=arrival_lens.active;
            arrival_lens.Observe(guest,cam,effective);
            ocarina_return_lens.Observe(guest,cam,effective);
            form_camera.ChangeMode(guest,cam,effective);
            entry_recovery_orbit.Observe(guest,cam,effective);
            deku_free_camera.Observe(cam,effective);
            if(MM3D::FormCamera::diagnostics.load()) {
                const auto player=guest.Read(cam+0xa4).value_or(0);
                LOG_INFO(Core_ARM11,"Arrival lens mode: before={} active={} setting={} normal={} native={} ground={:08x} requested={}",
                    arrival_before,arrival_lens.active,guest.Read(cam+0x154).value_or(0)>>16,
                    arrival_lens.NormalFov(guest,guest.Read(cam+0x154).value_or(0)>>16).value_or(-1.f),
                    std::bit_cast<float>(guest.Read(cam+0x110).value_or(0)),
                    player?guest.Read(player+0x94).value_or(0):0,effective);
                ++form_trace_count;
                LOG_INFO(Core_ARM11,"Form camera mode: cam={:08x} requested={} mode_before={} effective={} radius={} saved={}",
                    cam,requested,mode_before?(*mode_before&65535):999u,effective,form_camera.radius,form_camera.saved);
            }
            parent.jit->Regs()[4]=cam+0x100; // displaced ADD; native mode selection retained
            return;
        }
        if(swi==MM3D::CameraLive::ProjectionSVC) {
            // SVC is a synchronization boundary: R4 and S0 are live here.
            // Emulate the replaced VLDR, changing only its destination register.
            const u32 native=memory.Read32(parent.jit->Regs()[4]+0x18);
            struct CameraMemory {Memory::MemorySystem& memory;std::optional<u32> Read(u32 at){return memory.Read32OrNullopt(at);}} guest{memory};
            const auto projection=parent.jit->Regs()[4];
            float configured=MM3D::CameraLive::ConfiguredFov(guest,projection);
            const auto output=MM3D::CameraLive::ProjectionValue(native,configured);
            parent.jit->ExtRegs()[0]=output;
            if(!draw_seed&&MM3D::Lockstep::Network().Wanted())draw_seed=memory.Read32(MM3D::Lockstep::SeedAddress);
            if(guest.Read(MM3D::CameraLive::CameraPointer)==std::optional<u32>(projection))
                ShiftView(projection); // local player 2: the view between the two Links
            // Manual form capture remains available for all supported forms, including Deku.
            if(MM3D::FormCamera::diagnostics.load()) {
                const auto ctx=memory.Read32(0x72f5c0);
                std::optional<u32> game,player,form;
                if(ctx) game=memory.Read32(ctx+0x16c);
                if(game) player=memory.Read32(*game+0x20dc);
                if(player) form=memory.Read32(*player+0x1fc);
                const bool form_match=form&&(MM3D::FormCamera::SupportedForm(*form>>24)||(*form>>24)==3);
                if(form_match&&memory.Read32(MM3D::CameraLive::CameraPointer)==projection) {
                    const auto indices=game?memory.Read32(*game+0xa78):std::optional<u32>{};
                    const unsigned index=indices?(*indices>>16):99;
                    const auto camera=(game&&index<4)?(*game+0x408+index*0x198):0;
                    const auto mode=camera?memory.Read32(camera+0x158):std::optional<u32>{};
                    const auto radius=camera?memory.Read32(camera+0xf0):std::optional<u32>{};
                    const u32 mode_value=mode?(u32(*mode)&65535):999u;
                    const float native_value=std::bit_cast<float>(native),output_value=std::bit_cast<float>(output),
                        radius_value=radius?std::bit_cast<float>(*radius):0.f;
                    std::array<u32,6> pose{};
                    for(unsigned axis=0;axis<6;++axis)pose[axis]=memory.Read32(projection+0x28+axis*4);
                    const bool changed=pose!=form_last_pose||mode_value!=form_last_mode||std::abs(native_value-form_last_native)>.05f||
                        std::abs(output_value-form_last_output)>.05f||std::abs(radius_value-form_last_radius)>.05f;
                    if(changed) {
                        ++form_projection_count;form_last_pose=pose;form_last_mode=mode_value;form_last_native=native_value;
                        form_last_output=output_value;form_last_radius=radius_value;
                        LOG_INFO(Core_ARM11,"Form camera projection: form={} mode={} native_fov={} configured={} output_fov={} radius={} projection={:08x} eye=({},{},{}) at=({},{},{}) target={:08x} flags={:08x} camera={:08x} index={} setting={}",
                            *form>>24,mode_value,native_value,configured,output_value,radius_value,projection,
                            std::bit_cast<float>(pose[0]),std::bit_cast<float>(pose[1]),std::bit_cast<float>(pose[2]),
                            std::bit_cast<float>(pose[3]),std::bit_cast<float>(pose[4]),std::bit_cast<float>(pose[5]),
                            camera?guest.Read(camera+0xbc).value_or(0):0,camera?guest.Read(camera+0x170).value_or(0):0,
                            camera,index,camera?guest.Read(camera+0x154).value_or(0)>>16:0);
                    }
                }
            }
            return;
        }
#endif
        if(coop_call.active&&++coop_call_kernel==2000) {
            // Co-op: our SpawnActor call is stuck in the game's loader (2000 kernel calls):
            // log where, from the return addresses on the stack.
            std::string trail;
            for(u32 a=parent.jit->Regs()[13];a<coop_call.sp&&a<parent.jit->Regs()[13]+0x2000;a+=4) {
                const u32 v=memory.Read32(a);
                if(v>=0x100000&&v<0x61d000)trail+=fmt::format(" {:X}",v);
            }
            LOG_WARNING(Core_ARM11,"Co-op spawn call: 2000 kernel calls without returning (SVC 0x{:X} at {:08X}), stack:{}",swi,parent.jit->Regs()[15],trail);
        }
        svc_context.CallSVC(swi);
    }

    void ExceptionRaised(VAddr pc, Dynarmic::A32::Exception exception) override {
        switch (exception) {
        case Dynarmic::A32::Exception::UndefinedInstruction:
        case Dynarmic::A32::Exception::UnpredictableInstruction:
        case Dynarmic::A32::Exception::DecodeError:
        case Dynarmic::A32::Exception::NoExecuteFault:
            break;
        case Dynarmic::A32::Exception::Breakpoint:
#ifdef ENABLE_GDBSTUB
            if (GDBStub::IsConnected()) {
                parent.SetPC(pc);
                parent.ServeBreak(SIGTRAP);
                return;
            }
#endif
            break;
        case Dynarmic::A32::Exception::SendEvent:
        case Dynarmic::A32::Exception::SendEventLocal:
        case Dynarmic::A32::Exception::WaitForInterrupt:
        case Dynarmic::A32::Exception::WaitForEvent:
        case Dynarmic::A32::Exception::Yield:
        case Dynarmic::A32::Exception::PreloadData:
        case Dynarmic::A32::Exception::PreloadDataWithIntentToWrite:
        case Dynarmic::A32::Exception::PreloadInstruction:
            return;
        }

        static constexpr auto ExceptionToString = [](Dynarmic::A32::Exception e) -> std::string {
            switch (e) {
            case Dynarmic::A32::Exception::UndefinedInstruction:
                return "UndefinedInstruction";
            case Dynarmic::A32::Exception::UnpredictableInstruction:
                return "UnpredictableInstruction";
            case Dynarmic::A32::Exception::DecodeError:
                return "DecodeError";
            case Dynarmic::A32::Exception::NoExecuteFault:
                return "NoExecuteFault";
            case Dynarmic::A32::Exception::Breakpoint:
                return "Breakpoint";
            default:
                return fmt::format("Unknown({})", e);
            }
        };

        parent.SetPC(pc);
#ifdef ENABLE_GDBSTUB
        if (GDBStub::IsConnected()) {
            parent.ServeBreak(SIGILL);
        } else
#endif
        {
            Core::ExceptionType exc_type;
            switch (exception) {
            case Dynarmic::A32::Exception::UndefinedInstruction:
            case Dynarmic::A32::Exception::UnpredictableInstruction:
            case Dynarmic::A32::Exception::DecodeError:
            case Dynarmic::A32::Exception::NoExecuteFault:
                exc_type = Core::ExceptionType::UndefinedInstruction;
                break;
            case Dynarmic::A32::Exception::Breakpoint:
                exc_type = Core::ExceptionType::Break;
                break;
            default:
                exc_type = Core::ExceptionType::UndefinedInstruction;
                break;
            }
            Core::LogException(parent.system, exc_type);
        }
    }

    void AddTicks(std::uint64_t ticks) override {
        parent.GetTimer().AddTicks(ticks);
    }
    std::uint64_t GetTicksRemaining() override {
        s64 ticks = parent.GetTimer().GetDowncount();
        return static_cast<u64>(ticks <= 0 ? 0 : ticks);
    }
    std::uint64_t GetTicksForCode(bool is_thumb, VAddr, std::uint32_t instruction) override {
        return Core::TicksForInstruction(is_thumb, instruction);
    }

    ARM_Dynarmic& parent;
    Kernel::SVCContext svc_context;
    Memory::MemorySystem& memory;
};

ARM_Dynarmic::ARM_Dynarmic(Core::System& system_, Memory::MemorySystem& memory_, u32 core_id_,
                           std::shared_ptr<Core::Timing::Timer> timer_,
                           Core::ExclusiveMonitor& exclusive_monitor_)
    : ARM_Interface(core_id_, timer_), system(system_), memory(memory_),
      cb(std::make_unique<DynarmicUserCallbacks>(*this)),
      exclusive_monitor{dynamic_cast<Core::DynarmicExclusiveMonitor&>(exclusive_monitor_)} {
    SetPageTable(memory.GetCurrentPageTable());
}

ARM_Dynarmic::~ARM_Dynarmic() = default;

MICROPROFILE_DEFINE(ARM_Jit, "ARM JIT", "ARM JIT", MP_RGB(255, 64, 64));

void ARM_Dynarmic::Run() {
    ASSERT(memory.GetCurrentPageTable() == current_page_table);
    MICROPROFILE_SCOPE(ARM_Jit);
    if (break_flag) [[unlikely]] {
        return;
    }

#ifdef ENABLE_MM3D_PRESENTATION
    if(MM3D::CameraMidpoint::enabled.load() || MM3D::CameraLive::enabled.load() || MM3D::CameraLive::capture_requested.load() || MM3D::CameraLive::desired_fov.load()>45.f || MM3D::CameraLive::needs_service.load()) {
        const auto process=system.Kernel().GetCurrentProcess();
        if(process && process->codeset && process->codeset->program_id==0x0004000000125500ULL) {
            struct CameraMemory {
                Memory::MemorySystem& memory;
                std::optional<u32> Read(u32 at) { return memory.Read32OrNullopt(at); }


            } camera_memory{memory};
            MM3D::CameraLive::Service(camera_memory,current_page_table.get(),std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
        }
    }
    UpdateCameraTraceMode();
    if(camera_tracing && MM3D::CameraWriter::ShouldTrace()) {
        // Bound host time independently of guest progress/rendering. Each Step
        // returns after one instruction, including conditional and idle-loop code.
        for(unsigned i=0; i<256 && GetTimer().GetDowncount()>0; ++i) {
            if(!MM3D::CameraWriter::ShouldTrace()) break;
            const auto halt = MM3D::CameraWriter::StepWithSnapshot(*jit, cb->camera_instruction);
            if((halt & Dynarmic::HaltReason::UserDefined1) == Dynarmic::HaltReason::UserDefined1) break;
        }
    } else
#endif
    {
        jit->Run();
    }
#ifdef ENABLE_MM3D_PRESENTATION
    if (MM3D::NotebookInspector::enabled.load() && current_page_table) {
        struct Pages {
            Memory::MemorySystem& memory;
            Memory::PageTable& table;
            size_t size() const { return Memory::PAGE_TABLE_NUM_ENTRIES; }
            u8* operator[](size_t i) {
                if (table.attributes[i] == Memory::PageType::RasterizerCachedMemory)
                    return memory.GetPointer(static_cast<u32>(i << 12));
                return table.GetPointerArray()[i];
            }
        } pages{memory, *current_page_table};
        MM3D::NotebookInspector::Poll(pages, current_page_table.get());
    }
#endif
}

void ARM_Dynarmic::Step() {
    if (break_flag) [[unlikely]] {
        return;
    }

#ifdef ENABLE_MM3D_PRESENTATION
    UpdateCameraTraceMode();
    if(camera_tracing && MM3D::CameraWriter::ShouldTrace()) MM3D::CameraWriter::StepWithSnapshot(*jit, cb->camera_instruction);
    else
#endif
        jit->Step();
}

#ifdef ENABLE_MM3D_PRESENTATION
void ARM_Dynarmic::UpdateCameraTraceMode() {
    const bool wanted = MM3D::CameraWriter::ShouldTrace();
    if(wanted == camera_tracing) return;
    ThreadContext saved{};
    SaveContext(saved);
    // Switching backends may spuriously fail an outstanding exclusive store;
    // ARM permits this. Do not carry a stale local reservation into the new JIT.
    jit->ClearExclusiveState();
    jit = nullptr;
    jits.swap(camera_other_jits);
    camera_tracing = wanted;
    SetPageTable(current_page_table);
    jit->ClearExclusiveState();
    LoadContext(saved);
}
#endif
void ARM_Dynarmic::SetPC(u32 pc) {
    jit->Regs()[15] = pc;
}

u32 ARM_Dynarmic::GetPC() const {
    return jit->Regs()[15];
}

u32 ARM_Dynarmic::GetReg(int index) const {
    return jit->Regs()[index];
}

void ARM_Dynarmic::SetReg(int index, u32 value) {
    jit->Regs()[index] = value;
}

u32 ARM_Dynarmic::GetVFPReg(int index) const {
    return jit->ExtRegs()[index];
}

void ARM_Dynarmic::SetVFPReg(int index, u32 value) {
    jit->ExtRegs()[index] = value;
}

u32 ARM_Dynarmic::GetVFPSystemReg(VFPSystemRegister reg) const {
    switch (reg) {
    case VFP_FPSCR:
        return jit->Fpscr();
    case VFP_FPEXC:
        return fpexc;
    default:
        UNREACHABLE_MSG("Unknown VFP system register: {}", reg);
    }

    return UINT_MAX;
}

void ARM_Dynarmic::SetVFPSystemReg(VFPSystemRegister reg, u32 value) {
    switch (reg) {
    case VFP_FPSCR:
        jit->SetFpscr(value);
        return;
    case VFP_FPEXC:
        fpexc = value;
        return;
    default:
        UNREACHABLE_MSG("Unknown VFP system register: {}", reg);
    }
}

u32 ARM_Dynarmic::GetCPSR() const {
    return jit->Cpsr();
}

void ARM_Dynarmic::SetCPSR(u32 cpsr) {
    jit->SetCpsr(cpsr);
}

u32 ARM_Dynarmic::GetCP15Register(CP15Register reg) const {
    switch (reg) {
    case CP15_THREAD_UPRW:
        return cp15_state.cp15_thread_uprw;
    case CP15_THREAD_URO:
        return cp15_state.cp15_thread_uro;
    default:
        UNREACHABLE_MSG("Unknown CP15 register: {}", reg);
    }

    return 0;
}

void ARM_Dynarmic::SetCP15Register(CP15Register reg, u32 value) {
    switch (reg) {
    case CP15_THREAD_UPRW:
        cp15_state.cp15_thread_uprw = value;
        return;
    case CP15_THREAD_URO:
        cp15_state.cp15_thread_uro = value;
        return;
    default:
        UNREACHABLE_MSG("Unknown CP15 register: {}", reg);
    }
}

void ARM_Dynarmic::SaveContext(ThreadContext& ctx) {
    ctx.cpu_registers = jit->Regs();
    ctx.cpsr = jit->Cpsr();
    ctx.fpu_registers = jit->ExtRegs();
    ctx.fpscr = jit->Fpscr();
    ctx.fpexc = fpexc;
}

void ARM_Dynarmic::LoadContext(const ThreadContext& ctx) {
    jit->Regs() = ctx.cpu_registers;
    jit->SetCpsr(ctx.cpsr);
    jit->ExtRegs() = ctx.fpu_registers;
    jit->SetFpscr(ctx.fpscr);
    fpexc = ctx.fpexc;
}

void ARM_Dynarmic::PrepareReschedule() {
    if (jit->IsExecuting()) {
        jit->HaltExecution();
    }
}

void ARM_Dynarmic::ClearInstructionCache() {
#ifdef ENABLE_MM3D_PRESENTATION
    cb->menu_page_switch={};cb->menu_memory={};cb->menu_backdrop={};cb->menu_sound_context=0;
    for(const auto& j : camera_other_jits) j.second->ClearCache();
#endif
    for (const auto& j : jits) {
        j.second->ClearCache();
    }
}

void ARM_Dynarmic::InvalidateCacheRange(u32 start_address, std::size_t length) {
    jit->InvalidateCacheRange(start_address, length);
#ifdef ENABLE_MM3D_PRESENTATION
    // Also invalidate the dormant mode's cache for the active process.
    auto other = camera_other_jits.find(current_page_table);
    if(other != camera_other_jits.end()) other->second->InvalidateCacheRange(start_address, length);
#endif
}

void ARM_Dynarmic::ClearExclusiveState() {
    jit->ClearExclusiveState();
}

std::shared_ptr<Memory::PageTable> ARM_Dynarmic::GetPageTable() const {
    return current_page_table;
}

void ARM_Dynarmic::SetPageTable(const std::shared_ptr<Memory::PageTable>& page_table) {
    current_page_table = page_table;
    ThreadContext ctx{};
    if (jit) {
        SaveContext(ctx);
    }

    auto iter = jits.find(current_page_table);
    if (iter != jits.end()) {
        jit = iter->second.get();
        LoadContext(ctx);
        return;
    }

    auto new_jit = MakeJit();
    jit = new_jit.get();
    LoadContext(ctx);
    jits.emplace(current_page_table, std::move(new_jit));
}

void ARM_Dynarmic::ServeBreak([[maybe_unused]] int signal) {
#ifdef ENABLE_GDBSTUB
    GDBStub::Break(signal);
#endif
}

std::unique_ptr<Dynarmic::A32::Jit> ARM_Dynarmic::MakeJit() {
    Dynarmic::A32::UserConfig config;
    config.callbacks = cb.get();
    if (current_page_table
#ifdef ENABLE_MM3D_PRESENTATION
        && !camera_tracing
#endif
    ) {
        config.page_table = &current_page_table->GetPointerArray();
    }
#ifdef ENABLE_MM3D_PRESENTATION
    if(camera_tracing) config.code_cache_size = 16 * 1024 * 1024;
#endif
    config.coprocessors[15] = std::make_shared<DynarmicCP15>(cp15_state);
    config.define_unpredictable_behaviour = true;

    // Multi-process state
    config.processor_id = GetID();
    config.global_monitor = &exclusive_monitor.monitor;

    return std::make_unique<Dynarmic::A32::Jit>(config);
}

} // namespace Core
