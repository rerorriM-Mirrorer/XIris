// XIris native back end: IDirect3DDevice8 on D3D12 (docs/HOW-IT-WORKS.md).
// State is stored as D3D8 values; draws turn it into a PSO key, constant buffers and descriptor tables.

#include "d3d8to9.hpp"
#include <psapi.h>
#include "pipeline.hpp"
#include "native_owned_memory.hpp"
#include "stereo.hpp"
#include "vr_camera.hpp"
#include "vr_labels.hpp"
#include "ui_windows.hpp"
#include "vr_pad.hpp"
#include "pad_search.hpp"
#include "game_time.hpp"
#include "frame_presenter.hpp"
#include "screen_vrr.hpp"
#include "vr_names.hpp"
#include "vr_cursor.hpp"
#include "vr_settings.hpp"
#include "look_settings.hpp"
#include "panel/panel.hpp"
#include "imgui.h"
#include "look_passes.hpp"
#include "glow_pass.hpp"
#include "look_motion.hpp"
#include "zone_environment.hpp"
#include "directional_shadows.hpp"
#include "sm1.hpp"
#include "effect_coordinates.hpp"
#include "screen_visibility.hpp"
#include "scene_registry.hpp"
#include "actor_scheduler.hpp"
#include "scenery_renderer.hpp"
#ifdef XI12_ACTOR_HANDOFF
#include "owned_actor_renderer.hpp"
#include "character_eye_visibility.hpp"
#endif
#include "lamps.hpp"
#include "scene_debug_view.hpp"
#include "client_discovery.hpp"
#include "crash_record.hpp"
#include "shutdown_diagnostics.hpp"
#include "rt_service.hpp"
#include "rt_assets.hpp"
#include "rt_pack.hpp"   // (rt_texture_colour: an effect texture's mean colour, effect_lights.inl)
#include "look_sun.hpp"
#include "sun_bodies.hpp"
#include "sun_body_pool.hpp"
#include "game.hpp"
#ifdef XI12_ACTOR_HANDOFF
#include "actor_handoff.hpp"
#include <wrl/client.h>
#include "../scene/actor_appearance.hpp"
#endif
#include "xi.hpp"
#include <cmath>
#include <chrono>   // (A's fork: the lights' fades, effect_lights.inl)
#include <cstring>
#include <array>
#include <cfloat>
#include <map>
#include <tuple>
#include <intrin.h>

// Debug builds: in a draw-dump frame, note which game functions issued each draw (Device::note_draw_callers).
#ifdef XI12_SCENE_DEBUG
#define XI12_NOTE_DRAW_CALLERS() do { if (dump_) note_draw_callers(_AddressOfReturnAddress()); } while (0)
#else
#define XI12_NOTE_DRAW_CALLERS() do {} while (0)
#endif

namespace xi12::native
{
    static Device *play_device = nullptr;
	template <class T> static void safe_release(T *&p) { if (p) { p->Release(); p = nullptr; } }

	// ---- state blocks ----------------------------------------------------------------------------------------------
	struct StateBlock
	{
		std::map<DWORD, DWORD> rs;
		std::map<uint32_t, DWORD> tss;              // stage << 8 | type
		std::map<DWORD, D3DMATRIX> xf;
		bool has_material = false;
		D3DMATERIAL8 material = {};
		std::map<DWORD, D3DLIGHT8> lights;
		std::map<DWORD, BOOL> light_enable;
		bool has_viewport = false;
		D3DVIEWPORT8 viewport = {};
		std::map<DWORD, IDirect3DBaseTexture8 *> textures;   // referenced
		bool has_vs = false, has_ps = false;
		DWORD vs = 0, ps = 0;
		std::map<DWORD, std::array<float, 4>> vsc, psc;
		std::map<UINT, std::pair<IDirect3DVertexBuffer8 *, UINT>> streams;   // referenced
		bool has_indices = false;
		IDirect3DIndexBuffer8 *indices = nullptr;   // referenced
		UINT base_vertex = 0;
		~StateBlock()
		{
			for (auto &t : textures) if (t.second) t.second->Release();
			for (auto &s : streams) if (s.second.first) s.second.first->Release();
			if (indices) indices->Release();
		}
	};

	enum : uint32_t
	{
		DIRTY_RT = 1, DIRTY_VP = 2, DIRTY_FFVS = 4, DIRTY_VSC = 8, DIRTY_PSC = 16, DIRTY_VSCOMMON = 32, DIRTY_PSCOMMON = 64,
		DIRTY_TEX = 128, DIRTY_SAMPLERS = 256, DIRTY_STREAMS = 512, DIRTY_INDICES = 1024, DIRTY_ALL = 0xFFFFFFFF
	};

	static void identity(D3DMATRIX &m) { memset(&m, 0, sizeof(m)); m._11 = m._22 = m._33 = m._44 = 1; }
	static void mul(const D3DMATRIX &a, const D3DMATRIX &b, D3DMATRIX &o)
	{
		D3DMATRIX r;
		for (int i = 0; i < 4; ++i)
			for (int j = 0; j < 4; ++j)
				r.m[i][j] = a.m[i][0] * b.m[0][j] + a.m[i][1] * b.m[1][j] + a.m[i][2] * b.m[2][j] + a.m[i][3] * b.m[3][j];
		o = r;
	}
	// inverse transpose of the upper 3x3 (for normals), as a 4x4
	static void normal_matrix(const D3DMATRIX &m, D3DMATRIX &o)
	{
		const float a = m._11, b = m._12, c = m._13, d = m._21, e = m._22, f = m._23, g = m._31, h = m._32, i = m._33;
		const float A = e * i - f * h, B = -(d * i - f * g), C = d * h - e * g;
		const float det = a * A + b * B + c * C;
		identity(o);
		if (fabsf(det) < 1e-20f)
			return;
		const float inv = 1.0f / det;
		// inverse transpose = cofactor matrix / det
		o._11 = A * inv; o._12 = B * inv; o._13 = C * inv;
		o._21 = -(b * i - c * h) * inv; o._22 = (a * i - c * g) * inv; o._23 = -(a * h - b * g) * inv;
		o._31 = (b * f - c * e) * inv; o._32 = -(a * f - c * d) * inv; o._33 = (a * e - b * d) * inv;
	}
	static void color4(D3DCOLOR c, float *o)
	{
		o[0] = ((c >> 16) & 0xFF) / 255.0f;
		o[1] = ((c >> 8) & 0xFF) / 255.0f;
		o[2] = (c & 0xFF) / 255.0f;
		o[3] = ((c >> 24) & 0xFF) / 255.0f;
	}
	static float f32(DWORD v) { float f; memcpy(&f, &v, 4); return f; }

	static UINT index_count(D3DPRIMITIVETYPE t, UINT prims)
	{
		switch (t)
		{
		case D3DPT_POINTLIST: return prims;
		case D3DPT_LINELIST: return prims * 2;
		case D3DPT_LINESTRIP: return prims + 1;
		case D3DPT_TRIANGLELIST: return prims * 3;
		case D3DPT_TRIANGLESTRIP: return prims + 2;
		case D3DPT_TRIANGLEFAN: return prims + 2;
		default: return 0;
		}
	}

	// A zone lamp's flame, glow or crystal (a placed picture of a scenery data file) stays in sight this many times farther
	// (look's lamps_far, set each frame; 1: the game's distances) under both of the game's distance rules for it: its
	// elements' fade (Device::effect_distance) and its generator's emitter range (lamp_emitter_distance).
	static float effect_lamp_far = 1.f;
	// The emitter range: op 0x0a of a generator's emitter program, which the generator update runs every frame, weighs the
	// camera's distance from the generator against the op's far distance (0: a general one) and its near one; outside, the
	// generator makes no new elements and its last ones run out. Port Jeuno's wall lanterns stop at 25 units (their
	// crystals go at about 24 although the room is in plain sight), others at 30, 35 or 55. For a zone lamp's generator the
	// distance weighed is divided by lamps_far, never below the op's near distance; every other generator keeps the game's.
	// Taken at the op's square root and store of that distance (6 bytes), which the thunk does as the game did.
	static uintptr_t lamp_emitter_site = 0;
	static uint8_t lamp_emitter_saved[6]{};
	static void __fastcall lamp_emitter_distance(uintptr_t generator, float *distance, const float *op)
	{
		const float nearest = op[2];   // (op[1]: its far distance)
		if (effect_lamp_far > 1.f && *distance > nearest && LampRegistry::zone_lamp(generator))
			*distance = (std::max)(*distance / effect_lamp_far, nearest);
	}
	static __declspec(naked) void lamp_emitter_thunk()
	{
		__asm {
			fsqrt                          // the game's two instructions: the distance, stored at its esp + 0x28
			fstp dword ptr [esp + 0x2c]
			pushad
			lea edx, [esp + 0x4c]          // (that store, past our return address and the eight registers saved)
			push ebx                       // the op
			mov ecx, esi                   // the generator
			call lamp_emitter_distance
			popad
			ret
		}
	}
	static const char *install_lamp_emitter(const ClientText &t)
	{
		const auto at = t.find("E8 ?? ?? ?? ?? D9 40 44 D8 64 24 50 8B 0D ?? ?? ?? ?? D9 5C 24 44 D9 40 48 D8 64 24 54 D9 5C 24 48 D9 40 4C "
			"D8 64 24 58 8D 44 24 44 50 8D 44 24 48 50 D9 5C 24 54 8B 11 FF 52 38 D9 FA D9 5C 24 28 D9 43 04 D8 1D ?? ?? ?? ?? DF E0 F6 C4 44 7A");
		if (!at) return "not found";
		const auto site = at + 0x3b;   // fsqrt; fstp [esp + 0x28]
		memcpy(lamp_emitter_saved, reinterpret_cast<const void *>(site), sizeof lamp_emitter_saved);
		uint8_t patch[6]{0xe8, 0, 0, 0, 0, 0x90};
		const auto relative = uint32_t(uintptr_t(&lamp_emitter_thunk) - site - 5);
		memcpy(patch + 1, &relative, 4);
		if (!game::write_code(site, patch, sizeof patch)) return "patch failed";
		lamp_emitter_site = site;
		return nullptr;
	}
	static void remove_lamp_emitter()
	{
		if (lamp_emitter_site) game::write_code(lamp_emitter_site, lamp_emitter_saved, sizeof lamp_emitter_saved);
		lamp_emitter_site = 0;
	}
	// A game fault on zone change: a new character model looks its "inte" schedule up in the zone's resources, which are
	// empty between leaving one zone and loading the next. The game's test for that jumps into the lookup with an unset
	// pointer (the model's vtable read as a resource list; issue 1, FFXiMain+0x724da), where its twin ("inst") leaves.
	// The jump is pointed at the function's own not-found exit (the pop edi; pop esi; pop ecx; ret that +0x43 reaches).
	static uintptr_t zone_gap_site = 0;
	static const char *install_zone_gap_guard(const ClientText &t)
	{
		const auto at = t.find("51 56 A1 ?? ?? ?? ?? 8B F1 57 8B 88 AC 01 00 00 8B BE ?? ?? ?? ?? F7 DF 1B FF 81 E7 00 00 00 FE 81 C7 69 6E 74 65 "
			"85 C9 74 1D 8B 96 ?? ?? ?? ?? 8D 44 24 08 52 6A 01 50 E8 ?? ?? ?? ?? 8B 44 24 08 85 C0 74 5E EB 04 8B 44 24 08 8B 08 57");
		if (!at) return "not found";
		if (!t.matches(at + 0xa3, "5F 5E 59 C3")) return "its exit differs";
		const uint8_t exit = 0xa3 - 0x2a;
		if (!game::write_code(at + 0x29, &exit, 1)) return "patch failed";
		zone_gap_site = at + 0x29;
		return nullptr;
	}
	static void remove_zone_gap_guard()
	{
		const uint8_t stock = 0x1d;
		if (zone_gap_site) game::write_code(zone_gap_site, &stock, 1);
		zone_gap_site = 0;
	}

#ifdef XI12_ACTOR_HANDOFF
	static Device *active_actor_device;
#endif
	static Device *active_scenery_device;

	class Device final : public IDirect3DDevice8
	{
	public:
		Device(Direct3D8 *d3d, UINT adapter, D3DDEVTYPE type, HWND focus, DWORD behavior) : d3d_(d3d), adapter_(adapter), type_(type), focus_(focus), behavior_(behavior)
		{
			d3d_->AddRef();
		}
		~Device()
		{
			teardown();
			r_.shutdown();
			d3d_->Release();
		}
		// The one teardown, run by the final Release (the Device shell itself stays alive on purpose: resources the game
		// still holds call back into it) and by the destructor. Idempotent. Order matters: the zone-light hook publishes
		// into scenery_, so the environment is stopped before the scenery goes; a device whose start failed has no
		// queue or fence, and the renderer's waits skip themselves then.
		void teardown()
		{
			if (torn_down_) return;
			torn_down_ = true;
			shutdown_diagnostics::checkpoint("release-entry");
			scene_wind_.stop(); sun_installed_=false;
			shutdown_diagnostics::checkpoint("wind-stopped");
			stop_scenery();
			shutdown_diagnostics::checkpoint("scenery-stopped");
#ifndef XI12_SCENE_DEBUG
			inspection_environment_active_=false; inspection_.reset(); inspection_environment_owned_=false;
#endif
			environment_.shutdown(); environment_installed_=false;
#ifdef XI12_ACTOR_HANDOFF
			eye_visibility_.reset();
#endif
			scenery_.reset();
			shutdown_diagnostics::checkpoint("scenery-reset");
			if (play_device==this) play_device=nullptr;
#ifndef XI12_SCENE_DEBUG
			scene_inspection_failed(); scene_inspection_stopped();
#endif
#ifdef XI12_ACTOR_HANDOFF
			sun_player_shadow_.reset();
			sun_remote_shadows_.clear();
			retire_actor_work();
			shutdown_diagnostics::checkpoint("actor-retired");
#endif
			remove_screen_visibility(this);
			remove_look_hooks();
			restore_legacy_shadows();
			restore_scenery_detail();
			shutdown_diagnostics::checkpoint("hooks-restored");
			log("native: device released after %llu frames", static_cast<unsigned long long>(r_.frame));
			log_pipeline_stats();
			r_.wait_idle();
			helper_teardown();   // after wait_idle: nothing is queued behind the look helper
			shutdown_diagnostics::checkpoint("gpu-idle");
			shadows_.shutdown();
			pointer_image_.destroy(this);
			xi12::panel::shutdown();
			for (auto *t : panel_textures_) t->Release();
			panel_textures_.clear();
			if(mouse_confined_){ClipCursor(nullptr);mouse_confined_=false;}
			stereo_.reset();
			shutdown_diagnostics::checkpoint("stereo-reset");
			stereo_.producer.close();
			vr_camera_.shutdown();
			vr_labels_.shutdown();
			vr_names_.shutdown();
			vr_cursor_.shutdown();
			ui_windows_.shutdown();
			vr_pad_.shutdown();
			pad_search_.shutdown();
			remove_zone_gap_guard();
			game_time_.shutdown();
			window_image_.Reset(); names_layer_.Reset(); names_depth_.destroy(this); proxy_depth_.destroy(this);
			motion_teardown();
			vr_ui_target_.Reset();
			vr_ui_candidate_.Reset();
			stereo_scene_.Reset();
			stereo_scene_depth_.Reset();
			shutdown_diagnostics::checkpoint("vr-closed");
			presenter_.stop();   // (its thread presents on the swap chain)
			for (auto &t : framegen_real_) t.Reset();
			for (auto &set : framegen_made_) for (auto &t : set) t.Reset();
			framegen_skip_cpu_ = nullptr; framegen_skip_readback_.Reset(); framegen_skip_src_.Reset();
			for (auto &l : framegen_layer_) framegen_layer_free(l);
			for (auto &l : framegen_menu_layer_) framegen_layer_free(l);
			if (r_.swap) { r_.swap->Release(); r_.swap = nullptr; }
			shutdown_diagnostics::checkpoint("swap-released");
		}

		bool init(D3DPRESENT_PARAMETERS8 *pp)
		{
			crash_record::install();
			if (cfg_int("native.shutdown_diagnostics",0)) {
				const auto dir=cfg("native.shutdown_diagnostics_dir", ".");
				wchar_t path[MAX_PATH]{};
				if (MultiByteToWideChar(CP_UTF8,0,dir.c_str(),-1,path,MAX_PATH))
					log("native: shutdown diagnostics %s",shutdown_diagnostics::start(path)?"active":"failed");
			}
			pp_ = *pp;
			if (pp_.BackBufferFormat == D3DFMT_UNKNOWN)
				pp_.BackBufferFormat = D3DFMT_X8R8G8B8;
			HWND hwnd = pp_.hDeviceWindow ? pp_.hDeviceWindow : focus_;
			if (!pp_.BackBufferWidth || !pp_.BackBufferHeight)
			{
				RECT rc = {};
				GetClientRect(hwnd, &rc);
				pp_.BackBufferWidth = (std::max)(1L, rc.right - rc.left);
				pp_.BackBufferHeight = (std::max)(1L, rc.bottom - rc.top);
			}
			*pp = pp_;
			log("native: CreateDevice behavior 0x%X, %ux%u format %u, windowed %d, swap effect %u, auto depth %d (%u), interval %u",
				behavior_, pp_.BackBufferWidth, pp_.BackBufferHeight, pp_.BackBufferFormat, pp_.Windowed, pp_.SwapEffect,
				pp_.EnableAutoDepthStencil, pp_.AutoDepthStencilFormat, pp_.FullScreen_PresentationInterval);
			if (!r_.init(hwnd, pp_.BackBufferWidth, pp_.BackBufferHeight, cfg_int("native.vsync", 0) != 0))
				return false;
			if (!pipe_.init(&r_))
				return false;
            // Support switches (read by the build you play): the world take-over, and the bodies on top of it. "Off" is
            // whole: without the world nothing below is allocated or hooked (and every per-eye effect, halo, flare and lamp
            // that hangs on it stays on the game's path); without bodies there is no actor scheduler, pose or body hook.
            const bool scenery_on = cfg_int("native.m1_scenery", 1) != 0;
            bodies_on_ = scenery_on && cfg_int("native.m1_actor_all", 1) != 0;
            const bool actor_schedule =
#ifdef XI12_ACTOR_HANDOFF
                bodies_on_ && cfg_inspection_int("native.m1_actor_schedule", 1) != 0;
#else
                false;
#endif
            const bool actor_registry = actor_schedule
#ifdef XI12_SCENE_DEBUG
                || cfg_int("native.scene_registry", 0) != 0
#endif
                ;
            const bool scenery_requested = actor_registry || scenery_on;
            if (scenery_requested) {
                scenery_ = std::make_unique<SceneryState>();
#ifdef XI12_SCENE_DEBUG
                scenery_->inspection.stereo=&stereo_;
#endif
                scenery_->color.init(*this, r_);
#ifdef XI12_ACTOR_HANDOFF
                std::shared_ptr<OwnedActorGpuSkin> actor_gpu_skin;
                if(cfg_int("native.m1_actor_gpu_skin",1)!=0) {
                    actor_gpu_skin=std::make_shared<OwnedActorGpuSkin>();
                    if(!actor_gpu_skin->init(r_)) {log("native: requested owned GPU skin unavailable; CPU path retained");actor_gpu_skin.reset();}
                }
                scenery_->registry.actor_gpu_skin=bool(actor_gpu_skin);
                scenery_->actor_color.init(*this,r_,cfg_int("native.m1_actor_entity",0),cfg_inspection_int("native.m1_actor_body",1)!=0,bodies_on_,std::move(actor_gpu_skin));
                scenery_->registry.actor_consumers = cfg_inspection_int("native.m1_actor_consumers", 1) != 0;
                scenery_->registry.share_actor_pose = std::clamp(cfg_inspection_int("native.m1_actor_shared_pose", 1), 0, 2);
                scenery_->registry.vr_keep_unloaded_characters=cfg_int("native.vr_keep_unloaded",0)!=0;
#ifdef XI12_SCENE_DEBUG
                scenery_->inspection.owned_actor_renderer=&scenery_->actor_color;
                scenery_->registry.actor_parity_probe=cfg_int("native.m1_actor_parity",0)!=0;
                scenery_->registry.actor_body_suppression=cfg_int("native.m1_actor_body",1)!=0;
#endif
#endif
            }
            log("native: M1 scenery state %s", scenery_ ? "allocated" : "disabled (no registry/color allocation)");
			stereo_.init(r_, pipe_);
			if (stereo_.producer.configured()) {
                VrOptions defaults;defaults.level=float(cfg_int("native.vr_level",0)!=0);
                defaults.follow=float(cfg_int("native.vr_follow",0)!=0);
                vr_settings_init(dll_dir()+L"\\vr-settings.ini",defaults,dll_dir()+L"\\vr-command.txt");
                vr_camera_installed_ = vr_camera_.init();
            }
            {   // The look's choices, live through the add-ons or look-command.txt. The start values are fixed in the code
                // (look_start); xiris.ini's look keys override them one by one (look_read_ini, docs/HOW-IT-WORKS.md).
                LookOptions defaults=look_start();
                look_read_ini(defaults,[](const char *key) { return cfg(key,""); },
                              [](const std::string &line) { log("native: %s",line.c_str()); });
                look_settings_init(defaults,dll_dir()+L"\\look-command.txt");
                log("native: look: %s",look_describe(defaults).c_str());
                xi12::panel::init(r_.hwnd,dll_dir());   // the settings panel (panel/panel.cpp), drawn at Present (draw_panel)
            }
#ifdef XI12_SCENE_DEBUG
            // Observe the validated native camera calls without a presenter or head-following state.
            if(!stereo_.producer.configured() && cfg_int("native.camera_observe",0)) vr_camera_installed_=vr_camera_.init();
#endif
			// Labels (names, damage numbers) in the eyes: with a headset, or with the synthetic test eyes (native.vr_stereo
			// without a headset) when asked for, so their eye pictures can show them.
			if ((stereo_.producer.configured() || cfg_int("native.vr_stereo")) && cfg_int("native.vr_labels", 1)) {
                if (cfg_int("native.vr_name_pass",0)) vr_names_.init(this,[](void *p,VrNames &names) { static_cast<Device *>(p)->draw_world_labels(names); });
				else vr_names_.init_scope(this,names_pass);
				vr_labels_installed_ = vr_labels_.init(vr_names_.per_eye());
            }
            if(stereo_.producer.configured() && !vr_names_.cursor_owned()) vr_cursor_installed_=vr_cursor_.init();
			vr_ui_enabled_ = stereo_.producer.configured() && cfg_int("native.vr_ui", 1);
			if (vr_ui_enabled_) ui_windows_.init(this, [](void *p) { static_cast<Device *>(p)->flush_ui(); });
			if (stereo_.producer.configured() && cfg_int("native.vr_pad", 1)) vr_pad_.init();
			pad_search_.init();
			if (const auto missing = install_zone_gap_guard(ClientText::loaded(uintptr_t(GetModuleHandleW(L"FFXiMain.dll")))))
				log("native: zone change guard left out (the game's model schedule lookup: %s)", missing);
			else log("native: zone change guard on: a model made before the zone's resources skips its schedule");
			// The 32-bit game with 2 GB of address space, not 4: its program is not large-address-aware (Square Enix's own
			// pol.exe, which a PlayOnline update can put back over a patched one). Zone loads then fail once it runs short
			// (issue 26). Said at start, and in the settings panel.
			if (MEMORYSTATUSEX m{sizeof(MEMORYSTATUSEX)}; GlobalMemoryStatusEx(&m) && m.ullTotalVirtual < (3ull << 30)) {
				char exe[MAX_PATH] = "";
				GetModuleFileNameA(nullptr, exe, MAX_PATH);
				const char *name = strrchr(exe, '\\');
				memory_notice_ = std::string("This game has 2 GB of memory to work with, not 4: ") + (name ? name + 1 : exe) +
					" is not large-address-aware. Zones can fail to load once it runs out; XIris's README says how to fix it.";
				log("native: %s (%llu MB of address space)", memory_notice_.c_str(), m.ullTotalVirtual >> 20);
			}
			game_time_.init();
            invisible_eye_body_ = cfg_inspection_int("native.vr_invisible_body",1)!=0;
			D3D12_FEATURE_DATA_FORMAT_SUPPORT fs = { DXGI_FORMAT_B4G4R4A4_UNORM };
			has4444_ = SUCCEEDED(r_.dev->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &fs, sizeof(fs))) && (fs.Support1 & D3D12_FORMAT_SUPPORT1_TEXTURE2D);
			if (!make_swap_images())
				return false;
			reset_state();
			discover_legacy_shadows();
			set_legacy_shadows(cfg_int("native.legacy_shadows",0)!=0);
			const bool sun = cfg_int("native.sun_moon", 0) != 0;
			if (sun)
			{
				sun_terrain_precision_ = cfg_int("native.sun_moon_terrain_precision", 1) != 0;
			}
			// One frame entry for the zone light the game publishes before its first scenery draw: the scene
			// snapshot, then the parked sun map when it is on, then our scenery (zone_light_frame).
			if (sun || scenery_)
			{
				WorldCasterLayout layout{};
				TransportCasterLayout transport{};
				const bool transport_wanted = scenery_ || cfg_int("native.sun_moon_transport_casters", 1) != 0;
				environment_installed_ = environment_.init(*this, [](IDirect3DDevice8 &device, const ZoneLight &light) {
					static_cast<Device &>(device).zone_light_frame(light);
				}, layout, transport_wanted ? &transport : nullptr,
					sun && (cfg_int("native.sun_moon_remote_players", 1) != 0 || cfg_int("native.sun_moon_npc_casters", 1) != 0));
				if (environment_installed_) {
#ifndef XI12_SCENE_DEBUG
					inspection_layout_=layout; inspection_transport_=transport;
#endif
					if(scenery_) { scenery_->registry.layout=layout; scenery_->registry.transport=transport; }
#ifndef XI12_SCENE_DEBUG
					if(scenery_) scenery_->registry.transport_readers=stereo_.mode || stereo_.producer.configured();
#endif
#ifdef XI12_SCENE_DEBUG
					// The inspection camera anchors on the player's position.
					if(cfg_int("native.scene_debug_camera",0)) environment_.enable_position();
#endif
				}
				sun_installed_ = sun && environment_installed_;
				if (sun_installed_ && layout.pool_step)
				{
					bool player_caster = false;
#ifdef XI12_ACTOR_HANDOFF
					sun_local_caster_ = cfg_int("native.sun_moon_player_caster", 1) != 0;
					sun_remote_enabled_ = environment_.server_hide().bit && cfg_int("native.sun_moon_remote_players", 1);
					sun_npc_enabled_ = environment_.server_hide().bit && cfg_int("native.sun_moon_npc_casters", 1);
					sun_initial_pose_ = sun_npc_enabled_ && cfg_int("native.sun_moon_npc_initial_pose", 0);
					player_caster = sun_local_caster_ || sun_remote_enabled_ || sun_npc_enabled_;
					sun_share_skin_ = player_caster && cfg_int("native.sun_moon_share_actor_skin", 1) != 0;
					sun_positions_only_ = player_caster && cfg_int("native.sun_moon_shadow_positions", 0) != 0;
					sun_depth_appearance_ = player_caster && cfg_int("native.sun_moon_depth_appearance", 0) != 0;
					if (sun_local_caster_ || sun_remote_enabled_)
						sun_share_pose_ = std::clamp(cfg_int("native.sun_moon_share_actor_pose", 2), 0, 2);
#endif
					shadows_.set_wind(&scene_wind_);
					shadows_.init(*this, r_, layout, player_caster, cfg_int("native.sun_moon_cutout_casters", 1) != 0, transport);
					shadows_.set_static_casters(cfg_int("native.m1_sun_merge", 1) != 0);
					shadows_.set_moving_casters(cfg_int("native.m1_sun_merge_moving", 1) != 0);
					// The sun's near-world map follows the player: ask the zone environment for its position.
					if (cfg_int("native.sun_moon_near_world", 1)) environment_.enable_position();
				}
			}
            if (scenery_ && actor_registry && environment_installed_)
                scenery_->actors.init(scenery_->registry, actor_schedule);
#ifdef XI12_SCENE_DEBUG
            // Scheduling owns discovery/reset first; inspection must not install
            // its nonscheduling fallback before the requested scheduler.
            if(scenery_ && environment_installed_) {
                scenery_->inspection.init(*this,r_,scenery_->registry.layout,scenery_->registry.transport);
                scenery_->inspection.sun_merged=cfg_int("native.m1_sun_merge", 1) != 0;
                scenery_->inspection.sun_merged_moving=cfg_int("native.m1_sun_merge_moving", 1) != 0;
            }
#endif
			if (scenery_ && scenery_on && environment_installed_)
				start_scenery();
			// Full detail (the lodfix add-on built in): the game's detail choice, found once our scenery has read it as
			// the game wrote it, then switched (native.full_detail at start, /look detail and the options window after).
			discover_scenery_detail();
			set_scenery_detail(cfg_int("native.full_detail",0)!=0);
            // The lamp registry feeds the eyes and our own light (each lamp at its own strength for the light meters and for lamps as our own lights: the game's own record dims a lamp by the camera's distance; a lamp's light at
            // its visible flame; a lamp given a light). Installed at every start: XIris starts at Preset Off, and a preset or a character's saved settings switch the sun on only later, when it can no longer be installed.
            if(scenery_ && scenery_->enabled && cfg_int("native.m2_lamps",1) && scenery_->lamps.init(r_))
                scenery_->registry.lamps=&scenery_->lamps;
#ifdef XI12_SCENE_DEBUG
            // Inspection: lamp identity on flat and eye slots (identity only; nothing consumes it).
            if(scenery_ && cfg_int("native.scene_light_keys",0)) {scenery_->registry.capture_light_keys=true;if(scenery_->registry.lamps)scenery_->registry.lamps->observe_bodies();}
#endif
#ifdef XI12_ACTOR_HANDOFF
            if((stereo_.mode || stereo_.producer.configured()) && scenery_ && cfg_int("native.vr_character_visibility",1)) {
                eye_visibility_=std::make_unique<CharacterEyeVisibility>(*this,r_);
                // An unresolved native contract leaves eye coverage absent, so existing stock-body replay stays in use.
                if (!eye_visibility_->init()) eye_visibility_.reset();
#ifdef XI12_SCENE_DEBUG
                scenery_->inspection.eye_visibility=eye_visibility_.get();
#endif
            }
#endif
			shutdown_diagnostics::checkpoint("device-initialized");
			return true;
		}

		Renderer &renderer() { return r_; }
#ifdef XI12_ACTOR_HANDOFF
        const CharacterEyeAnswer *eye_answer(uintptr_t actor,unsigned eye)const{return eye_visibility_?eye_visibility_->answer(actor,eye):nullptr;}
        void eye_glow(uintptr_t element,const DirectX::XMFLOAT4X4 &matrix,const DirectX::XMFLOAT4 *corners,uintptr_t context) {
            if(!eye_visibility_ || !stereo_.mode) return;
            flush_ui();
            for(unsigned i=0;i<2;++i) {
                Image depth;
                if(stereo_.visibility_depth(i,depth)) eye_visibility_->glow(element,matrix,corners,context,i,depth);
            }
            // Query restores its D3D8 state; the decoder already invalidates its compute PSO.
            // Nothing to bind here when an unsupported/unready callback follows a native waited readback.
        }
#ifdef XI12_SCENE_DEBUG
        void eye_reference(uintptr_t actor,const float *rect,float depth,uint32_t count){if(eye_visibility_)eye_visibility_->reference(actor,rect,depth,count);}
#endif
        void eye_condition(const CharacterEyeAnswer *answer) {
            // Flush old UI under its old condition. Resource preparation remains unconditional;
            // only the actual draw commands below are predicated, including after a list reopen.
            flush_ui();eye_draw_condition_=answer;
        }
#endif
        void finish_scene_actors() { if (scenery_) scenery_->actors.finish_init(); }
		bool has4444() const { return has4444_; }

		// ---- IUnknown -------------------------------------------------------------------------------------------
		HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) override
		{
			if (!ppv)
				return E_POINTER;
			if (riid == __uuidof(IUnknown) || riid == __uuidof(IDirect3DDevice8))
			{
				AddRef();
				*ppv = static_cast<IDirect3DDevice8 *>(this);
				return S_OK;
			}
			*ppv = nullptr;
			return E_NOINTERFACE;
		}
		ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(InterlockedIncrement(&refs_)); }
		ULONG STDMETHODCALLTYPE Release() override
		{
			const LONG n = InterlockedDecrement(&refs_);
			if (n == 0)
				teardown();   // the Device shell stays; the swapchain goes so a new device can present to the window
			return static_cast<ULONG>(n);
		}

		// ---- device-level queries ---------------------------------------------------------------------------------
		HRESULT STDMETHODCALLTYPE TestCooperativeLevel() override { return D3D_OK; }
		UINT STDMETHODCALLTYPE GetAvailableTextureMem() override { return 0x7FF00000; }
		HRESULT STDMETHODCALLTYPE ResourceManagerDiscardBytes(DWORD) override { return D3D_OK; }
		HRESULT STDMETHODCALLTYPE GetDirect3D(IDirect3D8 **pp) override
		{
			if (!pp) return D3DERR_INVALIDCALL;
			d3d_->AddRef();
			*pp = d3d_;
			return D3D_OK;
		}
		HRESULT STDMETHODCALLTYPE GetDeviceCaps(D3DCAPS8 *caps) override { return d3d_->GetDeviceCaps(adapter_, type_, caps); }
		HRESULT STDMETHODCALLTYPE GetDisplayMode(D3DDISPLAYMODE *m) override { return d3d_->GetAdapterDisplayMode(adapter_, m); }
		HRESULT STDMETHODCALLTYPE GetCreationParameters(D3DDEVICE_CREATION_PARAMETERS *p) override
		{
			if (!p) return D3DERR_INVALIDCALL;
			p->AdapterOrdinal = adapter_;
			p->DeviceType = type_;
			p->hFocusWindow = focus_;
			p->BehaviorFlags = behavior_;
			return D3D_OK;
		}
		HRESULT STDMETHODCALLTYPE SetCursorProperties(UINT x, UINT y, IDirect3DSurface8 *s) override
		{
            D3DSURFACE_DESC8 desc{};
            if(!s || FAILED(s->GetDesc(&desc)) || desc.Format!=D3DFMT_A8R8G8B8 || x>=desc.Width || y>=desc.Height)
                return D3DERR_INVALIDCALL;
            D3DLOCKED_RECT lock{};
            const auto hr=s->LockRect(&lock,nullptr,D3DLOCK_READONLY);
            if(FAILED(hr)) return hr;
            std::vector<uint8_t> pixels(size_t(desc.Width)*desc.Height*4);
            for(UINT row=0;row<desc.Height;++row)
                memcpy(pixels.data()+size_t(row)*desc.Width*4,static_cast<const uint8_t *>(lock.pBits)+size_t(row)*lock.Pitch,size_t(desc.Width)*4);
            s->UnlockRect();
            pointer_image_.destroy(this);
            pointer_pixels_=std::move(pixels);pointer_width_=desc.Width;pointer_height_=desc.Height;
            pointer_hot_x_=x;pointer_hot_y_=y;
            log("native: cursor image %ux%u hotspot=%u,%u",desc.Width,desc.Height,x,y);
            return D3D_OK;
		}
		void STDMETHODCALLTYPE SetCursorPosition(UINT x, UINT y, DWORD flags) override
		{
			static int logged = 0;
			if (logged++ < 3)
				log("native: SetCursorPosition %u,%u flags %lu", x, y, flags);
		}
		BOOL STDMETHODCALLTYPE ShowCursor(BOOL show) override
		{
			const BOOL old = cursor_;
			cursor_ = show;
			static int changes = 0;
			if (old != show && changes++ < 10)
				log("native: ShowCursor(%d) at frame %llu", show, static_cast<unsigned long long>(r_.frame));
			return old;
		}
		HRESULT STDMETHODCALLTYPE CreateAdditionalSwapChain(D3DPRESENT_PARAMETERS8 *, IDirect3DSwapChain8 **) override { return D3DERR_NOTAVAILABLE; }
		HRESULT STDMETHODCALLTYPE GetRasterStatus(D3DRASTER_STATUS *s) override
		{
			if (!s) return D3DERR_INVALIDCALL;
			s->InVBlank = FALSE;
			s->ScanLine = 0;
			return D3D_OK;
		}
		void STDMETHODCALLTYPE SetGammaRamp(DWORD flags, const D3DGAMMARAMP *ramp) override
		{
			// Stored for GetGammaRamp only. FFXI runs windowed, where D3D8 doesn't apply gamma ramps either; logged so a
			// call (e.g. a fullscreen setup) is noticed.
			if (!ramp)
				return;
			gamma_ = *ramp;
			static int calls = 0;
			if (calls++ < 5)
				log("native: SetGammaRamp(flags %u): red 0x%04X..0x%04X..0x%04X", flags, ramp->red[0], ramp->red[128], ramp->red[255]);
		}
		void STDMETHODCALLTYPE GetGammaRamp(D3DGAMMARAMP *ramp) override { if (ramp) *ramp = gamma_; }
		HRESULT STDMETHODCALLTYPE ValidateDevice(DWORD *passes) override { if (passes) *passes = 1; return D3D_OK; }
		HRESULT STDMETHODCALLTYPE GetInfo(DWORD, void *, DWORD) override { return S_FALSE; }
		HRESULT STDMETHODCALLTYPE SetPaletteEntries(UINT n, const PALETTEENTRY *e) override { if (e && n < 256) memcpy(palette_[n], e, sizeof(palette_[n])); return D3D_OK; }
		HRESULT STDMETHODCALLTYPE GetPaletteEntries(UINT n, PALETTEENTRY *e) override { if (e && n < 256) memcpy(e, palette_[n], sizeof(palette_[n])); return D3D_OK; }
		HRESULT STDMETHODCALLTYPE SetCurrentTexturePalette(UINT n) override { palette_index_ = n; return D3D_OK; }
		HRESULT STDMETHODCALLTYPE GetCurrentTexturePalette(UINT *n) override { if (n) *n = palette_index_; return D3D_OK; }

		// ---- swap chain, present, reset ------------------------------------------------------------------------
		bool make_swap_images()
		{
			auto *bb = new Image();
			if (!bb->create(this, pp_.BackBufferWidth, pp_.BackBufferHeight, 1, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, false))
				return false;
			bb->format = pp_.BackBufferFormat;   // reported format; the resource is B8G8R8A8 to copy into the swapchain
			backbuffer_ = new Surface8(this, bb);
			if (pp_.EnableAutoDepthStencil)
			{
				auto *ds = new Image();
				if (!ds->create(this, pp_.BackBufferWidth, pp_.BackBufferHeight, 1, 1, D3DUSAGE_DEPTHSTENCIL, pp_.AutoDepthStencilFormat, D3DPOOL_DEFAULT, false))
					return false;
				auto_ds_ = new Surface8(this, ds);
			}
			return true;
		}

		HRESULT STDMETHODCALLTYPE Reset(D3DPRESENT_PARAMETERS8 *pp) override
		{
			shutdown_diagnostics::checkpoint("reset-entry");
			flush_ui();
			if (!pp)
				return D3DERR_INVALIDCALL;
			presenter_.stop();   // the swap chain back on our own queue (Reset resizes it); frame generation starts again at Present
			r_.wait_idle();
			stereo_.reset();
			look_reset();
			if(scenery_) { scenery_->reference.Reset(); scenery_->rendered_frame=UINT64_MAX; scenery_->snapshot_frame=UINT64_MAX; }
#ifdef XI12_SCENE_DEBUG
			if(scenery_) { scenery_->comparison.destroy(this); scenery_->comparison_depth.destroy(this); scenery_->pair_frame=UINT64_MAX; }
#endif
#ifdef XI12_ACTOR_HANDOFF
			fade_targets_.clear(); glow_targets_.clear(); actor_refraction_targets_.clear();
#endif
			for(auto &t:distortion_source_) t.Reset();
			for(auto &t:distortion_crop_) t.Reset();
			distortion_ready_=false; distortion_original_crop_=nullptr;
			stereo_scene_.Reset();
			stereo_scene_depth_.Reset();
			vr_ui_target_.Reset();
			vr_ui_candidate_.Reset();
			if (vr_ui_enabled_)
				stereo_.producer.set_ui_size(0, 0);
			stereo_selected_ = false;
			stereo_projection_dirty_ = true;
			sun_moon_receivers_ = sun_moon_view_active_ = false;
			release_bindings();
			safe_release(backbuffer_);
			safe_release(auto_ds_);
			D3DPRESENT_PARAMETERS8 n = *pp;
			if (n.BackBufferFormat == D3DFMT_UNKNOWN)
				n.BackBufferFormat = D3DFMT_X8R8G8B8;
			if (!n.BackBufferWidth || !n.BackBufferHeight)
			{
				RECT rc = {};
				GetClientRect(r_.hwnd, &rc);
				n.BackBufferWidth = (std::max)(1L, rc.right - rc.left);
				n.BackBufferHeight = (std::max)(1L, rc.bottom - rc.top);
			}
			pp_ = n;
			*pp = n;
			// (Either failing, on a lost device for one, leaves no back buffer: Present and GetBackBuffer then say so.)
			if ((n.BackBufferWidth != r_.width || n.BackBufferHeight != r_.height) && !r_.resize(n.BackBufferWidth, n.BackBufferHeight))
				return D3DERR_DRIVERINTERNALERROR;
			if (!make_swap_images())
				return D3DERR_DRIVERINTERNALERROR;
			reset_state();
			log("native: Reset to %ux%u", n.BackBufferWidth, n.BackBufferHeight);
			shutdown_diagnostics::checkpoint("reset-complete");
			return D3D_OK;
		}

		HRESULT STDMETHODCALLTYPE Present(const RECT *, const RECT *, HWND, const RGNDATA *) override
		{
#ifdef XI12_SCENE_DEBUG
			if (dump_) fprintf(dump_, "present frame %llu look %u jitter %.6g %.6g bias %.6g\n", static_cast<unsigned long long>(r_.frame),
				look_used_.look, jitter_now_[0], jitter_now_[1], mip_bias_now_);   // this frame's shift and bias
			// A transient spell can stop drawing before the recorder's next callback.
			// Close at the frame boundary too, rather than holding its file until another effect appears.
			if(element_census_file && r_.frame>=element_census_last) { fclose(element_census_file); element_census_file=nullptr; }
#endif
			if (!backbuffer_)
				return D3DERR_DEVICELOST;   // a Reset that failed
			draw_panel();
			flush_ui();
			Image *bb = backbuffer_->img;
			confine_mouse();
			VrProducer *producer = nullptr;
			if (stereo_.mode && stereo_selected_)
			{
				if (stereo_.eye_commands != stereo_eye_start_)
				{
					eyes_label_flush();   // the eyes' labels, together (look_eyes.inl)
					eyes_cut();   // The look in the eyes (look_eyes.inl): both eyes through the look helper and back
                    draw_mouse_pointer();
					Image *world = static_cast<Surface8 *>(stereo_scene_.Get())->img;
					stereo_.capture(world->res, world->state);
					stereo_.producer.warp(look_.vr_spacewarp != 0, vr_warp_frame_ == r_.frame ? &vr_warp_ : nullptr);
					producer = (vr_skip_&8) ? nullptr : stereo_.export_frame();
				}
				stereo_selected_ = false;
			}
			if (!eye_labels_.empty()) eyes_label_drop();   // (labels for eyes that were not cut this frame)
#ifdef XI12_SCENE_DEBUG
            if(scenery_ && scenery_->snapshot_frame==r_.frame && scenery_->rendered_frame==r_.frame) scenery_->registry.compare_view();
            if(scenery_) scenery_->inspection.owned_color_ready=scenery_->rendered_frame==r_.frame;
            if (scenery_ && scenery_->inspection.present(*bb, environment_.light())) {
                dirty_ = DIRTY_ALL; bound_pso_ = nullptr; bound_topo_ = D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;
                memset(bound_vb_, 0, sizeof(bound_vb_)); memset(bound_stride_, 0, sizeof(bound_stride_)); bound_ib_ = 0;
            }
            if(scenery_ && scenery_->inspection.capture_pair && scenery_->pair_frame==r_.frame) {
                scenery_->inspection.capture_pair=false;
                capture_owned_pair();
            }
#endif
#ifdef XI12_ACTOR_HANDOFF
            if(eye_visibility_)eye_visibility_->finish();
            actor_view_fade_end_frame(r_.frame);
#endif
			screen_visibility_frame_end(this);
			if (r_.frame_times && environment_installed_) {   // this frame's arc calls into its row
				const CelestialFrame &arc = environment_.celestial_frame();
				r_.frame_times->clock({arc.in, arc.used, environment_.continuous_state(), arc.calls, arc.smoothed, arc.passed});
			}
			framegen_control();   // (frame generation's presenter on or off with its setting)
			{
				HitchScope hitch(g_hitch.present);
				if (presenter_.running()) framegen_present(bb, producer);
				else { framegen_between_wait(true); r_.present(bb->res, bb->state, producer); }   // (frame generation just stopped)
			}
			FrameLimit frame_limit;   // (game_time_.frame at the end of Present: the wait as close to the next frame as it can be)
			frame_limit.shown = presenter_.running() ? 1 + framegen_made_frame_ : 1;   // frame generation: the limit counts what is shown
			frame_limit.setting = look_.fps_limit; frame_limit.background = look_.fps_background;
			frame_limit.vsync = r_.sync_interval != 0 || (presenter_.running() && presenter_.vsync());   // (frame generation on vblanks)
			frame_limit.vr = stereo_.mode || stereo_.producer.configured();
			frame_limit.in_world = environment_installed_ && environment_.light() && environment_.light()->player;
			long frame_player = -1;   // the local player's entity index (smooth motion's cutscene stall help) and entity (cutscenes)
			uintptr_t frame_entity = 0;
			if (environment_installed_ && environment_.players().user_handle) {
				const auto &p = environment_.players();
				const auto *entries = reinterpret_cast<const uintptr_t *>(p.entries);
				const auto valid = [&](uint32_t index, uint32_t id) {
					const auto entity = index < p.limit ? entries[index] : 0;
					return entity && *reinterpret_cast<const uint32_t *>(entity + p.entity_id) == id &&
						(*reinterpret_cast<const uint32_t *>(entity + p.entity_flags) & p.valid_bit);
				};
				// Your character: in the world the control handle names it (the user handle a stale one), but a talk or a
				// cutscene hands that handle to the event's NPC; so it is taken only outside events and only as a player
				// character, and found again by its server id (kept across zones) when its index changes.
				if (!GameTime::in_event())
					for (const auto handle : {p.user_handle, p.control_handle}) {
						const auto id = *reinterpret_cast<const uint32_t *>(handle + p.handle_id);
						const auto index = *reinterpret_cast<const uint32_t *>(handle + p.handle_index);
						if (id && GameTime::player_index(index) && valid(index, id)) { player_id_ = id; player_index_ = index; break; }
					}
				if (player_id_ && !valid(player_index_, player_id_))
					for (uint32_t i = 0; i < p.limit; ++i)
						if (GameTime::player_index(i) && valid(i, player_id_)) { player_index_ = i; break; }
				if (player_id_ && valid(player_index_, player_id_)) {
					frame_player = long(player_index_);
					frame_entity = entries[player_index_];
				}
			}
			look_frame_end();
			hitch_frame_end(r_.frame - 1, r_.frame_times.get());   // (present counted the frame on)
			if (environment_installed_)
			{
				const auto *light = environment_.light();
				shadows_.end_frame(light != nullptr);
#ifdef XI12_ACTOR_HANDOFF
				if (!light || !light->player)
				{
					sun_player_shadow_.reset();
					sun_remote_shadows_.clear();
					sun_local_prepared_ = false;
				}
#endif
				environment_.end_frame();
				sun_moon_receivers_ = sun_moon_view_active_ = false;
			}
			stereo_eye_start_ = stereo_.eye_commands;
            vr_ui_backbuffer_ready_=false;
            ui_windows_.hide(vr_hud_hidden());
            if(const auto skip=vr_debug_skip();skip!=vr_skip_){
                log("native: VR measurement switches=%u class=%u at frame %llu; eye draws since last change over %llu frames: all=%llu blended=%llu shader=%llu nodepthwrite=%llu labels=%llu characters=%llu sky=%llu",
                    skip&0xffff,skip>>16,static_cast<unsigned long long>(r_.frame),static_cast<unsigned long long>(r_.frame-vr_class_frame_),vr_class_draws_[6],
                    vr_class_draws_[0],vr_class_draws_[1],vr_class_draws_[2],vr_class_draws_[3],vr_class_draws_[4],vr_class_draws_[5]);
                vr_skip_=skip;vr_class_frame_=r_.frame;memset(vr_class_draws_,0,sizeof vr_class_draws_);
            }
            const auto recenter=vr_options_.recenter,restart=vr_options_.restart;
            if(stereo_.producer.configured() && vr_settings_poll(vr_options_)) {
                vr_camera_.options(vr_options_.level!=0,vr_options_.follow!=0);stereo_.level(vr_options_.level!=0);
                vr_labels_.scale=vr_options_.labelscale;vr_cursor_.scale=vr_options_.cursorscale;
                stereo_.producer.settings({vr_options_.ui_dist,vr_options_.ui_size,vr_options_.ui_down,vr_options_.scale,vr_options_.revision,0},
                    (recenter!=vr_options_.recenter ? vr::Recenter:0)|(restart!=vr_options_.restart ? vr::Restart:0));
                log("native: VR settings revision=%u level=%.0f follow=%.0f labelscale=%.3f cursorscale=%.3f",
                    vr_options_.revision,vr_options_.level,vr_options_.follow,vr_options_.labelscale,vr_options_.cursorscale);
            }
			if (vr_ui_candidate_)
			{
				if (vr_ui_target_.Get() != vr_ui_candidate_.Get())
				{
					auto *target = static_cast<Surface8 *>(vr_ui_candidate_.Get());
					vr_ui_target_ = vr_ui_candidate_;
					stereo_.producer.set_ui_size(target->width(), target->height());
					log("native: VR UI source selected %ux%u, backbuffer=%u",
						target->width(), target->height(), target == backbuffer_);
				}
				vr_ui_candidate_.Reset();
			}
			if (stereo_.begin_frame())
				stereo_projection_dirty_ = true;
			vr_pad_.frame(stereo_.mode && stereo_.producer.active() ? &stereo_.producer.view().pad : nullptr);
			pad_search_.frame();
			if (vr_camera_installed_)
				vr_camera_.frame(stereo_.mode ? &stereo_.producer.view() : nullptr);
			if (vr_labels_installed_)
				vr_labels_.frame(stereo_.mode != 0);
            bool names_enabled=!(vr_skip_&16);
            vr_names_.labelscale=vr_options_.labelscale; vr_names_.cursorscale=vr_options_.cursorscale;
#ifdef XI12_SCENE_DEBUG
            if(scenery_) {
                names_enabled=names_enabled && scenery_->inspection.name_pass!=0;
                if(scenery_->inspection.name_scale>0)vr_names_.labelscale=scenery_->inspection.name_scale;
                if(scenery_->inspection.cursor_scale>0)vr_names_.cursorscale=scenery_->inspection.cursor_scale;
            }
#endif
            vr_names_.frame(stereo_.mode != 0,names_enabled);
            if (vr_cursor_installed_) vr_cursor_.frame(stereo_.mode != 0);
			if (dump_)
			{
#ifdef XI12_SCENE_DEBUG
				// Which patched call sites still point at our hooks, and how many calls each brought this frame.
				if (scenery_ && scenery_->enabled) {
					const auto base = uintptr_t(GetModuleHandleW(L"FFXiMain.dll"));
					const auto &census = scenery_->inspection;
					auto report = [&](uintptr_t call, uintptr_t hook, const char *kind) {
						const auto target = call + 5 + uintptr_t(*reinterpret_cast<const int32_t *>(call + 1));
						size_t n = 0;
						for (const auto &i : census.original_instances) n += i.site == call + 5;
						fprintf(dump_, "%s call %lx -> %s, %zu calls in the census frame\n", kind, static_cast<unsigned long>(call - base),
							target == hook ? "our hook" : "not ours", n);
					};
					for (const auto call : scenery_->registry.scenery_layout.calls) report(call, uintptr_t(&scenery_instance), "scenery");
					if (scenery_->fixed_patched) report(scenery_->registry.layout.fixed.call, uintptr_t(&fixed_instance), "fixed-list");
					fprintf(dump_, "census frame %llu (dumped frame %llu): %zu hooked calls\n", static_cast<unsigned long long>(census.original_frame),
						static_cast<unsigned long long>(r_.frame - 1), census.original_instances.size());
				}
#endif
				fclose(dump_);
				dump_ = nullptr;
				log("native: draw dump done (%u draws)", dump_draws_);
			}
#ifdef XI12_SCENE_DEBUG
			if (dump_frames_left_ || (r_.frame % 30) == 0)
			{
				// dump.flag beside the DLL, holding a frame count (default 1, at most 8): that many consecutive frames of
				// per-draw state, one drawdump-<frame>.txt each (inspection build only). Consecutive frames let a draw be
				// matched to itself in the next frame.
				static const std::wstring dflag = dll_dir() + L"\\dump.flag";
				if (!dump_frames_left_ && GetFileAttributesW(dflag.c_str()) != INVALID_FILE_ATTRIBUTES)
				{
					unsigned n = 1;
					if (FILE *ff = _wfopen(dflag.c_str(), L"r")) { if (fscanf_s(ff, "%u", &n) != 1) n = 1; fclose(ff); }
					dump_frames_left_ = (std::min)((std::max)(n, 1u), 8u);
					DeleteFileW(dflag.c_str());
				}
				if (dump_frames_left_)
				{
					--dump_frames_left_;
					wchar_t name[64];
					swprintf(name, 64, L"\\drawdump-%llu.txt", static_cast<unsigned long long>(r_.frame));
					dump_ = _wfopen((dll_dir() + name).c_str(), L"w");
					dump_draws_ = 0;
                    if (scenery_ && cfg_int("native.scene_dump_pair",0)) scenery_->inspection.capture_pair=true;
				}
			}
			if ((r_.frame % 30) == 0 && scenery_)
			{
				// outside-keep.flag beside the DLL: pieces wholly outside a view stay on the game's own path (SceneRegistry).
				static const std::wstring kflag = dll_dir() + L"\\outside-keep.flag";
				const bool keep = GetFileAttributesW(kflag.c_str()) != INVALID_FILE_ATTRIBUTES;
				if (keep != scenery_->registry.keep_outside)
				{
					scenery_->registry.keep_outside = keep;
					log("native: inspection: pieces wholly outside a view %s", keep ? "left to the game (outside-keep.flag)" : "decided again");
				}
			}
			// probe-answers.flag beside the DLL (holding a frame count): record the game's occlusion answers for that
			// many frames into probe-answers.csv. Observation only; nothing rendered changes.
			if (r_.probe_answers_until && r_.frame >= r_.probe_answers_until) {
				const std::wstring path = dll_dir() + L"\\probe-answers.csv", temp = path + L".tmp";
				if (FILE *f = _wfopen(temp.c_str(), L"w")) {
					fprintf(f, "frame,consumer_rva,object,answer,use_depth,x0,y0,x1,y1,depth,name\n");
					for (const auto &a : r_.probe_answers)
						fprintf(f, "%llu,%X,%X,%u,%u,%.2f,%.2f,%.2f,%.2f,%.7f,%s\n", static_cast<unsigned long long>(a.frame), a.consumer, a.object,
							a.answer, a.use_depth, a.rect[0], a.rect[1], a.rect[2], a.rect[3], a.depth, a.name);
					fclose(f);
					MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING);
				}
				log("native: probe answers recorded (%zu tests)", r_.probe_answers.size());
				r_.probe_answers.clear(); r_.probe_answers_until = 0;
			}
			// placement-watch.flag beside the DLL ("start" or "stop"): which bytes of the game's placement records change,
			// and whether the change-driven snapshot would miss any it reads; written to placement-watch.json on stop.
			if ((r_.frame % 30) == 15 && scenery_) {
				static const std::wstring wflag = dll_dir() + L"\\placement-watch.flag";
				if (FILE *f = _wfopen(wflag.c_str(), L"r")) {
					char word[16]{};
					const bool read = fscanf(f, "%15s", word) == 1;
					fclose(f); DeleteFileW(wflag.c_str());
					if (read) scenery_->registry.watch_placements(!strcmp(word, "start"), dll_dir() + L"\\placement-watch.json");
				}
			}
			if ((r_.frame % 30) == 0 && !r_.probe_answers_until) {
				static const std::wstring pflag = dll_dir() + L"\\probe-answers.flag";
				if (FILE *f = _wfopen(pflag.c_str(), L"r")) {
					unsigned frames = 0;
					if (fscanf(f, "%u", &frames) != 1 || !frames) frames = 120;
					fclose(f); DeleteFileW(pflag.c_str());
					r_.probe_answers.clear(); r_.probe_answers_until = r_.frame + frames;
				}
			}
#endif
			if ((r_.frame % 3600) == 1)
				log_pipeline_stats();
			else if ((r_.frame % 30) == 0)
			{
				// stats.flag beside the DLL: log the counters now (tools write it between test steps)
				static const std::wstring flag = dll_dir() + L"\\stats.flag";
				if (GetFileAttributesW(flag.c_str()) != INVALID_FILE_ATTRIBUTES)
				{
					DeleteFileW(flag.c_str());
					log_pipeline_stats();
				}
#ifdef XI12_SCENE_DEBUG
				// readback-spin.txt beside the DLL (inspection build): microseconds to poll the fence on readbacks (0 = event only)
				static const std::wstring spin = dll_dir() + L"\\readback-spin.txt";
				if (FILE *f = _wfopen(spin.c_str(), L"r"))
				{
					int us = 0;
					if (fscanf(f, "%d", &us) == 1)
						r_.spin_us = us;
					fclose(f);
					DeleteFileW(spin.c_str());
					log("native: readback spin %d us", r_.spin_us);
					log_pipeline_stats();
				}
#endif
			}
			if (reflex_on_) nvidia_frame_start(r_.dev);   // (Reflex's wait, once a frame, before the next frame starts)
			game_time_.frame(frame_limit, r_.hwnd, frame_player, frame_entity, look_.cutscene_speed);   // the limit's wait, then the next frame's tick
#ifdef XI12_SCENE_DEBUG
			{   // timing-trace.flag beside the DLL: the next 240 frames' change of the camera's view, one log line each (smooth motion's check)
				static int trace_left = 0;
				static D3DMATRIX trace_view{};
				static const std::wstring tflag = dll_dir() + L"\\timing-trace.flag";
				if (!trace_left && (r_.frame % 30) == 0 && GetFileAttributesW(tflag.c_str()) != INVALID_FILE_ATTRIBUTES) {
					DeleteFileW(tflag.c_str());
					trace_left = 241;
				}
				if (trace_left) {
					float change = 0;
					for (int i = 0; i < 4; ++i) for (int j = 0; j < 4; ++j) change += fabsf(xf_[0].m[i][j] - trace_view.m[i][j]);
					if (trace_left-- < 241) log("native: timing trace frame %llu view change %.6f", static_cast<unsigned long long>(r_.frame), change);
					trace_view = xf_[0];
				}
			}
#endif
			if (r_.frame_times) {
				r_.frame_times->poll(r_.frame);
				r_.frame_times->start(r_.stats_readback_waits, r_.stats_readback_us);
			}
			return D3D_OK;
		}

		const D3DMATRIX &view_transform() const { return xf_[0]; }
		// A whole-image GPU copy: the body refraction pass and the same-frame inspection pair.
		void copy_image(Image &source, Image &dest)
		{
			r_.ensure_open();
			r_.transition(source.res, source.state, D3D12_RESOURCE_STATE_COPY_SOURCE);
			r_.transition(dest.res, dest.state, D3D12_RESOURCE_STATE_COPY_DEST);
			r_.list->CopyResource(dest.res, source.res);
			dest.last_gpu_write = r_.pending_value();
		}
#ifdef XI12_ACTOR_HANDOFF
		std::unique_ptr<ActorHandoff> cohort_template;   // the parked sun cohort's template (start_sun_cohort)
		void retire_actor_work()
		{
			if (active_actor_device == this)
			{
				remove_actor_client();
				active_actor_device = nullptr;
			}
			cohort_template.reset();
		}
		void invalidate_actor_pipeline() { bound_pso_ = nullptr; }

		bool actor_declaration(DWORD handle) const
		{
			auto it = shaders_.find(handle);
			return it != shaders_.end() && it->second->code.empty() && it->second->decl.stream_mask == 7;
		}

        void disable_owned_actor_color() { if(scenery_)scenery_->actor_color.init(*this,r_,0); }
        bool scene_actor_replace_body(uint32_t self,uint32_t actor,uint32_t body,uint32_t look) {
            if(!scenery_)return false;
            auto &s=*scenery_;bool main_displayed=s.enabled && s.rendered_frame==r_.frame;
#ifdef XI12_SCENE_DEBUG
            main_displayed=main_displayed && s.inspection.shows_owned_main();
#endif
            const bool shadow=shadows_.actor_active();
            const bool covered=s.actor_color.body_coverage(s.registry,actor,main_displayed,stereo_.mode!=0,shadow,shadow && shadows_.near_world_active());
            s.registry.actor_draw_seen(actor,covered);
            // The game's body draw would compute this actor's sky reflection matrix now; our copies use it in every view.
            s.registry.actor_sky_transform(actor);

            if(!covered)return false;
            const auto result=ActorHandoff::scene_body_pose(self,actor,body,look,s.actor_color.body_model(),s.actor_color.body_triangles());
            s.actor_color.body_result(result);
            if(result==1)s.registry.actor_native_pose(actor,self);
            // The game's body draw is skipped: turn the body's aura outline as that draw would have.
            if(result)ActorHandoff::scene_aura_step(actor);
            return result!=0;
        }
#ifdef XI12_SCENE_DEBUG
        // Row-10 cause (debug only): on a pair frame, the environment-pass state of one body, the game's draw and ours.
        uintptr_t env_scope_actor_=0; bool env_owned_audit_=false; unsigned env_audit_lines_=0; uint64_t env_audit_frame_=UINT64_MAX;
        bool env_audited(uintptr_t actor) const {
            if(!scenery_ || !actor || !scenery_->inspection.env_audit_entity || scenery_->pair_frame!=r_.frame) return false;
            const auto entity=*reinterpret_cast<const uintptr_t *>(actor+0x70);
            return entity && *reinterpret_cast<const uint32_t *>(entity+0x78)==scenery_->inspection.env_audit_entity;
        }
        void env_audit_log(const char *who,UINT count) {
            if(env_audit_frame_!=r_.frame){env_audit_frame_=r_.frame;env_audit_lines_=0;}
            if(env_audit_lines_++>=60) return;
            const auto &m=xf_[3];
            log("native: env audit %s sampler1 u=%u v=%u mag=%u min=%u mip=%u localviewer=%u normalize=%u",who,tss_[1][D3DTSS_ADDRESSU],tss_[1][D3DTSS_ADDRESSV],
                tss_[1][D3DTSS_MAGFILTER],tss_[1][D3DTSS_MINFILTER],tss_[1][D3DTSS_MIPFILTER],rs_[D3DRS_LOCALVIEWER],rs_[D3DRS_NORMALIZENORMALS]);
            if((tss_[1][D3DTSS_TEXCOORDINDEX]>>16)==3) {
                D3DMATRIX ours{}; float worst=-1;
                if(ActorHandoff::sky_transform(ours)) { worst=0; for(unsigned i=0;i<16;++i) worst=(std::max)(worst,std::fabs((&ours._11)[i]-(&m._11)[i])); }
                log("native: env audit %s sky matrix now-from-inputs max_diff=%g",who,worst);
            }
            log("native: env audit %s blend=%u src=%u dst=%u zen=%u zw=%u cull=%u op0=%u args0=%u,%u tex0=%p tci0=%08x fog=%u",who,rs_[D3DRS_ALPHABLENDENABLE],rs_[D3DRS_SRCBLEND],rs_[D3DRS_DESTBLEND],rs_[D3DRS_ZENABLE],rs_[D3DRS_ZWRITEENABLE],rs_[D3DRS_CULLMODE],tss_[0][D3DTSS_COLOROP],tss_[0][D3DTSS_COLORARG1],tss_[0][D3DTSS_COLORARG2],static_cast<void *>(tex_[0]),tss_[0][D3DTSS_TEXCOORDINDEX],rs_[D3DRS_FOGENABLE]);
            log("native: env audit %s frame=%llu count=%u tex1=%p tci1=%08x ttff1=%u op1=%u/%u args1=%u,%u/%u,%u op0a=%u args0a=%u,%u tfactor=%08x ambient=%08x lighting=%u specular=%u spec_src=%u mat_spec=(%.4f,%.4f,%.4f) power=%.4f emissive=%.4f m3=[%.5f %.5f %.5f | %.5f %.5f %.5f | %.5f %.5f %.5f | %.5f %.5f %.5f]",
                who,r_.frame,count,static_cast<void *>(tex_[1]),tss_[1][D3DTSS_TEXCOORDINDEX],tss_[1][D3DTSS_TEXTURETRANSFORMFLAGS],tss_[1][D3DTSS_COLOROP],tss_[1][D3DTSS_ALPHAOP],
                tss_[1][D3DTSS_COLORARG1],tss_[1][D3DTSS_COLORARG2],tss_[1][D3DTSS_ALPHAARG1],tss_[1][D3DTSS_ALPHAARG2],tss_[0][D3DTSS_ALPHAOP],tss_[0][D3DTSS_ALPHAARG1],tss_[0][D3DTSS_ALPHAARG2],
                rs_[D3DRS_TEXTUREFACTOR],rs_[D3DRS_AMBIENT],rs_[D3DRS_LIGHTING],rs_[D3DRS_SPECULARENABLE],rs_[D3DRS_SPECULARMATERIALSOURCE],
                material_.Specular.r,material_.Specular.g,material_.Specular.b,material_.Power,material_.Emissive.r,
                m._11,m._12,m._13,m._21,m._22,m._23,m._31,m._32,m._33,m._41,m._42,m._43);
        }
        void env_audit_native(UINT count) {
            if(!env_scope_actor_ || !env_audited(env_scope_actor_)) return;
            env_audit_pass("game",count);
            if(tex_[1] && (tss_[1][D3DTSS_TEXCOORDINDEX]&0xffff0000u)) env_audit_log("game",count);
        }
        // Every pass of the audited body, one short line each (its own budget): which draws carry a reflection.
        unsigned env_pass_lines_=0; uint64_t env_pass_frame_=UINT64_MAX;
        void env_audit_pass(const char *who,UINT count) {
            if(env_pass_frame_!=r_.frame){env_pass_frame_=r_.frame;env_pass_lines_=0;}
            if(env_pass_lines_++>=240) return;
            log("native: env pass %s frame=%llu count=%u tex0=%p tci1=%08x tfactor=%08x zen=%u light=%u",who,r_.frame,count,static_cast<void *>(tex_[0]),
                tex_[1]?tss_[1][D3DTSS_TEXCOORDINDEX]:0u,rs_[D3DRS_TEXTUREFACTOR],rs_[D3DRS_ZENABLE],rs_[D3DRS_LIGHTING]);
        }
#endif
        void scene_actor_body_scope(uintptr_t actor,const float *position,const float *direction,uint32_t body,uint32_t look,uint32_t color) {
            body_scope_actor_=actor;   // the game's draws of this body, until the scope ends (actor 0), take their sun share
            if(!scenery_) return;
            auto &s=*scenery_;
#ifdef XI12_SCENE_DEBUG
            env_scope_actor_=actor; env_owned_audit_=env_audited(actor);
#endif
#ifdef XI12_SCENE_DEBUG
            if(actor && s.pair_frame==r_.frame)
                log("native: material pair deadline frame=%llu actor=%08x incoming_color=%08x owned_alpha=%u raw_color=%08x near=%.9g bits=%u",r_.frame,unsigned(actor),color,unsigned(owned_actor_alpha(actor)),*reinterpret_cast<const uint32_t *>(actor+0x660),*reinterpret_cast<const float *>(actor+0x664),*reinterpret_cast<const uint32_t *>(actor+0x734));
#endif
            if(actor) s.registry.actor_draw_probe(actor);
            // This frame's head-look inputs and the place the game's draw puts the body, before our main-view draw
            // below and before the game's pose.
            if(actor && !ActorHandoff::scene_shared_draw_pose(s.registry,uint32_t(actor),body,look,position,direction))
                ActorHandoff::scene_look_step(s.registry,uint32_t(actor),position,direction);

            const bool here=actor && s.enabled && s.rendered_frame==r_.frame && rt_==s.reference.Get() && ds_;
            bool main_displayed=here;
#ifdef XI12_SCENE_DEBUG
            main_displayed=main_displayed && s.inspection.shows_owned_main();
#endif
            // Our copy enters the main view at the game's own draw of this body: the same characters, the same order,
            // straight into the game's picture as our scenery is.
            motion_recording_=main_displayed && motion_records();   // a body that moved is recorded at its draw
            // VR (look_eyes.inl): our body's draw into the game's own picture records its movement too; each eye's motion
            // pass replays it with that eye's camera (its positions are the world's).
            if(main_displayed && !motion_recording_ && look_in_eyes() && eyes_frame_==r_.frame && motion_on() && motion_now_.frame==r_.frame)
                motion_recording_=true;
            sun_body_main_=main_displayed;   // into the world picture, its sun share beside it
            bool drawn=main_displayed && s.actor_color.render_main(s.registry,actor,*rt_->img,*ds_->img,s.main_view,s.main_projection,look_main_shift());
            sun_body_main_=false;
            motion_recording_=false;
#ifdef XI12_SCENE_DEBUG
            // The game's picture shows its own body (m1-original): on a pair frame ours goes into the pair image.
            if(here && !main_displayed && s.pair_frame==r_.frame && !s.pair_holds_original)
                drawn=s.actor_color.render_main(s.registry,actor,s.comparison,s.comparison_depth,s.main_view,s.main_projection);
            env_owned_audit_=false;
#endif
            if(drawn) invalidate_owned_state();
            s.original_actor_covered=actor && s.rendered_frame==r_.frame && s.actor_color.covers_main(s.registry,actor);
            s.original_actor_in_picture=s.original_actor_covered && main_displayed;
            s.original_actor_eyes=actor?s.actor_color.covered_eyes(s.registry,actor):0;
#ifdef XI12_SCENE_DEBUG
            static const bool trace_eye_depth=cfg_int("native.vr_visibility_trace",0)!=0;
            if(trace_eye_depth && here && r_.frame<=12000)
                log("native: eye native body visit frame=%llu actor=%08x owned_main=%u owned_eyes=%u native_key=%.9g",
                    r_.frame,unsigned(actor),unsigned(drawn),s.original_actor_eyes,
                    *reinterpret_cast<const float *>(actor+0x8c));
#endif
        }
#include "actor_material_effects.inl"
		bool draw_actor(const scene::Material &material, const std::vector<ActorPartDraw> &parts, ActorLightTint tint, uint32_t game_device, bool write_depth, const ActorEnvironment *environment_transform, const ActorView *view = nullptr, const ActorMaterialEffects *effects = nullptr)
		{
            if (view) {
#ifdef XI12_SCENE_DEBUG
                if(effects && scenery_ && scenery_->pair_frame==r_.frame)
                    log("native: material pair draw frame=%llu view=%u shine=%p refract=%u factor=%08x level=%.9g",r_.frame,view->target.view_id,effects->shine,unsigned(effects->refract),effects->refraction_factor,effects->level);
#endif
                ActorMaterialEffects current=effects?*effects:ActorMaterialEffects{};
                if(effects && !capture_actor_refraction(*view,current))return false;
                const auto old_view=xf_[0],old_projection=xf_[1]; const auto old_vp=vp_;
                const auto *old_target=independent_view_target_;
                const auto old_shadow_view=view_to_shadow_,old_shadow_clip=clip_to_shadow_;
                const bool old_shadow_active=sun_moon_view_active_;
                const bool old_sun_view=sun_body_view_; const int64_t old_sun_mask=sun_body_mask_;
                const float old_own_light=body_own_light_; body_own_light_=view->glows ? look_used_.glow_light : 0.f;
                independent_view_target_=&view->target;
                memcpy(&xf_[0],&view->view,64);memcpy(&xf_[1],&view->projection,64);
                vp_={0,0,view->target.width,view->target.height,0,1};
                sun_moon_view_active_=shadows_.receiver_transform(xf_[0],xf_[1],view_to_shadow_,clip_to_shadow_,sun_clip_xyw_);
                // our body in the main view (or its fading copy): its passes take the share of its sun copies.
                sun_body_view_=(sun_body_main_ && view->target.view_id==0) || eyes_body_view(view->target);   // (VR: look_eyes.inl)
                sun_body_mask_=sun_body_view_?int64_t(sun_body_material_copies(material,view->lamp_lights,
                    [&](scene::Light &light){tint(game_device,&light);})):-1;
                // VR: an eye's body reads the light meters from that eye's view (the frame's constants are the game camera's).
                float old_meters_view[16]; memcpy(old_meters_view,&bounce_ff_.view_to_world,64);
                const bool eye_meters=sun_body_view_ && view->target.view_id && bounce_ff_frame_==r_.frame;
                if(eye_meters) {
                    DirectX::XMFLOAT4X4 back;
                    DirectX::XMStoreFloat4x4(&back,DirectX::XMMatrixInverse(nullptr,DirectX::XMLoadFloat4x4(&view->view)));
                    memcpy(&bounce_ff_.view_to_world,&back,64); bounce_ff_addr_=0;
                }
                invalidate_owned_state();
                const bool result=draw_actor(material,parts,tint,game_device,write_depth,environment_transform,nullptr,effects?&current:nullptr);
                if(eye_meters) { memcpy(&bounce_ff_.view_to_world,old_meters_view,64); bounce_ff_addr_=0; }
                independent_view_target_=old_target;xf_[0]=old_view;xf_[1]=old_projection;vp_=old_vp;
                view_to_shadow_=old_shadow_view;clip_to_shadow_=old_shadow_clip;sun_moon_view_active_=old_shadow_active;
                sun_body_view_=old_sun_view; sun_body_mask_=old_sun_mask; body_own_light_=old_own_light;
                invalidate_owned_state(); return result;
            }
			if (!rt_ || !ds_ || recording_)
				return false;
			flush_ui();
#ifdef XI12_SCENE_DEBUG
			// Draw dumps label these draws as ours; otherwise they would carry the previous game draw's callers.
			if (dump_) note_draw_callers(_AddressOfReturnAddress());
			dump_source_ = "actor";
#endif

			// The actor owns these draw inputs only for its admitted visit.
			// The next game draw sees the same logical device state as before.
			DWORD render[std::size(rs_)];
			DWORD stages[3][32];
			memcpy(render, rs_, sizeof render);
			memcpy(stages, tss_, sizeof stages);
			const auto old_material = material_;
			const auto old_world = xf_[10];
			const auto old_vs = vs_, old_ps = ps_;
			const auto old_texture = tex_[0];
			const auto old_environment = tex_[1];
			const auto old_environment_transform = xf_[3];
			const auto old_uv = streams_[2];
			const auto old_index = ib_;
			lights_.swap(actor_lights_);
			lights_.resize(material.light_count);

			for (unsigned i = 0; i < scene::RenderCount; ++i)
				rs_[scene::render_states[i]] = material.state[i];
			rs_[D3DRS_ALPHABLENDENABLE] = TRUE; // observed ONE/ZERO path
			if (!write_depth)
				rs_[D3DRS_ZWRITEENABLE] = FALSE; // local depth-contribution control
			rs_[D3DRS_FILLMODE] = game_fill_;
			rs_[D3DRS_STENCILENABLE] = FALSE;
			rs_[D3DRS_DIFFUSEMATERIALSOURCE] = D3DMCS_COLOR1;
			rs_[D3DRS_SPECULARMATERIALSOURCE] = D3DMCS_COLOR2;
			rs_[D3DRS_AMBIENTMATERIALSOURCE] = D3DMCS_COLOR1;
			rs_[D3DRS_EMISSIVEMATERIALSOURCE] = D3DMCS_MATERIAL;
			for (unsigned stage = 0; stage < 2; ++stage)
				for (unsigned i = 0; i < scene::StageCount; ++i)
					tss_[stage][scene::stage_states[i]] = material.stages[stage].state[i];
			tss_[1][D3DTSS_COLOROP] = D3DTOP_MODULATE2X;
			tss_[1][D3DTSS_ALPHAOP] = D3DTOP_MODULATE4X;
			tss_[1][D3DTSS_COLORARG1] = tss_[1][D3DTSS_ALPHAARG1] = D3DTA_CURRENT;
			tss_[1][D3DTSS_COLORARG2] = tss_[1][D3DTSS_ALPHAARG2] = D3DTA_TFACTOR;
			tss_[0][D3DTSS_RESULTARG] = tss_[1][D3DTSS_RESULTARG] = D3DTA_CURRENT;
			tss_[2][D3DTSS_COLOROP] = D3DTOP_DISABLE;
			memcpy(&material_, material.surface, sizeof material_);
			identity(xf_[10]); // the gameplay palette already contains the body transform
			ps_ = 0;
			constexpr uint32_t touched = DIRTY_FFVS | DIRTY_VSCOMMON | DIRTY_PSCOMMON |
				DIRTY_SAMPLERS | DIRTY_TEX | DIRTY_STREAMS | DIRTY_INDICES;
			dirty_ |= touched;
			bound_pso_ = nullptr; // the skin dispatch bound a compute PSO

			bool success = true;
			IDirect3DBaseTexture8 *environment = nullptr;
			DWORD environment_coords = 0;
			DWORD ordinary_stage[32];
			memcpy(ordinary_stage, tss_[1], sizeof ordinary_stage);
			const auto ordinary_alpha_arg = tss_[0][D3DTSS_ALPHAARG2];
			float light_gain = -1.f;
			for (const auto &part : parts)
			{
				vs_ = part.declaration;
				streams_[2] = {part.uv, 8};
				ib_ = part.indices;
				for (size_t pass_index=0;pass_index<part.passes.size();++pass_index)
				{
					const auto &pass=part.passes[pass_index];
					if (light_gain != pass.light_gain)
					{
						light_gain = pass.light_gain;
						for (unsigned i = 0; i < material.light_count; ++i)
						{
							auto light = material.lights[i];
							for (unsigned channel = 0; channel < 3; ++channel)
								light.diffuse[channel] *= light_gain;
							if (light.diffuse[0] || light.diffuse[1] || light.diffuse[2])
								tint(game_device, &light);
							auto &slot = lights_[i];
							slot.defined = slot.enabled = true;
							static_assert(sizeof(slot.light) == sizeof(light));
							memcpy(&slot.light, &light, sizeof light);
						}
						dirty_ |= DIRTY_FFVS;
					}
					if (body_gain_ != pass.ambient_gain)
					{
						body_gain_ = pass.ambient_gain;
						dirty_ |= DIRTY_FFVS;
					}
					if (environment != pass.environment || (environment && environment_coords != pass.environment_coords))
					{
						environment = pass.environment;
						environment_coords = pass.environment_coords;
						if (environment)
						{
							tex_[1] = environment;
							// The actor's own map from the camera-space normal, or the sky from the reflection vector.
							xf_[3] = environment_coords == D3DTSS_TCI_CAMERASPACEREFLECTIONVECTOR ?
								environment_transform->reflection : environment_transform->normal;
							// Gear shine as the PS2 drew it (look_settings.hpp's gear_shine): the reflection picture read from
							// its middle, a half plus half the camera-space normal (y turned: the picture's rows run down). The
							// game's own matrix takes the normal straight, which reads the picture's corner.
							if (look_used_.gear_shine && environment_coords == D3DTSS_TCI_CAMERASPACENORMAL)
							{
								D3DMATRIX middle{};
								middle._11 = .5f, middle._22 = -.5f, middle._41 = middle._42 = .5f, middle._44 = 1.f;
								xf_[3] = middle;
							}
							tss_[0][D3DTSS_ALPHAARG2] = D3DTA_TFACTOR;
							tss_[1][D3DTSS_COLOROP] = D3DTOP_MODULATEALPHA_ADDCOLOR;
							tss_[1][D3DTSS_ALPHAOP] = D3DTOP_ADD;
							tss_[1][D3DTSS_COLORARG2] = tss_[1][D3DTSS_ALPHAARG2] = D3DTA_TEXTURE;
							tss_[1][D3DTSS_TEXCOORDINDEX] = environment_coords | 1;
							tss_[1][D3DTSS_TEXTURETRANSFORMFLAGS] = D3DTTFF_COUNT3;
						}
						else
						{
							tex_[1] = old_environment;
							xf_[3] = old_environment_transform;
							tss_[0][D3DTSS_ALPHAARG2] = ordinary_alpha_arg;
							memcpy(tss_[1], ordinary_stage, sizeof tss_[1]);
						}
						rs_[D3DRS_ALPHABLENDENABLE] = !environment;
						dirty_ |= DIRTY_FFVS | DIRTY_TEX;
					}
					if (material_.Emissive.r != pass.emissive)
					{
						material_.Emissive.r = material_.Emissive.g = material_.Emissive.b = pass.emissive;
						dirty_ |= DIRTY_FFVS;
					}
					tex_[0] = pass.texture;
					SetRenderState(D3DRS_AMBIENT, pass.ambient);
					// (gear shine as the PS2 drew it: at full strength, where the PC adds half)
					SetRenderState(D3DRS_TEXTUREFACTOR, look_used_.gear_shine && pass.environment && pass.environment_coords == D3DTSS_TCI_CAMERASPACENORMAL
						? (pass.factor & 0xFFFFFF) | ((std::min)(255ul, 2 * (pass.factor >> 24)) << 24) : pass.factor);
#ifdef XI12_SCENE_DEBUG
					if(env_audited(scene_draw_actor_debug)) {
						env_audit_pass("ours",pass.type==D3DPT_TRIANGLESTRIP?pass.count-2:pass.count/3);
						if(environment) env_audit_log("ours-env",pass.count);
					}
#endif
					if (!prepare(pass.type, 0, part.streams[pass.mirror]))
					{
						success = false;
						break;
					}
					draw_indexed(pass.count, pass.first, 0);
					if(effects && (pass_index+1==part.passes.size() || !part.passes[pass_index+1].mirror)) {
                        const bool mirrored=pass.mirror && pass_index && !part.passes[pass_index-1].mirror &&
                            pass.first==part.passes[pass_index-1].first && pass.count==part.passes[pass_index-1].count;
                        if(!draw_actor_material_effects(part,&part.passes[pass_index-(mirrored?1:0)],mirrored?2:1,*effects)) {success=false;break;}
                    }
				}
				if (!success)
					break;
			}
			body_gain_ = 1;
			memcpy(rs_, render, sizeof render);
			memcpy(tss_, stages, sizeof stages);
			material_ = old_material;
			xf_[10] = old_world;
			vs_ = old_vs;
			ps_ = old_ps;
			tex_[0] = old_texture;
			tex_[1] = old_environment;
			xf_[3] = old_environment_transform;
			streams_[2] = old_uv;
			ib_ = old_index;
			lights_.swap(actor_lights_);
			dirty_ |= touched;
#ifdef XI12_SCENE_DEBUG
			dump_source_ = nullptr;
#endif
			return success;
		}

		// A partly transparent body, or one with an aura, drawn as the game draws one (CXiSkeletonActor_DrawModel with
		// a colour alpha below 0x80 or an aura; FUN_1001d250 / FUN_1001d3c0 in the local client): the body opaque into a
		// colour target cleared to zero that shares the view's depth buffer, then one screen quad over the view with the
		// target as texture and diffuse alpha = the body's alpha byte (RGB 0x80): colour and alpha MODULATE2X of diffuse
		// and texture, point sampling (the game sets it for this quad), alpha test GREATER 0, SRCALPHA / INVSRCALPHA, no
		// depth test or write.
		// An aura's outline comes between the two (0x10038A90 and 0x10038E20): the body's picture shrunk into a 256 x 256
		// target, then that small picture stretched over the view once per entry of the aura's definition but the last,
		// shifted by the entry's radius times the radius scale in pixels at (360 * i / count + turn) degrees and modulated
		// by its colour (colour x2, alpha x4, blended), and for the last entry unshifted and unblended (alpha test GREATER
		// 0x60): a ring of copies around the body and a solid backing behind it. Ours is scaled to the screen, the copies
		// crisp (body_glow.hpp, glow_pass.cpp).
		bool draw_actor_faded(const scene::Material &material, const std::vector<ActorPartDraw> &parts, ActorLightTint tint,
			uint32_t game_device, const ActorView &view, uint8_t alpha, const ActorEnvironment *environment_transform, const ActorAura *aura, const ActorMaterialEffects *effects=nullptr)
		{
			ActorMaterialEffects current=effects?*effects:ActorMaterialEffects{};
#ifdef XI12_SCENE_DEBUG
            if(effects && scenery_ && scenery_->pair_frame==r_.frame)
                log("native: material pair fade frame=%llu view=%u alpha=%u",r_.frame,view.target.view_id,unsigned(alpha));
#endif
			if(effects && !capture_actor_refraction(view,current))return false;
			const auto &target = view.target;
			auto &fade = fade_targets_[uint64_t(target.width) << 32 | target.height];
			if (!fade && FAILED(CreateTexture(target.width, target.height, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &fade)))
				return false;
			auto &image = static_cast<Texture8 *>(fade.Get())->img;
			if (!image.res) return false;
			Image *shrunk = nullptr, *whole = nullptr;
			if (aura) {
				uint32_t w, h;
				copy_size(target.width, target.height, w, h);
				auto &small_picture = glow_targets_[uint64_t(w) << 32 | h];
				auto &filled = glow_targets_[1ull << 63 | uint64_t(target.width) << 32 | target.height];   // (the body's, its holes filled)
				if ((!small_picture && FAILED(CreateTexture(w, h, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &small_picture))) ||
					(!filled && FAILED(CreateTexture(target.width, target.height, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &filled))))
					return false;
				shrunk = &static_cast<Texture8 *>(small_picture.Get())->img;
				whole = &static_cast<Texture8 *>(filled.Get())->img;
				if (!shrunk->res || shrunk->srv == UINT(-1) || !whole->res || whole->srv == UINT(-1) || image.srv == UINT(-1) ||
					!glow_pass_.ready(r_, target.color)) return false;
			}
			flush_ui();
			r_.ensure_open();
			r_.transition(image.res, image.state, D3D12_RESOURCE_STATE_RENDER_TARGET);
			SceneryTarget offscreen = target;
			offscreen.rtv = image.rtv_handle(this, 0);
			offscreen.color = image.res->GetDesc().Format;
			const float clear[4]{0, 0, 0, 0};
			r_.list->ClearRenderTargetView(offscreen.rtv, clear, 0, nullptr);
			const ActorView body{offscreen, view.view, view.projection, view.lamp_lights, view.glows};
			// the body's sun share goes over the share below as the quad below lays its colour over the picture (by
			// the quad's alpha: twice the alpha byte times the body's own alpha), and its depth is the body's, as the depth
			// buffer now holds it, so the helper traces the blend from the body's point. An aura's body is laid over the
			// picture whole whatever its alpha (the game's solid backing, draw_body_glow), so its share replaces what is
			// below, an opaque pass: by its alpha it went dark close to the camera, where the game fades a body out.
			const float old_fade = sun_body_fade_;
			sun_body_fade_ = aura ? 1.f : (std::min)(1.f, 2.f * float(alpha) / 255.f);
			const bool body_drawn = draw_actor(material, parts, tint, game_device, true, environment_transform, &body,effects?&current:nullptr);
			sun_body_fade_ = old_fade;
			if (!body_drawn)
				return false;
			if (aura) {
				draw_body_glow(view, image, *whole, *shrunk, *aura, alpha);
				return true;
			}

			DWORD render[std::size(rs_)];
			DWORD stages[3][32];
			memcpy(render, rs_, sizeof render);
			memcpy(stages, tss_, sizeof stages);
			const auto old_vs = vs_, old_ps = ps_;
			IDirect3DBaseTexture8 *old_textures[std::size(tex_)];
			memcpy(old_textures, tex_, sizeof old_textures);
			const auto old_vp = vp_;
			const auto *old_target = independent_view_target_;
			rs_[D3DRS_ZENABLE] = FALSE; rs_[D3DRS_ZWRITEENABLE] = FALSE;
			rs_[D3DRS_ALPHATESTENABLE] = TRUE; rs_[D3DRS_BLENDOP] = D3DBLENDOP_ADD;
			rs_[D3DRS_SRCBLEND] = D3DBLEND_SRCALPHA; rs_[D3DRS_DESTBLEND] = D3DBLEND_INVSRCALPHA;
			rs_[D3DRS_CULLMODE] = D3DCULL_NONE; rs_[D3DRS_FILLMODE] = D3DFILL_SOLID; rs_[D3DRS_STENCILENABLE] = FALSE;
			rs_[D3DRS_LIGHTING] = FALSE; rs_[D3DRS_FOGENABLE] = FALSE; rs_[D3DRS_COLORWRITEENABLE] = 15;
			rs_[D3DRS_SHADEMODE] = D3DSHADE_GOURAUD;
			auto &stage = tss_[0];
			stage[D3DTSS_COLORARG1] = stage[D3DTSS_ALPHAARG1] = D3DTA_DIFFUSE;
			stage[D3DTSS_COLORARG2] = stage[D3DTSS_ALPHAARG2] = D3DTA_TEXTURE;
			stage[D3DTSS_TEXCOORDINDEX] = 0; stage[D3DTSS_TEXTURETRANSFORMFLAGS] = D3DTTFF_DISABLE;
			stage[D3DTSS_RESULTARG] = D3DTA_CURRENT;
			stage[D3DTSS_ADDRESSU] = stage[D3DTSS_ADDRESSV] = D3DTADDRESS_CLAMP; stage[D3DTSS_MIPFILTER] = D3DTEXF_NONE;
			tss_[1][D3DTSS_COLOROP] = tss_[1][D3DTSS_ALPHAOP] = D3DTOP_DISABLE;
			for (auto &t : tex_) t = nullptr;
			vs_ = D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1; ps_ = 0;
			const auto quad = [&](const SceneryTarget &to, IDirect3DBaseTexture8 *texture, float x, float y, float w, float h, DWORD diffuse) {
				tex_[0] = texture;
				independent_view_target_ = &to;
				vp_ = {0, 0, to.width, to.height, 0, 1};
				dirty_ = DIRTY_ALL; bound_pso_ = nullptr;
				float v[4][7]{{x, y, 0, 1, 0, 0, 0}, {x + w, y, 0, 1, 0, 1, 0}, {x, y + h, 0, 1, 0, 0, 1}, {x + w, y + h, 0, 1, 0, 1, 1}};
				for (auto &e : v) memcpy(&e[4], &diffuse, 4);
				return SUCCEEDED(draw_up(D3DPT_TRIANGLESTRIP, 2, v, sizeof v[0]));
			};
			rs_[D3DRS_ALPHAFUNC] = D3DCMP_GREATER; rs_[D3DRS_ALPHAREF] = 0; rs_[D3DRS_ALPHABLENDENABLE] = TRUE;
			stage[D3DTSS_COLOROP] = stage[D3DTSS_ALPHAOP] = D3DTOP_MODULATE2X;
			stage[D3DTSS_MAGFILTER] = stage[D3DTSS_MINFILTER] = D3DTEXF_POINT;
			const bool drawn = quad(target, fade.Get(), 0, 0, float(target.width), float(target.height), DWORD(alpha) << 24 | 0x808080u);
			memcpy(rs_, render, sizeof render);
			memcpy(tss_, stages, sizeof stages);
			vs_ = old_vs; ps_ = old_ps; memcpy(tex_, old_textures, sizeof old_textures); vp_ = old_vp;
			independent_view_target_ = old_target;
			invalidate_owned_state();
			return drawn;
		}
		// A glowing body's picture laid over the view with its glow behind it (body_glow.hpp): `body` the picture it was drawn
		// into, `whole` that with its thin holes filled (the copies'), `shrunk` that made smaller (the solid backing's).
		void draw_body_glow(const ActorView &view, Image &body, Image &whole, Image &shrunk, const ActorAura &aura, uint8_t alpha)
		{
			constexpr auto read = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
			const auto &target = view.target;
			const unsigned entries = *reinterpret_cast<const uint8_t *>(aura.definition + 0x31);
			const float lens = scenery_ && scenery_->main_projection._22 > 0 ? scenery_->main_projection._22 : view.projection._22;   // the game's own camera's
			GlowCopy copies[kGlowCopies]{};
			unsigned count = 0;
			for (unsigned i = 0; i + 1 < entries && count < kGlowCopies; ++i) {
				double angle = double(int(360 * i) / int(entries) + aura.angle) * aura.degree;
				if (angle > 3.1415f) angle -= 6.283f;
				if (angle < -3.1415f) angle += 6.283f;
				auto &c = copies[count++];
				glow_shift(double(*reinterpret_cast<const float *>(aura.definition + 0x3c + 8 * i)) * aura.radius_scale, angle,
					view.projection._11, view.projection._22, lens, c.shift);
				const auto colour = *reinterpret_cast<const uint32_t *>(aura.definition + 0x40 + 8 * i);   // red first
				for (unsigned n = 0; n < 4; ++n) c.colour[n] = float(colour >> 8 * n & 0xff) / 255.f;
			}
			// The copies cover the sun share of what is behind them too, while the sun's pictures are open for this view. Not
			// while path tracing runs (the last hand-off was traced): there the ring is one of the effects laid over the traced
			// light by what it changed in the picture kept from before them (look_glow_before, look_before_target), the
			// ground's whole light behind it included, and the share taken here too took the sun off twice: rings dark over
			// sunlit ground, near black where the ring was in that picture.
			look_glow_before(target);
			D3D12_CPU_DESCRIPTOR_HANDLE before_rtv;
			const bool traced_ring = look_before_target(target, before_rtv);
			const bool traced_lays = traced_ring && traced_frame_ + 1 == r_.frame;
			D3D12_CPU_DESCRIPTOR_HANDLE share[2]{};
			const LookSunTargets &into = sun_targets_for(target);
			const bool shared = !traced_lays && (target.view_id == 0 ? sun_body_main_ : eyes_body_view(target)) && into.drawable(r_.frame) &&
				into.width() == target.width && into.height() == target.height;
			if (shared) into.views(share, sun_slice_for(target));
			// The view's depth, where it can be read: the glow stays behind what is nearer than the body, and the holes what is
			// nearer leaves in the body's picture are filled.
			ID3D12Resource *depth = nullptr;
			DXGI_FORMAT depth_format = DXGI_FORMAT_UNKNOWN, family;
			D3D12_RESOURCE_STATES eye_state = D3D12_RESOURCE_STATE_DEPTH_WRITE, *state = &eye_state;
			unsigned slice = 0;
			if (target.view_id == 0 && ds_ && ds_->img->res && ds_->img->srv != UINT(-1) && ds_->img->dsv_handle(this).ptr == target.dsv.ptr) {
				depth = ds_->img->res; state = &ds_->img->state; depth_format = format_info(ds_->img->format).srv;
			} else if ((target.view_id == 1 || target.view_id == 2) && stereo_.depth() && eye_depth_formats(stereo_.depth_format(), family, depth_format)) {
				depth = stereo_.depth(); slice = target.view_id - 1;
			}
			r_.ensure_open();
			r_.transition(body.res, body.state, read);
			if (depth) r_.transition(depth, *state, read);
			r_.transition(whole.res, whole.state, D3D12_RESOURCE_STATE_RENDER_TARGET);
			glow_pass_.fill(whole.rtv_handle(this, 0), target.width, target.height, r_.srv_cpu.at(body.srv), depth, depth_format, slice, view.projection);
			r_.transition(whole.res, whole.state, read);
			r_.transition(shrunk.res, shrunk.state, D3D12_RESOURCE_STATE_RENDER_TARGET);
			glow_pass_.shrink(shrunk.rtv_handle(this, 0), shrunk.width, shrunk.height, r_.srv_cpu.at(whole.srv), target.width, target.height);
			r_.transition(shrunk.res, shrunk.state, read);
			glow_pass_.draw(target.rtv, shared ? share : nullptr, target.color, target.width, target.height, r_.srv_cpu.at(body.srv),
				r_.srv_cpu.at(whole.srv), r_.srv_cpu.at(shrunk.srv), shrunk.width, shrunk.height, depth, depth_format, slice, view.projection,
				copies, count, alpha);
			// Path tracing: the body, not its ring, into the picture kept from before the game's effects (look_before_target).
			if (traced_ring) {
				D3D12_RESOURCE_STATES before = D3D12_RESOURCE_STATE_COMMON;
				ID3D12Resource *kept = look_before_resource(target);   // (flat's, or this eye's)
				r_.transition(kept, before, D3D12_RESOURCE_STATE_RENDER_TARGET);
				glow_pass_.solid(before_rtv, target.color, target.width, target.height, r_.srv_cpu.at(body.srv));
				r_.transition(kept, before, D3D12_RESOURCE_STATE_COMMON);
			}
			if (depth) r_.transition(depth, *state, D3D12_RESOURCE_STATE_DEPTH_WRITE);
			invalidate_owned_state();
		}
#endif

#ifdef XI12_ACTOR_HANDOFF
		void prepare_loaded_sun(uintptr_t local, ActorHandoff::SunSkin player_skin, ActorHandoff::SunSkin npc_skin, bool depth_only)
		{
			const auto &p = environment_.players();
			const auto hide = environment_.server_hide();
			const auto *entries = reinterpret_cast<const uint32_t *>(p.entries);
			const auto first = sun_npc_enabled_ ? 0u : 0x400u;
			const auto end = sun_remote_enabled_ ? 0x700u : 0x400u;
			for (unsigned i = first; i < end; ++i)
			{
				const auto entity = entries[i];
				if (!entity)
					continue;
				if (!(scene::appearance_word(entity + p.entity_flags) & p.valid_bit)) {
					continue;
				}
				const auto actor = scene::appearance_word(entity + p.actor);
				if (!actor || actor == local || (scene::appearance_read<uint8_t>(actor + hide.offset) & hide.bit)) {
					continue;
				}
                if(scenery_ && scenery_->actor_color.covers_shadow(actor)) continue;
				const bool npc = i < 0x400;
				if (npc && !ActorHandoff::npc_shadow_candidate(actor)) {
					continue;
				}
				auto &remote = sun_remote_shadows_[actor];
				if (!remote.handoff)
				{
					remote.handoff = cohort_template->cohort_member(npc, npc && sun_initial_pose_);
					remote.npc = npc;
				}
				remote.seen = r_.frame;
				remote.handoff->move(actor, depth_only);
				const auto before = sun_actor_draws_.size();
				auto skin = npc ? npc_skin : player_skin;
				const bool cast = remote.handoff->prepare_sun_caster(actor, sun_actor_draws_, skin, sun_share_pose_ && !npc);
				if (cast)
				{
					remote.prepared = r_.frame;
					++(npc ? sun_npc_visits_ : sun_remote_visits_);
					(npc ? sun_npc_draws_ : sun_remote_draws_) += sun_actor_draws_.size() - before;
				}
			}
			for (auto it = sun_remote_shadows_.begin(); it != sun_remote_shadows_.end();)
				if (it->second.seen != r_.frame)
					it = sun_remote_shadows_.erase(it);
				else
					++it;
		}

		void retire_remote_sun(uint32_t actor)
		{
			if (actor)
				sun_remote_shadows_.erase(actor);
			else
				sun_remote_shadows_.clear();
		}
#endif

        bool invisible_eye_body_enabled() const {
            bool enabled=invisible_eye_body_;
#ifdef XI12_SCENE_DEBUG
            if(scenery_ && scenery_->inspection.invisible_body>=0) enabled=scenery_->inspection.invisible_body!=0;
#endif
            return enabled && stereo_.mode;
        }
#ifdef XI12_SCENE_DEBUG
        void dump_observed_camera(FILE *f) const {
            if(!vr_camera_.valid()) { fprintf(f,",\"native_camera\":null");return; }
            fprintf(f,",\"native_camera\":{\"view\":[");
            const auto &view=vr_camera_.reference_view(),&projection=vr_camera_.reference_projection();
            for(unsigned i=0;i<16;++i)fprintf(f,"%s%.9g",i?",":"",reinterpret_cast<const float *>(&view)[i]);
            fprintf(f,"],\"projection\":[");
            for(unsigned i=0;i<16;++i)fprintf(f,"%s%.9g",i?",":"",reinterpret_cast<const float *>(&projection)[i]);
            fprintf(f,"]}");
        }
#endif
        void begin_scene_actor_snapshot(const ZoneLight &light) {
#ifdef XI12_SCENE_ACTOR_POSE
            if (scenery_) scenery_->registry.invisible_eye_body = invisible_eye_body_enabled();
            if (scenery_ && scenery_->registry.schedule_actor_pose && scenery_->snapshot_frame != r_.frame) {
                auto &registry = scenery_->registry;
                registry.actor_eye_consumer = stereo_.mode != 0;
                registry.actor_local_entity = light.player ? scene::appearance_word(light.player + 0x70) : 0;
                registry.actor_local_caster = shadows_.actor_caster() && sun_local_caster_;
                registry.actor_remote_caster = shadows_.actor_caster() && sun_remote_enabled_;
                registry.actor_npc_caster = shadows_.actor_caster() && sun_npc_enabled_;
                if(scenery_->enabled) prepare_owned_snapshot(light);
                else {scenery_->registry.begin_guarded(&light,r_.frame);scenery_->snapshot_frame=r_.frame;}
                ActorHandoff::scene_material_tick(scenery_->registry);
            }
#endif
        }
		// The one frame entry (zone environment hook): the scene snapshot, then the parked sun map when it is on, then
		// our scenery. A released device has no scene state and publishes nothing.
		void zone_light_frame(const ZoneLight &light)
		{
			if (!scenery_ && !sun_installed_) return;
			if (r_.frame_times) {   // the recorder's light columns, only while it is on
				const auto &l = light.light;
				const float direction[3]{l.Direction.x, l.Direction.y, l.Direction.z}, diffuse[3]{l.Diffuse.r, l.Diffuse.g, l.Diffuse.b};
				r_.frame_times->light(direction, diffuse, light.ambient);
			}
			motion_capture();   // this frame's main camera
			look_glow_view();   // ... and for the far glow cards
			begin_scene_actor_snapshot(light);
#ifdef XI12_SCENE_DEBUG
			if (scenery_) scenery_->inspection.begin(light, r_.frame, xf_[0], xf_[1], *this);
#endif
			if (sun_installed_) prepare_sun_moon(light);
			if (scenery_) begin_owned_scenery(light);
		}
		void prepare_sun_moon(const ZoneLight &light)
		{
			sun_actor_draws_.clear();
#ifdef XI12_ACTOR_HANDOFF
            std::vector<ActorShadowDraw> owned_actor_shadows;
            if(scenery_) scenery_->actor_color.shadows(scenery_->registry,owned_actor_shadows,
                light.player?scene::appearance_word(light.player+0x70):0,sun_local_caster_,sun_remote_enabled_,sun_npc_enabled_);
#endif
			float player_origin[3]{};
			size_t player_draws = 0;
#ifdef XI12_ACTOR_HANDOFF
			sun_local_prepared_ = false;
#endif
			D3D12_SAMPLER_DESC packed_sampler;
			bool enable_packed_cutouts = shadows_.packed_cutouts();
			if (enable_packed_cutouts)
				sampler_desc(0, packed_sampler);
			flush_ui();
#ifdef XI12_ACTOR_HANDOFF
			const auto &direct = light.light.Diffuse;
			const bool share_skin = sun_share_skin_
				;
			const bool positions_only = sun_positions_only_
				;
			const auto shadow_skin = positions_only ? ActorHandoff::SunSkin::Positions : ActorHandoff::SunSkin::Full;
			const auto player_skin = share_skin ? ActorHandoff::SunSkin::Shared : shadow_skin;
			const bool depth_only = sun_depth_appearance_
				;
			if (shadows_.actor_caster() && cohort_template && light.player && (direct.r > 0 || direct.g > 0 || direct.b > 0)
				)
			{
				if (sun_local_caster_ && (!scenery_ || !scenery_->actor_color.covers_shadow(light.player)))
				{
					if (!sun_player_shadow_)
						sun_player_shadow_ = cohort_template->cohort_member();
					sun_player_shadow_->move(uint32_t(light.player), depth_only);
					sun_local_prepared_ = sun_player_shadow_->prepare_sun_caster(uint32_t(light.player), sun_actor_draws_,
						player_skin, sun_share_pose_ != 0, shadows_.player_detail() ? player_origin : nullptr);
					player_draws = sun_actor_draws_.size();
				}
				if ((sun_remote_enabled_ || sun_npc_enabled_)
					)
					prepare_loaded_sun(light.player, player_skin, shadow_skin, depth_only);
			}
#endif
#ifdef XI12_ACTOR_HANDOFF
            sun_actor_draws_.insert(sun_actor_draws_.end(),owned_actor_shadows.begin(),owned_actor_shadows.end());
#endif
			bool enable_cutouts = true, enable_transports = true, enable_fixed = true, reuse_fixed = true;
			bool owned=scenery_ && scenery_->enabled;
			if(owned) { prepare_owned_snapshot(light); owned=!scenery_->registry.view_requested || scenery_->registry.view_ready; }
#ifdef XI12_SCENE_DEBUG
			if(scenery_) { shadows_.set_static_casters(scenery_->inspection.sun_merged); shadows_.set_moving_casters(scenery_->inspection.sun_merged_moving); }
#endif
			if(r_.frame_times) { r_.ensure_open(); r_.frame_times->gpu_mark(r_.list,FrameTimes::ShadowBegin); }
			const bool recorded=shadows_.record(light, sun_actor_draws_, enable_cutouts, enable_transports, enable_fixed, reuse_fixed,
				enable_packed_cutouts ? &packed_sampler : nullptr, player_draws, player_origin, light.position_ready ? light.position.data() : nullptr,
				owned?&scenery_->registry:nullptr,owned?&scenery_->color:nullptr
#ifdef XI12_ACTOR_HANDOFF
				,scenery_?&scenery_->actor_color:nullptr
#endif
			);
			if(r_.frame_times) { r_.ensure_open(); r_.frame_times->gpu_mark(r_.list,FrameTimes::ShadowEnd); }
			if (recorded)
			{
				bound_pso_ = nullptr;
				bound_topo_ = D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;
				dirty_ |= DIRTY_RT | DIRTY_VP | DIRTY_STREAMS | DIRTY_INDICES;
				if (!sun_actor_draws_.empty() || shadows_.drew_cutouts())
					dirty_ |= DIRTY_TEX | DIRTY_SAMPLERS;
				if (shadows_.detail_active())
					dirty_ |= DIRTY_PSCOMMON;
			}
			sun_moon_view_ = xf_[0];
			sun_moon_projection_ = xf_[1];
			sun_clip_xyw_ = sun_terrain_precision_
				;
			sun_moon_receivers_ = sun_moon_view_active_ = shadows_.receiver_transform(xf_[0], xf_[1],
				view_to_shadow_, clip_to_shadow_, sun_clip_xyw_);
			sun_moon_projection_active_ = true;
			dirty_ |= DIRTY_FFVS | DIRTY_VSC;
		}

#ifdef XI12_SCENE_DEBUG
        void capture_owned_pair() {
            auto &s=*scenery_;
            if(!s.reference || s.rendered_frame!=r_.frame) return;
            const auto save=[&](Image &source,const wchar_t *name) {
                if(source.format!=D3DFMT_A8R8G8B8 && source.format!=D3DFMT_X8R8G8B8) return false;
                std::vector<uint8_t> pixels;UINT w=0,h=0;
                if(!read_pixels(source,pixels,w,h)) return false;
                FILE *f=_wfopen((dll_dir()+name).c_str(),L"wb");if(!f)return false;
                fprintf(f,"P6\n%u %u\n255\n",w,h);
                for(size_t p=0;p<pixels.size();p+=4) {
                    const uint8_t rgb[]{pixels[p+2],pixels[p+1],pixels[p]};fwrite(rgb,1,3,f);
                }
                fclose(f);return true;
            };
            auto &picture=*s.reference->img;
            const bool original=save(s.pair_holds_original?s.comparison:picture,L"\\scene-pair-original.ppm");
            const bool owned=save(s.pair_holds_original?picture:s.comparison,L"\\scene-pair-owned.ppm");
            if(FILE *f=_wfopen((dll_dir()+L"\\scene-pair.json").c_str(),L"w")) {
                fprintf(f,"{\"frame\":%llu,\"original\":%s,\"owned\":%s,\"picture\":\"%s\",\"actor_alpha\":[",r_.frame,original?"true":"false",owned?"true":"false",s.pair_holds_original?"owned":"original");
#ifdef XI12_ACTOR_HANDOFF
                // The pair readback can outlast a brief fade. Record its frame's opacity, not a later dump's.
                bool first=true;
                for(const auto &[key,object]:s.registry.actor_objects) {
                    const auto &o=*object;
                    if(!o.actor)continue;
                    fprintf(f,"%s{\"id\":%u,\"alpha\":%u,\"head_alpha\":%u,\"head_current\":%s}",first?"":",",o.entity_id,unsigned(owned_actor_alpha(o.actor)),unsigned(o.view_fade.alpha),(o.view_fade.ready && o.view_fade.frame==r_.frame)?"true":"false");
                    first=false;
                }
#endif
                fprintf(f,"]}");fclose(f);
            }
            static const bool loading_pairs=cfg_int("native.scene_loading_pairs",0)!=0;
            if(loading_pairs) {
                for(const auto *kind:{L"original",L"owned"}) {
                    const auto source=dll_dir()+L"\\scene-pair-"+kind+L".ppm";
                    const auto target=dll_dir()+L"\\loading-"+std::to_wstring(r_.frame)+L"-"+kind+L".ppm";
                    CopyFileW(source.c_str(),target.c_str(),FALSE);
                }
                size_t bound=0,missing=0;
                for(const auto &[key,asset]:s.registry.surface_assets) if(asset->sampled_snapshot==s.registry.snapshot)
                    for(const auto &surface:asset->surfaces) {bound+=surface.texture!=nullptr;missing+=surface.texture==nullptr;}
                log("native: loading pair frame=%llu epoch=%llu full_passes=%llu pending=%zu bound=%zu missing=%zu",r_.frame,
                    s.registry.epoch,s.registry.full_passes,s.registry.pending_texture_slots.size(),bound,missing);
            }
            r_.ensure_open();invalidate_owned_state();
        }
#endif
        void draw_world_labels(VrNames &names) {
            if (!stereo_.mode || !stereo_selected_ || (!names.cursor_scope() && (rt_!=stereo_scene_.Get() || ds_!=stereo_scene_depth_.Get())) || recording_) return;
            flush_ui();
            // Pending mirrored effects must precede this independent pass.
            if (r_.eye_commands) r_.submit();
            r_.ensure_open();
            DWORD saved_rs[256],saved_tss[8][32]; D3DMATRIX saved_xf[14];
            memcpy(saved_rs,rs_,sizeof rs_); memcpy(saved_tss,tss_,sizeof tss_); memcpy(saved_xf,xf_,sizeof xf_);
            IDirect3DBaseTexture8 *saved_tex[8]; memcpy(saved_tex,tex_,sizeof tex_);
            for (auto *texture:saved_tex) if(texture) texture->AddRef();
            const auto saved_vs=vs_,saved_ps=ps_; const auto saved_stream=streams_[0];
            if(saved_stream.vb) saved_stream.vb->AddRef();
            const auto saved_vp=vp_; const auto *saved_target=independent_view_target_;
            // Native cursor projection calls SetTransform. Keep its temporary eye
            // view from becoming the reference camera used to derive the next eye.
            const auto saved_camera_view=camera_view_; const auto saved_camera_far=camera_far_;
            for (unsigned i=0;i<2;++i) {
                SceneryTarget target; DirectX::XMFLOAT4X4 view,projection;
                if (!stereo_.scenery_view(i,saved_camera_view,target,view,projection)) continue;
                // The look in the eyes: names into their own layer, drawn without DLSS's shift (look_eyes.inl).
                if (eyes_names_target(i,target)) memcpy(&projection,&stereo_.plain_projection(i),64);
                independent_view_target_=&target;
                memcpy(&xf_[0],&view,64); memcpy(&xf_[1],&projection,64);
                invalidate_owned_state();
                // CPU glyph positions use the game's reference pixel dimensions.
                // The independent target viewport scales that picture into the eye.
                names.draw_eye(xf_[0],xf_[1],saved_camera_view,i);
                flush_ui();
            }
            independent_view_target_=saved_target; memcpy(rs_,saved_rs,sizeof rs_); memcpy(tss_,saved_tss,sizeof tss_);
            memcpy(xf_,saved_xf,sizeof xf_);
            for(unsigned i=0;i<8;++i) { SetTexture(i,saved_tex[i]); if(saved_tex[i]) saved_tex[i]->Release(); }
            SetStreamSource(0,saved_stream.vb,saved_stream.stride); if(saved_stream.vb) saved_stream.vb->Release();
            vs_=saved_vs; ps_=saved_ps; vp_=saved_vp;
            camera_view_=saved_camera_view;camera_far_=saved_camera_far;
            invalidate_owned_state();
        }
		void invalidate_owned_state() {
			r_.list->SetGraphicsRootSignature(r_.root); shadows_.invalidate_receiver();
			dirty_=DIRTY_ALL; bound_pso_=nullptr; bound_topo_=D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;
			memset(bound_vb_,0,sizeof bound_vb_); memset(bound_stride_,0,sizeof bound_stride_); bound_ib_=0;
		}
        void restore_visibility_shader(uint32_t shader) {
            if(vs_!=shader)flush_ui();
            vs_=shader;dirty_|=DIRTY_STREAMS;
        }
		bool show_owned_scenery() const {
			if(scenery_ && scenery_->vr_lean) return false;
#ifdef XI12_SCENE_DEBUG
			if(scenery_ && scenery_->inspection.original_color) return false;
#endif
			return true;
		}
		bool suppress_scenery_color() {
			const bool suppress=scenery_ && scenery_->original_covered && scenery_->rendered_frame==r_.frame &&
			   rt_==scenery_->reference.Get() && show_owned_scenery();
#ifdef XI12_SCENE_DEBUG
			if(scenery_) {
				auto &i=scenery_->inspection;
				if(suppress) ++i.suppressed_scenery_draws;
				if(i.original_current<i.original_instances.size() && rt_==scenery_->reference.Get())
					++(suppress?i.original_instances[i.original_current].suppressed:i.original_instances[i.original_current].passed);
			}
#endif
			return suppress;
		}

		void start_scenery() {
			auto &s=*scenery_; const auto text=ClientText::loaded(uintptr_t(GetModuleHandleW(L"FFXiMain.dll")));
			// The normal consumer borrows the same discovered world layout as the accepted shadow gather.
			const char *reason=s.registry.layout.pool_step?nullptr:"world layout unavailable";
			if(!reason) reason=discover_scenery_layout(text,s.registry.layout,s.registry.scenery_layout);
			s.registry.scenery_layout.refresh_textures=true; // texture completion (the former switch native.scene_texture_completion)
#ifndef XI12_SCENE_DEBUG
			// The CPU shape copies are for the inspection view, which in this build keeps a registry of its own.
			s.registry.caster_copies=false;
#endif
			if(!reason) reason=discover_scenery_inputs(text,s.registry.scenery_layout,s.registry.input_layout);
			// The game's own piece choice (camera lists, per-piece distance): on with owned scenery unless switched off.
			s.registry.view_requested=cfg_inspection_int("native.m1_view_select",1)!=0;
#ifdef XI12_SCENE_DEBUG
			s.registry.view_compare=s.registry.view_requested && cfg_int("native.m1_view_compare",0)!=0;
#endif
			if(s.registry.view_compare) s.registry.view_compare_path=dll_dir()+L"\\m1-view-match-"+std::to_wstring(GetCurrentProcessId())+L".csv";
			if(!reason && s.registry.view_requested) reason=discover_scene_view_layout(text,s.registry.view_layout);
			if(!reason && s.registry.view_requested && s.registry.layout.pool_data<s.registry.view_layout.pool_data_field) reason="view selection pool relationship unresolved";
			if(!reason && !(scene_wind_.start(r_,s.registry.layout,true,true) && scene_wind_.initializes())) reason="independent scenery wind updater unavailable";
			if(reason) { log("native: owned scenery unavailable (%s)",reason); return; }
			// Change-driven snapshot: needs the game's placement state pass and its toggle routine. Without them every
			// frame re-reads every placement (the earlier, slower snapshot); nothing is drawn differently.
			if(cfg_int("native.scene_incremental",1)) {
				if(const auto missing=discover_scene_state_pass(text,s.registry.layout,s.registry.state_pass))
					log("native: scenery snapshot reads every placement every frame (%s)",missing);
				else {
					// Count every run of the state pass: its calls go through state_pass, which then runs the game's own.
					state_pass_routine=s.registry.state_pass.routine;
					for(const auto call:s.registry.state_pass.calls) {
						const auto relative=uint32_t(uintptr_t(&state_pass)-call-5);
						if(!game::write_code(call+1,&relative,4)) { log("native: state pass call patch failed"); stop_scenery(); return; }
						s.state_pass_calls.push_back(call);
					}
					s.registry.incremental=true;
					log("native: scenery snapshot re-reads every placement only after the game's state pass (%zu calls)",s.state_pass_calls.size());
				}
			}
			// Moving-zone pools (ride zones): drawn by us when the routine's moving-zone transform is found in this client.
			if(cfg_inspection_int("native.m1_moving_zones",1)) {
				if(const auto missing=discover_moving_transform(text,s.registry.scenery_layout.instance,s.registry.layout,s.registry.moving_transform))
					log("native: moving-zone scenery stays on the game's path (%s)",missing);
				else log("native: moving-zone scenery owned; transform at renderer+0x%x",s.registry.moving_transform);
			}
			active_scenery_device=this; s.enabled=true;
			// Ships, airships, ferries, Mog House furniture and plants, cutscene props: the transport drawer's family.
			if(const auto missing=discover_rigid_model(text,s.registry.transport,s.registry.layout,s.registry.scenery_layout,s.registry.rigid))
				log("native: rigid model colour unavailable (%s)",missing);
			else if(cfg_int("native.m1_rigid_models",1)) {
				const auto call=s.registry.rigid.call;
				const auto relative=uint32_t(uintptr_t(&rigid_model_instance)-call-5);
				s.rigid_patched=game::write_code(call+1,&relative,4);
				s.registry.rigid_models=s.rigid_patched;
				log("native: rigid model colour ownership %s; area 0, l_01, native first-buffer and admission",s.rigid_patched?"enabled":"unavailable");
			}
			for(const auto call:s.registry.scenery_layout.calls) {
				const auto relative=uint32_t(uintptr_t(&scenery_instance)-call-5);
				if(!game::write_code(call+1,&relative,4)) { log("native: scenery call patch failed"); stop_scenery(); return; }
			}
			// Door and lever leaves: without the fixed-list call they simply stay on the game's own drawing.
			if(const auto call=s.registry.layout.fixed.call; call && s.registry.layout.fixed.routine) {
				const auto relative=uint32_t(uintptr_t(&fixed_instance)-call-5);
				if(!game::write_code(call+1,&relative,4)) { log("native: fixed scenery call patch failed"); stop_scenery(); return; }
				s.fixed_patched=true;
			} else log("native: fixed-list scenery call not found; door and lever leaves stay on the original path");
			log("native: owned scenery enabled; drawn into the game's own picture and depth buffer");
			// The effect patches below change nothing on the flat screen (inventory section 5): install them only when eyes
			// are configured, with the same test as the eye effect installs further down. A flat session never has them.
			const bool effect_eyes=stereo_.mode || stereo_.producer.configured();
			if(!effect_eyes) log("native: no eyes configured; effect mesh, view-box, view-gate and billboard patches not installed");
			if(effect_eyes && cfg_inspection_int("native.effect_mesh_view",1)) {
				if(const auto missing=discover_effect_view(text)) log("native: effect meshes keep the game's camera test (%s)",missing);
				else {
					const auto relative=uint32_t(uintptr_t(&effect_view)-effect_view_site-5);
					if(game::write_code(effect_view_site+1,&relative,4) && ((effect_view_mode=cfg_inspection_int("native.effect_mesh_view",1)),true)) log("native: effect meshes drawn for every view (bounds test at +0x%x, mode %d)",
						unsigned(effect_view_site-uintptr_t(GetModuleHandleW(L"FFXiMain.dll"))),effect_view_mode);
					else { log("native: effect mesh bounds test patch failed"); effect_view_site=0; }
				}
			}
			{
				const int own=cfg_inspection_int("native.effect_mesh_own",2);
				bool census=false;
#ifdef XI12_SCENE_DEBUG
				census=cfg_int("native.effect_mesh_census",0)!=0;
#endif
				if((own && effect_eyes) || census) {
					const auto base=uintptr_t(GetModuleHandleW(L"FFXiMain.dll"));
					if(const auto missing=discover_effect_mesh(text,s.registry.layout)) log("native: effect meshes stay on the game's drawer (%s)",missing);
					else {
						const auto relative=uint32_t(uintptr_t(&effect_mesh_call)-effect_mesh.site-5);
						if(game::write_code(effect_mesh.site+1,&relative,4)) {
							effect_mesh_own=unsigned(own);
							log("native: effect mesh hook at +0x%x (drawer +0x%x, element world +0x%x, asset +0x%x); %s",unsigned(effect_mesh.site-base),
								unsigned(effect_mesh.drawer-base),effect_mesh.world,effect_mesh.asset,effect_mesh_own==2?"our drawer follows the active eyes":effect_mesh_own?"drawn by our drawer from the per-frame copy":"game's drawer");
						} else { log("native: effect mesh call patch failed"); effect_mesh={}; }
					}
				}
			}
#ifdef XI12_SCENE_DEBUG
			if(cfg_int("native.effect_alloc_census",0)) install_effect_alloc_census(text);
#endif
			if(effect_eyes && (view_box_mode=cfg_inspection_int("native.effect_view_generators",1))!=0) {
				const auto base=uintptr_t(GetModuleHandleW(L"FFXiMain.dll"));
				if(const auto missing=discover_view_box(text)) { log("native: effect generators keep the game's view test (%s)",missing); view_box=0; }
				else {
					bool ok=true;
					for(const auto site:view_box_sites) { const auto relative=uint32_t(uintptr_t(&effect_view_box)-site-5); ok=game::write_code(site+1,&relative,4) && ok; }
					if(ok) log("native: effect view-box test +0x%x (calls +0x%x generator, +0x%x element), mode %d",unsigned(view_box-base),
						unsigned(view_box_sites[0]-base),unsigned(view_box_sites[1]-base),view_box_mode);
					else log("native: effect view-box test patch failed");
				}
			}
			// The effects' distance fade, flat and in VR: in VR the length without the camera-direction rejection (below);
			// a zone lamp's flame and glow fade farther away by lamps_far (effect_distance). Every other fade is the game's.
			if(const auto missing=discover_effect_distance(text)) log("native: effect fades are the game's own (%s)",missing);
			else {
				bool installed=true;
				for(auto &site:effect_distance_sites) {
					memcpy(site.saved.data(),reinterpret_cast<const void *>(site.address),site.saved.size());
					std::array<uint8_t,7> patch{0x8b,0xcb,0xe8};
					const auto relative=uint32_t(uintptr_t(&effect_distance)-site.address-7);
					memcpy(patch.data()+3,&relative,4);
					installed=game::write_code(site.address,patch.data(),patch.size()) && installed;
				}
				if(!installed) for(auto &site:effect_distance_sites) {
					game::write_code(site.address,site.saved.data(),site.saved.size()); site={};
				}
				log(installed?"native: effect distance fades hooked (zone lamps fade farther; in VR no camera-direction rejection)":
					"native: effect distance call patch failed; original fades retained");
			}
			if(const auto missing=install_lamp_emitter(text)) log("native: lamp emitter range %s; zone lamps' generators keep the game's range",missing);
			else log("native: lamp emitter range hooked at +0x%x (zone lamps' generators keep making their flames farther away)",
				unsigned(lamp_emitter_site-uintptr_t(GetModuleHandleW(L"FFXiMain.dll"))));
			if(effect_eyes && (element_gate_mode=cfg_inspection_int("native.effect_view_elements",1))!=0) {
				const auto base=uintptr_t(GetModuleHandleW(L"FFXiMain.dll"));
				if(const auto missing=discover_element_gate(text)) { log("native: effect elements keep the game's view gate (%s)",missing); element_gate=0; }
				else {
					bool ok=true;
					for(const auto site:element_gate_sites) { const auto relative=uint32_t(uintptr_t(&effect_element_gate)-site-5); ok=game::write_code(site+1,&relative,4) && ok; }
					if(ok) log("native: effect element view gate +0x%x (calls +0x%x, +0x%x), mode %d",unsigned(element_gate-base),
						unsigned(element_gate_sites[0]-base),unsigned(element_gate_sites[1]-base),element_gate_mode);
					else log("native: effect element view gate patch failed");
				}
			}
			// The eyes' billboards, and on the flat screen too the far glow cards (look_glow_note): the look starts on without
			// `native.look` in xiris.ini and can be switched on later, so not keyed to that line.
			if(cfg_inspection_int("native.effect_billboards",1)) {
				effect_depth_own_=cfg_inspection_int("native.effect_depth",1)!=0;
				const auto base=uintptr_t(GetModuleHandleW(L"FFXiMain.dll"));
				if(const auto missing=discover_effect_element(text)) log("native: effect billboards keep the plain eye re-projection (%s)",missing);
				else {
					const auto relative=uint32_t(uintptr_t(&effect_element_matrix)-effect_element.site-5);
					if(game::write_code(effect_element.site+1,&relative,4)) log("native: effect element matrix call at +0x%x (builder +0x%x); billboards face each eye",
						unsigned(effect_element.site-base),unsigned(effect_element.builder-base));
					else { log("native: effect element matrix call patch failed"); effect_element={}; }
				}
			}
#ifdef XI12_ACTOR_HANDOFF
            install_eye_halos(text);
            install_eye_flares(text);
#endif
            // Installed when eyes are CONFIGURED: synthetic eyes, or a headset presenter even before its first handshake
            // (the presenter acknowledges later, from its own process, so stereo_.mode is still 0 here). Each detour tests
            // the ACTIVE eyes (stereo_.mode) every time it runs, as the halo and flare installs do. No eyes: nothing here.
            const bool eyes=stereo_.mode || stereo_.producer.configured();
            const bool distortion=eyes && cfg_inspection_int("native.effect_distortion",1)!=0,texcoords=eyes && cfg_inspection_int("native.effect_eye_texcoords",1)!=0, batches=eyes && cfg_inspection_int("native.effect_eye_batches",1)!=0, full_distortion=eyes && cfg_inspection_int("native.effect_full_distortion",1)!=0;
            if(eyes && cfg_inspection_int("native.effect_viewspace",1)) install_effect_viewspace(text);
            discover_effect_lights(text);   // (light from spells and abilities: which effect elements belong to an action)
            if(install_effect_dispatch(text,distortion || texcoords || batches || full_distortion)) {
                if(distortion) install_effect_distortion(text);
                if(texcoords) install_effect_texcoords(text);
                if(batches) install_effect_batches(text);
                if(full_distortion) install_full_distortion(text);
            }
            if(eyes && cfg_inspection_int("native.effect_screen",1)) install_effect_screen(text);
            if(eyes && cfg_inspection_int("native.effect_history",1)) install_effect_history(text);
            if(eyes && cfg_inspection_int("native.effect_crossfade",1)) install_effect_crossfade(text);
            install_effect_flash(text);
#ifdef XI12_SCENE_DEBUG
			// Effects research aid: the loaded (unpacked) code section, written once beside our DLL for offline
			// disassembly. Local only; nothing is read back.
			if(cfg_int("native.dump_client_text",0)) {
				const auto path=dll_dir()+L"\\ffximain-text.bin";
				if(FILE *f=_wfopen(path.c_str(),L"wb")) {
					const auto base=uintptr_t(GetModuleHandleW(L"FFXiMain.dll"));
					const uint32_t header[2]{uint32_t(base),uint32_t(text.start-base)};
					fwrite(header,sizeof header,1,f); fwrite(reinterpret_cast<const void *>(text.start),1,text.size,f); fclose(f);
					log("native: client code section written (%zu bytes at +0x%x)",text.size,unsigned(text.start-base));
				}
			}
#endif
		}
		void stop_scenery() {
			if(!scenery_) return;
#ifdef XI12_ACTOR_HANDOFF
            remove_eye_flares();
            remove_eye_halos();
#endif
            remove_effect_viewspace();
#ifdef XI12_ACTOR_HANDOFF
            log("native: actor material effects shine_draws=%llu refraction_draws=%llu",actor_shine_draws_,actor_refraction_draws_);
#endif
            remove_effect_crossfade();
            remove_effect_history();
			remove_effect_screen();
            remove_effect_batches();
            remove_full_distortion();
            remove_effect_distortion();
            remove_effect_flash();
            remove_effect_dispatch();
			for(auto &site:effect_distance_sites) if(site.address) {
				game::write_code(site.address,site.saved.data(),site.saved.size()); site={};
			}
			remove_lamp_emitter();
			auto &s=*scenery_;
			if(s.enabled) for(const auto call:s.registry.scenery_layout.calls) {
				const auto relative=uint32_t(s.registry.scenery_layout.instance-call-5);
				game::write_code(call+1,&relative,4);
			}
			if(s.fixed_patched) {
				const auto call=s.registry.layout.fixed.call;
				const auto relative=uint32_t(s.registry.layout.fixed.routine-call-5);
				game::write_code(call+1,&relative,4); s.fixed_patched=false;
			}
			if(s.rigid_patched) {
				const auto call=s.registry.rigid.call;
				const auto relative=uint32_t(s.registry.rigid.draw-call-5);
				game::write_code(call+1,&relative,4);s.rigid_patched=false;s.registry.rigid_models=false;
			}
			for(const auto call:s.state_pass_calls) {
				const auto relative=uint32_t(state_pass_routine-call-5);
				game::write_code(call+1,&relative,4);
			}
			s.state_pass_calls.clear(); s.registry.incremental=false;
			if(effect_view_site) {
				const auto relative=uint32_t(effect_view_test-effect_view_site-5);
				game::write_code(effect_view_site+1,&relative,4); effect_view_site=0; effect_view_all=false;
			}
			if(effect_mesh.site) {
				const auto relative=uint32_t(effect_mesh.drawer-effect_mesh.site-5);
				game::write_code(effect_mesh.site+1,&relative,4); effect_mesh={}; effect_mesh_own=false;
			}
#ifdef XI12_SCENE_DEBUG
			remove_effect_alloc_census();
#endif
			if(view_box) {
				for(auto &site:view_box_sites) if(site) { const auto relative=uint32_t(view_box-site-5); game::write_code(site+1,&relative,4); site=0; }
				view_box=0; view_box_all=false;
			}
			if(element_gate) {
				for(auto &site:element_gate_sites) if(site) { const auto relative=uint32_t(element_gate-site-5); game::write_code(site+1,&relative,4); site=0; }
				element_gate=0; element_gate_all=false;
			}
			if(effect_element.site) {
				const auto relative=uint32_t(effect_element.builder-effect_element.site-5);
				game::write_code(effect_element.site+1,&relative,4); effect_element={};
			}
			effect_depth_rule={}; effect_billboard_={};
#ifdef XI12_SCENE_DEBUG
			if(element_census_file) { fclose(element_census_file); element_census_file=nullptr; }
#endif
#ifdef XI12_SCENE_DEBUG
			if(effect_census_file) { fclose(effect_census_file); effect_census_file=nullptr; }
#endif
			if(active_scenery_device==this) active_scenery_device=nullptr;
			s.enabled=false; s.reference.Reset();
		}
		// Every original scenery piece the game draws passes through one of these two routines: the scenery-instance
		// routine (ordinary pieces; parent = moving-zone transform) or the fixed-list routine (door and lever leaves).
		static void __fastcall scenery_instance(uintptr_t renderer,void *,uintptr_t table,uintptr_t placement,int parent) {
			original_instance<false>(renderer,table,placement,parent,uintptr_t(_ReturnAddress()));
		}
		static void __fastcall fixed_instance(uintptr_t renderer,void *,uintptr_t table,uintptr_t placement) {
			original_instance<true>(renderer,table,placement,0,uintptr_t(_ReturnAddress()));
		}
		static void __fastcall rigid_model_instance(uintptr_t renderer,void *,uintptr_t placement,uintptr_t extra) {
			auto &self=*active_scenery_device;auto &s=*self.scenery_;
			const auto actor=placement-s.registry.rigid.instance;
			const auto found=s.registry.objects.find((uint64_t(unsigned(SceneFamily::Transport)+1)<<56)|actor);
			const auto *object=found==s.registry.objects.end()?nullptr:&found->second;
			// Our matrix is built at the frame's start, the game's just before this draw: every draw compares the two.
			// The family is ours once one matched, and goes back to the game for the session if one ever differs.
			if(object && s.registry.frame==self.r_.frame && object->transform_frame==s.registry.frame && s.registry.rigid_validated>=0) {
				const float *ours=&object->world._11,*game=reinterpret_cast<const float *>(placement+s.registry.layout.placement_world);
				float err=0; bool same=true;   // a non-finite element never matches
				for(unsigned k=0;k<16;++k) {const float d=std::fabs(ours[k]-game[k])/(std::max)(1.f,std::fabs(game[k])); same&=d<1e-3f; err=(std::max)(err,d);}
				const int verdict=same?1:-1;
				if(verdict!=s.registry.rigid_validated)
					log(verdict>0?"native: rigid model matrix confirmed against the game's own draw (relative difference %.3g, actor %08x); the family is ours from the next frame"
						:"native: rigid model matrix differs from the game's own draw (relative difference %.3g, actor %08x); the family stays on the game's path",err,unsigned(actor));
				s.registry.rigid_validated=verdict;
			}
			// A piece our record hides while the game draws it stays the game's (reported: the hide rule would differ).
			if(object && object->hidden) {
				static unsigned reported=0;
				if(reported<4) {++reported;log("native: the game drew rigid model actor %08x that our record hides; left to the game",unsigned(actor));}
				object=nullptr;
			}
			const bool previous=s.original_covered,previous_eye=s.original_eye_covered;
			s.original_covered=object && s.color.covers(s.registry,*object);
			s.original_eye_covered=object && s.color.covers_eye(s.registry,*object);
#ifdef XI12_SCENE_DEBUG
            const auto suppressed=s.inspection.suppressed_scenery_draws;
            if(object)++found->second.rigid_native_calls;
#endif
			reinterpret_cast<void(__thiscall *)(uintptr_t,uintptr_t,uintptr_t)>(s.registry.rigid.draw)(renderer,placement,extra);
#ifdef XI12_SCENE_DEBUG
            if(object)found->second.rigid_suppressed_draws+=s.inspection.suppressed_scenery_draws-suppressed;
#endif
			s.original_covered=previous;s.original_eye_covered=previous_eye;
		}
		// The game's placement state pass (zone and interior loads): counted, then run unchanged.
		static inline uintptr_t state_pass_routine=0;
		// Effect meshes: the effect system's mesh drawer tests each mesh element's bounds
		// against the game's camera before drawing it. Our eyes look where the game camera does not (head turn, wider
		// field), so a mesh the game skips is missing in them (a fountain cut off). While the eyes are active
		// (native.effect_mesh_view nonzero, default 1; 2 is the same, the eyes are required either way) the test answers "in view": the game's own drawer then
		// draws every live mesh element in its usual place in the effect order, the flat picture clips what is off screen,
		// and each eye draws it from its own camera. Found in the loaded client; on no match the game's test stays.
		static inline uintptr_t effect_view_site=0, effect_view_test=0;
		static inline bool effect_view_all=false;
		static inline int effect_view_mode=0;
		static int __fastcall effect_view(uintptr_t renderer,void *,const void *matrix,const void *bounds) {
			if(effect_view_all) return 0;
			using Test=int(__thiscall *)(uintptr_t,const void *,const void *);
			return reinterpret_cast<Test>(effect_view_test)(renderer,matrix,bounds);
		}
		static const char *discover_effect_view(const ClientText &t) {
			const auto drawer=t.find("81 EC 8C 00 00 00 53 8B 9C 24 94 00 00 00 55 89 4C 24 08 56 81 C1 ?? ?? ?? ?? 57 51 8D 44 24 20 53 50 E8");
			if(!drawer) return "effect mesh drawer not found";
			// Its bounds test: ecx = renderer, matrix and bounds pushed, nonzero result leaves the drawer.
			if(!t.matches(drawer+0x3d,"8D 4D ?? 8D 54 24 5C 51 8B 4C 24 14 52 E8 ?? ?? ?? ?? 85 C0 0F 85"))
				return "effect mesh bounds test call not matched";
			const auto test=t.branch(drawer+0x4a);
			if(!test || !t.matches(test,"83 EC 60 53 56 8B 74 24 6C 57 8B 7C 24 74 33 C9"))
				return "effect mesh bounds test entry not matched";
			effect_view_site=drawer+0x4a; effect_view_test=test;
			return nullptr;
		}
		// Effect mesh elements: the effect system's mesh-element draw has one call site, which passes
		// the element's world matrix (element + world offset) and its mesh asset (element + asset offset) to the mesh
		// drawer (thiscall on the renderer, 4 arguments, ret 0x10). The drawer tests the mesh's bounds against the game's
		// camera, then sets the world matrix and draws each part. Our hook takes that call. With native.effect_mesh_own = 1
		// (default) our own drawer draws the element from our per-frame copy (the element's matrix, asset and arguments at the call,
		// so an element that ends is gone the same frame and its per-frame matrix and fade are current): the same device
		// calls as the game's drawer, through the same state-cache wrappers, in the same place in the effect order, but with
		// no camera test: the flat picture clips what is off screen and each eye draws it from its own camera.
		// Everything is read from the loaded drawer's own instructions and checked by pattern; on no match the game's
		// drawer stays. Debug build: with effect-mesh-census.flag the calls of N frames are written to a census file.
		struct EffectMeshLayout {
			uintptr_t site=0, drawer=0, cdx=0, set_world=0, light_helper=0, draw=0, light_on=0, light_off=0;
			uint32_t world=0, asset=0, light_flag=0, stat=0;
		};
		static inline EffectMeshLayout effect_mesh{};
		static inline unsigned effect_mesh_own=0; // 0: game; 1: ours; 2: ours only while the eyes are active.
		static const char *discover_effect_mesh(const ClientText &t, const WorldCasterLayout &w) {
			const auto site=t.find("8B 87 ?? ?? ?? ?? 8D 8F ?? ?? ?? ?? 50 51 8B 0D ?? ?? ?? ?? E8");
			if(!site) return "effect mesh call site not found";
			const auto d=t.branch(site+0x14);
			if(!d || !t.matches(d,"81 EC 8C 00 00 00 53 8B 9C 24 94 00 00 00 55 89 4C 24 08 56 81 C1"))
				return "effect mesh drawer entry not matched";
			const auto u8=[](uintptr_t p){return *reinterpret_cast<const uint8_t *>(p);};
			const auto u32=[](uintptr_t p){return *reinterpret_cast<const uint32_t *>(p);};
			if(!t.matches(d+0x115,"8B 5D") || u8(d+0x117)!=w.asset_groups || !t.matches(d+0x120,"8B 45") || u8(d+0x122)!=w.asset_group_count)
				return "effect mesh drawer asset layout differs from the scenery asset layout";
			if(!t.matches(d+0x8e,"8B 0D ?? ?? ?? ?? 50 68 00 01 00 00") || !t.matches(d+0xb8,"8A 81 ?? ?? ?? ?? 84 C0 75 0F 8B 15 ?? ?? ?? ?? 52 E8") ||
			   !t.matches(d+0x4a9,"8B 88 ?? ?? ?? ?? 03 CA 89 88") || !t.matches(d+0x4e1-0x10,"8B 46 F0 8B 4D 2C 50 6A 00 51 8B 0D ?? ?? ?? ?? E8") ||
			   !t.matches(d+0x5e8,"A1 ?? ?? ?? ?? 50 E8") || !t.matches(d+0x4bc,"8B 55 24 8B 40 0C 52 8B 16") || !t.matches(d+0xd6,"8B 55 20 52"))
				return "effect mesh drawer state, statistic or draw sequence not matched";
			EffectMeshLayout l;
			l.site=site+0x14; l.drawer=d; l.asset=u32(site+2); l.world=u32(site+8);
			l.cdx=u32(d+0x90); l.set_world=t.branch(d+0xac); l.light_flag=u32(d+0xba); l.light_on=u32(d+0xc4);
			l.light_helper=t.branch(d+0xc9); l.stat=u32(d+0x4ab); l.draw=t.branch(d+0x4e1); l.light_off=u32(d+0x5e9);
			if(!l.set_world || !l.light_helper || !l.draw || t.branch(d+0x5ee)!=l.light_helper || u32(d+0x4e1-0x10+12)!=l.cdx)
				return "effect mesh drawer helpers inconsistent";
			effect_mesh=l;
			return nullptr;
		}
		// Our drawer: the game's mesh drawer's device calls, from our copy, without its camera test.
		static void own_mesh_draw(uintptr_t renderer,const float *world_in,uintptr_t asset,int a3) {
			const auto &l=effect_mesh;
			const auto rd32=[](uintptr_t p){return *reinterpret_cast<const uint32_t *>(p);};
			const auto cdx=rd32(l.cdx);
			alignas(16) D3DMATRIX world; memcpy(&world,world_in,sizeof world);
			world._41+=*reinterpret_cast<const float *>(asset+0xe0); world._42+=*reinterpret_cast<const float *>(asset+0xe4);
			world._43+=*reinterpret_cast<const float *>(asset+0xe8); world._44+=*reinterpret_cast<const float *>(asset+0xec);
			using SetWorld=void(__thiscall *)(uintptr_t,uint32_t,const D3DMATRIX *);
			using Draw=void(__thiscall *)(uintptr_t,uint32_t,uint32_t,uint32_t);
			using Light=void(__cdecl *)(uint32_t);
			reinterpret_cast<SetWorld>(l.set_world)(cdx,0x100,&world);
			const bool light=*reinterpret_cast<const uint8_t *>(renderer+l.light_flag)==0;
			if(light) reinterpret_cast<Light>(l.light_helper)(rd32(l.light_on));
			auto *dev=*reinterpret_cast<IDirect3DDevice8 **>(cdx+0xc);
			const auto tss=[&](DWORD s,DWORD k,DWORD v){ dev->SetTextureStageState(s,static_cast<D3DTEXTURESTAGESTATETYPE>(k),v); };
			dev->SetVertexShader(rd32(asset+0x20)); tss(0,13,1); tss(0,14,1);
			const auto groups=rd32(asset+0x60);
			if(!groups) return;   // the game's drawer leaves here too, without its closing states
			int mode=-1;
			const int group_count=static_cast<int>(rd32(asset+0x44));
			for(int g=0;g<group_count;++g) {
				const auto group=groups+uintptr_t(g)*0x24;
				const int parts=static_cast<int>(rd32(group));
				const auto first=rd32(group+4);
				for(int i=0;i<parts;++i) {
					const auto part=first+uintptr_t(i)*0xc0;
					const auto vb=rd32(part+0x28);
					if(!vb) continue;
					const auto record=rd32(part+4);
					if(record) {
						if(mode!=0) {
							mode=0;
							if(!a3) { tss(0,1,4); tss(0,2,2); tss(0,3,3); tss(1,1,6); tss(1,2,1); tss(1,3,0); tss(0,4,5); tss(0,5,2); tss(0,6,3); tss(1,4,6); tss(1,5,1); tss(1,6,0); }
							else { tss(0,1,4); tss(0,2,2); tss(0,3,1); tss(1,1,6); tss(1,2,1); tss(1,3,3); tss(0,4,6); tss(0,5,0); tss(0,6,3); tss(1,4,1); }
							tss(2,1,1); tss(2,4,1);
						}
						const auto texture=rd32(record+0x40)?rd32(record+0x40):rd32(record+0x44);
						dev->SetTexture(0,reinterpret_cast<IDirect3DBaseTexture8 *>(texture));
					} else {
						if(mode!=1) { mode=1; tss(0,1,5); tss(0,2,1); tss(0,3,3); tss(0,4,6); tss(0,5,1); tss(0,6,3); tss(1,1,1); tss(1,4,1); }
						dev->SetTexture(0,nullptr);
					}
					*reinterpret_cast<uint32_t *>(renderer+l.stat)+=rd32(part+0x18);
					dev->SetStreamSource(0,reinterpret_cast<IDirect3DVertexBuffer8 *>(vb),rd32(asset+0x24));
					reinterpret_cast<Draw>(l.draw)(cdx,rd32(asset+0x2c),0,rd32(part+0x18));
				}
			}
			if(mode!=0) { tss(0,1,5); tss(0,2,2); tss(0,3,1); tss(1,1,1); }
			tss(0,4,6); tss(0,5,0); tss(0,6,2); tss(1,4,1);
			if(light) reinterpret_cast<Light>(l.light_helper)(rd32(l.light_off));
		}
#ifdef XI12_SCENE_DEBUG
		static inline FILE *effect_census_file=nullptr;
		static inline uint64_t effect_census_frame=UINT64_MAX, effect_census_checked=UINT64_MAX, effect_census_last=0;
#endif
		static void __fastcall effect_mesh_call(uintptr_t renderer,void *,const float *world,uintptr_t asset,int a3,int a4) {
			auto *self=active_scenery_device;
#ifdef XI12_SCENE_DEBUG
			if(self && self->effect_census_checked!=self->r_.frame) {
				self->effect_census_checked=self->r_.frame;
				if(effect_census_file && self->r_.frame>effect_census_last) { fclose(effect_census_file); effect_census_file=nullptr; }
				else if(effect_census_file) fprintf(effect_census_file,"frame %llu\n",static_cast<unsigned long long>(self->r_.frame));
				const auto flag=dll_dir()+L"\\effect-mesh-census.flag";
				if(!effect_census_file && GetFileAttributesW(flag.c_str())!=INVALID_FILE_ATTRIBUTES) {
					unsigned frames=1; if(FILE *ff=_wfopen(flag.c_str(),L"r")) { if(fscanf_s(ff,"%u",&frames)!=1) frames=1; fclose(ff); }
					DeleteFileW(flag.c_str());
					effect_census_frame=self->r_.frame; effect_census_last=self->r_.frame+(std::clamp)(frames,1u,600u)-1;
					effect_census_file=_wfopen((dll_dir()+L"\\effect-mesh-census-"+std::to_wstring(self->r_.frame)+L".txt").c_str(),L"w");
				}
			}
			const bool record=self && effect_census_file && self->r_.frame>=effect_census_frame && self->r_.frame<=effect_census_last;
			const uint32_t before=record?*reinterpret_cast<const uint32_t *>(renderer+effect_mesh.stat):0;
#endif
			bool own=effect_mesh_own && (effect_mesh_own!=2 || (self && self->stereo_.mode));
#ifdef XI12_SCENE_DEBUG
			if(self && self->scenery_ && self->scenery_->inspection.effect_drawer>=0) own=self->scenery_->inspection.effect_drawer==1;
#endif
			// Flat screen = the original: with the eyes off the game's own drawer (and its camera test) draws, so the flat
			// game does no extra work; our drawer (no camera test) only while the eyes are active.
			own=own && self && self->stereo_.mode;
			if(own) own_mesh_draw(renderer,world,asset,a3);
			else {
				using Draw=void(__thiscall *)(uintptr_t,const float *,uintptr_t,int,int);
				reinterpret_cast<Draw>(effect_mesh.drawer)(renderer,world,asset,a3,a4);
			}
#ifdef XI12_SCENE_DEBUG
			if(record) {
				char name[17]{}; if(asset) memcpy(name,reinterpret_cast<const void *>(asset+8),16);
				for(auto &c:name) if(c && (c<32 || c>126)) c='?';
				const bool drew=*reinterpret_cast<const uint32_t *>(renderer+effect_mesh.stat)!=before;
				fprintf(effect_census_file,"element %08x asset %08x name '%s' a3 %d a4 %d drew %u own %u blend %u:%u,%u z %u%u fog %u tfactor %08x pos %.3f %.3f %.3f world",
					unsigned(uintptr_t(world)-effect_mesh.world),unsigned(asset),name,a3,a4,unsigned(drew),unsigned(own),
					unsigned(self->rs_[D3DRS_ALPHABLENDENABLE]),unsigned(self->rs_[D3DRS_SRCBLEND]),unsigned(self->rs_[D3DRS_DESTBLEND]),
					unsigned(self->rs_[D3DRS_ZENABLE]),unsigned(self->rs_[D3DRS_ZWRITEENABLE]),unsigned(self->rs_[D3DRS_FOGENABLE]),unsigned(self->rs_[D3DRS_TEXTUREFACTOR]),world[12],world[13],world[14]);
				for(unsigned i=0;i<16;++i) fprintf(effect_census_file," %.6g",world[i]);
				fprintf(effect_census_file,"\n");
			}
#endif
		}
		// Effect billboards. Every effect element's matrix (element + 0xa0) is built in game-camera space
		// by one routine, called once per element draw from the common element draw wrapper. A billboard (flag word
		// +0x10c bit 0, bits 0x1c0 clear) gets only its own rotation and scale at its camera-space centre: screen-aligned
		// for the game camera, so the eyes saw it turned to the game camera. We take that call; after the game has built
		// the matrix we note a billboard's rotation, and each eye then draws that element with the same rotation and
		// scale at its centre carried into the eye (StereoViews::billboard_matrices). Found by pattern; on a miss the
		// eyes keep the plain re-projection. Nothing of the game's own work changes.
		struct EffectElementLayout { uintptr_t site=0, builder=0; uint32_t matrix=0, flags=0; };
		static inline EffectElementLayout effect_element{};
		struct EffectBillboard { uint64_t frame=UINT64_MAX; float rotation[9]{},depth_offset=0; };
		EffectBillboard effect_billboard_{};
		static inline EffectDepthRule effect_depth_rule{};
		bool effect_depth_own_=false;
		bool effect_depth_enabled() const {
			bool own=effect_depth_own_;
#ifdef XI12_SCENE_DEBUG
			if(scenery_ && scenery_->inspection.effect_depth>=0) own=scenery_->inspection.effect_depth!=0;
#endif
			return own;
		}
		float effect_depth_offset() const { return effect_depth_enabled()?effect_billboard_.depth_offset:0; }
		static const char *discover_effect_element(const ClientText &t) {
			const auto at=t.find("8B 0D ?? ?? ?? ?? 8D 44 24 20 50 6A 03 8B 89 ?? ?? ?? ?? E8 ?? ?? ?? ?? 8B CD C6 44 24 13 01 E8 ?? ?? ?? ?? 8D B5 A0 00 00 00 B9 10 00 00 00 8B FB F3 A5");
			if(!at) return "element draw wrapper's matrix call not found";
			const auto builder=t.branch(at+0x1f);
			// The builder: matrix stack slot, flag word +0x10c bit 0, bits 0x1c0, and the billboard branch writing +0xa0 from +0x60.
			if(!builder || !t.matches(builder,"83 EC 08 A1 ?? ?? ?? ?? 53 8B D9 55 8B 88 90 0A 00 00 56 57 8B BC 88 10 0A 00 00 41 89 88 90 0A 00 00 8A 83 0C 01 00 00 A8 01") ||
			   !t.matches(builder+0x30,"8B 83 0C 01 00 00 A9 C0 01 00 00") || !t.matches(builder+0x67,"8D AB A0 00 00 00 8D 73 60"))
				return "element matrix builder not matched";
			effect_element={at+0x1f,builder,0xa0,0x10c};
			const auto bias=effect_element.site+0x14;
			if(t.matches(bias,"D9 43 38 D9 E1 D8 15 ?? ?? ?? ?? DF E0 25 00 41 00 00 0F 84 ?? ?? ?? ?? D8 0D") &&
			   t.matches(bias+0x3d,"D8 0D ?? ?? ?? ?? D8 8D 28 01 00 00")) {
				const auto cutoff=t.data_operand(bias+7),rate=t.data_operand(bias+0x1a),scale=t.data_operand(bias+0x3f);
				if(cutoff && rate && scale) {
					effect_depth_rule={*reinterpret_cast<const float *>(cutoff),*reinterpret_cast<const float *>(rate),*reinterpret_cast<const float *>(scale),true};
					effect_depth_rule.valid=std::isfinite(effect_depth_rule.cutoff) && std::isfinite(effect_depth_rule.rate) &&
						std::isfinite(effect_depth_rule.scale) && effect_depth_rule.cutoff>0 && effect_depth_rule.rate>=0;
				}
			}
			if(!effect_depth_rule.valid) log("native: effect depth producer unavailable; eyes retain game projection bias");
			else log("native: effect depth producer cutoff=%.9g rate=%.9g scale=%.9g",effect_depth_rule.cutoff,effect_depth_rule.rate,effect_depth_rule.scale);
			return nullptr;
		}
#ifdef XI12_SCENE_DEBUG
		static inline FILE *element_census_file=nullptr;
		static inline uint64_t element_census_last=0;
#endif
		static void __fastcall effect_element_matrix(uintptr_t element,void *) {
			reinterpret_cast<void(__thiscall *)(uintptr_t)>(effect_element.builder)(element);
			auto *self=active_scenery_device;
			if(!self) return;
			const auto flags=*reinterpret_cast<const uint32_t *>(element+effect_element.flags);
			const auto *m=reinterpret_cast<const float *>(element+effect_element.matrix);
			const bool billboard=(flags&1) && !(flags&0x1c0); if(billboard) self->look_glow_note(m);   // (the far glow cards, look_glow_world)
			if(billboard) {
				self->effect_billboard_.frame=self->r_.frame;
				self->effect_billboard_.depth_offset=(flags&0x400000)?0:*reinterpret_cast<const float *>(element+0x128);
				for(unsigned r=0;r<3;++r) for(unsigned c=0;c<3;++c) self->effect_billboard_.rotation[r*3+c]=m[r*4+c];
			} else self->effect_billboard_.frame=UINT64_MAX;
#ifdef XI12_SCENE_DEBUG
			// effect-element-census.flag (number of frames): one line per element draw: class (vtable), flags, billboard.
			if(!element_census_file) {
				const auto flag=dll_dir()+L"\\effect-element-census.flag";
				if(GetFileAttributesW(flag.c_str())!=INVALID_FILE_ATTRIBUTES) {
					unsigned frames=1; if(FILE *ff=_wfopen(flag.c_str(),L"r")) { if(fscanf_s(ff,"%u",&frames)!=1) frames=1; fclose(ff); }
					DeleteFileW(flag.c_str());
					element_census_last=self->r_.frame+(std::clamp)(frames,1u,600u)-1;
					element_census_file=_wfopen((dll_dir()+L"\\effect-element-census-"+std::to_wstring(self->r_.frame)+L".txt").c_str(),L"w");
				}
			}
			if(element_census_file) {
				if(self->r_.frame>element_census_last) { fclose(element_census_file); element_census_file=nullptr; }
				else fprintf(element_census_file,"frame %llu element %08x class %08x flags %08x billboard %u pos %.3f %.3f %.3f\n",
					static_cast<unsigned long long>(self->r_.frame),unsigned(element),*reinterpret_cast<const uint32_t *>(element),flags,unsigned(billboard),m[12],m[13],m[14]);
			}
#endif
		}
#ifdef XI12_SCENE_DEBUG
		// Debug: how many effect elements the game creates per frame. Every effect object is
		// allocated through one tiny allocator (cdecl size, extra: forwards size + extra*4 and 3 to the game's heap
		// routine); its entry jumps to this copy, which counts element-sized (0x194) allocations into
		// effect-alloc-census-<frame>.txt for the frames asked by effect-alloc-census.flag, then makes the same call.
		static inline uintptr_t effect_alloc_entry=0, effect_alloc_heap=0;
		static inline uint8_t effect_alloc_saved[5]{};
		static inline FILE *alloc_census_file=nullptr;
		static inline uint64_t alloc_census_last=0, alloc_census_frame=UINT64_MAX;
		static inline unsigned alloc_census_count=0;
		static void *__cdecl effect_alloc(uint32_t size,uint32_t extra) {
			auto *self=active_scenery_device;
			if(self) {
				if(!alloc_census_file) {
					const auto flag=dll_dir()+L"\\effect-alloc-census.flag";
					if(GetFileAttributesW(flag.c_str())!=INVALID_FILE_ATTRIBUTES) {
						unsigned frames=1; if(FILE *ff=_wfopen(flag.c_str(),L"r")) { if(fscanf_s(ff,"%u",&frames)!=1) frames=1; fclose(ff); }
						DeleteFileW(flag.c_str());
						alloc_census_last=self->r_.frame+(std::clamp)(frames,1u,600u)-1; alloc_census_frame=self->r_.frame; alloc_census_count=0;
						alloc_census_file=_wfopen((dll_dir()+L"\\effect-alloc-census-"+std::to_wstring(self->r_.frame)+L".txt").c_str(),L"w");
					}
				}
				if(alloc_census_file) {
					if(self->r_.frame!=alloc_census_frame) {
						fprintf(alloc_census_file,"frame %llu elements %u\n",static_cast<unsigned long long>(alloc_census_frame),alloc_census_count);
						alloc_census_frame=self->r_.frame; alloc_census_count=0;
						if(self->r_.frame>alloc_census_last) { fclose(alloc_census_file); alloc_census_file=nullptr; }
					}
					if(size==0x194) ++alloc_census_count;
				}
			}
			return reinterpret_cast<void *(__cdecl *)(uintptr_t,int)>(effect_alloc_heap)(uintptr_t(size)+uintptr_t(extra)*4,3);
		}
		static void install_effect_alloc_census(const ClientText &t) {
			// The factory's element case: push esi; push 0x194; call allocator; add esp,8; test eax,eax.
			const auto at=t.find("E9 ?? ?? ?? ?? 56 68 94 01 00 00 E8 ?? ?? ?? ?? 83 C4 08 85 C0 0F 84");
			const auto entry=at?t.branch(at+0xb):0;
			if(!entry || !t.matches(entry,"8B 44 24 08 8B 4C 24 04 6A 03 8D 14 81 52 E8 ?? ?? ?? ?? 83 C4 08 C3")) { log("native: effect allocation census unavailable"); return; }
			effect_alloc_heap=t.branch(entry+0xe);
			memcpy(effect_alloc_saved,reinterpret_cast<const void *>(entry),5);
			uint8_t jump[5]{0xE9}; const auto relative=uint32_t(uintptr_t(&effect_alloc)-entry-5); memcpy(jump+1,&relative,4);
			if(game::write_code(entry,jump,5)) { effect_alloc_entry=entry; log("native: effect allocation census at +0x%x",unsigned(entry-uintptr_t(GetModuleHandleW(L"FFXiMain.dll")))); }
		}
		static void remove_effect_alloc_census() {
			if(effect_alloc_entry) { game::write_code(effect_alloc_entry,effect_alloc_saved,5); effect_alloc_entry=0; }
			if(alloc_census_file) { fclose(alloc_census_file); alloc_census_file=nullptr; }
		}
#endif
		// The effect elements' view gate. Each element's per-frame update asks one routine
		// whether to submit the element to the ordering table (to be drawn) this frame. It answers yes, except for
		// elements with flag 0x40000 in +0x10c, which it tests against the GAME camera's frustum (a sphere at the
		// element's origin): outside, the element is not drawn, although it keeps existing and updating. So effects
		// behind the player were missing from the eyes. While the eyes are active (native.effect_view_elements = 1,
			// default) the gate answers yes. Flat mode always retains the original gate. The game's update,
		// emission and timing are untouched. Two call sites (the two update variants), found by pattern and checked.
		static inline uintptr_t element_gate_sites[2]{}, element_gate=0;
		// The original distance getter returns zero behind the game camera, causing op 2e/48 to erase opacity
		// before the submit gate. In VR use that getter's own vector-length helper for either direction;
		// the op's distance thresholds and lifetime rules still run unchanged. Other virtual getters stay original.
		struct EffectDistanceSite { uintptr_t address=0; std::array<uint8_t,7> saved{}; };
		static inline std::array<EffectDistanceSite,2> effect_distance_sites{};
		static inline uintptr_t effect_distance_getter=0,effect_distance_math=0;
		// A zone lamp's flame, glow or crystal (LampRegistry::running_flame) fades by its distance over effect_lamp_far.
		static float __fastcall effect_distance(uintptr_t element,void *) {
			const auto table=*reinterpret_cast<const uintptr_t *>(element);
			const auto getter=*reinterpret_cast<const uintptr_t *>(table+0x44);
			float d;
			if(element_gate_all && getter==effect_distance_getter) {
				const auto math=*reinterpret_cast<const uintptr_t *>(effect_distance_math);
				const auto methods=*reinterpret_cast<const uintptr_t *>(math);
				d=reinterpret_cast<float(__thiscall *)(uintptr_t,const float *)>(*reinterpret_cast<const uintptr_t *>(methods+0x94))(
					math,reinterpret_cast<const float *>(element+0x188));
			} else d=reinterpret_cast<float(__thiscall *)(uintptr_t)>(getter)(element);
			return effect_lamp_far>1.f && LampRegistry::running_flame() ? d/effect_lamp_far : d;
		}
		static const char *discover_effect_distance(const ClientText &t) {
			const auto getter=t.find("D9 81 90 01 00 00 D8 1D ?? ?? ?? ?? DF E0 25 00 41 00 00 75 07 D9 05 ?? ?? ?? ?? C3 A1 ?? ?? ?? ?? 81 C1 88 01 00 00 51 8B C8 8B 10 FF 92 94 00 00 00 C3");
			const auto a=t.find("8B 13 8B CB FF 52 44 D9 54 24 18 D8 1D ?? ?? ?? ?? DF E0 F6 C4 44 7A 0F C7 83 38 01 00 00 00 00 00 00");
			const auto b=t.find("8B 03 8B CB FF 50 44 D9 54 24 18 D8 1D ?? ?? ?? ?? DF E0 F6 C4 44 0F 8B");
			if(!getter || !a || !b) return "element distance getter/call contracts unresolved";
			effect_distance_getter=getter; effect_distance_math=*reinterpret_cast<const uint32_t *>(getter+0x1d);
			effect_distance_sites[0].address=a; effect_distance_sites[1].address=b;
			return nullptr;
		}
		static inline bool element_gate_all=false;
		static inline int element_gate_mode=0;
		static bool __fastcall effect_element_gate(uintptr_t element,void *) {
#ifdef XI12_SCENE_DEBUG
			if(element_census_file && active_scenery_device) fprintf(element_census_file,"frame %llu update %08x class %08x flags %08x opacity %.5g hidden %u lifetime %.5g sort %.5g pos %.4f %.4f %.4f\n",
				static_cast<unsigned long long>(active_scenery_device->r_.frame),unsigned(element),*reinterpret_cast<const uint32_t *>(element),*reinterpret_cast<const uint32_t *>(element+0x10c),
				*reinterpret_cast<const float *>(element+0x138),unsigned(*reinterpret_cast<const uint8_t *>(element+0x17a)),
				*reinterpret_cast<const float *>(element+0x110),*reinterpret_cast<const float *>(element+0x12c),
				*reinterpret_cast<const float *>(element+0x188),*reinterpret_cast<const float *>(element+0x18c),*reinterpret_cast<const float *>(element+0x190));
#endif
			if(element_gate_all) return true;
			return reinterpret_cast<bool(__thiscall *)(uintptr_t)>(element_gate)(element);
		}
		static const char *discover_element_gate(const ClientText &t) {
			const auto a=t.find("8B CE E8 ?? ?? ?? ?? 84 C0 74 07 8B CE E8 ?? ?? ?? ?? 5F 5E 32 C0");
			const auto b=t.find("8B CE E8 ?? ?? ?? ?? 84 C0 74 07 8B CE E8 ?? ?? ?? ?? 32 C0 5E C3");
			if(!a || !b) return "element update's gate calls not found";
			const auto gate=t.branch(a+2);
			if(!gate || t.branch(b+2)!=gate || t.branch(a+0xd)!=t.branch(b+0xd)) return "element gate calls disagree";
			if(!t.matches(gate,"83 EC 18 56 8B F1 8A 86 79 01 00 00 84 C0") || !t.matches(gate+0x4a,"8B 86 0C 01 00 00 C1 E8 12 A8 01"))
				return "element view gate not matched";
			element_gate=gate; element_gate_sites[0]=a+2; element_gate_sites[1]=b+2;
			return nullptr;
		}
		// The effect system's view-box test. A generator out of the
		// game camera's view leaves its op stream for the frame and does not emit, so its elements run out and effects
		// behind the player do not exist; an element op with the same test hides its element. The test is the game
		// camera's frustum (its planes include the far plane, so view and distance are one test). While the eyes are
		// active (native.effect_view_generators = 1, default), a "not in view" from the game becomes "in
		// view" when the box's origin (the matrix translation, in game-camera space) lies within the game camera's far
		// distance: only the view part is lifted, the distance part still applies, and every other generator condition
		// is the game's own. The generator interpreter starts no sound or script; nothing server-visible depends on it.
		static inline uintptr_t view_box_sites[2]{}, view_box=0;
		static inline bool view_box_all=false;
		static inline int view_box_mode=0;
		static inline float camera_far_=0;
		static bool __cdecl effect_view_box(const float *matrix,const void *box,uint32_t flag,void *occlusion) {
			const bool game=reinterpret_cast<bool(__cdecl *)(const float *,const void *,uint32_t,void *)>(view_box)(matrix,box,flag,occlusion);
			const float d=matrix?std::sqrt(matrix[12]*matrix[12]+matrix[13]*matrix[13]+matrix[14]*matrix[14]):-1.f;
			const bool answer=game || (view_box_all && matrix && camera_far_>0 && d<=camera_far_);
#ifdef XI12_SCENE_DEBUG
			if(element_census_file && active_scenery_device) fprintf(element_census_file,"frame %llu viewbox caller %08x game %u answer %u distance %.2f far %.2f\n",
				static_cast<unsigned long long>(active_scenery_device->r_.frame),unsigned(uintptr_t(_ReturnAddress())),unsigned(game),unsigned(answer),d,camera_far_);
#endif
			return answer;
		}
		static const char *discover_view_box(const ClientText &t) {
			const auto a=t.find("80 E1 01 51 8B CB E8 ?? ?? ?? ?? 50 55 E8 ?? ?? ?? ?? 8B 6C 24 28 83 C4 10 84 C0");
			const auto b=t.find("6A 01 68 ?? ?? ?? ?? 57 E8 ?? ?? ?? ?? 83 C4 10 84 C0 0F 85");
			if(!a || !b) return "view-box test calls not found";
			const auto target=t.branch(a+0xd);
			if(!target || t.branch(b+8)!=target) return "view-box test calls disagree";
			if(!t.matches(target,"A1 ?? ?? ?? ?? 83 EC 10 8B 0D ?? ?? ?? ?? D9 80 C4 0D 00 00 56 05 10 0B 00 00"))
				return "view-box test not matched";
			view_box=target; view_box_sites[0]=a+0xd; view_box_sites[1]=b+8;
			return nullptr;
		}
		bool effect_billboard_draw() const {
			if(effect_billboard_.frame!=r_.frame) return false;
#ifdef XI12_SCENE_DEBUG
			if(scenery_ && scenery_->inspection.effect_billboards==0) return false;
#endif
			const float *w=&xf_[10]._11;
			for(unsigned r=0;r<3;++r) for(unsigned c=0;c<3;++c) if(w[r*4+c]!=effect_billboard_.rotation[r*3+c]) return false;
			return true;
		}
#include "effect_distortion.inl"
#include "effect_batches.inl"
#include "effect_full_distortion.inl"
#include "effect_screen.inl"
#include "effect_history.inl"
#include "effect_crossfade.inl"
#include "effect_viewspace.inl"
#ifdef XI12_ACTOR_HANDOFF
#include "eye_halos.inl"
#include "eye_flares.inl"
#endif
#include "effect_dispatch.inl"
#include "look_frame.inl"
#include "look_motion.inl"
#include "look_shift.inl"
#include "look_helper.inl"
#include "effect_lights.inl"
#include "named_lights.inl"   // (A's fork)
#include "look_eyes.inl"
		static void __fastcall state_pass(uintptr_t renderer,void *) {
			scene_state_passes.fetch_add(1,std::memory_order_release);
			reinterpret_cast<void(__thiscall *)(uintptr_t)>(state_pass_routine)(renderer);
		}
		template<bool Fixed> static void original_instance(uintptr_t renderer,uintptr_t table,uintptr_t placement,int parent,uintptr_t site) {
			auto &self=*active_scenery_device; auto &s=*self.scenery_;
			const auto object=s.registry.placement_object(placement);
			const bool previous=s.original_covered;
			const bool previous_eye=s.original_eye_covered;
			s.original_covered=object && (!parent || object->moving) && s.color.covers(s.registry,*object) &&
				(!s.registry.view_requested || s.registry.selected_for_view(*object,0));
			s.original_eye_covered=object && (!parent || object->moving) && s.color.covers_eye(s.registry,*object) &&
				(!s.registry.view_requested || (s.registry.view_eye_ready[0] && s.registry.view_eye_ready[1] &&
				 s.registry.selected_for_view(*object,1) && s.registry.selected_for_view(*object,2)));
#ifdef XI12_SCENE_DEBUG
			// Nested calls (a piece drawn from inside another piece's call) restore the outer piece afterwards.
			const auto placement_before=s.original_placement;
			s.original_placement=placement;
			auto &census=s.inspection;
			if(census.original_frame!=self.r_.frame) {census.original_instances.clear();census.original_frame=self.r_.frame;}
			const auto census_previous=census.original_current;
			census.original_current=census.original_instances.size();
			{
				const char *why="owned",*detail="";
				if(parent && !(object && object->moving)) why="moving-zone transform";
				else if(!object) why="not in registry";
				else if(object->admission==SceneryAdmission::Dormant) why="dormant";
				else if(object->admission==SceneryAdmission::NotScenery || object->hidden || !object->transform_frame) why="hidden or no transform";
				else {
					for(const auto &a:object->lods) {
						if(!a || !a->covered) {why="model not read";detail=a?a->reason:"missing level of detail";break;}
					}
					if(!strcmp(why,"owned")) {
						const auto input=s.registry.area_inputs.find(object->area);
						if(!object->local_lights_ready) why="lamp light not resolved";
						else if(input==s.registry.area_inputs.end() || !input->second.ready) why="area light not ready";
						else if(!s.original_covered) why="not selected by owned view";
					}
				}
				census.original_instances.push_back({placement,why,detail,0,0,parent!=0,Fixed,site});
			}
			if(s.registry.view_compare) {++s.registry.view_native_instances; if(!parent && object && object->admission==SceneryAdmission::Ordinary && s.color.covers(s.registry,*object)) s.registry.compare_native_instance(placement); }
#endif
			const bool watch_lamps=!Fixed && !parent && object && object->inherits_lamp && renderer==s.registry.renderer;
			const auto drawn_before=watch_lamps?s.registry.drawn_count():0;
#ifdef XI12_SCENE_DEBUG
			++census.original_depth;
			if(self.dump_) fprintf(self.dump_,"> %s call %lx placement %u depth %u covered %u at draw %u stack %p\n",Fixed?"fixed-list":"scenery",
				static_cast<unsigned long>(site-5-uintptr_t(GetModuleHandleW(L"FFXiMain.dll"))),unsigned(placement),census.original_depth,unsigned(s.original_covered),self.dump_draws_,_AddressOfReturnAddress());
#endif
			if constexpr(Fixed) {
				using Draw=void(__thiscall *)(uintptr_t,uintptr_t,uintptr_t);
				reinterpret_cast<Draw>(s.registry.layout.fixed.routine)(renderer,table,placement);
			} else {
				using Draw=void(__thiscall *)(uintptr_t,uintptr_t,uintptr_t,int);
#ifdef XI12_SCENE_DEBUG
				// Ride-zone diagnosis: the placement's own matrix against the world matrix the game draws it with.
				// A few calls per scene epoch, moving-zone (parent) calls and ordinary ones as the control.
				static uint64_t ride_epoch=UINT64_MAX, ride_sample_frame=UINT64_MAX; static unsigned ride_logged[2]{};
				if(ride_epoch!=s.registry.epoch) {ride_epoch=s.registry.epoch;ride_logged[0]=ride_logged[1]=0;}
				const unsigned ride_kind=parent?1:0;
				const bool ride_sample=parent && self.r_.frame%300==0 && ride_sample_frame!=self.r_.frame;
				const bool ride_log=ride_logged[ride_kind]<6 || ride_sample; if(ride_sample) ride_sample_frame=self.r_.frame;
				D3DMATRIX ride_before{}; if(ride_log) ride_before=self.xf_[10];
#endif
				// Before the discovered moving-zone matrix is used, confirm once against the game's own draw: the world
				// matrix its routine sets for a moving piece must equal placement x that matrix.
				const bool validate=parent && s.registry.moving_transform && !s.registry.moving_validated;
				D3DMATRIX validate_before{}; if(validate) validate_before=self.xf_[10];
				reinterpret_cast<Draw>(s.registry.scenery_layout.instance)(renderer,table,placement,parent);
				if(validate && memcmp(&validate_before,&self.xf_[10],sizeof validate_before)) {
					DirectX::XMFLOAT4X4 world,moving,expected;
					memcpy(&world,reinterpret_cast<const void *>(placement+s.registry.layout.placement_world),64);
					memcpy(&moving,reinterpret_cast<const void *>(renderer+s.registry.moving_transform),64);
					DirectX::XMStoreFloat4x4(&expected,DirectX::XMLoadFloat4x4(&world)*DirectX::XMLoadFloat4x4(&moving));
					const float *e=&expected._11,*g=&self.xf_[10]._11; float err=0;
					for(unsigned k=0;k<16;++k) err=(std::max)(err,std::fabs(e[k]-g[k])/(std::max)(1.f,std::fabs(g[k])));
					s.registry.moving_validated=err<1e-3f?1:-1;
					log(s.registry.moving_validated>0?"native: moving-zone transform confirmed against the game's own draw (relative difference %.3g); moving pieces owned from the next frame"
						:"native: moving-zone transform does not reproduce the game's draw (relative difference %.3g); moving pieces stay on the game's path",err);
				}
#ifdef XI12_SCENE_DEBUG
				if(ride_log && memcmp(&ride_before,&self.xf_[10],sizeof ride_before)) {
					++ride_logged[ride_kind];
					D3DMATRIX pw; memcpy(&pw,reinterpret_cast<const void *>(placement+s.registry.layout.placement_world),sizeof pw); const auto &dw=self.xf_[10];
					log("native: ride diag epoch=%llu frame=%llu parent=%d placement=%08x placement_world=[%.4g %.4g %.4g | %.4g %.4g %.4g | %.4g %.4g %.4g | %.4g %.4g %.4g] drawn_world=[%.4g %.4g %.4g | %.4g %.4g %.4g | %.4g %.4g %.4g | %.4g %.4g %.4g]",
						s.registry.epoch,self.r_.frame,parent,unsigned(placement),pw._11,pw._12,pw._13,pw._21,pw._22,pw._23,pw._31,pw._32,pw._33,pw._41,pw._42,pw._43,
						dw._11,dw._12,dw._13,dw._21,dw._22,dw._23,dw._31,dw._32,dw._33,dw._41,dw._42,dw._43);
					if(parent && object) {
						// Our registry's matrix for this piece (this frame) against what the game drew it with.
						const float *ours=&object->world._11; const float *game=&dw._11; float err=0;
						for(unsigned k=0;k<16;++k) err=(std::max)(err,std::fabs(ours[k]-game[k]));
						log("native: ride check frame=%llu placement=%08x moving=%d registry_vs_drawn_max_diff=%.4g",self.r_.frame,unsigned(placement),int(object->moving),err);
					}
				}
#endif
			}
			if(watch_lamps && s.registry.drawn_count()!=drawn_before) s.registry.observe_lamp_slots(placement);
#ifdef XI12_SCENE_DEBUG
			if(self.dump_) fprintf(self.dump_,"< placement %u at draw %u\n",unsigned(placement),self.dump_draws_);
            static const bool trace_eye_depth=cfg_int("native.vr_visibility_trace",0)!=0;
            if(trace_eye_depth && self.r_.frame<=12000 && census.original_current<census.original_instances.size()) {
                const auto &visit=census.original_instances[census.original_current];
                if(visit.passed || !s.original_eye_covered)
                    log("native: eye native scenery visit frame=%llu placement=%08x passed=%u suppressed=%u eye_covered=%u",
                        self.r_.frame,unsigned(placement),visit.passed,visit.suppressed,unsigned(s.original_eye_covered));
            }
			s.original_placement=placement_before; --census.original_depth;
			census.original_current=census_previous;
#endif
			s.original_covered=previous;
			s.original_eye_covered=previous_eye;
		}
		void prepare_owned_snapshot(const ZoneLight &light) {
			auto &s=*scenery_; if(!s.enabled) return;
#ifdef XI12_SCENE_ACTOR_POSE
            s.registry.invisible_eye_body = invisible_eye_body_enabled();
#endif
            if(s.material_frame!=r_.frame) {
                D3D12_SAMPLER_DESC samplers[2]; sampler_desc(0,samplers[0]); sampler_desc(1,samplers[1]);
                s.color.material_state(samplers);s.material_frame=r_.frame;
                static uint64_t said_epoch=UINT64_MAX; static unsigned said=0;   // what the game's scenery sampler is (the 16x rule needs mips)
                if(said_epoch!=s.registry.epoch && said<8) {
                    said_epoch=s.registry.epoch; ++said;
                    const DWORD *t=tss_[0];
                    log("native: scenery sampler: min %lu mag %lu mip %lu, max anisotropy %lu, lod bias %g, max mip level %lu (16x %s)",
                        t[D3DTSS_MINFILTER],t[D3DTSS_MAGFILTER],t[D3DTSS_MIPFILTER],t[D3DTSS_MAXANISOTROPY],double(f32(t[D3DTSS_MIPMAPLODBIAS])),
                        t[D3DTSS_MAXMIPLEVEL],look_used_.aniso ? "on" : "off");
                }
            }
            s.color.aniso(look_used_.aniso!=0);
            if(s.snapshot_frame==r_.frame) return;
            HitchScope hitch_snapshot(g_hitch.snapshot);
            scene_wind_.hold(look_used_.view==ViewTruth);   // (the true picture adds its frames up: the wind stands still)
            scene_wind_.prepare_scene(light);
			{ HitchScope hitch(g_hitch.registry); s.registry.begin_guarded(&light,r_.frame); } s.snapshot_frame=r_.frame;
#ifdef XI12_SCENE_DEBUG
            // Loading-frame evidence only: three same-frame pairs after each full resource snapshot.
            // Synchronous image readbacks are deliberately excluded from cost runs.
            static const bool loading_pairs=cfg_int("native.scene_loading_pairs",0)!=0;
            if(loading_pairs) {
                static uint64_t pass=UINT64_MAX;static unsigned remaining=0;
                if(pass!=s.registry.full_passes) {pass=s.registry.full_passes;remaining=3;}
                if(remaining) {--remaining;s.inspection.capture_pair=true;}
            }
#endif
		}
#ifdef XI12_SCENE_DEBUG
		// The pair image starts as the game's picture is now (its clear and sky, before any scenery).
		void begin_pair(Image &color,Image &depth,bool picture_ours,const DirectX::XMFLOAT4X4 &vp,const DirectX::XMFLOAT3 &eye,
			const ZoneLight &light,const DirectX::XMFLOAT4X4 &view) {
			auto &s=*scenery_; if(s.pair_frame==r_.frame) return;
			if(!s.comparison.res || s.comparison.width!=color.real_width() || s.comparison.height!=color.real_height() || s.comparison.format!=color.format ||
			   !s.comparison_depth.res || s.comparison_depth.width!=depth.real_width() || s.comparison_depth.height!=depth.real_height() || s.comparison_depth.format!=depth.format) {
				s.comparison.destroy(this); s.comparison_depth.destroy(this);
				if(!s.comparison.create(this,color.real_width(),color.real_height(),1,1,D3DUSAGE_RENDERTARGET,color.format,D3DPOOL_DEFAULT,false) ||
				   !s.comparison_depth.create(this,depth.real_width(),depth.real_height(),1,1,D3DUSAGE_DEPTHSTENCIL,depth.format,D3DPOOL_DEFAULT,false)) return;
			}
			copy_image(color,s.comparison); copy_image(depth,s.comparison_depth);
			s.pair_frame=r_.frame; s.pair_holds_original=picture_ours;
			if(!picture_ours) s.color.render(s.registry,s.comparison,s.comparison_depth,vp,eye,&light,view,&shadows_);
			dirty_|=DIRTY_RT;
		}
#endif
		void begin_owned_scenery(const ZoneLight &light) {
			if(!scenery_) return;
			effect_view_all=effect_view_site && effect_view_mode!=0 && stereo_.mode;
			element_gate_all=element_gate && element_gate_mode!=0 && stereo_.mode;
			view_box_all=view_box && view_box_mode!=0 && stereo_.mode;
			effect_lamp_far=look_used_.look ? look_used_.lamps_far : 1.f;
			scenery_->registry.lamp_pieces=effect_lamp_far>1.f;
			scenery_->registry.lamp_glass_on=look_used_.look && look_used_.lamps_own && look_used_.lamps_body;   // (lamps_body: a lantern's glass lit evenly)
#ifdef XI12_SCENE_DEBUG
			if(scenery_ && scenery_->inspection.effect_generators>=0)
				view_box_all=view_box && stereo_.mode && scenery_->inspection.effect_generators==1;
#endif
			auto &s=*scenery_;
#ifdef XI12_SCENE_DEBUG
			// Ride-zone diagnosis: which early exit stops our picture, logged once per scene epoch and reason.
			static uint64_t exit_epoch=UINT64_MAX; static unsigned exit_mask=0;
			const auto note_exit=[&](unsigned bit,const char *why){ if(exit_epoch!=s.registry.epoch){exit_epoch=s.registry.epoch;exit_mask=0;} if(!(exit_mask&bit)){exit_mask|=bit;log("native: ride diag epoch=%llu owned picture skipped: %s",s.registry.epoch,why);} };
			if(s.enabled && !light.player) note_exit(1,"no player in zone light");
#endif
			if(!s.enabled || !light.player || s.rendered_frame==r_.frame || !rt_ || !ds_ || rt_->subresource() || ds_->subresource()) return;
			prepare_owned_snapshot(light);   // also prepares the scene wind, once per frame
#ifdef XI12_SCENE_DEBUG
			if(s.registry.view_requested && !s.registry.view_ready) note_exit(2,"view selection not ready");
#endif
			if(s.registry.view_requested && !s.registry.view_ready) return;
			// Our scenery goes straight into the game's own picture and depth buffer, at the point where the game's own
			// scenery would start: after its clear and its sky (the sky tests depth but never writes it). Everything the
			// game draws afterwards, including its occlusion tests, sees our scenery's depth as it saw its own.
			auto &color=*rt_->img; auto &depth=*ds_->img;
			if(!color.res || !depth.res || depth.width<color.width || depth.height<color.height ||
			   depth.real_width()<color.real_width() || depth.real_height()<color.real_height()) return;
			s.reference=rt_;
			proxy_stale_=true; proxy_why_=4;   // our scenery is about to write the world depth
			r_.ensure_open();
			if(r_.frame_times) r_.frame_times->gpu_mark(r_.list,FrameTimes::ColorBegin);
			DirectX::XMFLOAT4X4 view,projection,vp; memcpy(&view,&xf_[0],64); memcpy(&projection,&xf_[1],64);
			DirectX::XMStoreFloat4x4(&vp,DirectX::XMLoadFloat4x4(&view)*DirectX::XMLoadFloat4x4(&projection));
			DirectX::XMFLOAT3 eye; DirectX::XMStoreFloat3(&eye,DirectX::XMMatrixInverse(nullptr,DirectX::XMLoadFloat4x4(&view)).r[3]);
			if(s.registry.view_requested) {
				s.registry.view_main_eye=eye;s.registry.view_main_list=s.registry.camera_list(eye);
				s.registry.view_eye_ready[0]=s.registry.view_eye_ready[1]=false;
			}
			s.color.fog_state(rs_[D3DRS_FOGENABLE]!=0);
			s.color.fill_state(game_fill_==D3DFILL_WIREFRAME);
#ifdef XI12_ACTOR_HANDOFF
            s.main_view=view; s.main_projection=projection;
#endif
#ifdef XI12_SCENE_DEBUG
			s.color.trace_draws(dump_);
#endif
			// In the headset nobody sees the flat owned-scenery image. Skip that pass and let the flat window show the
			// game's own picture; the eyes below still get the owned scenery.
			static const bool lean_allowed=cfg_int("native.vr_lean_scenery",1)!=0;
			s.vr_lean=lean_allowed && stereo_.mode && stereo_.producer.active();
			bool draw_flat=!s.vr_lean;
#ifdef XI12_SCENE_DEBUG
			// Comparison views: the game's own scenery (it draws into these buffers itself), only what the game still
			// draws (ours hidden, its covered draws still suppressed), or a rejected frame (the game's own scenery stays).
			if(s.inspection.original_color || s.inspection.game_only || s.inspection.reject_owned_frame) draw_flat=false;
			if(s.inspection.game_only && !s.vr_lean) s.color.select_main(s.registry,vp,eye);
#endif
#ifdef XI12_SCENE_DEBUG
			if(s.inspection.capture_pair && (jitter_now_[0] || jitter_now_[1] || mip_bias_now_)) {   // its halves would not match
				s.inspection.capture_pair=false;
				log("native: inspection: a pair capture is refused while the camera shift or the texture bias is on (/look jitter off and /look mipbias off first)");
			} else if(s.inspection.capture_pair) begin_pair(color,depth,draw_flat,vp,eye,light,view);
#endif
			HitchScope hitch_scenery(g_hitch.scenery);
			if(draw_flat && !look_in_eyes() && motion_records()) {   // what moved, recorded at its draw
				motion_sink_.moving(s.registry.moving_world);
				s.color.motion(&motion_sink_);
			}
			// the ray-traced sun: the term and our depth beside the colour, and with our own sun light its surface.
			D3D12_CPU_DESCRIPTOR_HANDLE sun_targets[4]{};
			if(draw_flat && !look_in_eyes() && look_sun_frame(s.registry,eye,light,color,sun_targets))
			{
				s.color.rock_soft(look_used_.rock_soft); s.color.night(night_ambient_,night_moon_);
				s.color.material_maps(look_used_.material_maps,material_pack_dir(),look_used_.material_check!=0);
				s.color.sun_targets(sun_targets,look_used_.sun_cutouts!=0,look_used_.view==ViewSunOnly,look_used_.sun_rock==RockFlat,look_used_.sun_darkness,
					look_used_.game_light!=0,1.f-look_used_.paint_shade,sun_all_on_,sun_fixed_kept_,
					sun_fixed_kept_ ? look_used_.lamps_indoor_light : 1.f,sun_areas_);
				s.color.sun_shape(sun_fade_,sun_ray_shaped_ ? sun_ray_ : nullptr);
				s.color.sun_lamp_points(&frame_lamp_lookup_,lamps_marked_);
				s.color.sun_paint(sun_targets_.paint(r_.frame) ? sun_targets_.paint_view() : D3D12_CPU_DESCRIPTOR_HANDLE{});
			}
			const bool rendered=!draw_flat || s.color.render(s.registry,color,depth,vp,eye,&light,view,&shadows_,look_main_shift());
			s.color.sun_targets(nullptr);
			s.color.sun_shape(1.f,nullptr);
			s.color.bounce(nullptr);   // (look_sun_frame set it for this draw)
			s.color.motion(nullptr);
			if(r_.frame_times) r_.frame_times->gpu_mark(r_.list,FrameTimes::ColorEnd);
#ifdef XI12_SCENE_DEBUG
			if(rendered && !s.inspection.reject_owned_frame) s.rendered_frame=r_.frame;
#else
			if(rendered) s.rendered_frame=r_.frame;
#endif
#ifdef XI12_SCENE_DEBUG
			s.color.trace_draws(nullptr);
#endif
			unsigned eyes_drawn=0;
			// The look in the headset (look_eyes.inl): the frame's sun and light work for both eyes, and each eye's pictures.
			const bool eye_look=s.vr_lean && look_in_eyes() && s.rendered_frame==r_.frame && eyes_scenery_begin(s.registry,light);
			if(stereo_.mode && s.rendered_frame==r_.frame) {
				VertexDecl scene_decl{};
				if(prepare_stereo_target(scene_decl)) {
					D3DMATRIX room; stereo_.set_camera_basis(xf_[0],vr_camera_.room_from_view(room)?&room:nullptr);
					stereo_.set_projection(xf_[1],xf_[1]);
#ifdef XI12_ACTOR_HANDOFF
                    DirectX::XMFLOAT3 fade_eyes[2];stereo_.scenery_eye_centers(xf_[0],fade_eyes);
                    actor_view_fade_head(s.registry,r_.frame,{(fade_eyes[0].x+fade_eyes[1].x)*.5f,
                        (fade_eyes[0].y+fade_eyes[1].y)*.5f,(fade_eyes[0].z+fade_eyes[1].z)*.5f});
#endif
					// (on the main list, as the eyes' scenery: it runs before the eye list's pending draws, which stay outside)
					if(r_.frame_times) {r_.ensure_open();r_.frame_times->gpu_mark(r_.list,FrameTimes::EyeSceneryBegin);}
					for(unsigned i=0;i<2;++i) {
						SceneryTarget target;
						if(!stereo_.scenery_view(i,xf_[0],target,view,projection)) continue;
						DirectX::XMStoreFloat4x4(&vp,DirectX::XMLoadFloat4x4(&view)*DirectX::XMLoadFloat4x4(&projection));
						DirectX::XMStoreFloat3(&eye,DirectX::XMMatrixInverse(nullptr,DirectX::XMLoadFloat4x4(&view)).r[3]);
						if(s.registry.view_requested) {s.registry.view_eye[i]=eye;s.registry.view_eye_list[i]=s.registry.camera_list(eye);}
						if(eye_look) { eyes_camera(i,view); eyes_scenery_eye(s.color,i,true); target.mip_bias=eye_mip_bias_; }
						const bool eye_rendered=s.color.render(s.registry,target,vp,eye,&light,view,&shadows_);
						if(eye_look) eyes_scenery_eye(s.color,i,false);
						if(s.registry.view_requested)s.registry.view_eye_ready[i]=eye_rendered;
						if(eye_rendered) { ++stereo_.eye_commands; ++eyes_drawn; }
#ifdef XI12_ACTOR_HANDOFF
                        if(eye_visibility_) {
                            // The native query emits D3D8 draws; scenery left its own graphics root bound.
                            invalidate_owned_state();
                            eye_visibility_->begin(s.registry);Image eye_depth;
                            if(stereo_.visibility_depth(i,eye_depth)) {
                                eye_visibility_->eye(i,eye_depth,target.width,target.height,view,projection);
                                // Path tracing: the first glowing body's ring takes this eye's picture before effects
                                // (look_glow_before), so the bodies without a ring go first: drawn after it they were left
                                // out of that picture, and the last step laid them over their traced light as effects.
                                const bool rings_last=look_traced_wanted();
                                for(unsigned pass=0;pass<(rings_last?2u:1u);++pass)
                                for(const auto *actor:eye_visibility_->ordered()) {
                                    if(rings_last && (ActorHandoff::scene_aura(uint32_t(actor->actor)).definition!=0)!=(pass==1)) continue;
                                    eye_condition(nullptr);
                                    const auto &answer=eye_visibility_->test(*actor);
                                    if(answer.state==CharacterEyeAnswer::Hidden) {
                                        s.actor_color.render_eye_actor(s.registry,actor->actor,target,view,projection,true);
                                        continue;
                                    }
                                    eye_condition(&answer);
                                    if(s.actor_color.render_eye_actor(s.registry,actor->actor,target,view,projection))++stereo_.eye_commands;
                                }
                                eye_condition(nullptr);
                            }
                        } else if(s.actor_color.render(s.registry,target,view,projection)) ++stereo_.eye_commands;
#endif
					}
					if(r_.frame_times) {r_.ensure_open();r_.frame_times->gpu_mark(r_.list,FrameTimes::EyeSceneryEnd);}
				}
			}
			if(s.vr_lean && eyes_drawn!=2) s.rendered_frame=UINT64_MAX;   // the game's own scenery draws stay in the eyes
			if(eye_look && eyes_drawn==2) eyes_frame_=r_.frame;
			invalidate_owned_state();
		}


		void log_pipeline_stats()
		{
			environment_.log_stats();
			shadows_.log_stats(sun_actor_draws_);
			if (environment_installed_)
				log("native: sun/moon receiver draws=%llu terrain=%llu", sun_moon_receiver_draws_, sun_moon_terrain_draws_);
			if (stereo_.mode || stereo_.producer.configured())
				log("native: stereo frame %llu mode=%u fixed=%llu translated=%llu native_actor=%llu eye_commands=%llu reference_commands=%llu staged_skips=%llu eye_list=%u eye_flushes=%llu submits=%llu",
					r_.frame, stereo_.mode, stereo_.fixed_draws, stereo_.translated_draws, stereo_.actor_draws,
					stereo_.eye_commands, stereo_.reference_commands, stereo_.staged_skips, unsigned(r_.eye_enabled), r_.stats_eye_flushes, r_.stats_submits);
			stereo_.producer.log_stats();
			vr_camera_.log_stats();
			if (vr_labels_installed_ || vr_ui_enabled_)
				log("native: VR overlay frame=%llu anchors=%llu name_scopes=%llu damage_scopes=%llu label_draws=%llu panel_draws=%llu unsupported_blends=%llu eye_label_runs=%llu eye_label_draws=%llu",
					r_.frame, vr_labels_.anchors, vr_labels_.scopes - vr_labels_.damage_scopes, vr_labels_.damage_scopes, stereo_.label_commands,
					stereo_.panel_commands, vr_ui_unsupported_blends_, eye_label_flushes_, eye_labels_drawn_);
            if(vr_cursor_installed_) log("native: VR cursor anchors=%llu card_draws=%llu object_anchors=%llu",vr_cursor_.anchors,vr_cursor_.draws,vr_cursor_.object_anchors);
            if(vr_ui_enabled_)log("native: VR backbuffer overlay draws=%llu, panel draws outside any window=%llu",vr_ui_overlay_draws_,vr_ui_outside_draws_);
			log("native: UI batches enabled=%d quads=%llu batches=%llu", ui_batch_,
				static_cast<unsigned long long>(ui_quads_), static_cast<unsigned long long>(ui_batches_));

			log("native: frame %llu: %zu PSOs (%.0f ms creating), %llu shaders compiled (%.0f ms) + %llu from the cache; %llu submits, %llu readback waits; "
				"upload ring full: %llu waits for older lists, %llu pieces from slices, %llu lists ended",
				static_cast<unsigned long long>(r_.frame), pipe_.pso_count(), pipe_.pso_ms, static_cast<unsigned long long>(pipe_.compiled),
				pipe_.compile_ms, static_cast<unsigned long long>(pipe_.from_disk), static_cast<unsigned long long>(r_.stats_submits),
				static_cast<unsigned long long>(r_.stats_readback_waits), static_cast<unsigned long long>(r_.stats_upload_waits),
				static_cast<unsigned long long>(r_.stats_upload_slices), static_cast<unsigned long long>(r_.stats_upload_ends));
			// memory: leaks show up as growth here across zone changes
			PROCESS_MEMORY_COUNTERS_EX pm = {};
			pm.cb = sizeof(pm);
			GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS *>(&pm), sizeof(pm));
			log("native: frame %llu: readbacks %llu, %.1f us and %.1f KB each on average (spin %d us); %llu frames had one; since the last"
				" line the frame that waited longest waited %.1f ms over %llu readbacks",
				static_cast<unsigned long long>(r_.frame), static_cast<unsigned long long>(r_.stats_readback_waits),
				r_.stats_readback_waits ? r_.stats_readback_us / r_.stats_readback_waits : 0.0,
				r_.stats_readback_waits ? r_.stats_readback_bytes / 1024.0 / r_.stats_readback_waits : 0.0, r_.spin_us,
				static_cast<unsigned long long>(r_.stats_wait_frames), r_.stats_wait_worst_us / 1000.0,
				static_cast<unsigned long long>(r_.stats_wait_worst_count));
			r_.stats_wait_worst_us = 0; r_.stats_wait_worst_count = 0;
			UINT arena_blocks = 0;
			UINT64 arena_reserved = 0, arena_used = 0;
			r_.buffer_stats(arena_blocks, arena_reserved, arena_used);
			// The 32-bit game's address space (2 GB, or 4 GB when its program is large-address-aware): what is left for zone data.
			MEMORYSTATUSEX vm{}; vm.dwLength = sizeof vm; GlobalMemoryStatusEx(&vm);
			log("native: frame %llu: memory %llu MB private, %llu MB video; %lld textures/surfaces, %lld buffers, %zu shaders, %zu state blocks; buffer memory %.1f of %llu MB in %u blocks, %llu renamed; address space %llu of %llu MB free",
				static_cast<unsigned long long>(r_.frame), static_cast<unsigned long long>(pm.PrivateUsage >> 20),
				static_cast<unsigned long long>(r_.gpu_bytes() >> 20), static_cast<long long>(r_.live_images),
				static_cast<long long>(r_.live_buffers), shaders_.size(), blocks_.size(), arena_used / 1048576.0,
				static_cast<unsigned long long>(arena_reserved >> 20), arena_blocks, static_cast<unsigned long long>(r_.stats_buffer_renames),
				vm.ullAvailVirtual >> 20, vm.ullTotalVirtual >> 20);
		}

#ifdef XI12_ACTOR_HANDOFF
        bool has_sun_actor_casters() const { return shadows_.actor_caster(); }
        // native.m1_scenery and native.m1_actor_all both on (support switches): our bodies, and every hook they need.
        bool bodies_on() const { return bodies_on_; }
        bool bodies_on_ = false;

#endif

		HRESULT STDMETHODCALLTYPE GetBackBuffer(UINT i, D3DBACKBUFFER_TYPE, IDirect3DSurface8 **pp) override
		{
			if (!pp || i != 0 || !backbuffer_) return D3DERR_INVALIDCALL;
			backbuffer_->AddRef();
			*pp = backbuffer_;
			return D3D_OK;
		}
		// The screen as it is shown, into the reader's system-memory surface (a screenshot). D3D8 hands back the whole
		// screen: here the window's last picture, where the window is on it.
		HRESULT STDMETHODCALLTYPE GetFrontBuffer(IDirect3DSurface8 *dst8) override {
#ifdef XI12_SCENE_DEBUG
			if (dump_) fprintf(dump_, "frontbuffer read\n");
#endif
			flush_ui();
			auto *dst = static_cast<Surface8 *>(dst8);
			std::vector<uint8_t> pixels; UINT w = 0, h = 0;
			if (!dst || !backbuffer_ || !read_pixels(*backbuffer_->img, pixels, w, h))
				return D3DERR_INVALIDCALL;
			POINT at = {};
			ClientToScreen(r_.hwnd, &at);
			return paste_pixels(pixels, w, h, w, h, RECT{ 0, 0, LONG(w), LONG(h) }, dst, at) ? D3D_OK : D3DERR_INVALIDCALL; }

		// A picture as it is on the graphics card, for a reader that wants it in system memory: its pixels at its real size,
		// four bytes each (B G R A), rows top down. (A render target keeps no CPU copy to copy from.)
		bool read_pixels(Image &source, std::vector<uint8_t> &pixels, UINT &w, UINT &h)
		{
			if (!source.res || (source.format != D3DFMT_A8R8G8B8 && source.format != D3DFMT_X8R8G8B8))
				return false;
			Image copy; copy.res = source.res; copy.state = source.state; copy.format = source.format;
			copy.width = w = source.real_width(); copy.height = h = source.real_height();
			copy.shadow.resize(1); copy.shadow[0].resize(size_t(w) * h * 4);
			r_.ensure_open(); copy.readback(this, 0); source.state = copy.state; r_.release_later(copy.rb);
			pixels = std::move(copy.shadow[0]);
			static bool logged = false;
			if (!logged) { logged = true; log("native: a picture read back into system memory (%ux%u; a screenshot)", w, h); }
			return true;
		}
		// Those pixels into a 32-bit system-memory surface: the rectangle `from`, given in the picture's own size sw x sh as
		// the game knows it (the real one may be another, the world picture), to `to`; cut to both, made opaque.
		bool paste_pixels(const std::vector<uint8_t> &pixels, UINT w, UINT h, UINT sw, UINT sh, const RECT &from, Surface8 *dst, const POINT &to)
		{
			Image *di = dst->img;
			const UINT ds = dst->subresource();
			if (di->shadow.size() <= ds || (di->format != D3DFMT_A8R8G8B8 && di->format != D3DFMT_X8R8G8B8) || !sw || !sh)
				return false;
			const LONG dw = LONG(dst->width()), dh = LONG(dst->height());
			const UINT pitch = row_pitch(di->format, dst->width());
			for (LONG y = (std::max)(from.top, 0L); y < (std::min)(from.bottom, LONG(sh)); ++y)
			{
				const LONG dy = to.y + (y - from.top);
				if (dy < 0 || dy >= dh)
					continue;
				const uint8_t *row = pixels.data() + size_t(UINT64(y) * h / sh) * w * 4;
				uint8_t *out = di->shadow[ds].data() + size_t(dy) * pitch;
				for (LONG x = (std::max)(from.left, 0L); x < (std::min)(from.right, LONG(sw)); ++x)
				{
					const LONG dx = to.x + (x - from.left);
					if (dx < 0 || dx >= dw)
						continue;
					memcpy(out + size_t(dx) * 4, row + size_t(UINT64(x) * w / sw) * 4, 3);
					out[size_t(dx) * 4 + 3] = 0xff;
				}
			}
			if (di->res) { di->dirty[ds] = 1; di->any_dirty = true; }
			return true;
		}

		// ---- resource creation -------------------------------------------------------------------------------
		HRESULT STDMETHODCALLTYPE CreateTexture(UINT w, UINT h, UINT levels, DWORD usage, D3DFORMAT fmt, D3DPOOL pool, IDirect3DTexture8 **pp) override
		{
			HitchScope hitch(g_hitch.texture_create); ++g_hitch.textures;
			if (!pp || !w || !h) return D3DERR_INVALIDCALL;
			*pp = nullptr;
			auto *t = new Texture8(this);
			if (!t->img.create(this, w, h, levels, 1, usage, fmt, pool, false))
			{
				delete t;
				return D3DERR_INVALIDCALL;
			}
			*pp = t;
			return D3D_OK;
		}
		HRESULT STDMETHODCALLTYPE CreateVolumeTexture(UINT, UINT, UINT, UINT, DWORD, D3DFORMAT, D3DPOOL, IDirect3DVolumeTexture8 **pp) override
		{
			if (pp) *pp = nullptr;
			log("native: CreateVolumeTexture not supported");
			return D3DERR_INVALIDCALL;
		}
		HRESULT STDMETHODCALLTYPE CreateCubeTexture(UINT edge, UINT levels, DWORD usage, D3DFORMAT fmt, D3DPOOL pool, IDirect3DCubeTexture8 **pp) override
		{
			if (!pp || !edge) return D3DERR_INVALIDCALL;
			*pp = nullptr;
			auto *t = new CubeTexture8(this);
			if (!t->img.create(this, edge, edge, levels, 6, usage, fmt, pool, false))
			{
				delete t;
				return D3DERR_INVALIDCALL;
			}
			*pp = t;
			return D3D_OK;
		}
		HRESULT STDMETHODCALLTYPE CreateVertexBuffer(UINT len, DWORD usage, DWORD fvf, D3DPOOL pool, IDirect3DVertexBuffer8 **pp) override
		{
			HitchScope hitch(g_hitch.buffer_create); ++g_hitch.buffers;
			if (!pp || !len) return D3DERR_INVALIDCALL;
			auto *b = new VertexBuffer8(this, fvf);
			if (!b->buf.create(this, len, usage, pool, false))
			{
				delete b;
				*pp = nullptr;
				return D3DERR_OUTOFVIDEOMEMORY;
			}
			*pp = b;
			return D3D_OK;
		}
		HRESULT STDMETHODCALLTYPE CreateIndexBuffer(UINT len, DWORD usage, D3DFORMAT fmt, D3DPOOL pool, IDirect3DIndexBuffer8 **pp) override
		{
			HitchScope hitch(g_hitch.buffer_create); ++g_hitch.buffers;
			if (!pp || !len) return D3DERR_INVALIDCALL;
			auto *b = new IndexBuffer8(this, fmt);
			if (!b->buf.create(this, len, usage, pool, true))
			{
				delete b;
				*pp = nullptr;
				return D3DERR_OUTOFVIDEOMEMORY;
			}
			*pp = b;
			return D3D_OK;
		}
		HRESULT STDMETHODCALLTYPE CreateRenderTarget(UINT w, UINT h, D3DFORMAT fmt, D3DMULTISAMPLE_TYPE, BOOL lockable, IDirect3DSurface8 **pp) override
		{
			if (!pp) return D3DERR_INVALIDCALL;
			auto *img = new Image();
			if (!img->create(this, w, h, 1, 1, D3DUSAGE_RENDERTARGET, fmt, D3DPOOL_DEFAULT, lockable != FALSE))
			{
				delete img;
				*pp = nullptr;
				return D3DERR_INVALIDCALL;
			}
			*pp = new Surface8(this, img);
			return D3D_OK;
		}
		HRESULT STDMETHODCALLTYPE CreateDepthStencilSurface(UINT w, UINT h, D3DFORMAT fmt, D3DMULTISAMPLE_TYPE, IDirect3DSurface8 **pp) override
		{
			if (!pp) return D3DERR_INVALIDCALL;
			auto *img = new Image();
			if (!img->create(this, w, h, 1, 1, D3DUSAGE_DEPTHSTENCIL, fmt, D3DPOOL_DEFAULT, false))
			{
				delete img;
				*pp = nullptr;
				return D3DERR_INVALIDCALL;
			}
			*pp = new Surface8(this, img);
			return D3D_OK;
		}
		HRESULT STDMETHODCALLTYPE CreateImageSurface(UINT w, UINT h, D3DFORMAT fmt, IDirect3DSurface8 **pp) override
		{
			if (!pp) return D3DERR_INVALIDCALL;
			auto *img = new Image();
			if (!img->create(this, w, h, 1, 1, 0, fmt, D3DPOOL_SYSTEMMEM, false))
			{
				delete img;
				*pp = nullptr;
				return D3DERR_INVALIDCALL;
			}
			*pp = new Surface8(this, img);
			return D3D_OK;
		}

		// ---- copies ---------------------------------------------------------------------------------------------
		HRESULT STDMETHODCALLTYPE CopyRects(IDirect3DSurface8 *src8, const RECT *rects, UINT count, IDirect3DSurface8 *dst8, const POINT *points) override
		{
			flush_ui();
			if (!src8 || !dst8 || src8 == dst8)
				return D3DERR_INVALIDCALL;
			auto *src = static_cast<Surface8 *>(src8);
			auto *dst = static_cast<Surface8 *>(dst8);
			eyes_label_hazard(dst->img);   // (a waiting eye label that reads it goes first)
			const Image *bb = backbuffer_ ? backbuffer_->img : nullptr;
			if (src->img->format != dst->img->format && !(src->img == bb || dst->img == bb))
				return D3DERR_INVALIDCALL;
			if (framegen_layers_live_ && (dst->img == bb || dst->img == framegen_menu_ || src->img == bb || src->img == framegen_menu_))
				framegen_layers_off("a copy to or from the window after the game's copy");
			RECT full = { 0, 0, static_cast<LONG>(src->width()), static_cast<LONG>(src->height()) };
			if (!count)
			{
				rects = &full;
				count = 1;
			}
#ifdef XI12_SCENE_DEBUG
			if (dump_) {
				const RECT r0 = rects ? rects[0] : full; const POINT p0 = points ? points[0] : POINT{ r0.left, r0.top };
				fprintf(dump_, "copy"); dump_surface("src", src); dump_surface("dst", dst);
				fprintf(dump_, " rects %u first %ld,%ld,%ld,%ld to %ld,%ld\n", count, r0.left, r0.top, r0.right, r0.bottom, p0.x, p0.y);
			}
#endif
			for (UINT i = 0; i < count; ++i)
			{
				const RECT sr = rects ? rects[i] : full;
				const POINT dp = points ? points[i] : POINT{ sr.left, sr.top };
				copy_rect(src, sr, dst, dp);
			}
			return D3D_OK;
		}

		void copy_rect(Surface8 *src, const RECT &sr, Surface8 *dst, const POINT &dp)
		{
			Image *si = src->img, *di = dst->img;
			const UINT ss = src->subresource(), ds = dst->subresource();
			if (si->res && di->res && !(si->dirty.size() > ss && si->dirty[ss]))
			{
				// GPU -> GPU
				r_.ensure_open();
				di->upload_dirty(this);
				r_.transition(si->res, si->state, D3D12_RESOURCE_STATE_COPY_SOURCE);
				r_.transition(di->res, di->state, D3D12_RESOURCE_STATE_COPY_DEST);
				D3D12_TEXTURE_COPY_LOCATION s = {}, d = {};
				s.pResource = si->res;
				s.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
				s.SubresourceIndex = ss;
				d.pResource = di->res;
				d.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
				d.SubresourceIndex = ds;
				D3D12_BOX box = { static_cast<UINT>(sr.left), static_cast<UINT>(sr.top), 0, static_cast<UINT>(sr.right), static_cast<UINT>(sr.bottom), 1 };
				UINT dx = UINT(dp.x), dy = UINT(dp.y);
				if (si->res_w || di->res_w)
				{
					// both pictures at the same scale map their boxes; any other copy is not done, and the
					// world picture goes back to the game's size (latched until a choice changes or Reset).
					if (si->width != di->width || si->height != di->height || si->real_width() != di->real_width() || si->real_height() != di->real_height())
					{
						if (!look_fallback_) log("native: look: a copy between pictures at different scales (%ux%u real %ux%u -> %ux%u real %ux%u) was skipped",
							si->width, si->height, si->real_width(), si->real_height(), di->width, di->height, di->real_width(), di->real_height());
						look_fallback_ = "the game copied between pictures at different scales";
						return;
					}
					box = { UINT(look_map(sr.left, si->res_w, si->width, false)), UINT(look_map(sr.top, si->res_h, si->height, false)), 0,
						UINT(look_map(sr.right, si->res_w, si->width, false)), UINT(look_map(sr.bottom, si->res_h, si->height, false)), 1 };
					dx = UINT(look_map(dp.x, di->res_w, di->width, false)); dy = UINT(look_map(dp.y, di->res_h, di->height, false));
					box.right = (std::min)(box.right, (std::min)(si->real_width(), box.left + di->real_width() - dx));
					box.bottom = (std::min)(box.bottom, (std::min)(si->real_height(), box.top + di->real_height() - dy));
					if (box.right <= box.left || box.bottom <= box.top) return;
				}
				r_.list->CopyTextureRegion(&d, dx, dy, 0, &s, &box);
#ifdef XI12_SCENE_DEBUG
                if (di->m4_track_texture) ++di->m4_texture_revision;
#endif
				dirty_ |= DIRTY_TEX | DIRTY_RT;
				return;
			}
			// Through CPU copies: bring the source's CPU copy up to date, copy rows, mark the destination dirty.
			if (si->shadow.empty())
			{
				// The back buffer or a render target into system memory (a screenshot): read back from the card.
				std::vector<uint8_t> pixels; UINT w = 0, h = 0;
				if (!di->shadow.empty() && read_pixels(*si, pixels, w, h))
					paste_pixels(pixels, w, h, src->width(), src->height(), sr, dst, dp);
				return;
			}
			if (si->res && (si->rt || si->ds))
				si->readback(this, ss);
			if (di->shadow.empty())
				return;
			const FormatInfo &fi = format_info(si->format);
			const UINT spitch = row_pitch(si->format, src->width()), dpitch = row_pitch(di->format, dst->width());
			const UINT bw = fi.block ? 4 : 1;
			// Cut to both surfaces (D3D8 refuses a rectangle that leaves either): no row runs past a CPU copy.
			const LONG w = (std::min)({ sr.right - sr.left, LONG(src->width()) - sr.left, LONG(dst->width()) - dp.x });
			const LONG h = (std::min)({ sr.bottom - sr.top, LONG(src->height()) - sr.top, LONG(dst->height()) - dp.y });
			if (sr.left < 0 || sr.top < 0 || dp.x < 0 || dp.y < 0 || w <= 0 || h <= 0)
				return;
			const UINT rows = (h + bw - 1) / bw, bytes = row_pitch(si->format, w);
			for (UINT y = 0; y < rows; ++y)
			{
				const uint8_t *sp = si->shadow[ss].data() + SIZE_T(sr.top / bw + y) * spitch + SIZE_T(sr.left / bw) * fi.bytes;
				uint8_t *dpp = di->shadow[ds].data() + SIZE_T(dp.y / bw + y) * dpitch + SIZE_T(dp.x / bw) * fi.bytes;
				memcpy(dpp, sp, bytes);
			}
			if (di->res)
			{
				di->dirty[ds] = 1;
				di->any_dirty = true;
#ifdef XI12_SCENE_DEBUG
                if (di->m4_track_texture) ++di->m4_texture_revision;
#endif
			}
		}

		HRESULT STDMETHODCALLTYPE UpdateTexture(IDirect3DBaseTexture8 *src, IDirect3DBaseTexture8 *dst) override
		{
			flush_ui();
			Image *si = image_of(src), *di = image_of(dst);
			eyes_label_hazard(di);
			if (!si || !di || si->shadow.empty() || di->shadow.empty())
				return D3DERR_INVALIDCALL;
			for (UINT f = 0; f < (std::min)(si->faces, di->faces); ++f)
				for (UINT l = 0; l < (std::min)(si->levels, di->levels); ++l)
				{
					const auto &s = si->shadow[si->sub(f, l)];
					auto &d = di->shadow[di->sub(f, l)];
					memcpy(d.data(), s.data(), (std::min)(s.size(), d.size()));
					di->dirty[di->sub(f, l)] = 1;
				}
			di->any_dirty = di->res != nullptr;
#ifdef XI12_SCENE_DEBUG
            if (di->m4_track_texture) ++di->m4_texture_revision;
#endif
			return D3D_OK;
		}

		// ---- render targets, viewport, clear ----------------------------------------------------------------------
		HRESULT STDMETHODCALLTYPE SetRenderTarget(IDirect3DSurface8 *rt, IDirect3DSurface8 *ds) override
		{
			flush_ui();
			if (rt)
			{
				auto *s = static_cast<Surface8 *>(rt);
				if (!s->img->rt)
					return D3DERR_INVALIDCALL;
				eyes_label_hazard(s->img);
				s->AddRef();
				safe_release(rt_);
				rt_ = s;
				vp_ = { 0, 0, s->width(), s->height(), 0.0f, 1.0f };
				dirty_ |= DIRTY_VP | DIRTY_VSCOMMON;
			}
			auto *d = static_cast<Surface8 *>(ds);
			if (d)
				d->AddRef();
			safe_release(ds_);
			ds_ = d;
			dirty_ |= DIRTY_RT;
			if (rt_ && d && world_picture_ && rt_->img == world_picture_ && world_depth_ != d->img) { world_depth_ = d->img; look_track(d->img); }
#ifdef XI12_SCENE_DEBUG
			if (dump_) { fprintf(dump_, "target"); dump_surface("rti", rt_); dump_surface("dsi", ds_); fputc('\n', dump_); }
#endif
			return D3D_OK;
		}
		HRESULT STDMETHODCALLTYPE GetRenderTarget(IDirect3DSurface8 **pp) override
		{
			if (!pp) return D3DERR_INVALIDCALL;
			*pp = rt_;
			if (rt_) rt_->AddRef();
			return rt_ ? D3D_OK : D3DERR_NOTFOUND;
		}
		HRESULT STDMETHODCALLTYPE GetDepthStencilSurface(IDirect3DSurface8 **pp) override
		{
			if (!pp) return D3DERR_INVALIDCALL;
			*pp = ds_;
			if (ds_) ds_->AddRef();
			return ds_ ? D3D_OK : D3DERR_NOTFOUND;
		}
#ifndef XI12_SCENE_DEBUG
        void scene_overlay() {
            if (!scene_inspection_requested()) {
                inspection_environment_active_=false;
                if (inspection_) {
                    inspection_.reset();
                    if (!inspection_environment_owned_) environment_.restore_position_slot(inspection_previous_position_slot_);
                }
                scene_inspection_stopped();
                return;
            }
            if (!inspection_) {
                WorldCasterLayout layout{}; TransportCasterLayout transport{};
                if (!environment_installed_) {
                    inspection_environment_active_=true;
                    environment_installed_=environment_.init(*this, [](IDirect3DDevice8 &,const ZoneLight &) {},layout,&transport,false,&inspection_environment_active_);
                    inspection_environment_owned_=environment_installed_;
                } else {
                    layout=inspection_layout_; transport=inspection_transport_;
                }
                if (environment_installed_ && layout.placement_step) { inspection_layout_=layout; inspection_transport_=transport; }
                if (!environment_installed_ || !layout.placement_step) {
                    log("native: normal inspection unavailable (environment or scenery layout)");
                    inspection_environment_active_=false; scene_inspection_failed(); scene_inspection_stopped(); return;
                }
                inspection_environment_active_=true;
                inspection_previous_position_slot_=environment_.position_slot();
                if (!environment_.enable_position()) {
                    log("native: normal inspection unavailable (local position discovery)");
                    inspection_environment_active_=false; scene_inspection_failed(); scene_inspection_stopped(); return;
                }
                inspection_=std::make_unique<InspectionState>();
                inspection_->color.init(*this,r_);
                if (!inspection_->view.init(*this,r_,layout,transport)) {
                    inspection_.reset(); inspection_environment_active_=false;
                    if (!inspection_environment_owned_) environment_.restore_position_slot(inspection_previous_position_slot_);
                    scene_inspection_failed(); scene_inspection_stopped(); return;
                }
            }
            flush_ui();
            D3D12_SAMPLER_DESC samplers[2]; sampler_desc(0,samplers[0]); sampler_desc(1,samplers[1]);
            inspection_->color.material_state(samplers); inspection_->color.fog_state(rs_[D3DRS_FOGENABLE]!=0);
            const auto *light=environment_.light();
            if (light) inspection_->view.begin(*light,r_.frame,xf_[0],xf_[1],*this);
            Image *bb=backbuffer_->img;
            if(inspection_->view.present(*bb,light)) {
                r_.list->SetGraphicsRootSignature(r_.root);
                dirty_=DIRTY_ALL; bound_pso_=nullptr; bound_topo_=D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;
                memset(bound_vb_,0,sizeof(bound_vb_)); memset(bound_stride_,0,sizeof(bound_stride_)); bound_ib_=0;
            }
        }
#else
        void scene_overlay() {
            if (!scenery_) return;
            flush_ui();
            Image *bb=backbuffer_->img;
            scenery_->inspection.owned_color_ready=scenery_->rendered_frame==r_.frame;
            if(scenery_->inspection.present(*bb,environment_.light())) {
                r_.list->SetGraphicsRootSignature(r_.root);
                dirty_=DIRTY_ALL; bound_pso_=nullptr; bound_topo_=D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;
                memset(bound_vb_,0,sizeof(bound_vb_)); memset(bound_stride_,0,sizeof(bound_stride_)); bound_ib_=0;
            }
        }
#endif
		HRESULT STDMETHODCALLTYPE BeginScene() override { return D3D_OK; }
		HRESULT STDMETHODCALLTYPE EndScene() override { flush_ui(); return D3D_OK; }

		HRESULT STDMETHODCALLTYPE Clear(DWORD count, const D3DRECT *rects, DWORD flags, D3DCOLOR color, float z, DWORD stencil) override
		{
#ifdef XI12_SCENE_DEBUG
            if (dump_) fprintf(dump_,"clear frame %llu target %p depth %p flags %lu color %08lx z %.9g viewport %lu,%lu %lux%lu owned_frame %llu\n",
                r_.frame,rt_,ds_,flags,color,z,vp_.X,vp_.Y,vp_.Width,vp_.Height,scenery_?scenery_->rendered_frame:UINT64_MAX);
#endif
			flush_ui();
			if (!rt_)
				return D3DERR_INVALIDCALL;
			if (independent_view_target_ == &names_target_) { independent_view_target_ = nullptr; dirty_ |= DIRTY_RT | DIRTY_VP | DIRTY_VSCOMMON; }
			if (framegen_layers_live_ && (flags & D3DCLEAR_TARGET) && (rt_->img == backbuffer_->img || rt_->img == framegen_menu_))
				framegen_layers_off("the window cleared after the game's copy");
			bind_targets();
			// D3D8 clears inside the viewport only (and inside the given rects).
			const LONG vx = vp_.X, vy = vp_.Y, vr = vp_.X + vp_.Width, vb = vp_.Y + vp_.Height;
			std::vector<D3D12_RECT> rc;
			if (count && rects)
			{
				for (DWORD i = 0; i < count; ++i)
				{
					D3D12_RECT r = { (std::max)(rects[i].x1, vx), (std::max)(rects[i].y1, vy), (std::min)(rects[i].x2, vr), (std::min)(rects[i].y2, vb) };
					if (r.right > r.left && r.bottom > r.top)
						rc.push_back(r);
				}
				if (rc.empty())
					return D3D_OK;
			}
			else
				rc.push_back({ vx, vy, vr, vb });
			// Each picture's rectangles at its real size (factor 1 leaves them as they are).
			auto scaled = [&](const Image *img) {
				std::vector<D3D12_RECT> out(rc);
				if (img->res_w)
					for (auto &r : out)
						r = { look_map(r.left, img->res_w, img->width, false), look_map(r.top, img->res_h, img->height, false),
						      look_map(r.right, img->res_w, img->width, true), look_map(r.bottom, img->res_h, img->height, true) };
				return out;
			};
			float c[4];
			if (flags & D3DCLEAR_TARGET)
			{
				color4(color, c);
				const auto rr = scaled(rt_->img);
				r_.list->ClearRenderTargetView(rt_->img->rtv_handle(this, rt_->subresource()), c, static_cast<UINT>(rr.size()), rr.data());
			}
			D3D12_CLEAR_FLAGS cf = {};
			if ((flags & (D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL)) && ds_ && ds_->img->res)
			{
				if (flags & D3DCLEAR_ZBUFFER) cf |= D3D12_CLEAR_FLAG_DEPTH;
				if ((flags & D3DCLEAR_STENCIL) && ds_->img->format != D3DFMT_D16 && ds_->img->format != D3DFMT_D32) cf |= D3D12_CLEAR_FLAG_STENCIL;
				if (cf)
				{
					const auto rd = scaled(ds_->img);
					r_.transition(ds_->img->res, ds_->img->state, D3D12_RESOURCE_STATE_DEPTH_WRITE);   // a copy may have read it
					if (ds_->img == world_depth_) { proxy_stale_ = true; proxy_why_ = 3; }
					r_.list->ClearDepthStencilView(ds_->img->dsv_handle(this), cf, z, static_cast<UINT8>(stencil), static_cast<UINT>(rd.size()), rd.data());
				}
			}
#ifdef XI12_SCENE_DEBUG
			if (scenery_ && scenery_->pair_frame == r_.frame && rt_ == scenery_->reference.Get() && ds_) {
				auto &s = *scenery_;
				r_.transition(s.comparison.res, s.comparison.state, D3D12_RESOURCE_STATE_RENDER_TARGET);
				r_.transition(s.comparison_depth.res, s.comparison_depth.state, D3D12_RESOURCE_STATE_DEPTH_WRITE);
				if (flags & D3DCLEAR_TARGET) r_.list->ClearRenderTargetView(s.comparison.rtv_handle(this, 0), c, UINT(rc.size()), rc.data());
				if (cf) r_.list->ClearDepthStencilView(s.comparison_depth.dsv_handle(this), cf, z, UINT8(stencil), UINT(rc.size()), rc.data());
			}
#endif
			if (stereo_.mode && rt_ == stereo_scene_.Get() && ds_ == stereo_scene_depth_.Get() &&
				full_stereo_viewport())
				stereo_.clear(flags & D3DCLEAR_TARGET ? c : nullptr, cf, z, static_cast<UINT8>(stencil),
					static_cast<UINT>(rc.size()), rc.data());
			return D3D_OK;
		}

		HRESULT STDMETHODCALLTYPE SetViewport(const D3DVIEWPORT8 *v) override
		{
			if (!v) return D3DERR_INVALIDCALL;
			if (recording_) { recording_->has_viewport = true; recording_->viewport = *v; return D3D_OK; }
			flush_ui();
			vp_ = *v;
			dirty_ |= DIRTY_VP | DIRTY_VSCOMMON;
			return D3D_OK;
		}
		HRESULT STDMETHODCALLTYPE GetViewport(D3DVIEWPORT8 *v) override { if (!v) return D3DERR_INVALIDCALL; *v = vp_; return D3D_OK; }

		// ---- transforms, material, lights ---------------------------------------------------------------------------
		static int xf_index(D3DTRANSFORMSTATETYPE s)
		{
			const DWORD v = static_cast<DWORD>(s);
			if (v == D3DTS_VIEW) return 0;
			if (v == D3DTS_PROJECTION) return 1;
			if (v >= D3DTS_TEXTURE0 && v <= D3DTS_TEXTURE7) return 2 + (v - D3DTS_TEXTURE0);
			if (v >= 256 && v < 260) return 10 + (v - 256);
			return -1;
		}
		HRESULT STDMETHODCALLTYPE SetTransform(D3DTRANSFORMSTATETYPE s, const D3DMATRIX *m) override
		{
			const int i = xf_index(s);
			if (!m || i < 0) return D3DERR_INVALIDCALL;
			if (recording_) { recording_->xf[s] = *m; return D3D_OK; }
			flush_ui();
			xf_[i] = *m;
			if (i == 10) look_glow_world();   // a big far glow card of the game's held still, or left out
			// The game camera's own view (it carries the camera position): the effect pass draws with an identity view
			// and the sky with a rotation-only one, so a damage number's label mapping takes the camera from here.
			if (i == 0 && (m->_41 != 0 || m->_42 != 0 || m->_43 != 0)) camera_view_ = *m;
			// The game camera's far distance (perspective projection: _34 = 1): for the effect view-box lift.
			// Left-handed (_34 = 1): far = near * _33 / (_33 - 1), near = -_43 / _33. Right-handed (_34 = -1, FFXI's):
			// far = _43 / (_33 + 1).
			if (i == 1 && m->_34 == 1 && m->_33 > 1.0001f) { const float near_ = -m->_43 / m->_33; camera_far_ = near_ * m->_33 / (m->_33 - 1); }
			else if (i == 1 && m->_34 == -1 && m->_33 < -1.0000001f) camera_far_ = m->_43 / (m->_33 + 1);
			if (i == 0 && sun_moon_receivers_)
				sun_moon_view_active_ = memcmp(m, &sun_moon_view_, sizeof(*m)) == 0;
			if (i == 1 && sun_moon_receivers_)
				sun_moon_projection_active_ = memcmp(m, &sun_moon_projection_, sizeof(*m)) == 0;
			dirty_ |= DIRTY_FFVS;
			if (stereo_.mode && i == 1)
			{
				stereo_projection_dirty_ = true;
				dirty_ |= DIRTY_VSCOMMON;
			}
			return D3D_OK;
		}
		HRESULT STDMETHODCALLTYPE GetTransform(D3DTRANSFORMSTATETYPE s, D3DMATRIX *m) override
		{
			const int i = xf_index(s);
			if (!m || i < 0) return D3DERR_INVALIDCALL;
			*m = xf_[i];
			return D3D_OK;
		}
		HRESULT STDMETHODCALLTYPE MultiplyTransform(D3DTRANSFORMSTATETYPE s, const D3DMATRIX *m) override
		{
			const int i = xf_index(s);
			if (!m || i < 0) return D3DERR_INVALIDCALL;
			D3DMATRIX r;
			mul(*m, xf_[i], r);
			return SetTransform(s, &r);
		}
		HRESULT STDMETHODCALLTYPE SetMaterial(const D3DMATERIAL8 *m) override
		{
			if (!m) return D3DERR_INVALIDCALL;
			if (recording_) { recording_->has_material = true; recording_->material = *m; return D3D_OK; }
			flush_ui();
			material_ = *m;
			dirty_ |= DIRTY_FFVS;
			return D3D_OK;
		}
		HRESULT STDMETHODCALLTYPE GetMaterial(D3DMATERIAL8 *m) override { if (!m) return D3DERR_INVALIDCALL; *m = material_; return D3D_OK; }
		HRESULT STDMETHODCALLTYPE SetLight(DWORD i, const D3DLIGHT8 *l) override
		{
			if (!l || i >= 4096) return D3DERR_INVALIDCALL;   // (lights_ is a list: an index near 0xFFFFFFFF would wrap its resize; the game uses 0 to 7)
			if (recording_) { recording_->lights[i] = *l; return D3D_OK; }
			flush_ui();
			if (lights_.size() <= i) lights_.resize(i + 1);
			lights_[i].defined = true;
			lights_[i].light = *l;
			dirty_ |= DIRTY_FFVS;
			return D3D_OK;
		}
		HRESULT STDMETHODCALLTYPE GetLight(DWORD i, D3DLIGHT8 *l) override
		{
			if (!l || i >= lights_.size() || !lights_[i].defined) return D3DERR_INVALIDCALL;
			*l = lights_[i].light;
			return D3D_OK;
		}
		HRESULT STDMETHODCALLTYPE LightEnable(DWORD i, BOOL on) override
		{
			if (i >= 4096) return D3DERR_INVALIDCALL;   // (as SetLight)
			if (recording_) { recording_->light_enable[i] = on; return D3D_OK; }
			flush_ui();
			if (lights_.size() <= i) lights_.resize(i + 1);
			if (!lights_[i].defined)
			{
				// D3D8: enabling an undefined light defines the default one (white directional light down +z)
				lights_[i].defined = true;
				D3DLIGHT8 &l = lights_[i].light;
				memset(&l, 0, sizeof(l));
				l.Type = D3DLIGHT_DIRECTIONAL;
				l.Diffuse.r = l.Diffuse.g = l.Diffuse.b = 1.0f;
				l.Direction.z = 1.0f;
			}
			lights_[i].enabled = on != FALSE;
			dirty_ |= DIRTY_FFVS;
			return D3D_OK;
		}
		HRESULT STDMETHODCALLTYPE GetLightEnable(DWORD i, BOOL *on) override
		{
			if (!on || i >= lights_.size() || !lights_[i].defined) return D3DERR_INVALIDCALL;
			*on = lights_[i].enabled;
			return D3D_OK;
		}
		HRESULT STDMETHODCALLTYPE SetClipPlane(DWORD i, const float *p) override { if (!p || i >= 6) return D3DERR_INVALIDCALL; memcpy(clip_[i], p, 16); return D3D_OK; }
		HRESULT STDMETHODCALLTYPE GetClipPlane(DWORD i, float *p) override { if (!p || i >= 6) return D3DERR_INVALIDCALL; memcpy(p, clip_[i], 16); return D3D_OK; }

		// ---- render and texture-stage states ---------------------------------------------------------------------
		HRESULT STDMETHODCALLTYPE SetRenderState(D3DRENDERSTATETYPE s, DWORD v) override
		{
			const DWORD i = static_cast<DWORD>(s);
			if (i >= 256) return D3DERR_INVALIDCALL;
			if (recording_) { recording_->rs[i] = v; return D3D_OK; }
			if (i == D3DRS_FILLMODE) game_fill_ = v;   // Ashita's /fillmode; our own passes overwrite rs_
			if (rs_[i] == v) return D3D_OK;
			flush_ui();
			rs_[i] = v;
			switch (i)
			{
			case D3DRS_TEXTUREFACTOR: case D3DRS_FOGCOLOR: case D3DRS_ALPHAREF: dirty_ |= DIRTY_PSCOMMON; break;
			case D3DRS_FOGSTART: case D3DRS_FOGEND: case D3DRS_FOGDENSITY: dirty_ |= DIRTY_VSCOMMON; break;
			case D3DRS_AMBIENT: case D3DRS_SPECULARMATERIALSOURCE: case D3DRS_DIFFUSEMATERIALSOURCE: case D3DRS_AMBIENTMATERIALSOURCE:
			case D3DRS_EMISSIVEMATERIALSOURCE: case D3DRS_LIGHTING: dirty_ |= DIRTY_FFVS; break;
			default: break;
			}
			return D3D_OK;
		}
		HRESULT STDMETHODCALLTYPE GetRenderState(D3DRENDERSTATETYPE s, DWORD *v) override
		{
			if (!v || static_cast<DWORD>(s) >= 256) return D3DERR_INVALIDCALL;
			*v = rs_[s];
			return D3D_OK;
		}
		HRESULT STDMETHODCALLTYPE SetTextureStageState(DWORD stage, D3DTEXTURESTAGESTATETYPE t, DWORD v) override
		{
			if (stage >= 8 || static_cast<DWORD>(t) >= 32) return D3DERR_INVALIDCALL;
			if (recording_) { recording_->tss[(stage << 8) | t] = v; return D3D_OK; }
			if (tss_[stage][t] == v) return D3D_OK;
			flush_ui();
			tss_[stage][t] = v;
			if ((t >= D3DTSS_ADDRESSU && t <= D3DTSS_MAXANISOTROPY) || t == D3DTSS_ADDRESSW)
				dirty_ |= DIRTY_SAMPLERS;
			return D3D_OK;
		}
		HRESULT STDMETHODCALLTYPE GetTextureStageState(DWORD stage, D3DTEXTURESTAGESTATETYPE t, DWORD *v) override
		{
			if (!v || stage >= 8 || static_cast<DWORD>(t) >= 32) return D3DERR_INVALIDCALL;
			*v = tss_[stage][t];
			return D3D_OK;
		}

		// ---- state blocks -------------------------------------------------------------------------------------------
		HRESULT STDMETHODCALLTYPE BeginStateBlock() override
		{
			flush_ui();
			if (recording_) return D3DERR_INVALIDCALL;
			recording_ = new StateBlock();
			return D3D_OK;
		}
		HRESULT STDMETHODCALLTYPE EndStateBlock(DWORD *token) override
		{
			if (!token || !recording_) return D3DERR_INVALIDCALL;
			*token = ++next_block_;
			blocks_[*token] = recording_;
			recording_ = nullptr;
			return D3D_OK;
		}
		HRESULT STDMETHODCALLTYPE ApplyStateBlock(DWORD token) override
		{
			auto it = blocks_.find(token);
			if (it == blocks_.end() || recording_) return D3DERR_INVALIDCALL;
			const StateBlock &b = *it->second;
			for (auto &p : b.rs) SetRenderState(static_cast<D3DRENDERSTATETYPE>(p.first), p.second);
			for (auto &p : b.tss) SetTextureStageState(p.first >> 8, static_cast<D3DTEXTURESTAGESTATETYPE>(p.first & 0xFF), p.second);
			for (auto &p : b.xf) SetTransform(static_cast<D3DTRANSFORMSTATETYPE>(p.first), &p.second);
			if (b.has_material) SetMaterial(&b.material);
			for (auto &p : b.lights) SetLight(p.first, &p.second);
			for (auto &p : b.light_enable) LightEnable(p.first, p.second);
			if (b.has_viewport) SetViewport(&b.viewport);
			for (auto &p : b.textures) SetTexture(p.first, p.second);
			if (b.has_vs) SetVertexShader(b.vs);
			if (b.has_ps) SetPixelShader(b.ps);
			for (auto &p : b.vsc) SetVertexShaderConstant(p.first, p.second.data(), 1);
			for (auto &p : b.psc) SetPixelShaderConstant(p.first, p.second.data(), 1);
			for (auto &p : b.streams) SetStreamSource(p.first, p.second.first, p.second.second);
			if (b.has_indices) SetIndices(b.indices, b.base_vertex);
			return D3D_OK;
		}
		HRESULT STDMETHODCALLTYPE CaptureStateBlock(DWORD token) override
		{
			auto it = blocks_.find(token);
			if (it == blocks_.end() || recording_) return D3DERR_INVALIDCALL;
			StateBlock &b = *it->second;
			for (auto &p : b.rs) p.second = rs_[p.first];
			for (auto &p : b.tss) p.second = tss_[p.first >> 8][p.first & 0xFF];
			for (auto &p : b.xf) p.second = xf_[xf_index(static_cast<D3DTRANSFORMSTATETYPE>(p.first))];
			if (b.has_material) b.material = material_;
			for (auto &p : b.lights) if (p.first < lights_.size()) p.second = lights_[p.first].light;
			for (auto &p : b.light_enable) if (p.first < lights_.size()) p.second = lights_[p.first].enabled;
			if (b.has_viewport) b.viewport = vp_;
			for (auto &p : b.textures) { if (p.second) p.second->Release(); p.second = tex_[p.first]; if (p.second) p.second->AddRef(); }
			if (b.has_vs) b.vs = vs_;
			if (b.has_ps) b.ps = ps_;
			for (auto &p : b.vsc) memcpy(p.second.data(), vsc_[p.first], 16);
			for (auto &p : b.psc) memcpy(p.second.data(), psc_[p.first], 16);
			for (auto &p : b.streams)
			{
				if (p.second.first) p.second.first->Release();
				p.second = { streams_[p.first].vb, streams_[p.first].stride };
				if (p.second.first) p.second.first->AddRef();
			}
			if (b.has_indices)
			{
				if (b.indices) b.indices->Release();
				b.indices = ib_;
				b.base_vertex = base_vertex_;
				if (b.indices) b.indices->AddRef();
			}
			return D3D_OK;
		}
		HRESULT STDMETHODCALLTYPE DeleteStateBlock(DWORD token) override
		{
			auto it = blocks_.find(token);
			if (it == blocks_.end()) return D3DERR_INVALIDCALL;
			delete it->second;
			blocks_.erase(it);
			return D3D_OK;
		}
		HRESULT STDMETHODCALLTYPE CreateStateBlock(D3DSTATEBLOCKTYPE type, DWORD *token) override
		{
			if (!token || recording_) return D3DERR_INVALIDCALL;
			auto *b = new StateBlock();
			const bool all = type == D3DSBT_ALL, pixel = all || type == D3DSBT_PIXELSTATE, vertex = all || type == D3DSBT_VERTEXSTATE;
			static const DWORD pixel_rs[] = { D3DRS_ZENABLE, D3DRS_FILLMODE, D3DRS_SHADEMODE, D3DRS_ZWRITEENABLE, D3DRS_ALPHATESTENABLE, D3DRS_LASTPIXEL,
				D3DRS_SRCBLEND, D3DRS_DESTBLEND, D3DRS_ZFUNC, D3DRS_ALPHAREF, D3DRS_ALPHAFUNC, D3DRS_DITHERENABLE, D3DRS_ALPHABLENDENABLE, D3DRS_FOGSTART,
				D3DRS_FOGEND, D3DRS_FOGDENSITY, D3DRS_EDGEANTIALIAS, D3DRS_ZBIAS, D3DRS_STENCILENABLE, D3DRS_STENCILFAIL, D3DRS_STENCILZFAIL,
				D3DRS_STENCILPASS, D3DRS_STENCILFUNC, D3DRS_STENCILREF, D3DRS_STENCILMASK, D3DRS_STENCILWRITEMASK, D3DRS_TEXTUREFACTOR, D3DRS_WRAP0,
				D3DRS_WRAP1, D3DRS_WRAP2, D3DRS_WRAP3, D3DRS_WRAP4, D3DRS_WRAP5, D3DRS_WRAP6, D3DRS_WRAP7, D3DRS_COLORWRITEENABLE, D3DRS_BLENDOP,
				D3DRS_FOGCOLOR, D3DRS_FOGTABLEMODE };
			static const DWORD vertex_rs[] = { D3DRS_SHADEMODE, D3DRS_SPECULARENABLE, D3DRS_CULLMODE, D3DRS_FOGENABLE, D3DRS_FOGCOLOR,
				D3DRS_FOGTABLEMODE, D3DRS_FOGSTART, D3DRS_FOGEND, D3DRS_FOGDENSITY, D3DRS_RANGEFOGENABLE, D3DRS_AMBIENT, D3DRS_COLORVERTEX,
				D3DRS_FOGVERTEXMODE, D3DRS_CLIPPING, D3DRS_LIGHTING, D3DRS_NORMALIZENORMALS, D3DRS_LOCALVIEWER, D3DRS_EMISSIVEMATERIALSOURCE,
				D3DRS_AMBIENTMATERIALSOURCE, D3DRS_DIFFUSEMATERIALSOURCE, D3DRS_SPECULARMATERIALSOURCE, D3DRS_VERTEXBLEND, D3DRS_CLIPPLANEENABLE,
				D3DRS_SOFTWAREVERTEXPROCESSING, D3DRS_POINTSIZE, D3DRS_POINTSIZE_MIN, D3DRS_POINTSPRITEENABLE, D3DRS_POINTSCALEENABLE,
				D3DRS_POINTSCALE_A, D3DRS_POINTSCALE_B, D3DRS_POINTSCALE_C, D3DRS_MULTISAMPLEANTIALIAS, D3DRS_MULTISAMPLEMASK,
				D3DRS_PATCHEDGESTYLE, D3DRS_PATCHSEGMENTS, D3DRS_POINTSIZE_MAX, D3DRS_INDEXEDVERTEXBLENDENABLE, D3DRS_TWEENFACTOR };
			if (pixel) for (DWORD s : pixel_rs) b->rs[s] = rs_[s];
			if (vertex) for (DWORD s : vertex_rs) b->rs[s] = rs_[s];
			if (all)
			{
				for (DWORD s = 7; s < 174; ++s) b->rs[s] = rs_[s];
				for (DWORD i : { D3DTS_VIEW, D3DTS_PROJECTION }) b->xf[i] = xf_[xf_index(static_cast<D3DTRANSFORMSTATETYPE>(i))];
				for (DWORD t = 0; t < 8; ++t) b->xf[D3DTS_TEXTURE0 + t] = xf_[2 + t];
				for (DWORD w = 0; w < 4; ++w) b->xf[256 + w] = xf_[10 + w];
				b->has_material = true;
				b->material = material_;
				b->has_viewport = true;
				b->viewport = vp_;
				for (DWORD t = 0; t < 8; ++t) { b->textures[t] = tex_[t]; if (tex_[t]) tex_[t]->AddRef(); }
				b->has_ps = true;
				b->ps = ps_;
				for (DWORD c = 0; c < 8; ++c) memcpy(b->psc[c].data(), psc_[c], 16);
				for (UINT s = 0; s < 16; ++s) { b->streams[s] = { streams_[s].vb, streams_[s].stride }; if (streams_[s].vb) streams_[s].vb->AddRef(); }
				b->has_indices = true;
				b->indices = ib_;
				b->base_vertex = base_vertex_;
				if (ib_) ib_->AddRef();
			}
			for (DWORD st = 0; st < 8; ++st)
				for (DWORD t = 1; t < 29; ++t)
				{
					const bool vtx = t == D3DTSS_TEXCOORDINDEX || t == D3DTSS_TEXTURETRANSFORMFLAGS;
					if ((vtx && vertex) || (!vtx && pixel))
						b->tss[(st << 8) | t] = tss_[st][t];
				}
			if (vertex)
			{
				for (DWORD i = 0; i < lights_.size(); ++i)
					if (lights_[i].defined)
					{
						b->lights[i] = lights_[i].light;
						b->light_enable[i] = lights_[i].enabled;
					}
				b->has_vs = true;
				b->vs = vs_;
				for (DWORD c = 0; c < 96; ++c) memcpy(b->vsc[c].data(), vsc_[c], 16);
			}
			*token = ++next_block_;
			blocks_[*token] = b;
			return D3D_OK;
		}

		HRESULT STDMETHODCALLTYPE SetClipStatus(const D3DCLIPSTATUS8 *) override { return D3D_OK; }
		HRESULT STDMETHODCALLTYPE GetClipStatus(D3DCLIPSTATUS8 *s) override { if (s) memset(s, 0, sizeof(*s)); return D3D_OK; }

		// ---- textures -----------------------------------------------------------------------------------------------
		static Image *image_of(IDirect3DBaseTexture8 *t)
		{
			if (!t) return nullptr;
			switch (t->GetType())
			{
			case D3DRTYPE_TEXTURE: return &static_cast<Texture8 *>(static_cast<IDirect3DTexture8 *>(t))->img;
			case D3DRTYPE_CUBETEXTURE: return &static_cast<CubeTexture8 *>(static_cast<IDirect3DCubeTexture8 *>(t))->img;
			default: return nullptr;
			}
		}
		HRESULT STDMETHODCALLTYPE GetTexture(DWORD stage, IDirect3DBaseTexture8 **pp) override
		{
			if (!pp || stage >= 8) return D3DERR_INVALIDCALL;
			*pp = tex_[stage];
			if (*pp) (*pp)->AddRef();
			return D3D_OK;
		}
		HRESULT STDMETHODCALLTYPE SetTexture(DWORD stage, IDirect3DBaseTexture8 *t) override
		{
			if (stage >= 8) return D3DERR_INVALIDCALL;
			if (recording_)
			{
				auto &slot = recording_->textures[stage];
				if (t) t->AddRef();
				if (slot) slot->Release();
				slot = t;
				return D3D_OK;
			}
			if (tex_[stage] == t) return D3D_OK;
			flush_ui();
			if (t) t->AddRef();
			if (tex_[stage]) tex_[stage]->Release();
			tex_[stage] = t;
			dirty_ |= DIRTY_TEX;
			return D3D_OK;
		}

		// ---- streams and indices -----------------------------------------------------------------------------------
		HRESULT STDMETHODCALLTYPE SetStreamSource(UINT n, IDirect3DVertexBuffer8 *vb, UINT stride) override
		{
			if (n >= 16) return D3DERR_INVALIDCALL;
			if (recording_)
			{
				auto &slot = recording_->streams[n];
				if (vb) vb->AddRef();
				if (slot.first) slot.first->Release();
				slot = { vb, stride };
				return D3D_OK;
			}
			auto *v = static_cast<VertexBuffer8 *>(vb);
			if (streams_[n].vb != v || streams_[n].stride != stride) flush_ui();
			if (v) v->AddRef();
			if (streams_[n].vb) streams_[n].vb->Release();
			streams_[n] = { v, stride };
			dirty_ |= DIRTY_STREAMS;
			return D3D_OK;
		}
		HRESULT STDMETHODCALLTYPE GetStreamSource(UINT n, IDirect3DVertexBuffer8 **pp, UINT *stride) override
		{
			if (n >= 16 || !pp || !stride) return D3DERR_INVALIDCALL;
			*pp = streams_[n].vb;
			if (*pp) (*pp)->AddRef();
			*stride = streams_[n].stride;
			return D3D_OK;
		}
		HRESULT STDMETHODCALLTYPE SetIndices(IDirect3DIndexBuffer8 *ib, UINT base) override
		{
			if (recording_)
			{
				if (ib) ib->AddRef();
				if (recording_->indices) recording_->indices->Release();
				recording_->has_indices = true;
				recording_->indices = ib;
				recording_->base_vertex = base;
				return D3D_OK;
			}
			auto *i = static_cast<IndexBuffer8 *>(ib);
			if (i) i->AddRef();
			if (ib_) ib_->Release();
			ib_ = i;
			base_vertex_ = base;
			dirty_ |= DIRTY_INDICES;
			return D3D_OK;
		}
		HRESULT STDMETHODCALLTYPE GetIndices(IDirect3DIndexBuffer8 **pp, UINT *base) override
		{
			if (!pp || !base) return D3DERR_INVALIDCALL;
			*pp = ib_;
			if (ib_) ib_->AddRef();
			*base = base_vertex_;
			return D3D_OK;
		}

		// ---- shaders ------------------------------------------------------------------------------------------------
		HRESULT STDMETHODCALLTYPE CreateVertexShader(const DWORD *decl, const DWORD *fn, DWORD *handle, DWORD) override
		{
			if (!decl || !handle) return D3DERR_INVALIDCALL;
			auto *o = new ShaderObj();
			decl_from_d3d8(decl, o->decl);
			if (fn)
			{
				o->code.assign(fn, fn + sm1::token_length(fn));
				o->hash = fnv1a(o->code.data(), o->code.size() * 4);
				o->sun_moon_terrain = environment_installed_ && sun_moon_terrain_shader(*o);
#ifdef XI12_SCENE_DEBUG
				// native.dump_game_programs = 1: every vertex program the game creates, translated, beside the DLL
				// (game-programs/vs-HASH.hlsl, the hash the draw dump prints), to read which program does what.
				static const bool dump_programs = cfg_int("native.dump_game_programs", 0) != 0;
				if (dump_programs) {
					const auto folder = dll_dir() + L"\\game-programs";
					CreateDirectoryW(folder.c_str(), nullptr);
					wchar_t name[64]; swprintf(name, 64, L"\\vs-%016llx.hlsl", static_cast<unsigned long long>(o->hash));
					if (FILE *f = _wfopen((folder + name).c_str(), L"w")) {
						const auto res = sm1::translate_vs(o->code.data());
						fprintf(f, "// sun receiver program %u, %zu tokens\n%s\n", unsigned(o->sun_moon_terrain), o->code.size(), res.ok ? res.hlsl.c_str() : res.error.c_str());
						fclose(f);
					}
				}
#endif
			}
			const DWORD h = 0x80000000u | (++next_shader_ << 1);
			shaders_[h] = o;
			*handle = h;
			return D3D_OK;
		}
		HRESULT STDMETHODCALLTYPE SetVertexShader(DWORD h) override
		{
			if (recording_) { recording_->has_vs = true; recording_->vs = h; return D3D_OK; }
			if (vs_ != h || (h & 0x80000000)) flush_ui();
			vs_ = h;
			if (h & 0x80000000)
			{
				auto it = shaders_.find(h);
				if (it == shaders_.end()) return D3DERR_INVALIDCALL;
				// D3D8: constants in the declaration are loaded when the shader is set
				for (const auto &c : it->second->decl.consts)
				{
					const UINT n = static_cast<UINT>(c.second.size() / 4);
					for (UINT k = 0; k < n && c.first + k < 96; ++k)
						memcpy(vsc_[c.first + k], &c.second[k * 4], 16);
					dirty_ |= DIRTY_VSC;
				}
			}
			dirty_ |= DIRTY_STREAMS;
			return D3D_OK;
		}
		HRESULT STDMETHODCALLTYPE GetVertexShader(DWORD *h) override { if (!h) return D3DERR_INVALIDCALL; *h = vs_; return D3D_OK; }
		HRESULT STDMETHODCALLTYPE DeleteVertexShader(DWORD h) override
		{
			flush_ui();
			auto it = shaders_.find(h);
			if (it == shaders_.end()) return D3DERR_INVALIDCALL;
			delete it->second;   // PSOs built from it stay cached by content hash
			shaders_.erase(it);
			if (vs_ == h) vs_ = D3DFVF_XYZ;
			return D3D_OK;
		}
		HRESULT STDMETHODCALLTYPE SetVertexShaderConstant(DWORD reg, const void *data, DWORD count) override
		{
			if (!data || reg > 96 || count > 96 - reg)
			{
				static int logged = 0;
				if (logged++ < 5)
					log("native: SetVertexShaderConstant(c%lu, %lu) beyond c95 rejected", reg, count);
				return D3DERR_INVALIDCALL;
			}
			if (recording_)
			{
				for (DWORD i = 0; i < count; ++i) memcpy(recording_->vsc[reg + i].data(), static_cast<const float *>(data) + i * 4, 16);
				return D3D_OK;
			}
			flush_ui();
			memcpy(vsc_[reg], data, count * 16);
			dirty_ |= DIRTY_VSC;
			return D3D_OK;
		}
		HRESULT STDMETHODCALLTYPE GetVertexShaderConstant(DWORD reg, void *data, DWORD count) override
		{
			if (!data || reg > 96 || count > 96 - reg) return D3DERR_INVALIDCALL;
			memcpy(data, vsc_[reg], count * 16);
			return D3D_OK;
		}
		HRESULT STDMETHODCALLTYPE GetVertexShaderDeclaration(DWORD, void *, DWORD *size) override { if (size) *size = 0; return D3D_OK; }
		HRESULT STDMETHODCALLTYPE GetVertexShaderFunction(DWORD h, void *data, DWORD *size) override
		{
			auto it = shaders_.find(h);
			if (it == shaders_.end() || !size) return D3DERR_INVALIDCALL;
			const DWORD bytes = static_cast<DWORD>(it->second->code.size() * 4);
			if (data && *size >= bytes) memcpy(data, it->second->code.data(), bytes);
			*size = bytes;
			return D3D_OK;
		}
		HRESULT STDMETHODCALLTYPE CreatePixelShader(const DWORD *fn, DWORD *handle) override
		{
			if (!fn || !handle) return D3DERR_INVALIDCALL;
			auto *o = new ShaderObj();
			o->pixel = true;
			o->code.assign(fn, fn + sm1::token_length(fn));
			o->hash = fnv1a(o->code.data(), o->code.size() * 4);
			o->sun_moon_terrain = environment_installed_ && sun_moon_terrain_shader(*o);
			const DWORD h = 0x40000000u | ++next_shader_;
			shaders_[h] = o;
			*handle = h;
			return D3D_OK;
		}
		HRESULT STDMETHODCALLTYPE SetPixelShader(DWORD h) override
		{
			if (recording_) { recording_->has_ps = true; recording_->ps = h; return D3D_OK; }
			if (ps_ != h) flush_ui();
			ps_ = h;
			return D3D_OK;
		}
		HRESULT STDMETHODCALLTYPE GetPixelShader(DWORD *h) override { if (!h) return D3DERR_INVALIDCALL; *h = ps_; return D3D_OK; }
		HRESULT STDMETHODCALLTYPE DeletePixelShader(DWORD h) override
		{
			flush_ui();
			auto it = shaders_.find(h);
			if (it == shaders_.end()) return D3DERR_INVALIDCALL;
			delete it->second;
			shaders_.erase(it);
			if (ps_ == h) ps_ = 0;
			return D3D_OK;
		}
		HRESULT STDMETHODCALLTYPE SetPixelShaderConstant(DWORD reg, const void *data, DWORD count) override
		{
			if (!data || reg > 8 || count > 8 - reg) return D3DERR_INVALIDCALL;
			if (recording_)
			{
				for (DWORD i = 0; i < count; ++i) memcpy(recording_->psc[reg + i].data(), static_cast<const float *>(data) + i * 4, 16);
				return D3D_OK;
			}
			flush_ui();
			memcpy(psc_[reg], data, count * 16);
			dirty_ |= DIRTY_PSC;
			return D3D_OK;
		}
		HRESULT STDMETHODCALLTYPE GetPixelShaderConstant(DWORD reg, void *data, DWORD count) override
		{
			if (!data || reg > 8 || count > 8 - reg) return D3DERR_INVALIDCALL;
			memcpy(data, psc_[reg], count * 16);
			return D3D_OK;
		}
		HRESULT STDMETHODCALLTYPE GetPixelShaderFunction(DWORD h, void *data, DWORD *size) override
		{
			auto it = shaders_.find(h);
			if (it == shaders_.end() || !size) return D3DERR_INVALIDCALL;
			const DWORD bytes = static_cast<DWORD>(it->second->code.size() * 4);
			if (data && *size >= bytes) memcpy(data, it->second->code.data(), bytes);
			*size = bytes;
			return D3D_OK;
		}

		// ---- drawing ------------------------------------------------------------------------------------------------
		HRESULT STDMETHODCALLTYPE DrawPrimitive(D3DPRIMITIVETYPE type, UINT start, UINT prims) override
		{
#ifdef XI12_SCENE_DEBUG
			env_audit_native(prims);
#endif
            full_distortion_consumer_=full_distortion_element_ && full_distortion_consumer(type,start,prims);
            if(effect_batch_element_) effect_batch_draw_start_=start;
			XI12_NOTE_DRAW_CALLERS();
			flush_ui();
			if (!prims) return D3D_OK;
#ifdef XI12_SCENE_DEBUG
            if(scenery_ && scenery_->registry.view_compare && scenery_->original_placement) {
                ++scenery_->registry.view_native_api_visits;
                const auto o=scenery_->registry.placement_object(scenery_->original_placement);
                if(o && o->admission==SceneryAdmission::Ordinary && scenery_->color.covers(scenery_->registry,*o)) scenery_->registry.compare_native_draw(o->producer,!scenery_->original_covered);
            }
#endif
			if (suppress_scenery_color()) return D3D_OK;
			effect_light_corners_stream(start,index_count(type,prims));   // (light from spells: its corners' colours)
			if (!prepare(type,prims))
				return D3D_OK;
			effect_light_vertices_=nullptr;
#ifdef XI12_SCENE_DEBUG
            if (scene_registry) scene_registry->observe_draw(streams_[0].vb, xf_[10]);
#endif
			const UINT n = index_count(type, prims);
			if (type == D3DPT_TRIANGLESTRIP && vs_ == (D3DFVF_XYZ | D3DFVF_DIFFUSE) && streams_[0].vb && streams_[0].stride >= 16)
			{
				const BufferStore &b = streams_[0].vb->buf;
				const uint8_t *base = b.dynamic ? b.slice.cpu : (b.shadow.empty() ? nullptr : b.shadow.data());
				if (base && SIZE_T(start + n) * streams_[0].stride <= b.size)
					sky_dome_strip(base + SIZE_T(start) * streams_[0].stride, streams_[0].stride, n);
			}
			if (dump_ && streams_[0].vb && streams_[0].stride)
			{
				const BufferStore &b = streams_[0].vb->buf;
				const uint8_t *base = b.dynamic ? b.slice.cpu : (b.shadow.empty() ? nullptr : b.shadow.data());
				if (base && SIZE_T(start + 4) * streams_[0].stride <= b.size)
					dump_vertices(base + SIZE_T(start) * streams_[0].stride, streams_[0].stride, (std::min)(n, 4u));
			}
			if (type == D3DPT_TRIANGLEFAN)
			{
				if (!fan_indices(prims, nullptr, D3DFMT_UNKNOWN, 0))
					return D3D_OK;
				draw_indexed(prims * 3, 0, start);
			}
			else
				draw_vertices(n, start);
            if(full_distortion_consumer_) finish_full_distortion(type,start,prims);
            full_distortion_consumer_=false;
			return D3D_OK;
		}

		HRESULT STDMETHODCALLTYPE DrawIndexedPrimitive(D3DPRIMITIVETYPE type, UINT min_vertex, UINT, UINT start, UINT prims) override
		{
#ifdef XI12_SCENE_DEBUG
			env_audit_native(prims);
#endif
            full_distortion_consumer_=false;
			XI12_NOTE_DRAW_CALLERS();
			flush_ui();
			if (!prims || !ib_) return D3D_OK;
#ifdef XI12_SCENE_DEBUG
            if(scenery_ && scenery_->registry.view_compare && scenery_->original_placement) {
                ++scenery_->registry.view_native_api_visits;
                const auto o=scenery_->registry.placement_object(scenery_->original_placement);
                if(o && o->admission==SceneryAdmission::Ordinary && scenery_->color.covers(scenery_->registry,*o)) scenery_->registry.compare_native_draw(o->producer,!scenery_->original_covered);
            }
#endif
			if (suppress_scenery_color()) return D3D_OK;
			effect_light_corners_stream(base_vertex_+min_vertex,prims+2);
			if (!prepare(type,prims))
				return D3D_OK;
			effect_light_vertices_=nullptr;
			if (type == D3DPT_TRIANGLEFAN)
			{
				const uint8_t *src = ib_->buf.dynamic ? ib_->buf.slice.cpu : ib_->buf.shadow.data();
				const UINT isz = ib_->format == D3DFMT_INDEX32 ? 4 : 2;
				if (!src || !fan_indices(prims, src + SIZE_T(start) * isz, ib_->format, 0))
					return D3D_OK;
				draw_indexed(prims * 3, 0, base_vertex_);
				dirty_ |= DIRTY_INDICES;
				return D3D_OK;
			}
#ifdef XI12_SCENE_DEBUG
            if (scene_registry) scene_registry->observe_draw(streams_[0].vb, xf_[10]);
#endif
			const auto count = index_count(type, prims);
#ifdef XI12_SCENE_DEBUG
            if (dump_ && streams_[0].vb && streams_[0].stride) {
                const auto &b=streams_[0].vb->buf;
                const auto *data=b.dynamic?b.slice.cpu:b.shadow.data();
                const size_t first=size_t(base_vertex_)+min_vertex;
                fprintf(dump_," indexed start %u count %u base %u minimum %u vb %p stride %u\n",start,count,base_vertex_,min_vertex,streams_[0].vb,streams_[0].stride);
                if (data && (first+4)*streams_[0].stride<=b.size) dump_vertices(data+first*streams_[0].stride,streams_[0].stride,4);
            }
#endif
			draw_indexed(count, start, base_vertex_);
			return D3D_OK;
		}

		HRESULT STDMETHODCALLTYPE DrawPrimitiveUP(D3DPRIMITIVETYPE type, UINT prims, const void *data, UINT stride) override
		{
#ifdef XI12_SCENE_DEBUG
			env_audit_native(prims);
#endif
            full_distortion_consumer_=false;
			XI12_NOTE_DRAW_CALLERS();
			if (!prims || !data || !stride) return D3D_OK;
			// D3D8: an UP draw leaves stream 0 unset afterwards
			SetStreamSource(0, nullptr, 0);
			if (suppress_scenery_color()) return D3D_OK;
			if (final_copy_scope_ || after_final_copy_) {   // the game's copies draw from the window image
				HRESULT drawn = D3D_OK;
				if (look_copy_draw(type, prims, data, stride, drawn)) return drawn;
			}
			if (stereo_.mode && (vs_ & D3DFVF_POSITION_MASK)==D3DFVF_XYZRHW &&
                (type==D3DPT_TRIANGLELIST || type==D3DPT_TRIANGLESTRIP || type==D3DPT_TRIANGLEFAN) &&
                vr_cursor_.matches(data,stride,index_count(type,prims))) {
                flush_ui();vr_cursor_draw_=true;
                const auto result=draw_up(type,prims,data,stride);vr_cursor_draw_=false;return result;
            }
            // Bounded screen-space UI quads. FFXI chat uses depth testing with
			// zero-depth vertices; names/effects at world depth stay on the original path.
			if (ui_batch_ && !recording_ && !dump_ && !vr_names_.drawing() && !vr_names_.cursor_sprite() && !names_scope_ && type == D3DPT_TRIANGLESTRIP && prims == 2 &&
				stride == 28 && vs_ == 0x144 && !ps_ &&
				rs_[D3DRS_SHADEMODE] == D3DSHADE_GOURAUD &&
				(!rs_[D3DRS_ZENABLE] ||
				 (static_cast<const float *>(data)[2] == 0 && static_cast<const float *>(data)[9] == 0 &&
				  static_cast<const float *>(data)[16] == 0 && static_cast<const float *>(data)[23] == 0)))
			{
				if (ui_count_ == 256) flush_ui();
				const unsigned order[6] = {0, 1, 2, 2, 1, 3};
				for (unsigned i = 0; i < 6; ++i)
					memcpy(ui_vertices_.data() + (ui_count_ * 6 + i) * 28,
						static_cast<const uint8_t *>(data) + order[i] * 28, 28);
				++ui_count_; ++ui_quads_;
				return D3D_OK;
			}
			flush_ui();
            full_distortion_consumer_=full_distortion_element_ && full_distortion_consumer(type,0,prims,data,stride);
            const auto result=draw_up(type,prims,data,stride);
            if(full_distortion_consumer_)finish_full_distortion(type,0,prims,data);
            full_distortion_consumer_=false;return result;
		}

		HRESULT STDMETHODCALLTYPE DrawIndexedPrimitiveUP(D3DPRIMITIVETYPE type, UINT min_index, UINT num_vertices, UINT prims, const void *idx,
			D3DFORMAT ifmt, const void *data, UINT stride) override
		{
#ifdef XI12_SCENE_DEBUG
			env_audit_native(prims);
#endif
            full_distortion_consumer_=false;
			XI12_NOTE_DRAW_CALLERS();
			flush_ui();
			if (!prims || !data || !idx || !stride) return D3D_OK;
			SetStreamSource(0, nullptr, 0);
			SetIndices(nullptr, 0);
			if (suppress_scenery_color()) return D3D_OK;
			up_ = true;
            vr_cursor_draw_=stereo_.mode && (vs_ & D3DFVF_POSITION_MASK)==D3DFVF_XYZRHW &&
                vr_cursor_.matches(static_cast<const uint8_t *>(data)+size_t(min_index)*stride,stride,num_vertices);
			const UINT verts = min_index + num_vertices, isz = ifmt == D3DFMT_INDEX32 ? 4 : 2;
			const bool fan = type == D3DPT_TRIANGLEFAN;   // (its indices are made after the vertices are bound: fan_indices)
			const UINT n = fan ? 0 : index_count(type, prims);
			UploadAlloc va, ia;
			effect_light_corners(static_cast<const uint8_t *>(data)+size_t(min_index)*stride,stride,num_vertices);
			const bool ok = prepare(type,prims) && upload_prepared(type, prims, va, UINT64(verts) * stride, fan ? nullptr : &ia, UINT64(n) * isz);
			effect_light_vertices_=nullptr;
			up_ = false;
            vr_cursor_draw_=false;
			if (!ok)
				return D3D_OK;
			if (independent_view_target_ == &names_target_) look_name_bounds(data, stride, min_index, num_vertices);   // (a name's glyphs)
			memcpy(va.cpu, data, SIZE_T(verts) * stride);
			D3D12_VERTEX_BUFFER_VIEW v = { va.gpu, verts * stride, stride };
			r_.list->IASetVertexBuffers(0, 1, &v);
			cur_vb_[0] = v;
			bound_vb_[0] = 0;
			if (fan)
			{
				if (!fan_indices(prims, static_cast<const uint8_t *>(idx), ifmt, 0))
					return D3D_OK;
				draw_indexed(prims * 3, 0, 0);
				return D3D_OK;
			}
			memcpy(ia.cpu, idx, SIZE_T(n) * isz);
			D3D12_INDEX_BUFFER_VIEW iv = { ia.gpu, n * isz, isz == 4 ? DXGI_FORMAT_R32_UINT : DXGI_FORMAT_R16_UINT };
			r_.list->IASetIndexBuffer(&iv);
			cur_ib_ = iv;
			dirty_ |= DIRTY_INDICES;
			draw_indexed(n, 0, 0);
			return D3D_OK;
		}

		HRESULT STDMETHODCALLTYPE ProcessVertices(UINT, UINT, UINT, IDirect3DVertexBuffer8 *, DWORD) override { return D3D_OK; }
		HRESULT STDMETHODCALLTYPE DrawRectPatch(UINT, const float *, const D3DRECTPATCH_INFO *) override { return D3D_OK; }
		HRESULT STDMETHODCALLTYPE DrawTriPatch(UINT, const float *, const D3DTRIPATCH_INFO *) override { return D3D_OK; }
		HRESULT STDMETHODCALLTYPE DeletePatch(UINT) override { return D3D_OK; }

		void flush_ui()
		{
			if (!ui_count_) return;
			const UINT count = ui_count_;
			ui_count_ = 0;
			++ui_batches_;
			// Submit internally so API hooks do not observe an extra game draw.
			draw_up(D3DPT_TRIANGLELIST, count * 2, ui_vertices_.data(), 28);
		}
		void flush_ui_image(Image *image)
		{
			eyes_label_hazard(image);   // (VR: the eyes' waiting labels, look_eyes.inl)
			if (!ui_count_) return;
			if ((rt_ && rt_->img == image) || (ds_ && ds_->img == image)) { flush_ui(); return; }
			for (auto texture : tex_) if (image_of(texture) == image) { flush_ui(); return; }
		}

	private:
        // The game's name pass begins or ends: names in the eyes (VR), names after the copy (the look).
        static void names_pass(void *owner,bool begin) {
            auto &d=*static_cast<Device *>(owner);
            d.vr_labels_.names_pass(begin); d.look_names_scope(begin);
        }
        // In the headset the desktop is out of sight. Without this the Windows cursor can drift off the game
        // window, where the pointer vanishes from the menu panel and clicks land on other windows.
        void confine_mouse()
        {
            const bool want=vr_ui_enabled_ && vr_ui_target_ && stereo_.mode && stereo_.producer.active() && GetForegroundWindow()==r_.hwnd;
            RECT client{};POINT origin{};
            if(want && GetClientRect(r_.hwnd,&client) && ClientToScreen(r_.hwnd,&origin)) {
                const RECT area{origin.x,origin.y,origin.x+client.right,origin.y+client.bottom};
                ClipCursor(&area);mouse_confined_=true;
            } else if(mouse_confined_) {
                ClipCursor(nullptr);mouse_confined_=false;
            }
        }

        // The settings panel (panel/panel.cpp) over all the game and its add-ons drew: ImGui's triangles through this
        // device's own Direct3D 8 calls, as an overlay draws, so the headset's menu panel takes them too. Each clip rectangle
        // is a viewport (pre-transformed vertices keep their place; the viewport only cuts).
        std::vector<IDirect3DTexture8 *> panel_textures_;
        struct PanelVertex { float x, y, z, rhw; DWORD colour; float u, v; };
        std::vector<PanelVertex> panel_vertices_;
        static DWORD panel_argb(ImU32 c) { return (c & 0xff00ff00u) | (c & 0xffu) << 16 | (c >> 16 & 0xffu); }   // (ImGui's ABGR)
        void panel_texture(ImTextureData *t)
        {
            auto *texture = reinterpret_cast<IDirect3DTexture8 *>(static_cast<uintptr_t>(t->GetTexID()));
            if (t->Status == ImTextureStatus_WantDestroy && t->UnusedFrames > 0) {
                if (texture) {
                    panel_textures_.erase(std::remove(panel_textures_.begin(), panel_textures_.end(), texture), panel_textures_.end());
                    texture->Release();
                }
                t->SetTexID(ImTextureID_Invalid);
                t->SetStatus(ImTextureStatus_Destroyed);
                return;
            }
            if (t->Status != ImTextureStatus_WantCreate && t->Status != ImTextureStatus_WantUpdates) return;
            if (!texture) {
                if (FAILED(CreateTexture(t->Width, t->Height, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &texture))) return;
                panel_textures_.push_back(texture);
                t->SetTexID(static_cast<ImTextureID>(reinterpret_cast<uintptr_t>(texture)));
            }
            // shortcut: an update sends the whole picture again; glyphs are added rarely (a new size), so it stays cheap
            D3DLOCKED_RECT lock{};
            if (FAILED(texture->LockRect(0, &lock, nullptr, 0))) return;
            for (int y = 0; y < t->Height; ++y) {
                const auto *from = static_cast<const ImU32 *>(t->GetPixelsAt(0, y));
                auto *to = reinterpret_cast<DWORD *>(static_cast<uint8_t *>(lock.pBits) + size_t(y) * lock.Pitch);
                for (int x = 0; x < t->Width; ++x) to[x] = panel_argb(from[x]);
            }
            texture->UnlockRect(0);
            t->SetStatus(ImTextureStatus_OK);
        }
        void draw_panel()
        {
            ImDrawData *d = xi12::panel::frame(backbuffer_->width(), backbuffer_->height());
            if (!d) return;
            if (d->Textures)
                for (ImTextureData *t : *d->Textures) if (t->Status != ImTextureStatus_OK) panel_texture(t);
            if (d->TotalVtxCount == 0) return;
            DWORD block = 0;
            if (FAILED(CreateStateBlock(D3DSBT_ALL, &block))) return;
            IDirect3DSurface8 *rt = nullptr, *ds = nullptr;
            GetRenderTarget(&rt);
            GetDepthStencilSurface(&ds);
            SetRenderTarget(backbuffer_, nullptr);
            SetVertexShader(D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1);
            SetPixelShader(0);
            static const DWORD render_states[][2] = {
                {D3DRS_ZENABLE, FALSE}, {D3DRS_ZWRITEENABLE, FALSE}, {D3DRS_ALPHATESTENABLE, FALSE}, {D3DRS_CULLMODE, D3DCULL_NONE},
                {D3DRS_LIGHTING, FALSE}, {D3DRS_FOGENABLE, FALSE}, {D3DRS_STENCILENABLE, FALSE}, {D3DRS_FILLMODE, D3DFILL_SOLID},
                {D3DRS_SHADEMODE, D3DSHADE_GOURAUD}, {D3DRS_ALPHABLENDENABLE, TRUE}, {D3DRS_BLENDOP, D3DBLENDOP_ADD},
                {D3DRS_SRCBLEND, D3DBLEND_SRCALPHA}, {D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA}, {D3DRS_COLORWRITEENABLE, 0xf}};
            for (const auto &s : render_states) SetRenderState(D3DRENDERSTATETYPE(s[0]), s[1]);
            static const DWORD stage_states[][2] = {
                {D3DTSS_COLOROP, D3DTOP_MODULATE}, {D3DTSS_COLORARG1, D3DTA_TEXTURE}, {D3DTSS_COLORARG2, D3DTA_DIFFUSE},
                {D3DTSS_ALPHAOP, D3DTOP_MODULATE}, {D3DTSS_ALPHAARG1, D3DTA_TEXTURE}, {D3DTSS_ALPHAARG2, D3DTA_DIFFUSE},
                {D3DTSS_MINFILTER, D3DTEXF_LINEAR}, {D3DTSS_MAGFILTER, D3DTEXF_LINEAR}, {D3DTSS_MIPFILTER, D3DTEXF_NONE},
                {D3DTSS_ADDRESSU, D3DTADDRESS_CLAMP}, {D3DTSS_ADDRESSV, D3DTADDRESS_CLAMP}, {D3DTSS_TEXCOORDINDEX, 0},
                {D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE}};
            for (const auto &s : stage_states) SetTextureStageState(0, D3DTEXTURESTAGESTATETYPE(s[0]), s[1]);
            SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
            SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
            const float width = float(backbuffer_->width()), height = float(backbuffer_->height());
            for (const ImDrawList *list : d->CmdLists) {
                panel_vertices_.resize(list->VtxBuffer.Size);
                for (int i = 0; i < list->VtxBuffer.Size; ++i) {
                    const ImDrawVert &v = list->VtxBuffer[i];   // (half a pixel back: Direct3D 8's pixel centres)
                    panel_vertices_[i] = {v.pos.x - d->DisplayPos.x - 0.5f, v.pos.y - d->DisplayPos.y - 0.5f, 0, 1, panel_argb(v.col), v.uv.x, v.uv.y};
                }
                for (const ImDrawCmd &c : list->CmdBuffer) {
                    if (c.UserCallback || !c.ElemCount) continue;   // (the panel sets no callbacks)
                    const float x0 = (std::max)(0.0f, std::floor(c.ClipRect.x - d->DisplayPos.x)), y0 = (std::max)(0.0f, std::floor(c.ClipRect.y - d->DisplayPos.y));
                    const float x1 = (std::min)(width, std::ceil(c.ClipRect.z - d->DisplayPos.x)), y1 = (std::min)(height, std::ceil(c.ClipRect.w - d->DisplayPos.y));
                    if (x1 <= x0 || y1 <= y0) continue;
                    const D3DVIEWPORT8 clip{DWORD(x0), DWORD(y0), DWORD(x1 - x0), DWORD(y1 - y0), 0.0f, 1.0f};
                    SetViewport(&clip);
                    SetTexture(0, reinterpret_cast<IDirect3DTexture8 *>(static_cast<uintptr_t>(c.GetTexID())));
                    DrawIndexedPrimitiveUP(D3DPT_TRIANGLELIST, 0, UINT(panel_vertices_.size()), c.ElemCount / 3, list->IdxBuffer.Data + c.IdxOffset,
                        sizeof(ImDrawIdx) == 2 ? D3DFMT_INDEX16 : D3DFMT_INDEX32, panel_vertices_.data(), sizeof(PanelVertex));
                }
            }
            SetRenderTarget(rt, ds);
            if (rt) rt->Release();
            if (ds) ds->Release();
            ApplyStateBlock(block);
            DeleteStateBlock(block);
        }

        void draw_mouse_pointer()
        {
            if(!vr_ui_enabled_ || !cursor_ || !vr_ui_target_) return;
            POINT mouse{};RECT client{};
            if(!GetCursorPos(&mouse) || !ScreenToClient(r_.hwnd,&mouse) || !GetClientRect(r_.hwnd,&client) ||
                client.right<=0 || client.bottom<=0 || !PtInRect(&client,mouse)) return;
            auto *target=static_cast<Surface8 *>(vr_ui_target_.Get());
            if(!stereo_.prepare_panel(target->width(),target->height())) return;
            if(!pointer_image_.res) {
                if(pointer_pixels_.empty()) {
                    // Loader-neutral fallback; the game need not provide a cursor surface.
                    static const char *arrow[]={"X","XX","XOX","XOOX","XOOOX","XOOOOX","XOOOOOX","XOOOOOOX",
                        "XOOOOOOOX","XOOOOOOOOX","XOOOOOOOOOX","XOOOOOOOOOOX","XOOOOOOOOOOOX","XOOOOOOOOOOOOX",
                        "XOOOOOOOXXXXXX","XOOOOXOOX","XOOOX XOOX","XOOX  XOOX","XOX    XOOX","XX     XOOX","X       XX"};
                    pointer_width_=16;pointer_height_=24;pointer_pixels_.resize(16*24*4);
                    for(UINT y=0;y<std::size(arrow);++y) for(UINT x=0;x<strlen(arrow[y]);++x) {
                        const uint32_t pixel=arrow[y][x]=='X'?0xff000000:arrow[y][x]=='O'?0xffffffff:0;
                        memcpy(pointer_pixels_.data()+(y*16+x)*4,&pixel,4);
                    }
                }
                if(!pointer_image_.create(this,pointer_width_,pointer_height_,1,1,0,D3DFMT_A8R8G8B8,D3DPOOL_MANAGED,false)) return;
                pointer_image_.shadow[0]=pointer_pixels_;
            }
            const float sx=float(target->width())/client.right,sy=float(target->height())/client.bottom;
            if(stereo_.draw_pointer(this,pipe_,pointer_image_,(float(mouse.x)-pointer_hot_x_)*sx,(float(mouse.y)-pointer_hot_y_)*sy,
                pointer_width_*sx,pointer_height_*sy)) {
                dirty_=DIRTY_ALL;bound_pso_=nullptr;bound_topo_=D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;
                memset(bound_vb_,0,sizeof bound_vb_);memset(bound_stride_,0,sizeof bound_stride_);bound_ib_=0;
            }
        }

		bool full_stereo_viewport() const
		{
			return vp_.X == 0 && vp_.Y == 0 && vp_.Width == rt_->width() && vp_.Height == rt_->height();
		}

		bool prepare_stereo_target(const VertexDecl &decl)
		{
			// The game draws perspective geometry into a texture and composites
			// it to the swap image later. Keep compositor, UI and tiny query
			// viewports on their original surfaces.
			if (decl.rhw || !rt_->container || !ds_ || rt_->subresource() || ds_->subresource() ||
				xf_[1]._34 == 0 || xf_[1]._44 != 0 || !full_stereo_viewport())
				return false;
			if (!stereo_selected_)
			{
				const auto depth = res_dsv_format(ds_->img);
				if (depth == DXGI_FORMAT_UNKNOWN || !stereo_.set_targets(rt_->img->res, depth))
					return false;
				stereo_scene_ = rt_;
				stereo_scene_depth_ = ds_;
				stereo_selected_ = true;
				stereo_world_projection_ = xf_[1];
				if (stereo_.producer.configured())
				{
					D3DMATRIX room;
					stereo_.set_camera_basis(xf_[0], vr_camera_.room_from_view(room) ? &room : nullptr);
				}
			}
			if (rt_ != stereo_scene_.Get() || ds_ != stereo_scene_depth_.Get())
				return false;
			if (stereo_projection_dirty_)
			{
				stereo_.set_projection(xf_[1], stereo_world_projection_);
				stereo_projection_dirty_ = false;
				dirty_ |= DIRTY_VSCOMMON;
			}
			return true;
		}

		bool prepare_stereo_label()
		{
            if (vr_cursor_draw_ && stereo_selected_ && vr_camera_.valid() &&
                vr_cursor_.screen_to_clip(rt_->height(),vr_camera_.reference_view(),vr_camera_.reference_projection(),
                    vr_camera_.base_view(),vr_camera_.flat_projection(),stereo_label_from_screen_)) {
                stereo_.set_projection(vr_camera_.reference_projection(),stereo_world_projection_);
                stereo_projection_dirty_=true;dirty_|=DIRTY_VSCOMMON;++vr_cursor_.draws;return true;
            }
			if ((vr_skip_&16) || !vr_labels_.active() || !stereo_selected_ || rt_ != stereo_scene_.Get() || ds_ != stereo_scene_depth_.Get())
				return false;
			if (stereo_label_scope_ != vr_labels_.scopes)
			{
				stereo_label_scope_ = vr_labels_.scopes;
				const bool followed = vr_camera_.following();
				// The first scene draw can be sky with a rotation-only view.
				// The scoped name draw still has the full game camera.
				// A damage number is drawn inside the effect pass (identity view): use the game camera's own view.
				const auto &view = followed ? vr_camera_.reference_view() : vr_labels_.damage() ? camera_view_ : xf_[0];
				const auto &proj = followed ? vr_camera_.reference_projection() : xf_[1];
				const auto &base = followed ? vr_camera_.base_view() : view;
				const auto &flat = followed ? vr_camera_.flat_projection() : proj;
				stereo_label_valid_ = vr_labels_.screen_to_clip(vp_, view, proj, base, flat, stereo_label_from_screen_);
				if (stereo_label_valid_)
				{
					stereo_.set_projection(proj, stereo_world_projection_);
					stereo_projection_dirty_ = true; // a subsequent ordinary world draw restores its projection
					dirty_ |= DIRTY_VSCOMMON;
				}
			}
			return stereo_label_valid_;
		}

		bool is_panel_draw(const DrawKey &key, const VertexDecl &decl)
		{
            if(independent_view_target_ || vr_names_.cursor_sprite()) return false;
			if (!vr_ui_enabled_ || !stereo_.mode || !stereo_selected_ || !key.write_mask ||
                (!decl.rhw && (xf_[1]._34!=0 || xf_[1]._44==0)) ||
                (vr_cursor_draw_ && (stereo_label_constants_ || label_flat_)))
				return false;
			// Aspect correction can composite the world onto a UI
			// intermediate and later copy that already-combined image to
			// the physical backbuffer. Capture the UI before the final copy.
			if (rt_ != stereo_scene_.Get() && !key.zenable &&
				image_of(tex_[0]) == static_cast<Surface8 *>(stereo_scene_.Get())->img)
			{
				vr_ui_candidate_ = rt_;
				return false;
			}
			if(!vr_ui_target_ || ui_windows_.hidden())return false;
            if(rt_==backbuffer_ && image_of(tex_[0])==static_cast<Surface8 *>(vr_ui_target_.Get())->img) {
                // The final composite contains the world too: never copy it
                // into the transparent UI layer. Only later overlays belong.
                vr_ui_backbuffer_ready_=true;return false;
            }
            if (rt_ != vr_ui_target_.Get() && (rt_!=backbuffer_ || !vr_ui_backbuffer_ready_))
				return false;
			// (an overlay's box drawn "colour times alpha, nothing beneath" (SRCALPHA/ZERO: Windower's Bars) is laid on the
			// see-through panel as an ordinary translucent box: there is no picture beneath it there to replace)
			const bool over = key.src == D3DBLEND_SRCALPHA && (key.dst == D3DBLEND_INVSRCALPHA || key.dst == D3DBLEND_ZERO);
			const bool additive = (key.src == D3DBLEND_SRCALPHA || key.src == D3DBLEND_ONE) && key.dst == D3DBLEND_ONE;
			const bool premultiplied = key.src == D3DBLEND_ONE && key.dst == D3DBLEND_INVSRCALPHA;   // (an overlay's text: Windower's)
			if (key.blend && (key.op != D3DBLENDOP_ADD || (!over && !additive && !premultiplied && !(screen_level_scope_ && screen_overlay_draw()))))
			{
				++vr_ui_unsupported_blends_;
				// (each blend turned away, once: an overlay tool's draws that never reach the panel show here)
				const uint32_t seen = (key.src & 0xFF) | (key.dst & 0xFF) << 8 | (key.op & 0xFF) << 16 | (rt_ == backbuffer_ ? 1u << 24 : 0u);
				if (vr_ui_blends_logged_.size() < 16 && vr_ui_blends_logged_.insert(seen).second)
					log("native: VR UI: a draw %s with blend %u/%u op %u is not taken onto the panel", rt_ == backbuffer_ ? "over the back buffer" : "into the UI target",
						unsigned(key.src), unsigned(key.dst), unsigned(key.op));
				return false;
			}
			const auto *panel_source=static_cast<Surface8 *>(vr_ui_target_.Get());
            if (stereo_.prepare_panel(panel_source->width(), panel_source->height())) {
                if(rt_==backbuffer_ && rt_!=vr_ui_target_.Get())++vr_ui_overlay_draws_;
                else if(!ui_windows_.inside())++vr_ui_outside_draws_;
				return true;
            }
			vr_ui_enabled_ = false;
			stereo_.producer.set_ui_size(0, 0);
			return false;
		}

		// Bind on the eye list what prepare() bound on the main list, plus the eye pipeline and targets.
		bool bind_eye_list()
		{
			D3D12_CPU_DESCRIPTOR_HANDLE rtvs[3], dsv;
			if (!stereo_.eye_target(rtvs[0], dsv))
				return false;
			auto *e = r_.eye();
			auto &b = eye_bound_;
			if (b.epoch != r_.epoch)
			{
				b = {};
				b.epoch = r_.epoch;
			}
			// The look in the eyes: one of the game's covered-floor layers writes its share beside the colour, into both
			// eyes' sun pictures (look_eyes.inl), as the main list's eye draw below does.
			const UINT targets = eye_layer_ && sun_draw_mask_ ? 3u : 1u;
			if (b.targets != targets)
			{
				if (targets == 3)
				{
					eye_sun_.views(rtvs + 1, LookSunTargets::kWhole);
					r_.eye_reference(eye_sun_.term()); r_.eye_reference(eye_sun_.depth());
				}
				e->OMSetRenderTargets(targets, rtvs, FALSE, &dsv);
				b.targets = targets;
			}
			if (b.pso != stereo_pso_) { e->SetPipelineState(stereo_pso_); b.pso = stereo_pso_; }
			const D3D12_GPU_VIRTUAL_ADDRESS cbv[4] = { ff_bound_ ? ffvs_addr_ : vsc_addr_, cur_pixel_shader_ ? psc_addr_ : 0, pscommon_addr_, vscommon_addr_ };
			for (UINT i = 0; i < 4; ++i)
				if (cbv[i] && cbv[i] != b.cbv[i]) { e->SetGraphicsRootConstantBufferView(i, cbv[i]); b.cbv[i] = cbv[i]; }
			if (cur_bounce_ && (cur_bounce_ != b.bounce || cur_bounce_table_.ptr != b.bounce_table))
			{   // bounce light: the meters' constants and pictures, as prepare() bound them on the main list
				e->SetGraphicsRootConstantBufferView(r_.bounce_root, cur_bounce_);
				e->SetGraphicsRootDescriptorTable(r_.bounce_root + 1, cur_bounce_table_);
				b.bounce = cur_bounce_; b.bounce_table = cur_bounce_table_.ptr;
				for (const auto &picture : bounce_pictures_) if (picture) r_.eye_reference(picture.Get());
			}
			if (cur_srv_table_.ptr != b.srv) { e->SetGraphicsRootDescriptorTable(4, cur_srv_table_); b.srv = cur_srv_table_.ptr; }
			if (cur_sampler_table_.ptr != b.sampler) { e->SetGraphicsRootDescriptorTable(5, cur_sampler_table_); b.sampler = cur_sampler_table_.ptr; }
			for (UINT s = 0; s < 16; ++s)
				if ((cur_stream_mask_ >> s) & 1)
					if (memcmp(&b.vb[s], &cur_vb_[s], sizeof b.vb[s])) { e->IASetVertexBuffers(s, 1, &cur_vb_[s]); b.vb[s] = cur_vb_[s]; }
			if (cur_ib_.BufferLocation && memcmp(&b.ib, &cur_ib_, sizeof b.ib)) { e->IASetIndexBuffer(&cur_ib_); b.ib = cur_ib_; }
			if (b.topo != bound_topo_) { e->IASetPrimitiveTopology(bound_topo_); b.topo = bound_topo_; }
			const UINT stencil = rs_[D3DRS_STENCILREF] & 0xFF;
			if (cur_stencil_ && b.stencil != stencil) { e->OMSetStencilRef(stencil); b.stencil = stencil; }
			float min_z = stereo_label_constants_ ? 0.f : vp_.MinZ, max_z = stereo_label_constants_ ? 1.f : vp_.MaxZ;
			if (max_z < min_z) std::swap(min_z, max_z);
			if (b.min_z != min_z || b.max_z != max_z)
			{
				const D3D12_VIEWPORT viewport{0, 0, float(stereo_.width), float(stereo_.height), min_z, max_z};
				const D3D12_RECT scissor{0, 0, LONG(stereo_.width), LONG(stereo_.height)};
				e->RSSetViewports(1, &viewport); e->RSSetScissorRects(1, &scissor);
				b.min_z = min_z; b.max_z = max_z;
			}
			// Later writes to anything these draws read must wait until the eye list has run (Renderer::transition).
			// Static buffers need no entry: their memory is only written by the copies that run before both lists.
			const uint64_t serial = r_.stats_submits + 1;
			for (UINT s = 0; s < 4; ++s)
				if (Image *img = image_of(tex_[s]); img && img->res && img->eye_ref != serial) { img->eye_ref = serial; r_.eye_reference(img->res); }
			return true;
		}

		template<class Draw>
		void emit_prepared_draw(Draw draw)
		{
            if(independent_view_target_) {
#if defined(XI12_SCENE_DEBUG) && defined(XI12_ACTOR_HANDOFF)
                if (drawing_flare_) ++flare_draw_count_;
#endif
                draw(); count_sun_draw(); if(effect_recipe_drawing_) ++effect_recipe_draws_; if(vr_names_.drawing()) { if(vr_names_.cursor_scope()) ++vr_names_.cursor_draws; else ++vr_names_.glyphs; ++stereo_.eye_commands; } return; }
#ifdef XI12_ACTOR_HANDOFF
            // A body our copy covers on the main view: its game draws stay out of the game's picture (ours is drawn there).
            const bool actor_main_covered=scenery_ && scenery_->original_actor_in_picture;
#else
            const bool actor_main_covered=false;
#endif
            if(screen_copy_scope_ && !independent_view_target_ && stereo_selected_ && stereo_scene_ &&
               rt_!=stereo_scene_.Get() && image_of(tex_[0])==static_cast<Surface8 *>(stereo_scene_.Get())->img &&
               vs_==(D3DFVF_XYZRHW|D3DFVF_DIFFUSE|D3DFVF_TEX1) && !ps_ &&
               !rs_[D3DRS_ZENABLE] && !rs_[D3DRS_ZWRITEENABLE] && !rs_[D3DRS_ALPHABLENDENABLE] &&
               tss_[0][D3DTSS_COLOROP]==D3DTOP_MODULATE2X && tss_[1][D3DTSS_COLOROP]==D3DTOP_DISABLE)
                ++screen_copy_seen_;
            if(history_copy_phase_ || history_composite_scope_)observe_history_draw();
            if(crossfade_copy_scope_ || crossfade_composite_scope_)observe_crossfade_draw();
			if((!(vr_skip_&1) || !stereo_pso_) && !actor_main_covered) { draw(); count_sun_draw(); }
			if (framegen_layer_pso_) framegen_layers_draw(draw);   // (frame generation's interface layers: the same draw twice more)
#ifdef XI12_SCENE_DEBUG
			if(scenery_ && scenery_->pair_frame==r_.frame && rt_==scenery_->reference.Get() &&
			   (scenery_->pair_holds_original || (!scenery_->original_covered
#ifdef XI12_ACTOR_HANDOFF
			    && !scenery_->original_actor_covered
#endif
			   ))) {
				auto &s=*scenery_; r_.transition(s.comparison.res,s.comparison.state,D3D12_RESOURCE_STATE_RENDER_TARGET);
				r_.transition(s.comparison_depth.res,s.comparison_depth.state,D3D12_RESOURCE_STATE_DEPTH_WRITE);
				const auto color=s.comparison.rtv_handle(this,0),depth=s.comparison_depth.dsv_handle(this);
				r_.list->OMSetRenderTargets(1,&color,FALSE,&depth); draw(); dirty_|=DIRTY_RT;
			}
#endif
			if (stereo_.mode || stereo_.producer.configured())
				++stereo_.reference_commands;
			if (distortion_composite_ && vs_==(D3DFVF_XYZ|D3DFVF_DIFFUSE|D3DFVF_TEX1) && !ps_ && tss_[1][D3DTSS_COLOROP]==D3DTOP_DISABLE) {
				distortion_composite_consumed_=true; return; // its recognized recipe supplies current eye copies below
			}
            if(full_distortion_consumer_) return; // native flat above ran once; pure eye recipe follows this primitive
			if(scenery_ && scenery_->rendered_frame==r_.frame && scenery_->original_eye_covered) return;
#ifdef XI12_ACTOR_HANDOFF
            if(scenery_ && scenery_->original_actor_eyes==3) return;
#endif

#ifdef XI12_ACTOR_HANDOFF
            if (native_halo_drawing_ || native_flare_drawing_ || native_flash_drawing_) return; // Its private queued snapshot supplies the eye submissions.
#endif
			auto *list = r_.list;
			if (panel_pso_ && !(vr_skip_&4))
			{
				list->SetPipelineState(panel_pso_);
				stereo_.bind_panel();
				// The game's menus reach the panel from a menu-sized image and are stretched to the window on the
				// desktop. Addon overlays are drawn straight to the window, so stretch them the same way here;
				// otherwise they sit at their window pixel positions and the pointer does not line up with them.
				const bool overlay = rt_==backbuffer_ && rt_!=vr_ui_target_.Get();
				if (overlay)
				{
					const auto *panel = static_cast<Surface8 *>(vr_ui_target_.Get());
					const float sx = float(panel->width()) / rt_->width(), sy = float(panel->height()) / rt_->height();
					D3D12_VIEWPORT v = { vp_.X * sx, vp_.Y * sy, vp_.Width * sx, vp_.Height * sy, vp_.MinZ, vp_.MaxZ };
					if (v.MaxDepth < v.MinDepth) std::swap(v.MaxDepth, v.MinDepth);
					list->RSSetViewports(1, &v);
					const D3D12_RECT sc = { LONG(v.TopLeftX), LONG(v.TopLeftY), LONG(std::ceil(v.TopLeftX + v.Width)), LONG(std::ceil(v.TopLeftY + v.Height)) };
					list->RSSetScissorRects(1, &sc);
					dirty_ |= DIRTY_VP;
				}
				draw();
				stereo_.mark_panel_draw();
				bound_pso_ = nullptr;
				dirty_ |= DIRTY_RT;
			}
			if (!stereo_pso_ || (vr_skip_&2))
				return;
			++vr_class_draws_[6];
			for(unsigned bit=0;bit<6;++bit) vr_class_draws_[bit]+=(eye_class_>>bit)&1;
			if (eye_class_ & (vr_skip_>>16))
				return;
			if (r_.eye_enabled && stereo_.mode == 1 && bind_eye_list())
			{
				// The draw callbacks issue their draw on r_.list; nothing else happens while it is redirected.
				auto *flat = r_.list;
				r_.list = r_.eye();
				draw();
				r_.list = flat;
				++r_.eye_commands;
				++stereo_.eye_commands;
				if (stereo_label_constants_)
					++stereo_.label_commands;
				return;   // the main list still has the game's target and state bound
			}
			list->SetPipelineState(stereo_pso_);
			stereo_.set_viewport(stereo_label_constants_ ? 0.f : vp_.MinZ, stereo_label_constants_ ? 1.f : vp_.MaxZ);
            unsigned actor_eyes=0;
#ifdef XI12_ACTOR_HANDOFF
            if(scenery_)actor_eyes=scenery_->original_actor_eyes;
#endif
			if (stereo_.mode == 1)
			{
                if(!(actor_eyes&1)) {
                    if(eye_layer_ && sun_draw_mask_) {   // with both eyes' sun pictures beside (look_eyes.inl)
                        D3D12_CPU_DESCRIPTOR_HANDLE share[2]; eye_sun_.views(share,LookSunTargets::kWhole);
                        stereo_.bind(0,share,2);
                    } else
				        stereo_.bind(0);
				    draw();
				    ++stereo_.eye_commands;
                }
			}
			else
			{
                // A failed independent eye must not replay into its already-covered peer.
                if(!(actor_eyes&1)) {
				    stereo_.bind(1);
				    draw();
                    ++stereo_.eye_commands;
                }
                if(!(actor_eyes&2)) {
				    stereo_.bind(2);
				    list->SetGraphicsRootConstantBufferView(3, vscommon_addr_ + D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT);
				    draw();
				    list->SetGraphicsRootConstantBufferView(3, vscommon_addr_);
                    ++stereo_.eye_commands;
                }
			}
			if (stereo_label_constants_)
				++stereo_.label_commands;
			bound_pso_ = nullptr;
			dirty_ |= DIRTY_RT | DIRTY_VP;
		}

        template<class Draw> void conditioned_draw(Draw draw) {
#ifdef XI12_ACTOR_HANDOFF
            const auto *answer=eye_draw_condition_;
            if(answer && (answer->state==CharacterEyeAnswer::Hidden || answer->state==CharacterEyeAnswer::Unavailable))return;
            const bool conditional=answer && answer->state==CharacterEyeAnswer::Conditional;
            if(conditional) {
                if(r_.recording_eye())r_.eye_reference(answer->predicate);
                r_.list->SetPredication(answer->predicate,answer->offset,D3D12_PREDICATION_OP_EQUAL_ZERO);
            }
#endif
            draw();
#ifdef XI12_SCENE_DEBUG
            if(full_distortion_consumer_) {
                if(independent_view_target_)++full_distortion_eye_commands_;
                else ++full_distortion_native_commands_;
            }
#endif
#ifdef XI12_ACTOR_HANDOFF
            if(conditional)r_.list->SetPredication(nullptr,0,D3D12_PREDICATION_OP_EQUAL_ZERO);
#endif
        }

		void draw_indexed(UINT count, UINT first, INT base)
		{
			emit_prepared_draw([&] { conditioned_draw([&] {r_.list->DrawIndexedInstanced(count,1,first,base,0);}); });
		}

		void draw_vertices(UINT count, UINT first)
		{
			emit_prepared_draw([&] { conditioned_draw([&] {r_.list->DrawInstanced(count,1,first,0);}); });
		}

		HRESULT draw_up(D3DPRIMITIVETYPE type, UINT prims, const void *data, UINT stride)
		{
			if (eyes_label_draw(type, prims, data, stride))
				return D3D_OK;
			const UINT n = index_count(type, prims);
			up_ = true;
			UploadAlloc a;
			effect_light_corners(data,stride,n);
			const bool ok = prepare(type,prims) && upload_prepared(type, prims, a, UINT64(n) * stride);
			effect_light_vertices_=nullptr;
			up_ = false;
			if (!ok)
				return D3D_OK;
			if (dump_)
				dump_vertices(static_cast<const uint8_t *>(data), stride, (std::min)(n, 4u));
			if (independent_view_target_ == &names_target_) look_name_bounds(data, stride, 0, n);   // (a name's glyphs)
			memcpy(a.cpu, data, SIZE_T(n) * stride);
			D3D12_VERTEX_BUFFER_VIEW v = { a.gpu, n * stride, stride };
			r_.list->IASetVertexBuffers(0, 1, &v);
			cur_vb_[0] = v;
			bound_vb_[0] = 0;
			if (type == D3DPT_TRIANGLEFAN)
			{
				if (!fan_indices(prims, nullptr, D3DFMT_UNKNOWN, 0))
					return D3D_OK;
				draw_indexed(prims * 3, 0, 0);
			}
			else
				draw_vertices(n, 0);
			return D3D_OK;
		}

		// ---- draw preparation ------------------------------------------------------------------------------------
		// After prepare(): room for a draw's own vertices (and indices). A full ring can end the list in upload(): what
		// prepare() bound went with it, so both are taken again on the next list and prepare() binds once more.
		bool upload_prepared(D3DPRIMITIVETYPE type, UINT prims, UploadAlloc &v, UINT64 v_bytes, UploadAlloc *i = nullptr, UINT64 i_bytes = 0)
		{
			for (int tries = 0; tries < 2; ++tries)
			{
				v = r_.upload(v_bytes, 16);
				if (i) *i = r_.upload(i_bytes, 16);
				r_.ensure_open();
				if (r_.epoch == epoch_)
					return v.cpu && (!i || i->cpu);
				if (!prepare(type, prims))
					return false;
			}
			return false;   // (together more than the ring holds)
		}

		bool fan_indices(UINT prims, const uint8_t *src, D3DFORMAT fmt, UINT)
		{
			UploadAlloc a = r_.upload(UINT64(prims) * 3 * 4, 16);
			if (!a.cpu)
				return false;
			uint32_t *o = reinterpret_cast<uint32_t *>(a.cpu);
			auto at = [&](UINT i) -> uint32_t {
				if (!src) return i;
				return fmt == D3DFMT_INDEX32 ? reinterpret_cast<const uint32_t *>(src)[i] : reinterpret_cast<const uint16_t *>(src)[i];
			};
			for (UINT p = 0; p < prims; ++p)
			{
				o[p * 3 + 0] = at(0);
				o[p * 3 + 1] = at(p + 1);
				o[p * 3 + 2] = at(p + 2);
			}
			D3D12_INDEX_BUFFER_VIEW iv = { a.gpu, prims * 12, DXGI_FORMAT_R32_UINT };
			r_.list->IASetIndexBuffer(&iv);
			cur_ib_ = iv;
			dirty_ |= DIRTY_INDICES;
			return true;
		}

		// `sun`: the draw writes a character's sun share and depth too (sun_body_draw): the sun's two pictures
		// are bound beside the colour. When that cannot be (no depth bound), sun_draw_mask_ is cleared: today's pipeline.
		void bind_targets(bool sun = false)
		{
			r_.ensure_open();
			// These can submit and reopen the lists (Renderer::transition), so they come before the new-list check.
			Image *rt = rt_->img;
			Image *ds = ds_ ? ds_->img : nullptr;
			if (independent_view_target_ && independent_view_target_ != &names_target_) {
				proxy_stale_ = true; proxy_why_ = 2;   // our own bodies and effects draw into the world depth
			}
			if (!independent_view_target_ && ds && ds == world_depth_ && ds->res_w) {
				// (the copy is made again only for a draw that tests depth, and goes stale only after a draw that writes it)
				const bool tests = rs_[D3DRS_ZENABLE] != D3DZB_FALSE;
				if (!rt->res_w)
					ds = look_proxy_depth(tests);   // the game's own-size pictures test a copy of the depth at their size
				else if (tests && rs_[D3DRS_ZWRITEENABLE]) {
					proxy_stale_ = true; proxy_why_ = 1;   // the world depth itself is written
				}
			}
			if (!independent_view_target_)   // our own view of a body binds its own target below
			{
				rt->upload_dirty(this);
				r_.transition(rt->res, rt->state, D3D12_RESOURCE_STATE_RENDER_TARGET);
				if (ds && ds->res)
					r_.transition(ds->res, ds->state, D3D12_RESOURCE_STATE_DEPTH_WRITE);
			}
			if (r_.epoch != epoch_)
			{
				// A new command list: nothing is bound, and transient uploads from older lists may be recycled.
				epoch_ = r_.epoch;
				dirty_ = DIRTY_ALL;
				bound_pso_ = nullptr;
				memset(bound_vb_, 0, sizeof(bound_vb_));
				memset(bound_stride_, 0, sizeof(bound_stride_));
				bound_ib_ = 0;
				bound_topo_ = D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;
				memset(last_srvs_, 0, sizeof(last_srvs_));
				vsc_addr_ = psc_addr_ = ffvs_addr_ = vscommon_addr_ = pscommon_addr_ = 0;
				bounce_ff_addr_ = 0;
			}
            if(independent_view_target_) {
                const auto &target=*independent_view_target_;
                if(sun && target.depth!=DXGI_FORMAT_UNKNOWN) {
                    D3D12_CPU_DESCRIPTOR_HANDLE rtvs[4]{target.rtv};
                    const LookSunTargets &into=sun_targets_for(target);   // (an eye's slice in VR)
                    into.views(rtvs+1,sun_slice_for(target));
                    if(sun_draw_lamps_) rtvs[3]=into.lamps_view(sun_slice_for(target));
                    r_.list->OMSetRenderTargets(sun_draw_lamps_?4:3,rtvs,FALSE,&target.dsv);
                } else {
                    if(sun) { sun_draw_mask_=0; sun_draw_kind_=SunDrawMissed; sun_draw_lamps_=false; }
                    r_.list->OMSetRenderTargets(1,&target.rtv,FALSE,target.depth==DXGI_FORMAT_UNKNOWN?nullptr:&target.dsv);
                }
                sun_bound_=sun && sun_draw_mask_!=0;
                bound_rtv_format_=target.color;bound_dsv_format_=target.depth;
                D3D12_VIEWPORT viewport{0,0,float(target.width),float(target.height),0,1};
                D3D12_RECT scissor{0,0,LONG(target.width),LONG(target.height)};
                if(&target==&names_target_ && world_picture_) {
                    // Names after the copy: the game's world pixels land proportionally on the window-size layer.
                    const float sx=look_scale(target.width,world_picture_->width),sy=look_scale(target.height,world_picture_->height);
                    viewport={vp_.X*sx,vp_.Y*sy,vp_.Width*sx,vp_.Height*sy,vp_.MinZ,vp_.MaxZ};
                    if(viewport.MaxDepth<viewport.MinDepth) std::swap(viewport.MaxDepth,viewport.MinDepth);
                    scissor={LONG(std::floor(viewport.TopLeftX)),LONG(std::floor(viewport.TopLeftY)),
                             LONG(std::ceil(viewport.TopLeftX+viewport.Width)),LONG(std::ceil(viewport.TopLeftY+viewport.Height))};
                }
                r_.list->RSSetViewports(1,&viewport);r_.list->RSSetScissorRects(1,&scissor);
                dirty_&=~(DIRTY_RT|DIRTY_VP);return;
            }
			if (sun || sun_bound_)   // the sun's pictures are bound for this draw only
				dirty_ |= DIRTY_RT;
			if (dirty_ & DIRTY_RT)
			{
				const D3D12_CPU_DESCRIPTOR_HANDLE rtv = rt->rtv_handle(this, rt_->subresource());
				D3D12_CPU_DESCRIPTOR_HANDLE dsv = {};
				// D3D8 lets the depth buffer be larger than the target; D3D12 needs it at least as large. D3D8's rule on the
				// sizes the game believes, then D3D12's on the real ones ( can draw both at another size).
				const UINT rt_real_w = rt->res_w ? rt->res_w : rt_->width(), rt_real_h = rt->res_h ? rt->res_h : rt_->height();
				bool use_ds = ds && ds->res && ds->width >= rt_->width() && ds->height >= rt_->height();
				if (use_ds && (ds->real_width() < rt_real_w || ds->real_height() < rt_real_h)) {
					use_ds = false;
					if (!look_depth_warned_) { look_depth_warned_ = true; log("native: look: a %ux%u depth bound with a %ux%u picture at our size was dropped", ds->real_width(), ds->real_height(), rt_real_w, rt_real_h); }
				}
				if (use_ds)
					dsv = ds->dsv_handle(this);
				if (sun && use_ds)
				{
					D3D12_CPU_DESCRIPTOR_HANDLE rtvs[4]{rtv};
					sun_targets_.views(rtvs + 1);
					if (sun_draw_lamps_)
						rtvs[3] = sun_targets_.lamps_view();
					r_.list->OMSetRenderTargets(sun_draw_lamps_ ? 4 : 3, rtvs, FALSE, &dsv);
				}
				else
				{
					if (sun)
					{
						sun_draw_mask_ = 0;
						sun_draw_kind_ = SunDrawMissed;
						sun_draw_lamps_ = false;
					}
					r_.list->OMSetRenderTargets(1, &rtv, FALSE, use_ds ? &dsv : nullptr);
				}
				sun_bound_ = sun && sun_draw_mask_ != 0;
				bound_dsv_format_ = use_ds ? res_dsv_format(ds) : DXGI_FORMAT_UNKNOWN;
				bound_dsv_ = use_ds ? dsv : D3D12_CPU_DESCRIPTOR_HANDLE{};
				bound_rtv_format_ = rt->res->GetDesc().Format;
				dirty_ &= ~DIRTY_RT;
			}
			if (dirty_ & DIRTY_VP)
			{
				// The game's viewport in its own pixels, onto the picture's real size (factor 1: exactly today's numbers).
				const float sx = look_scale(rt->res_w, rt->width), sy = look_scale(rt->res_h, rt->height);
				D3D12_VIEWPORT v = { vp_.X * sx, vp_.Y * sy, vp_.Width * sx, vp_.Height * sy, vp_.MinZ, vp_.MaxZ };
				if (v.MaxDepth < v.MinDepth) std::swap(v.MaxDepth, v.MinDepth);
				r_.list->RSSetViewports(1, &v);
				D3D12_RECT sc = { look_map(LONG(vp_.X), rt->res_w, rt->width, false), look_map(LONG(vp_.Y), rt->res_h, rt->height, false),
					look_map(LONG(vp_.X + vp_.Width), rt->res_w, rt->width, true), look_map(LONG(vp_.Y + vp_.Height), rt->res_h, rt->height, true) };
				r_.list->RSSetScissorRects(1, &sc);
				dirty_ &= ~DIRTY_VP;
			}
		}

		static DXGI_FORMAT res_dsv_format(Image *ds)
		{
			switch (format_info(ds->format).srv)
			{
			case DXGI_FORMAT_R24_UNORM_X8_TYPELESS: return DXGI_FORMAT_D24_UNORM_S8_UINT;
			case DXGI_FORMAT_R16_UNORM: return DXGI_FORMAT_D16_UNORM;
			case DXGI_FORMAT_R32_FLOAT: return DXGI_FORMAT_D32_FLOAT;
			default: return DXGI_FORMAT_UNKNOWN;
			}
		}

		const VertexDecl *fvf_decl(DWORD fvf)
		{
			auto it = fvf_decls_.find(fvf);
			if (it == fvf_decls_.end())
			{
				VertexDecl d;
				decl_from_fvf(fvf, d);
				it = fvf_decls_.emplace(fvf, std::move(d)).first;
			}
			return &it->second;
		}

		bool translate(ShaderObj *o, uint32_t cube_mask)
		{
			if (o->translate_failed)
				return false;
			if (!o->pixel)
			{
				if (!o->hlsl.empty())
					return true;
				sm1::Result res = sm1::translate_vs(o->code.data());
				if (!res.ok)
				{
					o->translate_failed = true;
					log("native: vertex shader %016llx not translated: %s", static_cast<unsigned long long>(o->hash), res.error.c_str());
					return false;
				}
				o->hlsl = res.hlsl;
				return true;
			}
			auto it = o->ps_by_mask.find(cube_mask);
			if (it == o->ps_by_mask.end())
			{
				sm1::Result res = sm1::translate_ps(o->code.data(), cube_mask);
				if (!res.ok)
				{
					o->translate_failed = true;
					log("native: pixel shader %016llx not translated: %s", static_cast<unsigned long long>(o->hash), res.error.c_str());
					return false;
				}
				it = o->ps_by_mask.emplace(cube_mask, res.hlsl).first;
			}
			o->hlsl = it->second;
			return true;
		}

		bool prepare(D3DPRIMITIVETYPE type, UINT primitive_count
#ifdef XI12_ACTOR_HANDOFF
			, const D3D12_VERTEX_BUFFER_VIEW *actor_streams = nullptr
#endif
		)
		{
			if (!rt_ || lamp_halo_hidden_)   // (a lamp's glow card, lamp_halos off: the game ran it; nothing of it is drawn)
				return false;
			// DLSS's effects mask: the world picture before the frame's first effect draw (no interface pending in it)
			if (effect_scope_ && rt_->img == world_picture_ && !independent_view_target_ && !stereo_.mode && !ui_count_)
				look_effects_before();
			// ... and in the headset, path tracing's: the eyes' pictures before the frame's first effect draw into them
			if (effect_scope_ && stereo_.mode && stereo_selected_ && rt_ == stereo_scene_.Get() && !independent_view_target_ && !ui_count_)
				eyes_copy_before(true);
			// (light from spells and abilities: effect_lights.inl; in the headset the game draws them into the scene the eyes take)
			if (effect_light_kind_ && !independent_view_target_ && !ui_count_ &&
				(rt_->img == world_picture_ || (stereo_.mode && stereo_selected_ && rt_ == stereo_scene_.Get())))
				effect_light_note(primitive_count);

			// vertex input and shaders
			const VertexDecl *decl = nullptr;
			ShaderObj *vso = nullptr, *pso = nullptr;
			if (vs_ & 0x80000000)
			{
				auto it = shaders_.find(vs_);
				if (it == shaders_.end())
					return false;
				decl = &it->second->decl;
				if (!it->second->code.empty())
				{
					if (!translate(it->second, 0))
						return false;
					vso = it->second;
				}
			}
			else
				decl = fvf_decl(vs_);
			if (names_scope_ || independent_view_target_ == &names_target_)
				look_route_names(*decl);   // names after the copy
			stereo_pso_ = nullptr;
			panel_pso_ = nullptr;
            const bool independent_actor = independent_view_target_ != nullptr;
            // VR's per-eye names (VrNames::draw_eye): each name's glyphs a card at its place in the world, mapped into this
            // eye (name_card_clip), the VR name size around the name's own point.
            const bool name_card=independent_actor && stereo_.mode && decl->rhw &&
                (label_layer_ || (vr_names_.drawing() && !vr_names_.cursor_scope()));
            if(name_card!=name_card_on_ || (name_card && (label_layer_ || name_card_serial_!=vr_names_.anchor_serial))) {
                dirty_|=DIRTY_VSCOMMON;name_card_on_=name_card;name_card_serial_=vr_names_.anchor_serial;
                if(name_card) name_card_clip_=label_layer_ ? label_layer_clip_ : name_card_clip();
            }
			const bool screen_overlay = stereo_.mode && screen_overlay_draw();
            const bool stereo_draw = !independent_actor && stereo_.mode && (screen_overlay || prepare_stereo_target(*decl));
			const bool stereo_label = !independent_actor && stereo_.mode && decl->rhw && !label_flat_ && prepare_stereo_label();

            const auto camera_flags=stereo_draw && !decl->rhw?effect_camera_flags():0;
            if(camera_flags || stereo_effect_camera_)dirty_|=DIRTY_VSCOMMON;
            stereo_effect_camera_=camera_flags!=0;
            const bool viewspace=(camera_flags&12)==12;
            const bool effect_batch=!viewspace && stereo_draw && !vso && !decl->rhw && prepare_effect_batch(type,primitive_count);
            if(effect_batch || effect_batch!=stereo_effect_batch_) dirty_|=DIRTY_VSCOMMON;
            stereo_effect_batch_=effect_batch;
			D3DMATRIX sprite_clips[2]{};
            D3DMATRIX camera_clips[2]{};
            if(camera_flags) {
                const auto *centre=reinterpret_cast<const float *>(effect_space_element_+effect_element.matrix+48);
                const auto offset=effect_depth_enabled() && !(camera_flags&0x400000)?*reinterpret_cast<const float *>(effect_space_element_+0x128):0.f;
                stereo_.effect_camera_clips(camera_flags,effect_batch,{centre[0],centre[1],centre[2]},camera_clips,offset,effect_depth_rule);
                ++effect_space_prepared_;dirty_|=DIRTY_VSCOMMON;
            }
			// An effect billboard faces each eye, at any distance.
            const bool billboard = !camera_flags && !effect_batch && stereo_draw && !vso && !decl->rhw && effect_billboard_draw() &&
				(stereo_.billboard_matrices(xf_[0],xf_[10],sprite_clips,effect_depth_offset(),effect_depth_rule), true);
            const bool card = !camera_flags && !effect_batch && !billboard && stereo_draw && !vso && primitive_count==2 &&
#ifdef XI12_SCENE_DEBUG
                (!scenery_ || scenery_->inspection.sky_cards) &&
#endif
				(type==D3DPT_TRIANGLELIST || type==D3DPT_TRIANGLESTRIP || type==D3DPT_TRIANGLEFAN) &&
				stereo_.sky_card_matrices(xf_[0],xf_[10],sprite_clips);
			// Sky geometry: fixed-function, no depth writes, rotation-only view.
            const bool sprite = billboard || card || (!camera_flags && !effect_batch && stereo_draw && !vso && !decl->rhw && !rs_[D3DRS_ZWRITEENABLE] &&
				stereo_.sky_dome_matrices(xf_[0],xf_[10],sprite_clips));
			if(sprite || stereo_sprite_constants_ != sprite) dirty_ |= DIRTY_VSCOMMON;
			stereo_sprite_constants_=sprite;
            bool effect_tc=stereo_draw && !vso && !decl->rhw && effect_specular_scope_;
#ifdef XI12_SCENE_DEBUG
            if(scenery_ && scenery_->inspection.effect_texcoords==0) effect_tc=false;
#endif
            if(effect_tc || effect_tc!=stereo_effect_tc_) dirty_|=DIRTY_VSCOMMON;
            stereo_effect_tc_=effect_tc;
			if (stereo_label != stereo_label_constants_)
			{
				stereo_label_constants_ = stereo_label;
				dirty_ |= DIRTY_VSCOMMON;
			}
			look_world_draw(*decl);   // the camera shift and texture sharpness of a world draw
			eye_layer_ = false;
			sun_draw_mask_ = sun_body_draw(*decl, vso != nullptr);   // a character's sun share beside its colour
			sun_layer_ = false;
			if (!sun_draw_mask_ && !sun_draw_kind_)   // or one of the game's sun-lit scenery layers, with our own light
				sun_draw_mask_ = sun_layer_draw(*decl, vso != nullptr);
			// "sun gamelayers off" (the default; the Experimental tab): a draw of the layers' kind is not drawn at all.
			if (!look_used_.sun_layers_drawn && sun_layer_kind_) { sun_layer_ = false; sun_draw_mask_ = 0; sun_draw_kind_ = SunDrawNone; ++layers_hidden_; return false; }
			// Lamps and torches as our own lights on characters: such a draw (never a layer) writes the lamp surface too.
			sun_draw_lamps_ = sun_draw_mask_ && !sun_layer_ && lamps_marked_ && frame_lamps_frame_ == r_.frame &&
				(independent_view_target_ ? sun_targets_for(*independent_view_target_) : sun_targets_).lamps(r_.frame);
			look_size_game_picture();
			bind_targets(sun_draw_mask_ != 0 && !eye_layer_);   // (VR: the share goes with the copy into the eyes)
			ID3D12GraphicsCommandList *l = r_.list;

			// textures (stages 0-3)
			DrawKey k;
			k.name_card = name_card ? 1 : 0;
			D3D12_CPU_DESCRIPTOR_HANDLE srvs[8];
			uint32_t cube_mask = 0, feedback_mask = 0;
			for (UINT s = 0; s < 4; ++s)
			{
				srvs[s] = r_.null_srv_2d;
				srvs[4 + s] = r_.null_srv_cube;
				Image *img = image_of(tex_[s]);
				if (img && img->res && img->srv != UINT(-1) && (img == rt_->img || (ds_ && img == ds_->img)))
				{
					// The texture is also the current render (or depth) target. D3D8 leaves the result undefined; we
					// bind nothing in its place (what D3D11 does), so the target stays writable. Sampling gives zero.
					feedback_mask |= 1u << s;
					k.stage_type[s] = img->faces == 6 ? 2 : 1;
					if (img->faces == 6)
						cube_mask |= 1u << s;
				}
				else if (img && img->res && img->srv != UINT(-1))
				{
					img->upload_dirty(this);
					r_.transition(img->res, img->state, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
					const bool cube = img->faces == 6;
					srvs[cube ? 4 + s : s] = r_.srv_cpu.at(img->srv);
					k.stage_type[s] = cube ? 2 : 1;
					if (cube)
						cube_mask |= 1u << s;
				}
			}
			if (ps_)
			{
				auto it = shaders_.find(ps_);
				if (it == shaders_.end() || !translate(it->second, cube_mask))
					return false;
				pso = it->second;
			}

			// stream buffers (static data uploads must be recorded before the draw)
			D3D12_VERTEX_BUFFER_VIEW views[16];
			UINT max_stream = 0;
			if (!up_)
			{
				for (UINT s = 0; s < 16; ++s)
				{
					if (!(decl->stream_mask & (1u << s)))
						continue;
#ifdef XI12_ACTOR_HANDOFF
					if (actor_streams && s < 2)
						views[s] = actor_streams[s];
					else
#endif
					{
						VertexBuffer8 *vb = streams_[s].vb;
						if (!vb)
							return false;
						views[s] = { vb->buf.gpu_address(this), vb->buf.size, streams_[s].stride };
					}
					max_stream = s + 1;
				}
			}
			D3D12_INDEX_BUFFER_VIEW iview = {};
			if (ib_ && !up_)
				iview = { ib_->buf.gpu_address(this), ib_->buf.size, ib_->format == D3DFMT_INDEX32 ? DXGI_FORMAT_R32_UINT : DXGI_FORMAT_R16_UINT };

			// pipeline key
			k.decl_hash = decl->hash;
			k.vs_hash = vso ? vso->hash : 0;
			k.ps_hash = pso ? pso->hash : 0;
			const DWORD fog_table = rs_[D3DRS_FOGTABLEMODE], fog_vertex = rs_[D3DRS_FOGVERTEXMODE];
			if (rs_[D3DRS_FOGENABLE])
			{
				if (fog_table != D3DFOG_NONE)
				{
					k.fog_mode = static_cast<uint8_t>(fog_table == D3DFOG_EXP ? 2 : fog_table == D3DFOG_EXP2 ? 3 : 1);
					k.fog_table = 1;
				}
				else if (fog_vertex != D3DFOG_NONE && !vso)
					k.fog_mode = static_cast<uint8_t>(fog_vertex == D3DFOG_EXP ? 2 : fog_vertex == D3DFOG_EXP2 ? 3 : 1);
				else
					k.fog_mode = 4;
			}
			if (rs_[D3DRS_ALPHATESTENABLE])
				k.alpha_func = static_cast<uint8_t>(rs_[D3DRS_ALPHAFUNC]);
			k.specular_add = !pso && rs_[D3DRS_SPECULARENABLE] ? 1 : 0;
			if (!vso)
			{
				uint32_t f = 0;
				uint32_t regs = 0;
				for (const auto &e : decl->elems) regs |= 1u << e.reg;
				if (decl->rhw) f |= FFVS_RHW;
				if (regs & (1u << 3)) f |= FFVS_NORMAL;
				if (regs & (1u << 5)) f |= FFVS_DIFFUSE;
				if (regs & (1u << 6)) f |= FFVS_SPECULAR;
				if (rs_[D3DRS_LIGHTING]) f |= FFVS_LIGHTING;
				if (rs_[D3DRS_SPECULARENABLE]) f |= FFVS_SPECULAR_ON;
				if (rs_[D3DRS_LOCALVIEWER]) f |= FFVS_LOCALVIEWER;
				if (rs_[D3DRS_NORMALIZENORMALS]) f |= FFVS_NORMALIZE;
				if (f & FFVS_LIGHTING)
				{
					auto src = [&](DWORD st, uint32_t shift) {
						DWORD v = rs_[st];
						if (!rs_[D3DRS_COLORVERTEX]) v = D3DMCS_MATERIAL;
						if (v == D3DMCS_COLOR1 && !(f & FFVS_DIFFUSE)) v = D3DMCS_MATERIAL;
						if (v == D3DMCS_COLOR2 && !(f & FFVS_SPECULAR)) v = D3DMCS_MATERIAL;
						f |= (v & 3) << shift;
					};
					src(D3DRS_DIFFUSEMATERIALSOURCE, FFVS_SRC_DIFFUSE_SHIFT);
					src(D3DRS_AMBIENTMATERIALSOURCE, FFVS_SRC_AMBIENT_SHIFT);
					src(D3DRS_SPECULARMATERIALSOURCE, FFVS_SRC_SPECULAR_SHIFT);
					src(D3DRS_EMISSIVEMATERIALSOURCE, FFVS_SRC_EMISSIVE_SHIFT);
				}
				f |= 4u << FFVS_STAGES_SHIFT;
				for (UINT s = 0; s < 4; ++s)
				{
					const DWORD tci = tss_[s][D3DTSS_TEXCOORDINDEX], ttf = tss_[s][D3DTSS_TEXTURETRANSFORMFLAGS];
					const UINT set = tci & 0xFFFF, gen = (tci >> 16) & 3;
					UINT insize = 0;
					for (const auto &e : decl->elems)
						if (e.reg == 7 + set)
							insize = e.format == DXGI_FORMAT_R32_FLOAT ? 1 : e.format == DXGI_FORMAT_R32G32_FLOAT ? 2 : e.format == DXGI_FORMAT_R32G32B32_FLOAT ? 3 : 4;
					k.ff_tc[s] = (set & 0xFF) | (gen << 8) | ((ttf & 7) << 10) | ((ttf & D3DTTFF_PROJECTED) ? 1u << 13 : 0) | (insize << 14);
				}
				k.ff_vs = f;
			}
			if (!pso)
			{
				// Only what changes the output goes into the key: unused arguments, disabled stages and unsampled
				// textures are left out, so equal shaders aren't compiled twice.
				bool active = true;
				for (UINT s = 0; s < 4; ++s)
				{
					const DWORD *t = tss_[s];
					const DWORD cop = t[D3DTSS_COLOROP];
					if (!active || cop == D3DTOP_DISABLE)
					{
						active = false;
						memset(k.ff_ps[s], 0, sizeof(k.ff_ps[s]));
						k.stage_type[s] = 0;
						k.stage_misc[s] = 0;
						continue;
					}
					bool uses_tex = false;
					auto put = [&](UINT op, DWORD a1, DWORD a2, DWORD a0, uint8_t *dst) {
						bool u0 = false, u1 = false, u2 = false;
						switch (op)
						{
						case D3DTOP_DISABLE: case 0: break;
						case D3DTOP_SELECTARG1: u1 = true; break;
						case D3DTOP_SELECTARG2: u2 = true; break;
						case D3DTOP_MULTIPLYADD: case D3DTOP_LERP: u0 = u1 = u2 = true; break;
						default: u1 = u2 = true; break;
						}
						dst[0] = static_cast<uint8_t>(op);
						dst[1] = u1 ? static_cast<uint8_t>(a1) : 0;
						dst[2] = u2 ? static_cast<uint8_t>(a2) : 0;
						dst[3] = u0 ? static_cast<uint8_t>(a0) : 0;
						// An op that reads the texture of a stage with none bound passes the current colour on, as D3D
						// does (Wine's rule from its tests on Windows): Windower's plain boxes (Bars' meters) are
						// MODULATE of TEXTURE and DIFFUSE with no texture, black when the texture read as (0,0,0,1).
						if (!k.stage_type[s] && ((dst[1] & 0xF) == D3DTA_TEXTURE || (dst[2] & 0xF) == D3DTA_TEXTURE || (dst[3] & 0xF) == D3DTA_TEXTURE))
						{
							dst[0] = D3DTOP_SELECTARG1;
							dst[1] = D3DTA_CURRENT;
							dst[2] = dst[3] = 0;
						}
						for (int a = 1; a <= 3; ++a)
							if (dst[a] && (dst[a] & 0xF) == D3DTA_TEXTURE)
								uses_tex = true;
						if (op == D3DTOP_BLENDTEXTUREALPHA || op == D3DTOP_BLENDTEXTUREALPHAPM)
							uses_tex = true;
					};
					put(cop, t[D3DTSS_COLORARG1], t[D3DTSS_COLORARG2], t[D3DTSS_COLORARG0], &k.ff_ps[s][0]);
					put(t[D3DTSS_ALPHAOP], t[D3DTSS_ALPHAARG1], t[D3DTSS_ALPHAARG2], t[D3DTSS_ALPHAARG0], &k.ff_ps[s][4]);
					if (!uses_tex)
						k.stage_type[s] = 0;
					k.stage_misc[s] = static_cast<uint8_t>((t[D3DTSS_RESULTARG] == 5 ? 1 : 0) |
						((uses_tex && (t[D3DTSS_TEXTURETRANSFORMFLAGS] & D3DTTFF_PROJECTED)) ? 2 : 0));
				}
				// Texture coordinates nobody samples don't matter either (fixed-function pixel stage only).
				if (!vso)
					for (UINT s = 0; s < 4; ++s)
						if (!k.stage_type[s])
							k.ff_tc[s] = 0;
			}
#ifdef XI12_ACTOR_HANDOFF
            if (drawing_flare_ && flare_gpu_alpha_ && !vso && !pso) k.stage_misc[0] |= 16;
            if (drawing_flare_tint_ && !pso) k.stage_misc[0] |= 32;
            if (drawing_halo_ && halo_gpu_alpha_ && !pso) {
                k.stage_misc[0] |= 4;
                if (drawing_halo_->element[0x16c]==0x44) k.stage_misc[0] |= 8;
            }
#endif
			if (!vso)
			{
				uint32_t &f = k.ff_vs;
				bool reflect = false, normal_gen = false;
				for (UINT s = 0; s < 4; ++s)
				{
					const UINT gen = (k.ff_tc[s] >> 8) & 3;
					reflect |= gen == 3;
					normal_gen |= gen == 1 || gen == 3;
				}
				if (f & FFVS_RHW)
					f &= ~(FFVS_LIGHTING | FFVS_SPECULAR_ON | (0xFFu << FFVS_SRC_DIFFUSE_SHIFT));
				if (!(f & FFVS_LIGHTING))
					f &= ~FFVS_SPECULAR_ON;
				if (!((f & FFVS_LIGHTING) && (f & FFVS_SPECULAR_ON)) && !reflect)
					f &= ~FFVS_LOCALVIEWER;
				if (!(f & FFVS_NORMAL) || !((f & FFVS_LIGHTING) || normal_gen))
					f &= ~FFVS_NORMALIZE;
			}
			if (k.alpha_func == D3DCMP_ALWAYS)
				k.alpha_func = 0;
			k.blend = rs_[D3DRS_ALPHABLENDENABLE] ? 1 : 0;
			if (k.blend)
			{
				k.src = static_cast<uint8_t>(rs_[D3DRS_SRCBLEND]);
				k.dst = static_cast<uint8_t>(rs_[D3DRS_DESTBLEND]);
				k.op = static_cast<uint8_t>(rs_[D3DRS_BLENDOP]);
			}
			k.write_mask = static_cast<uint8_t>(rs_[D3DRS_COLORWRITEENABLE] & 0xF);
			k.dsv = bound_dsv_format_;
			k.rtv = bound_rtv_format_;
			if (independent_view_target_ == &names_target_ || label_layer_)
				k.panel = 1;   // premultiplied: the names layer is laid over the world later, with the same result as today
			if (k.dsv != DXGI_FORMAT_UNKNOWN)
			{
				k.zenable = rs_[D3DRS_ZENABLE] ? 1 : 0;
				if (k.zenable)   // with depth off, write, function and bias don't change anything
				{
					k.zwrite = rs_[D3DRS_ZWRITEENABLE] ? 1 : 0;
					k.zfunc = static_cast<uint8_t>(rs_[D3DRS_ZFUNC]);
					k.zbias = static_cast<int8_t>(rs_[D3DRS_ZBIAS] & 0x1F);
				}
				if (rs_[D3DRS_STENCILENABLE])
				{
					k.stencil = 1;
					k.sfail = static_cast<uint8_t>(rs_[D3DRS_STENCILFAIL]);
					k.szfail = static_cast<uint8_t>(rs_[D3DRS_STENCILZFAIL]);
					k.spass = static_cast<uint8_t>(rs_[D3DRS_STENCILPASS]);
					k.sfunc = static_cast<uint8_t>(rs_[D3DRS_STENCILFUNC]);
					k.sread = static_cast<uint8_t>(rs_[D3DRS_STENCILMASK]);
					k.swrite = static_cast<uint8_t>(rs_[D3DRS_STENCILWRITEMASK]);
				}
			}
			if (label_layer_)   // as a label drawn straight into the eyes (below)
			{
				const bool on_top = k.zenable && k.zfunc == D3DCMP_ALWAYS;
				k.zenable = k.zwrite = !vr_cursor_draw_; k.stencil = 0; k.zbias = 0;
				k.zfunc = on_top ? D3DCMP_ALWAYS : D3DCMP_LESSEQUAL;
			}
			k.cull = static_cast<uint8_t>(rs_[D3DRS_CULLMODE]);
			k.fill = static_cast<uint8_t>(rs_[D3DRS_FILLMODE]);
			k.topology = static_cast<uint8_t>(type == D3DPT_POINTLIST ? D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT
				: (type == D3DPT_LINELIST || type == D3DPT_LINESTRIP) ? D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE : D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE);
			const bool opaque_replace = !k.blend || (k.src == D3DBLEND_ONE && k.dst == D3DBLEND_ZERO && k.op == D3DBLENDOP_ADD);
			bool sun_receiver = sun_moon_view_active_ && !vso && !pso && k.zwrite && opaque_replace &&
				(k.ff_vs & (FFVS_LIGHTING | FFVS_NORMAL)) == (FFVS_LIGHTING | FFVS_NORMAL);
			// Authored terrain transition layers carry the same directional/ambient
			// shader terms as the base; preserve their original alpha and depth state.
			bool terrain_transition = k.zenable && k.blend && k.src == D3DBLEND_SRCALPHA &&
				k.dst == D3DBLEND_INVSRCALPHA && k.op == D3DBLENDOP_ADD;
			const bool terrain_surface = (k.zwrite && !k.blend) || terrain_transition;
			const bool sun_terrain = sun_moon_view_active_ && sun_moon_projection_active_ && vso && pso &&
				vso->sun_moon_terrain && pso->sun_moon_terrain && terrain_surface && shadows_.uses_zone_light()
				;
			if (sun_draw_mask_)
			{
				// the ray-traced sun's share and depth beside the colour (the parked shadow map does not also
				// receive here). A fading body's offscreen pass, below full opacity, blends its share by its fade (aref.y).
				// One of the game's sun-lit scenery layers (sun_layer_draw) blends its share by its own alpha alone.
				sun_receiver = false;
				if (!eye_layer_)   // (VR's layer: the light split for the eyes' copy alone, below)
					k.ff_vs |= FFVS_SUN_TERM | (!sun_layer_ && sun_body_fade_ < 1.f ? FFVS_SUN_TERM_FADED : 0u) |
						(!sun_layer_ && look_used_.bodies_pixel ? FFVS_SUN_PIXEL : 0u);   // (a character: its sun and moon per pixel)
				// Bounce light: such a draw (a character, one of the game's sun-lit layers) reads the light meters too, in
				// a frame our scenery does.
				if (bounce_ff_frame_ == r_.frame && !vso && (k.ff_vs & FFVS_LIGHTING) && !(k.ff_vs & FFVS_RHW))
					k.stage_misc[0] |= 64;
				// Lamps and torches as our own lights: a character's draw writes the lamp surface as a fourth target.
				if (sun_draw_lamps_)
					k.stage_misc[0] |= 128;
			}
			if (sun_receiver)
				k.ff_vs |= FFVS_SUN_SHADOW;
			if (sun_terrain)
				k.ff_vs |= VS_SUN_TERRAIN | (sun_clip_xyw_ ? VS_SUN_CLIP_XYW : 0);
			if ((sun_receiver || sun_terrain) && shadows_.detail_active())
			{
				k.ff_vs |= PS_SUN_DETAIL;
				if (shadows_.near_world_active())
					k.ff_vs |= PS_SUN_NEAR_WORLD;
			}

			if (feedback_mask)
			{
				// Diagnostics: is the stage actually read (fixed function after normalisation, or a pixel shader)?
				static int logged = 0;
				if (logged < 12)
				{
					++logged;
					for (UINT s = 0; s < 4; ++s)
						if (feedback_mask & (1u << s))
						{
							const Image *img = image_of(tex_[s]);
							log("native: frame %llu: stage %u texture is the current %s target (%ux%u, %u levels, rt subresource %u); "
								"read by %s, colorop %u", static_cast<unsigned long long>(r_.frame), s, img == rt_->img ? "render" : "depth",
								img->width, img->height, img->levels, rt_->subresource(),
								pso ? "pixel shader" : (k.stage_type[s] ? "fixed-function stage" : "nobody"),
								static_cast<unsigned>(tss_[s][D3DTSS_COLOROP]));
						}
				}
			}
			if (dump_)
				dump_draw(type, k, vso, pso, *decl);
			ID3D12PipelineState *state = last_pso_;
			if (!state || memcmp(&k, &last_pso_key_, sizeof(k)) != 0)
			{
				state = pipe_.get(k, *decl, vso, pso);
				if (!state)
					return false;
				last_pso_key_ = k;
				last_pso_ = state;
			}
			if (state != bound_pso_)
			{
				l->SetPipelineState(state);
				bound_pso_ = state;
			}
			if ((stereo_draw || stereo_label) && (k.dsv != DXGI_FORMAT_UNKNOWN || vr_cursor_draw_ || screen_overlay))
			{
				auto eye_key = k;
				eye_key.stereo = stereo_.mode;
				if (eye_layer_ && sun_draw_mask_) eye_key.ff_vs |= FFVS_SUN_TERM;   // The look in the eyes: the layer's share there
                if(screen_overlay) eye_key.dsv=stereo_.depth_format();
				if (stereo_.format != DXGI_FORMAT_UNKNOWN)
					eye_key.rtv = stereo_.format;
				if (stereo_label)
				{
					eye_key.ff_vs |= FFVS_EYE_LABEL;
                    eye_key.dsv = stereo_.depth_format();
					eye_key.zenable = !vr_cursor_draw_;
					eye_key.zwrite = !vr_cursor_draw_;
					eye_key.stencil = 0;
					eye_key.zfunc = k.zenable && k.zfunc==D3DCMP_ALWAYS ? D3DCMP_ALWAYS : D3DCMP_LESSEQUAL;   // (Overhead's parts drawn on top)
				}
                if(effect_tc) for(auto &tc:eye_key.ff_tc) if(((tc>>8)&3)==1) {
                    // Screen-facing geometry already preserves its native camera-space normal.
                    if(!sprite && !viewspace && !(camera_flags && (camera_flags&1) && !(camera_flags&0x1c0))) tc|=1u<<30;
                    // Authored bit 1 appends camera rotation after the authored texture orientation.
                    if((effect_specular_flags_&3)==3) tc|=1u<<31;
                }
                if(effect_batch) { eye_key.ff_vs|=FFVS_EYE_BATCH;eye_key.decl_hash=effect_batch_decl_.hash; }
                stereo_pso_ = pipe_.get(eye_key,effect_batch?effect_batch_decl_:*decl,vso,pso);
				eye_class_ = (k.blend?1u:0u)|(vso?2u:0u)|(!k.zwrite?4u:0u)|(stereo_label?8u:0u)|(sprite?32u:0u);
				if (stereo_pso_ && !stereo_label)
				{
#ifdef XI12_ACTOR_HANDOFF
					if (actor_streams)
						{ ++stereo_.actor_draws; eye_class_|=16u; }
					else
#endif
					if (vso)
						++stereo_.translated_draws;
					else
						++stereo_.fixed_draws;
				}
			}
			if (is_panel_draw(k, *decl))
			{
				auto panel_key = k;
				panel_key.panel = screen_level_scope_ && screen_overlay ? (k.dst==D3DBLEND_ONE?3:2) : 1;
				panel_key.rtv = stereo_.format;
				panel_key.dsv = DXGI_FORMAT_UNKNOWN;
				panel_key.zenable = panel_key.zwrite = panel_key.stencil = 0;
				panel_pso_ = pipe_.get(panel_key, *decl, vso, pso);
			}
			framegen_layer_pso_ = framegen_layers_live_ ? framegen_layer_pso(k, *decl, vso, pso) : nullptr;
			if (k.stencil)
				l->OMSetStencilRef(rs_[D3DRS_STENCILREF] & 0xFF);

			// constants
			if (vso)
			{
				if (dirty_ & DIRTY_VSC || !vsc_addr_ || vs_shadow_bound_ != sun_terrain)
				{
					UploadAlloc a = r_.upload(sizeof(vsc_) + (sun_terrain ? sizeof clip_to_shadow_ : 0), 256);
					memcpy(a.cpu, vsc_, sizeof(vsc_));
					if (sun_terrain)
						memcpy(a.cpu + sizeof(vsc_), &clip_to_shadow_, sizeof clip_to_shadow_);
					vsc_addr_ = a.gpu;
					vs_shadow_bound_ = sun_terrain;
					dirty_ &= ~DIRTY_VSC;
				}
				l->SetGraphicsRootConstantBufferView(0, vsc_addr_);
				ff_bound_ = false;
				cur_bounce_ = 0;
				if (sun_terrain)
				{
					shadows_.bind_receiver();
					++sun_moon_terrain_draws_;
				}
			}
			else
			{
				// The tuning tab's characters in shade: this draw's sun copy takes that share of the ambient light, by
				// the colour sources the move weighs (a new source needs new constants too).
				// One of the game's sun-lit scenery layers takes the tab's shadow darkness instead, as our scenery does.
				const bool layer = sun_layer_ && sun_draw_mask_;
				const float body_shade = !sun_draw_mask_ ? 0.f : layer ? sun_layer_darkness_ : sun_body_shade_;
				const uint32_t shade_sources = body_shade != 0 ? (k.ff_vs >> FFVS_SRC_DIFFUSE_SHIFT) & 0xF : 0u;
				// The check "characters' ambient light off": a body's own draws get none.
				const bool body_ambient_off = sun_char_ambient_off_ && sun_light_frame_ == r_.frame && body_scope_actor_ != 0;   // (only in a frame of our own light)
				// The check "FFXI's own light off": such a layer keeps only its copies of the zone's light, as our scenery does.
				const bool layer_light_off = layer && sun_game_light_off_;
				// Lamps and torches as our own lights: this draw's game lamps that the helper lights by are left out.
				const uint64_t own_lamps = sun_draw_lamps_ && sun_draw_mask_ ? r_.frame + 1 : 0;
				// A character under our own light on everything: the game's stand-in lights that are no copy of the zone's
				// go: the covered light with "no painted sunlight under roofs"; a lamp's directional light while our own
				// lamps light the character, and anything else unmatched during the hand-over's swing.
				const uint32_t body_rule = !(sun_draw_mask_ && !sun_layer_ && sun_all_on_) ? 0u :
					(look_used_.sun_layers ? 1u : 0u) | (sun_draw_lamps_ || sun_swinging_ ? 2u : 0u);
				if (dirty_ & DIRTY_FFVS || !ffvs_addr_ || !ff_bound_ || ff_shadow_bound_ != sun_receiver || ff_sun_bound_ != sun_draw_mask_ || ff_lamps_bound_ != own_lamps || ff_body_rule_bound_ != body_rule ||
					ff_shade_bound_ != body_shade || ff_shade_sources_ != shade_sources || ff_ambient_off_bound_ != body_ambient_off ||
					ff_layer_off_bound_ != layer_light_off || (sun_draw_mask_ && ff_shape_bound_ != sun_shape_serial_))
				{
					FFVSConstants c;
					build_ffvs(c, sun_receiver ? environment_.light() : nullptr, sun_draw_mask_, body_shade, shade_sources, own_lamps != 0, body_rule);
					ff_lamps_bound_ = own_lamps;
					ff_body_rule_bound_ = body_rule;
					if (body_ambient_off || layer_light_off)
					{
						c.global_ambient[0] = c.global_ambient[1] = c.global_ambient[2] = 0;
						for (auto &light : c.lights)
							light.ambient[0] = light.ambient[1] = light.ambient[2] = 0;
					}
					if (layer_light_off)
						for (auto &light : c.lights)
							if (light.att2_cost_cosp[3] == 0)
								light.diffuse[0] = light.diffuse[1] = light.diffuse[2] = light.specular[0] = light.specular[1] = light.specular[2] = 0;
					ff_ambient_off_bound_ = body_ambient_off;
					ff_layer_off_bound_ = layer_light_off;
					ff_sun_bound_ = sun_draw_mask_;
					ff_shape_bound_ = sun_shape_serial_;
					ff_shade_bound_ = body_shade;
					ff_shade_sources_ = shade_sources;
					UploadAlloc a = r_.upload(sizeof(c) + (sun_receiver ? sizeof view_to_shadow_ : 0), 256);
					memcpy(a.cpu, &c, sizeof(c));
					if (sun_receiver)
						memcpy(a.cpu + sizeof(c), &view_to_shadow_, sizeof view_to_shadow_);
					ffvs_addr_ = a.gpu;
					ff_shadow_bound_ = sun_receiver;
					dirty_ &= ~DIRTY_FFVS;
				}
				l->SetGraphicsRootConstantBufferView(0, ffvs_addr_);
				ff_bound_ = true;
				cur_bounce_ = 0;
				if (k.stage_misc[0] & 64)
				{
					// Bounce light: this frame's constants (once per list) and the meters' two pictures.
					if (!bounce_ff_addr_)
					{
						UploadAlloc a = r_.upload(sizeof bounce_ff_, 256);
						memcpy(a.cpu, &bounce_ff_, sizeof bounce_ff_);
						bounce_ff_addr_ = a.gpu;
					}
					l->SetGraphicsRootConstantBufferView(r_.bounce_root, bounce_ff_addr_);
					const D3D12_CPU_DESCRIPTOR_HANDLE pictures[2]{r_.srv_cpu.at(bounce_srvs_[0]), r_.srv_cpu.at(bounce_srvs_[1])};
					cur_bounce_table_ = r_.gpu_srv_table(pictures, 2);
					l->SetGraphicsRootDescriptorTable(r_.bounce_root + 1, cur_bounce_table_);
					cur_bounce_ = bounce_ff_addr_;   // (an eye draw binds the same on the eye list)
				}
				if (sun_receiver)
				{
					shadows_.bind_receiver();
					++sun_moon_receiver_draws_;
				}
			}
			if (pso && (dirty_ & DIRTY_PSC || !psc_addr_))
			{
				UploadAlloc a = r_.upload(sizeof(psc_), 256);
				memcpy(a.cpu, psc_, sizeof(psc_));
				psc_addr_ = a.gpu;
				dirty_ &= ~DIRTY_PSC;
			}
			if (pso)
				l->SetGraphicsRootConstantBufferView(1, psc_addr_);
			if (dirty_ & DIRTY_VSCOMMON || !vscommon_addr_)
			{
				VSCommon c = {};
				c.viewport[0] = static_cast<float>(vp_.X);
				c.viewport[1] = static_cast<float>(vp_.Y);
				c.viewport[2] = static_cast<float>((std::max)(1ul, vp_.Width));
				c.viewport[3] = static_cast<float>((std::max)(1ul, vp_.Height));
				c.depth[0] = vp_.MinZ;
				c.depth[1] = vp_.MaxZ;
				// Half a real pixel for every draw ( draws some pictures at another size than the game
				// believes): 3D draws through half_pixel, screen-pixel draws by moving the viewport origin (pipeline.cpp
				// maps x + 0.5 - vpr.x). Factor 1 gives exactly today's constants.
				float sx = 1.f, sy = 1.f;
				if (independent_view_target_ == &names_target_ && world_picture_)
					sx = look_scale(names_target_.width, world_picture_->width), sy = look_scale(names_target_.height, world_picture_->height);
				else if (!independent_view_target_)
					sx = look_scale(rt_->img->res_w, rt_->img->width), sy = look_scale(rt_->img->res_h, rt_->img->height);
				c.viewport[0] -= 0.5f / sx - 0.5f;
				c.viewport[1] -= 0.5f / sy - 0.5f;
				c.half_pixel[0] = (1.0f + 2 * shift_bound_[0]) / (c.viewport[2] * sx);   // + Stage 3's camera shift (0: off)
				c.half_pixel[1] = -(1.0f + 2 * shift_bound_[1]) / (c.viewport[3] * sy);
				c.fog[0] = f32(rs_[D3DRS_FOGSTART]);
				c.fog[1] = f32(rs_[D3DRS_FOGEND]);
				c.fog[2] = f32(rs_[D3DRS_FOGDENSITY]);
				constexpr UINT alignment = D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT;
				const UINT size = stereo_.mode == 2 ? 2 * alignment : stereo_.mode ? sizeof(StereoVSConstants) : sizeof(c);
				UploadAlloc a = r_.upload(size, alignment);
				if (stereo_.mode)
				{
					c.half_pixel[2] = 1.f / stereo_.width;
					c.half_pixel[3] = -1.f / stereo_.height;
					c.depth[2] = stereo_label_constants_ ? 1.f : 0.f;
                    c.depth[3] = sprite ? 1.f : 0.f;
                    StereoVSConstants eyes{c, {camera_flags?camera_clips[0]:sprite?sprite_clips[0]:stereo_.clip[0], camera_flags?camera_clips[1]:sprite?sprite_clips[1]:stereo_.clip[1]},
                        name_card_on_?name_card_clip_:(stereo_effect_tc_ || stereo_effect_batch_)?stereo_.texture_rotations:stereo_label_from_screen_};
					memcpy(a.cpu, &eyes, sizeof eyes);
					if (stereo_.mode == 2)
					{
                        eyes.clip[0] = camera_flags?camera_clips[1]:sprite?sprite_clips[1]:stereo_.clip[1];
                        if(stereo_effect_tc_ || stereo_effect_batch_) memcpy(&eyes.label_from_screen._11,&eyes.label_from_screen._21,4*sizeof(float));
						memcpy(a.cpu + alignment, &eyes, sizeof eyes);
					}
				}
				else
					memcpy(a.cpu, &c, sizeof c);
				vscommon_addr_ = a.gpu;
				dirty_ &= ~DIRTY_VSCOMMON;
				l->SetGraphicsRootConstantBufferView(3, vscommon_addr_);
			}
			// a fading body's share goes over the share below by its alpha times this (ff_ps_source).
			const float term_fade = (k.ff_vs & FFVS_SUN_TERM_FADED) ? sun_body_fade_ : 0.f;
			if (dirty_ & DIRTY_PSCOMMON || !pscommon_addr_ || pscommon_fade_ != term_fade)
			{
				PSCommon c = {};
				color4(rs_[D3DRS_TEXTUREFACTOR], c.tfactor);
				color4(rs_[D3DRS_FOGCOLOR], c.fog_color);
				c.alpha_ref[0] = static_cast<float>(rs_[D3DRS_ALPHAREF] & 0xFF);
#ifdef XI12_ACTOR_HANDOFF
                if (drawing_halo_) {
                    c.alpha_ref[1]=float(drawing_halo_->element[0xfb]);
                    c.alpha_ref[2]=halo_opacity_;
                    c.alpha_ref[3]=*reinterpret_cast<const float *>(drawing_halo_->element+0x134);
                }
#endif
				if (term_fade)   // never with a halo (sun_body_draw)
					c.alpha_ref[1] = term_fade;
				pscommon_fade_ = term_fade;
				if (shadows_.detail_active())
					memcpy(c.sun_detail, shadows_.detail_mapping().data(), sizeof c.sun_detail);
				UploadAlloc a = r_.upload(sizeof(c), 256);
				memcpy(a.cpu, &c, sizeof(c));
				pscommon_addr_ = a.gpu;
				dirty_ &= ~DIRTY_PSCOMMON;
				l->SetGraphicsRootConstantBufferView(2, pscommon_addr_);
			}

			// descriptor tables
#ifdef XI12_ACTOR_HANDOFF
            if (drawing_flare_)
                l->SetGraphicsRootShaderResourceView(r_.glow_root,flare_answer_->predicate->GetGPUVirtualAddress()+flare_answer_->offset);
            if (drawing_flare_tint_)
                l->SetGraphicsRootShaderResourceView(r_.glow_root,flare_tint_address_+flare_eye_*4);
            if (drawing_halo_ && halo_gpu_alpha_ && !pso)
                l->SetGraphicsRootShaderResourceView(r_.glow_root,halo_answer_->predicate->GetGPUVirtualAddress()+halo_answer_->offset);
#endif
			if (dirty_ & DIRTY_TEX || memcmp(srvs, last_srvs_, sizeof(srvs)) != 0)
			{
				cur_srv_table_ = r_.gpu_srv_table(srvs, 8);
				l->SetGraphicsRootDescriptorTable(4, cur_srv_table_);
				memcpy(last_srvs_, srvs, sizeof(srvs));
				dirty_ &= ~DIRTY_TEX;
			}
			if (dirty_ & DIRTY_SAMPLERS)
			{
				D3D12_SAMPLER_DESC sd[4];
				for (UINT s = 0; s < 4; ++s)
				{
					sampler_desc(s, sd[s]);
					add_mip_bias(sd[s], bias_bound_);   // world texture sharpness (0: off)
					add_aniso(sd[s], aniso_bound_ && !(tss_[s][D3DTSS_TEXTURETRANSFORMFLAGS] & D3DTTFF_PROJECTED));
				}
				cur_sampler_table_ = r_.gpu_sampler_table(sd, 4);
				l->SetGraphicsRootDescriptorTable(5, cur_sampler_table_);
				dirty_ &= ~DIRTY_SAMPLERS;
			}

			// input assembler
			if (!up_)
			{
				for (UINT s = 0; s < max_stream; ++s)
					if (decl->stream_mask & (1u << s))
					{
						cur_vb_[s] = views[s];
						if (bound_vb_[s] != views[s].BufferLocation || bound_stride_[s] != views[s].StrideInBytes || dirty_ & DIRTY_STREAMS)
						{
							l->IASetVertexBuffers(s, 1, &views[s]);
							bound_vb_[s] = views[s].BufferLocation;
							bound_stride_[s] = views[s].StrideInBytes;
						}
					}
				dirty_ &= ~DIRTY_STREAMS;
				if (iview.BufferLocation)
					cur_ib_ = iview;
				if (iview.BufferLocation && (dirty_ & DIRTY_INDICES || bound_ib_ != iview.BufferLocation))
				{
					l->IASetIndexBuffer(&iview);
					bound_ib_ = iview.BufferLocation;
					dirty_ &= ~DIRTY_INDICES;
				}
			}
			else
				dirty_ |= DIRTY_STREAMS;
			const D3D12_PRIMITIVE_TOPOLOGY topo = type == D3DPT_POINTLIST ? D3D_PRIMITIVE_TOPOLOGY_POINTLIST
				: type == D3DPT_LINELIST ? D3D_PRIMITIVE_TOPOLOGY_LINELIST
				: type == D3DPT_LINESTRIP ? D3D_PRIMITIVE_TOPOLOGY_LINESTRIP
				: type == D3DPT_TRIANGLESTRIP ? D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP : D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
			if (topo != bound_topo_)
			{
				l->IASetPrimitiveTopology(topo);
				bound_topo_ = topo;
			}
			cur_stream_mask_ = up_ ? 1u : decl->stream_mask;
            if(effect_batch) {
                cur_vb_[15]=effect_batch_view_;cur_stream_mask_|=1u<<15;
                l->IASetVertexBuffers(15,1,&effect_batch_view_);
                bound_vb_[15]=effect_batch_view_.BufferLocation;bound_stride_[15]=effect_batch_view_.StrideInBytes;
            }
			cur_pixel_shader_ = pso != nullptr;
			cur_stencil_ = k.stencil != 0;
			// Uploading a texture or buffer this draw uses can submit pending eye draws that read the old contents,
			// which reopens the lists part-way through the bindings above. Bind once more on the fresh list; nothing
			// is pending then, so it cannot happen twice.
			if (r_.epoch != epoch_)
				return prepare(type, primitive_count
#ifdef XI12_ACTOR_HANDOFF
					, actor_streams
#endif
					);
			return true;
		}

		void sampler_desc(UINT s, D3D12_SAMPLER_DESC &d)
		{
			const DWORD *t = tss_[s];
			memset(&d, 0, sizeof(d));
			const DWORD mn = t[D3DTSS_MINFILTER], mg = t[D3DTSS_MAGFILTER], mp = t[D3DTSS_MIPFILTER];
			if (mn == D3DTEXF_ANISOTROPIC || mg == D3DTEXF_ANISOTROPIC)
				d.Filter = D3D12_FILTER_ANISOTROPIC;
			else
			{
				auto lin = [](DWORD f) { return f >= D3DTEXF_LINEAR ? D3D12_FILTER_TYPE_LINEAR : D3D12_FILTER_TYPE_POINT; };
				d.Filter = D3D12_ENCODE_BASIC_FILTER(lin(mn), lin(mg), lin(mp), D3D12_FILTER_REDUCTION_TYPE_STANDARD);
			}
			auto addr = [](DWORD a) { return (a >= 1 && a <= 5) ? static_cast<D3D12_TEXTURE_ADDRESS_MODE>(a) : D3D12_TEXTURE_ADDRESS_MODE_WRAP; };
			d.AddressU = addr(t[D3DTSS_ADDRESSU]);
			d.AddressV = addr(t[D3DTSS_ADDRESSV]);
			d.AddressW = addr(t[D3DTSS_ADDRESSW]);
			d.MipLODBias = f32(t[D3DTSS_MIPMAPLODBIAS]);
			d.MaxAnisotropy = (std::min)(16ul, (std::max)(1ul, t[D3DTSS_MAXANISOTROPY]));
			d.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
			color4(t[D3DTSS_BORDERCOLOR], d.BorderColor);
			d.MinLOD = static_cast<float>(t[D3DTSS_MAXMIPLEVEL]);
			d.MaxLOD = mp == D3DTEXF_NONE ? d.MinLOD : D3D12_FLOAT32_MAX;
		}

		// zone_light: the parked map's receivers weigh the light equal to it bit for bit. sun_copies:
		// instead, light slot i is weighed when bit i is set (sun_bodies.hpp's rule, sun_body_draw).
		// body_shade (the tuning tab's characters in shade, with sun_copies): the first sun copy takes that share of the
		// global ambient light (look_move_light), weighed by the material's colours when both sources are the material, by
		// 1 when both are the same vertex colour, otherwise the ambient alone is scaled; shade_sources: the draw's diffuse
		// (bits 0-1) and ambient (2-3) colour sources (FFVS_SRC_*: 0 the material, 1 and 2 a vertex colour).
		// `own_lamps`: lamps and torches as our own lights on this draw: its point lights that the helper lights by this
		// frame (own_lamp) are marked (position.w 2) for the vertex shader to leave out, and misc.z says to write its colour.
		// `body_rule` (a character under our own light on everything): its directional lights that are no copy of the
		// zone's are left out: bit 0 the covered light (straight down), bit 1 any other.
		void build_ffvs(FFVSConstants &c, const ZoneLight *zone_light, uint32_t sun_copies = 0, float body_shade = 0.f, uint32_t shade_sources = 0,
			bool own_lamps = false, uint32_t body_rule = 0)
		{
			memset(&c, 0, sizeof(c));
			D3DMATRIX wv;
			mul(xf_[10], xf_[0], wv);
			memcpy(c.world_view, &wv, 64);
			D3DMATRIX projection = xf_[1];
			// Into the game's shared picture (look_frame.inl): ground circles, drawn from above through the scene's projection,
			// so their width on the ground follows the screen's shape. The game's 4:3 keeps them as the game made them.
			if (game_picture_draw_ && projection._34 != 0 && projection._44 == 0) {
				projection._11 = std::copysign(std::abs(projection._22) * 0.75f, projection._11);
			}
			memcpy(c.proj, &projection, 64);
#ifdef XI12_ACTOR_HANDOFF
            if (drawing_halo_) {
                D3DMATRIX projection;
                stereo_.billboard_eye_matrices(drawing_halo_eye_,xf_[0],xf_[10],wv,projection,effect_depth_offset(),effect_depth_rule);
                memcpy(c.world_view,&wv,64);memcpy(c.proj,&projection,64);
            }
#endif
			D3DMATRIX n;
			normal_matrix(wv, n);
			memcpy(c.normal, &n, 64);
			for (int t = 0; t < 4; ++t)
				memcpy(c.tex[t], &xf_[2 + t], 64);
			memcpy(c.mat_diffuse, &material_.Diffuse, 16);
			memcpy(c.mat_ambient, &material_.Ambient, 16);
			memcpy(c.mat_specular, &material_.Specular, 16);
			memcpy(c.mat_emissive, &material_.Emissive, 16);
			color4(rs_[D3DRS_AMBIENT], c.global_ambient);
			c.misc[0] = material_.Power;
			c.body[0] = body_gain_; c.body[1] = body_own_light_; c.body[2] = 1.f;
			int count = 0;
			const D3DMATRIX &view = xf_[0];
			for (size_t i = 0; i < lights_.size() && count < 8; ++i)
			{
				if (!lights_[i].defined || !lights_[i].enabled)
					continue;
				const D3DLIGHT8 &L = lights_[i].light;
				FFLight &o = c.lights[count++];
				memcpy(o.diffuse, &L.Diffuse, 16);
				memcpy(o.specular, &L.Specular, 16);
				memcpy(o.ambient, &L.Ambient, 16);
				const float px = L.Position.x, py = L.Position.y, pz = L.Position.z;
				o.position[0] = px * view._11 + py * view._21 + pz * view._31 + view._41;
				o.position[1] = px * view._12 + py * view._22 + pz * view._32 + view._42;
				o.position[2] = px * view._13 + py * view._23 + pz * view._33 + view._43;
				o.position[3] = 1;
				if (own_lamps && L.Type == D3DLIGHT_POINT)
				{
					if (own_lamp(L.Position)) { o.position[3] = 2; ++lamp_ff_out_; }
					else ++lamp_ff_kept_;
				}
				float dx = L.Direction.x * view._11 + L.Direction.y * view._21 + L.Direction.z * view._31;
				float dy = L.Direction.x * view._12 + L.Direction.y * view._22 + L.Direction.z * view._32;
				float dz = L.Direction.x * view._13 + L.Direction.y * view._23 + L.Direction.z * view._33;
				const float len = sqrtf(dx * dx + dy * dy + dz * dz);
				if (len > 0) { dx /= len; dy /= len; dz /= len; }
				o.direction[0] = dx;
				o.direction[1] = dy;
				o.direction[2] = dz;
				o.direction[3] = static_cast<float>(L.Type);
				o.range_falloff_att01[0] = L.Range;
				o.range_falloff_att01[1] = L.Falloff;
				o.range_falloff_att01[2] = L.Attenuation0;
				o.range_falloff_att01[3] = L.Attenuation1;
				o.att2_cost_cosp[0] = L.Attenuation2;
				o.att2_cost_cosp[1] = cosf(L.Theta * 0.5f);
				o.att2_cost_cosp[2] = cosf(L.Phi * 0.5f);
				if (sun_copies)
				{
					o.att2_cost_cosp[3] = i < 31 && (sun_copies >> i & 1) ? 1.f : 0.f;
					if (o.att2_cost_cosp[3] != 0)   // the sun's copy as we shade with it: faded at the horizon, toward our ray
					{
						for (int ch = 0; ch < 3; ++ch) o.diffuse[ch] *= sun_fade_;
						if (sun_ray_shaped_)
						{
							const float rl = sqrtf(sun_ray_view_[0] * sun_ray_view_[0] + sun_ray_view_[1] * sun_ray_view_[1] + sun_ray_view_[2] * sun_ray_view_[2]);
							if (rl > 0) for (int ch = 0; ch < 3; ++ch) o.direction[ch] = sun_ray_view_[ch] / rl;
						}
					}
					if (body_shade != 0 && o.att2_cost_cosp[3] != 0)
					{
						const uint32_t diffuse_source = shade_sources & 3, ambient_source = shade_sources >> 2 & 3;
						const float *ma = &material_.Ambient.r, *md = &material_.Diffuse.r;
						float wa[3], ws[3];
						for (int ch = 0; ch < 3; ++ch)
						{
							wa[ch] = !diffuse_source && !ambient_source ? ma[ch] : 1.f;
							ws[ch] = !diffuse_source && !ambient_source ? md[ch] : diffuse_source == ambient_source ? 1.f : 0.f;
						}
						const float before = c.global_ambient[0] + c.global_ambient[1] + c.global_ambient[2];
						look_move_light(c.global_ambient, o.diffuse, body_shade, wa, ws);
						// (GI takes the flat ambient's place on a character: the share it keeps goes to the meters' light too,
						// or Character Shadow Darkness came undone under GI)
						const float after = c.global_ambient[0] + c.global_ambient[1] + c.global_ambient[2];
						if (before > 0) c.body[2] = after / before;
						body_shade = 0;   // once, on the first sun copy
					}
				}
				else if (zone_light && L.Type == D3DLIGHT_DIRECTIONAL)
				{
					const auto &d = zone_light->light.Direction;
					o.att2_cost_cosp[3] = L.Direction.x == d.x && L.Direction.y == d.y && L.Direction.z == d.z ? 1.f : 0.f;
				}
				if (body_rule && L.Type == D3DLIGHT_DIRECTIONAL && o.att2_cost_cosp[3] == 0)
				{
					const float dl = sqrtf(L.Direction.x * L.Direction.x + L.Direction.y * L.Direction.y + L.Direction.z * L.Direction.z);
					const bool down = dl > 0 && L.Direction.y / dl >= 0.99985f;   // within 1 degree of straight down (+y)
					const bool out = (body_rule & (down ? 1u : 2u)) != 0;
					float *sample = out ? body_out_sample_ : body_kept_sample_;
					if (L.Diffuse.r > 0 || L.Diffuse.g > 0 || L.Diffuse.b > 0)
					{
						sample[0] = L.Direction.x; sample[1] = L.Direction.y; sample[2] = L.Direction.z;
						sample[3] = L.Diffuse.r; sample[4] = L.Diffuse.g; sample[5] = L.Diffuse.b;
						++(out ? (down ? body_roof_out_ : body_other_out_) : body_kept_);
					}
					if (out)
						for (int ch = 0; ch < 3; ++ch) o.diffuse[ch] = o.specular[ch] = 0;
				}
			}
			if (night_ambient_ < 1.f || night_moon_ < 1.f)   // darker nights: the ambient and directional (sun, moon) light, not lamps
			{
				for (int ch = 0; ch < 3; ++ch) c.global_ambient[ch] *= night_ambient_;
				for (int k = 0; k < count; ++k)
				{
					FFLight &o = c.lights[k];
					for (int ch = 0; ch < 3; ++ch) o.ambient[ch] *= night_ambient_;
					if (o.direction[3] == float(D3DLIGHT_DIRECTIONAL))
						for (int ch = 0; ch < 3; ++ch) { o.diffuse[ch] *= night_moon_; o.specular[ch] *= night_moon_; }
				}
			}
			// Our light on everything (kSunBodyAdd, sun_body_draw): a body the game lit with another light than the zone's
			// gets the zone's sun or moon as one more directional light, weighed as its sun copy, so its share is traced.
			if ((sun_copies & kSunBodyAdd) && count < 8)
			{
				FFLight &o = c.lights[count++];
				for (int ch = 0; ch < 3; ++ch) o.diffuse[ch] = sun_light_diffuse_[ch] * sun_fade_;
				o.diffuse[3] = 1;
				float dx = sun_ray_[0] * view._11 + sun_ray_[1] * view._21 + sun_ray_[2] * view._31;
				float dy = sun_ray_[0] * view._12 + sun_ray_[1] * view._22 + sun_ray_[2] * view._32;
				float dz = sun_ray_[0] * view._13 + sun_ray_[1] * view._23 + sun_ray_[2] * view._33;
				const float len = sqrtf(dx * dx + dy * dy + dz * dz);
				if (len > 0) { dx /= len; dy /= len; dz /= len; }
				o.direction[0] = dx; o.direction[1] = dy; o.direction[2] = dz;
				o.direction[3] = static_cast<float>(D3DLIGHT_DIRECTIONAL);
				o.att2_cost_cosp[1] = o.att2_cost_cosp[2] = 1;
				o.att2_cost_cosp[3] = 1;
				c.misc[3] = 1;   // (the last light: gone where no sky is seen, pipeline.cpp)
			}
			c.misc[1] = static_cast<float>(count);
			c.misc[2] = own_lamps ? 1.f : 0.f;
		}

		// The game's own character shadows (its ground quad, projected and decal shadows): its shadow-mode branch is
		// found once at start, then switched live (native.legacy_shadows at start, /look gameshadows and the options
		// window after): off takes the game's own "mode 3, off" path (NOP; JMP rel32 ends where JZ rel32 did), on puts
		// the original bytes back. Not found: the game's path stays, and the option reports it unavailable.
		void discover_legacy_shadows()
		{
			const auto module = GetModuleHandleW(L"FFXiMain.dll");
			if (sizeof(void *) != 4 || !module)
			{
				log("native: the game's character shadows cannot be switched (32-bit FFXiMain required)");
				return;
			}
			const auto base = reinterpret_cast<uintptr_t>(module);
			uintptr_t branch;
			if (const auto *reason = discover_legacy_shadow_branch(ClientText::loaded(base), branch))
			{
				log("native: the game's character shadows cannot be switched (%s)", reason);
				return;
			}
			std::memcpy(legacy_shadow_original_.data(), reinterpret_cast<const void *>(branch), legacy_shadow_original_.size());
			legacy_shadow_module_ = module;
			legacy_shadow_branch_ = branch;
			log("native: the game's character shadow branch found (FFXiMain+0x%X)", unsigned(branch - base));
		}

		void set_legacy_shadows(bool on)
		{
			legacy_shadows_asked_ = on;   // asked once; legacy_shadows_state() reads what the bytes now say
			if (!legacy_shadow_branch_ || GetModuleHandleW(L"FFXiMain.dll") != legacy_shadow_module_)
				return;
			const auto *now = reinterpret_cast<const uint8_t *>(legacy_shadow_branch_);
			const bool patched = std::memcmp(now, legacy_shadow_off_, sizeof legacy_shadow_off_) == 0;
			const bool original = std::memcmp(now, legacy_shadow_original_.data(), sizeof legacy_shadow_off_) == 0;
			if (on && patched)
			{
				if (game::write_code(legacy_shadow_branch_, legacy_shadow_original_.data(), sizeof legacy_shadow_off_))
					log("native: the game's character shadows on");
				else
					log("native: the game's character shadows could not be switched on (branch write failed)");
			}
			else if (!on && original)
			{
				if (game::write_code(legacy_shadow_branch_, legacy_shadow_off_, sizeof legacy_shadow_off_))
					log("native: the game's character shadows off");
				else
					log("native: the game's character shadows could not be switched off (branch write failed)");
			}
			else if (!patched && !original)
				log("native: the game's character shadow branch changed since start; left alone");
		}

		// Full detail in the game's own drawing: its scenery routine loads the far, middle or near mesh slot by squared
		// distance; on, the far and middle loads read the near slot too (two operand bytes, as the lodfix add-on does;
		// the game's distance culls and box tests come before the choice and stay). The loader fills the near slot with the
		// best model a piece has, so nothing goes missing. Our own scenery follows SceneRegistry::full_detail.
		void discover_scenery_detail()
		{
			const auto module = GetModuleHandleW(L"FFXiMain.dll");
			if (sizeof(void *) != 4 || !module)
				return;
			uintptr_t instance = 0, select = 0;
			if (const auto *reason = ::xi12::native::discover_scenery_detail(ClientText::loaded(uintptr_t(module)), instance, select))
			{
				log("native: full detail cannot be switched in the game's own drawing (%s)", reason);
				return;
			}
			const auto *code = reinterpret_cast<const uint8_t *>(select);
			note_scenery_detail(select);   // later discoveries (the inspection view) read these originals
			detail_original_[0] = code[28];
			detail_original_[1] = code[52];
			detail_near_ = code[57];
			detail_module_ = module;
			detail_select_ = select;
			log("native: the game's scenery detail choice found (FFXiMain+0x%X)", unsigned(select - uintptr_t(module)));
		}

		void set_scenery_detail(bool on)
		{
			detail_asked_ = on;
			if (scenery_)
				scenery_->registry.full_detail = on;
			if (!detail_select_ || GetModuleHandleW(L"FFXiMain.dll") != detail_module_)
				return;
			const auto *code = reinterpret_cast<const uint8_t *>(detail_select_);
			const bool original = code[28] == detail_original_[0] && code[52] == detail_original_[1];
			const bool near_only = code[28] == detail_near_ && code[52] == detail_near_;
			if (on == near_only)
				return;
			if (!original && !near_only)
			{
				log("native: the game's scenery detail choice changed since start; left alone");
				return;
			}
			const uint8_t far_byte = on ? detail_near_ : detail_original_[0], middle_byte = on ? detail_near_ : detail_original_[1];
			if (game::write_code(detail_select_ + 28, &far_byte, 1) && game::write_code(detail_select_ + 52, &middle_byte, 1))
				log("native: full detail %s in the game's own drawing", on ? "on" : "off");
			else
				log("native: full detail could not be switched %s in the game's own drawing (code write failed)", on ? "on" : "off");
		}

		void restore_scenery_detail()
		{
			if (detail_select_ && GetModuleHandleW(L"FFXiMain.dll") == detail_module_)
			{
				const auto *code = reinterpret_cast<const uint8_t *>(detail_select_);
				if (code[28] == detail_near_ && code[52] == detail_near_)
				{
					if (game::write_code(detail_select_ + 28, &detail_original_[0], 1) && game::write_code(detail_select_ + 52, &detail_original_[1], 1))
						log("native: the game's scenery detail choice restored");
					else
						log("native: the game's scenery detail choice restore failed");
				}
			}
			detail_select_ = 0;
		}

		void restore_legacy_shadows()
		{
			if (!legacy_shadow_branch_ || GetModuleHandleW(L"FFXiMain.dll") != legacy_shadow_module_)
				return;
			auto patched = legacy_shadow_original_;
			std::memcpy(patched.data(), legacy_shadow_off_, sizeof legacy_shadow_off_);
			if (std::memcmp(reinterpret_cast<const void *>(legacy_shadow_branch_), patched.data(), patched.size()) == 0)
			{
				if (!game::write_code(legacy_shadow_branch_, legacy_shadow_original_.data(), sizeof legacy_shadow_off_))
				{
					log("native: legacy character shadow branch restore failed");
					return;
				}
				log("native: legacy character shadow branch restored");
			}
			legacy_shadow_branch_ = 0;
		}

		void reset_state()
		{
			release_bindings();
			memset(rs_, 0, sizeof(rs_));
			rs_[D3DRS_ZENABLE] = pp_.EnableAutoDepthStencil ? D3DZB_TRUE : D3DZB_FALSE;
			rs_[D3DRS_FILLMODE] = D3DFILL_SOLID;
			rs_[D3DRS_SHADEMODE] = D3DSHADE_GOURAUD;
			rs_[D3DRS_ZWRITEENABLE] = TRUE;
			rs_[D3DRS_LASTPIXEL] = TRUE;
			rs_[D3DRS_SRCBLEND] = D3DBLEND_ONE;
			rs_[D3DRS_DESTBLEND] = D3DBLEND_ZERO;
			rs_[D3DRS_CULLMODE] = D3DCULL_CCW;
			rs_[D3DRS_ZFUNC] = D3DCMP_LESSEQUAL;
			rs_[D3DRS_ALPHAFUNC] = D3DCMP_ALWAYS;
			rs_[D3DRS_FOGEND] = 0x3F800000;   // 1.0
			rs_[D3DRS_FOGDENSITY] = 0x3F800000;
			rs_[D3DRS_STENCILFAIL] = rs_[D3DRS_STENCILZFAIL] = rs_[D3DRS_STENCILPASS] = D3DSTENCILOP_KEEP;
			rs_[D3DRS_STENCILFUNC] = D3DCMP_ALWAYS;
			rs_[D3DRS_STENCILMASK] = rs_[D3DRS_STENCILWRITEMASK] = 0xFFFFFFFF;
			rs_[D3DRS_TEXTUREFACTOR] = 0xFFFFFFFF;
			rs_[D3DRS_CLIPPING] = TRUE;
			rs_[D3DRS_LIGHTING] = TRUE;
			rs_[D3DRS_COLORVERTEX] = TRUE;
			rs_[D3DRS_LOCALVIEWER] = TRUE;
			rs_[D3DRS_DIFFUSEMATERIALSOURCE] = D3DMCS_COLOR1;
			rs_[D3DRS_SPECULARMATERIALSOURCE] = D3DMCS_COLOR2;
			rs_[D3DRS_POINTSIZE] = 0x3F800000;
			rs_[D3DRS_POINTSCALE_A] = 0x3F800000;
			rs_[D3DRS_MULTISAMPLEANTIALIAS] = TRUE;
			rs_[D3DRS_MULTISAMPLEMASK] = 0xFFFFFFFF;
			rs_[D3DRS_COLORWRITEENABLE] = 0xF;
			rs_[D3DRS_BLENDOP] = D3DBLENDOP_ADD;
			rs_[D3DRS_POINTSIZE_MAX] = 0x42800000;   // 64.0
			memset(tss_, 0, sizeof(tss_));
			for (DWORD s = 0; s < 8; ++s)
			{
				DWORD *t = tss_[s];
				t[D3DTSS_COLOROP] = s == 0 ? D3DTOP_MODULATE : D3DTOP_DISABLE;
				t[D3DTSS_ALPHAOP] = s == 0 ? D3DTOP_SELECTARG1 : D3DTOP_DISABLE;
				t[D3DTSS_COLORARG1] = t[D3DTSS_ALPHAARG1] = D3DTA_TEXTURE;
				t[D3DTSS_COLORARG2] = t[D3DTSS_ALPHAARG2] = D3DTA_CURRENT;
				t[D3DTSS_COLORARG0] = t[D3DTSS_ALPHAARG0] = D3DTA_CURRENT;
				t[D3DTSS_RESULTARG] = D3DTA_CURRENT;
				t[D3DTSS_TEXCOORDINDEX] = s;
				t[D3DTSS_ADDRESSU] = t[D3DTSS_ADDRESSV] = t[D3DTSS_ADDRESSW] = D3DTADDRESS_WRAP;
				t[D3DTSS_MAGFILTER] = t[D3DTSS_MINFILTER] = D3DTEXF_POINT;
				t[D3DTSS_MIPFILTER] = D3DTEXF_NONE;
				t[D3DTSS_MAXANISOTROPY] = 1;
			}
			for (auto &m : xf_) identity(m);
			memset(&material_, 0, sizeof(material_));
			lights_.clear();
			memset(vsc_, 0, sizeof(vsc_));
			memset(psc_, 0, sizeof(psc_));
			vs_ = D3DFVF_XYZ;
			ps_ = 0;
			rt_ = backbuffer_;
			rt_->AddRef();
			ds_ = auto_ds_;
			if (ds_) ds_->AddRef();
			vp_ = { 0, 0, pp_.BackBufferWidth, pp_.BackBufferHeight, 0.0f, 1.0f };
			for (WORD i = 0; i < 256; ++i)
				gamma_.red[i] = gamma_.green[i] = gamma_.blue[i] = static_cast<WORD>(i * 257);
			dirty_ = DIRTY_ALL;
		}

		void release_bindings()
		{
			for (auto &t : tex_) safe_release(t);
			for (auto &s : streams_) { if (s.vb) s.vb->Release(); s = {}; }
			if (ib_) ib_->Release();
			ib_ = nullptr;
			safe_release(rt_);
			safe_release(ds_);
		}

		// ---- draw dump (dump.flag beside the DLL: one frame of per-draw state into drawdump-<frame>.txt) -----------
		FILE *dump_ = nullptr;
		UINT dump_draws_ = 0;
#ifdef XI12_SCENE_DEBUG
		unsigned dump_frames_left_ = 0;   // further consecutive frames still to dump (dump.flag's count)
		// Frame-map lines: a render target or depth surface by its image (the identity that survives re-binding), and
		// the textures a draw reads that are themselves render targets (the game sampling its own pictures).
		void dump_surface(const char *what, const Surface8 *s) {
			if (!s) { fprintf(dump_, " %s -", what); return; }
			fprintf(dump_, " %s %p %ux%u fmt %u%s%s", what, static_cast<void *>(s->img), s->width(), s->height(), unsigned(s->img->format),
				s == backbuffer_ ? " backbuffer" : "", s->container ? " texture" : "");
			if (s->subresource()) fprintf(dump_, " sub %u", s->subresource());
			if (s->img->res_w) fprintf(dump_, " real %ux%u", s->img->res_w, s->img->res_h);   // drawn at our size
			if (s->img == world_picture_) fprintf(dump_, " world");             // the world picture and its depth
			if (s->img == world_depth_) fprintf(dump_, " worlddepth");
		}
		void dump_target_reads() {
			for (UINT st = 0; st < 4; ++st)
				if (const Image *im = image_of(tex_[st]); im && (im->rt || im->ds))
					fprintf(dump_, " read%u %p %ux%u fmt %u%s", st, static_cast<const void *>(im), im->width, im->height, unsigned(im->format),
						im->ds ? " depth" : "");
		}
	public:
		void dump_lock(const Image *img, UINT sub, const RECT *rc, DWORD flags) {
			if (!dump_ || !(img->rt || img->ds)) return;
			fprintf(dump_, "lock img %p %ux%u fmt %u sub %u flags %lx", static_cast<const void *>(img), img->width, img->height, unsigned(img->format), sub, flags);
			if (rc) fprintf(dump_, " rect %ld,%ld,%ld,%ld", rc->left, rc->top, rc->right, rc->bottom);
			fputc('\n', dump_);
		}
	private:
#endif
#ifdef XI12_SCENE_DEBUG
		// Dump frames only: the game-module return addresses found above a draw call's own return address, so a
		// dumped draw names the game function that issued it even through a loader's device wrapper. A return
		// address counts only when the bytes before it are a call instruction.
		uintptr_t draw_callers_[12] = {};
		unsigned draw_caller_slots_[12] = {};
		const void *draw_callers_start_ = nullptr;
		const char *dump_source_ = nullptr; // set while our own code issues draws (printed as "ours <what>")
		uintptr_t draw_caller_args_[12][4] = {};
		unsigned draw_caller_count_ = 0;
		void note_draw_callers(const void *start) {
			// Return addresses in this renderer's own module are kept too (printed with an x prefix): they show whether
			// a game draw was issued from inside one of our hooks.
			static uintptr_t lo = 0, hi = 0, own_lo = 0, own_hi = 0;
			const auto range = [](uintptr_t m, uintptr_t &a, uintptr_t &b) {
				const auto nt = reinterpret_cast<const IMAGE_NT_HEADERS *>(m + reinterpret_cast<const IMAGE_DOS_HEADER *>(m)->e_lfanew);
				a = m; b = m + nt->OptionalHeader.SizeOfImage;
			};
			if (!lo)
				if (const auto m = reinterpret_cast<uintptr_t>(GetModuleHandleW(L"FFXiMain.dll"))) range(m, lo, hi);
			if (!own_lo) {
				HMODULE own = nullptr;
				if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
					reinterpret_cast<LPCWSTR>(&scenery_instance), &own)) range(reinterpret_cast<uintptr_t>(own), own_lo, own_hi);
			}
			draw_caller_count_ = 0;
			draw_callers_start_ = start;
			if (!lo) return;
			const auto top = reinterpret_cast<uintptr_t>(reinterpret_cast<const NT_TIB *>(NtCurrentTeb())->StackBase);
			for (auto p = static_cast<const uintptr_t *>(start); reinterpret_cast<uintptr_t>(p + 1) <= top && draw_caller_count_ < std::size(draw_callers_) &&
				p < static_cast<const uintptr_t *>(start) + 1024; ++p) {
				const uintptr_t a = *p;
				const bool game = a >= lo + 0x1000 && a < hi, own = own_lo && a >= own_lo + 0x1000 && a < own_hi;
				if (!game && !own) continue;
				const auto *b = reinterpret_cast<const uint8_t *>(a);
				const bool call = b[-5] == 0xE8 || (b[-6] == 0xFF && b[-5] == 0x15) || (b[-2] == 0xFF && (b[-1] & 0xF8) == 0xD0) ||
					(b[-2] == 0xFF && (b[-1] & 0xF8) == 0x10) || (b[-3] == 0xFF && (b[-2] & 0xF8) == 0x50) || (b[-6] == 0xFF && (b[-5] & 0xF8) == 0x90);
				if (call) {
					// Where on the stack it sat and the four words after it (a real return address is followed by
					// its call's arguments), so a caller's frame size can tell real return addresses from stale ones.
					draw_caller_slots_[draw_caller_count_] = unsigned(p - static_cast<const uintptr_t *>(start));
					for (unsigned i = 0; i < 4; ++i)
						draw_caller_args_[draw_caller_count_][i] = reinterpret_cast<uintptr_t>(p + 2 + i) <= top ? p[1 + i] : 0;
					draw_callers_[draw_caller_count_++] = game ? a - lo : (a - own_lo) | 0x80000000u;
				}
			}
		}
#endif
		void dump_draw(D3DPRIMITIVETYPE type, const DrawKey &k, ShaderObj *vso, ShaderObj *pso, const VertexDecl &decl)
		{
			FILE *f = dump_;
#ifdef XI12_SCENE_DEBUG
			fprintf(f, "  frames from %p:", draw_callers_start_);
			for (unsigned i = 0; i < draw_caller_count_; ++i)
				fprintf(f, " %s%lx@%u(%lx,%lx,%lx,%lx)", draw_callers_[i] & 0x80000000u ? "x" : "", static_cast<unsigned long>(draw_callers_[i] & 0x7fffffffu),
					draw_caller_slots_[i], static_cast<unsigned long>(draw_caller_args_[i][0]), static_cast<unsigned long>(draw_caller_args_[i][1]),
					static_cast<unsigned long>(draw_caller_args_[i][2]), static_cast<unsigned long>(draw_caller_args_[i][3]));
			fprintf(f, "\n");
#endif
			fprintf(f, "#%u prim %u rt %ux%u", dump_draws_++, static_cast<unsigned>(type), rt_->width(), rt_->height());
#ifdef XI12_SCENE_DEBUG
			dump_surface("rti", rt_); dump_surface("dsi", ds_); dump_target_reads();
			// the shift and bias this draw was given, and what decides them.
			fprintf(f, " look[shift %.6g %.6g bias %.6g rhw %u final %u after %u", shift_bound_[0], shift_bound_[1], bias_bound_,
				unsigned(decl.rhw), unsigned(final_copy_scope_), unsigned(after_final_copy_));
			if (independent_view_target_)
				fprintf(f, " view %u %ux%u%s", independent_view_target_->view_id, independent_view_target_->width, independent_view_target_->height,
					independent_view_target_ == &names_target_ ? " names" : "");
			fprintf(f, "]");
			fprintf(f, " game[");
			for (unsigned i = 0; i < draw_caller_count_; ++i)
				fprintf(f, "%s%s%lx", i ? " " : "", draw_callers_[i] & 0x80000000u ? "x" : "", static_cast<unsigned long>(draw_callers_[i] & 0x7fffffffu));
			fprintf(f, "]");
			if (scenery_) {
				// Which scenery call sites point at our hook right now (bit per call site, fixed-list site last).
				unsigned patched = 0, bit = 0;
				for (const auto call : scenery_->registry.scenery_layout.calls)
					patched |= unsigned(call && call + 5 + *reinterpret_cast<const int32_t *>(call + 1) == uintptr_t(&scenery_instance)) << bit++;
				if (const auto call = scenery_->registry.layout.fixed.call)
					patched |= unsigned(call + 5 + *reinterpret_cast<const int32_t *>(call + 1) == uintptr_t(&fixed_instance)) << bit;
				fprintf(f, " hooked %u covered %u rendered %u reference %u patched %x", scenery_->inspection.original_depth, unsigned(scenery_->original_covered),
					unsigned(scenery_->rendered_frame == r_.frame), unsigned(rt_ == scenery_->reference.Get()), patched);
				if (dump_source_) fprintf(f, " ours %s", dump_source_);
			}
			if(scenery_ && scenery_->original_placement) {
				fprintf(f," placement %u owned %u",unsigned(scenery_->original_placement),scenery_->original_covered);
				for(unsigned i=0;i<2;++i) {
					D3D12_SAMPLER_DESC original; sampler_desc(i,original); add_mip_bias(original,bias_bound_);
					auto owned=scenery_->color.material_sampler(i); add_mip_bias(owned,look_main_shift().bias);   // as each is drawn
					fprintf(f," sampler%u[f%u uv%u,%u bias%.9g aniso%u lod%.9g,%.9g] owned_sampler%u[f%u uv%u,%u bias%.9g aniso%u lod%.9g,%.9g]",i,original.Filter,original.AddressU,original.AddressV,original.MipLODBias,original.MaxAnisotropy,original.MinLOD,original.MaxLOD,i,owned.Filter,owned.AddressU,owned.AddressV,owned.MipLODBias,owned.MaxAnisotropy,owned.MinLOD,owned.MaxLOD);
				}
			}
#endif
			if (vso)
				fprintf(f, " vs %016llx", static_cast<unsigned long long>(vso->hash));
			else
				fprintf(f, " ffvs %08x", k.ff_vs);
#ifdef XI12_SCENE_DEBUG
			// The sun-shadow receiver's inputs for a program draw (the terrain receiver below needs all of them).
			if (vso && pso)
				fprintf(f, " sun_programs %u%u zone_light %u view %u projection %u", unsigned(vso->sun_moon_terrain), unsigned(pso->sun_moon_terrain),
					unsigned(shadows_.uses_zone_light()), unsigned(sun_moon_view_active_), unsigned(sun_moon_projection_active_));
#endif
			if (pso)
				fprintf(f, " ps %016llx", static_cast<unsigned long long>(pso->hash));
			else
				for (UINT s = 0; s < 4 && k.ff_ps[s][0]; ++s)
					fprintf(f, " st%u[c%u %x,%x a%u %x,%x t%u]", s, k.ff_ps[s][0], k.ff_ps[s][1], k.ff_ps[s][2], k.ff_ps[s][4], k.ff_ps[s][5],
						k.ff_ps[s][6], k.stage_type[s]);
            fprintf(f," effect_batch %u batch_start %u centres %zu",unsigned(stereo_effect_batch_),effect_batch_draw_start_,effect_batch_centres_.size());
            fprintf(f," effect_camera %x",effect_camera_flags());
            fprintf(f," effect_tci %u flags %u tc %08x,%08x,%08x,%08x",unsigned(stereo_effect_tc_),unsigned(effect_specular_flags_),k.ff_tc[0],k.ff_tc[1],k.ff_tc[2],k.ff_tc[3]);
			fprintf(f, " fog %u/%u blend %u:%u,%u z %u%u zfunc %u", k.fog_mode, k.fog_table, k.blend, k.src, k.dst, k.zenable, k.zwrite,k.zfunc);
#ifdef XI12_SCENE_DEBUG
            fprintf(f," cull %lu/%u",rs_[D3DRS_CULLMODE],unsigned(k.cull));
            for (const auto index:{10u,0u,1u}) {
                fprintf(f," transform%u[",index);
                for(unsigned n=0;n<16;++n) fprintf(f,"%s%.9g",n?",":"",reinterpret_cast<const float *>(&xf_[index])[n]);
                fputc(']',f);
            }
#endif
            if(independent_view_target_) fprintf(f," independent_view %u names %u cursor %u",independent_view_target_->view_id,unsigned(vr_names_.drawing()),unsigned(vr_names_.cursor_scope()));
			// Effects groundwork: screen-space (rhw), perspective, full viewport, and whether the draw meets the conditions
			// under which our VR eyes re-issue a 3D scene draw (prepare_stereo_target, before its stereo-mode checks).
			{
				const bool persp = xf_[1]._34 != 0 && xf_[1]._44 == 0, full = full_stereo_viewport();
				const bool eye3d = !decl.rhw && rt_->container && ds_ && !rt_->subresource() && !ds_->subresource() && persp && full;
				fprintf(f, " rhw %u persp %u fullvp %u eye3d %u", unsigned(decl.rhw != 0), unsigned(persp), unsigned(full), unsigned(eye3d));
			}
			fprintf(f, " rt%s viewport %lu,%lu %lux%lu depth %.6g,%.6g projZ %.9g,%.9g,%.9g bias %d",
				rt_ == backbuffer_ ? "=backbuffer" : "", vp_.X, vp_.Y, vp_.Width, vp_.Height, vp_.MinZ, vp_.MaxZ,
				xf_[1]._33, xf_[1]._34, xf_[1]._43, k.zbias);
#ifdef XI12_SCENE_DEBUG
            if(!vso) {
                fprintf(f," sky_card %u element_billboard %u effect_depth %.9g world[",stereo_sprite_constants_,unsigned(effect_billboard_draw()),effect_depth_offset());
                for(unsigned i=0;i<16;++i) fprintf(f,"%s%.9g",i?",":"",reinterpret_cast<const float *>(&xf_[10])[i]);
                fprintf(f,"] view[");
                for(unsigned i=0;i<16;++i) fprintf(f,"%s%.9g",i?",":"",reinterpret_cast<const float *>(&xf_[0])[i]);
                fprintf(f,"]");
            }
#endif
			fprintf(f, " viewT %.6g,%.6g,%.6g anchor %u",
				xf_[0]._41, xf_[0]._42, xf_[0]._43, stereo_label_constants_);
			fprintf(f, " lighting %lu amb %08lx colorvertex %lu src d%lu a%lu", rs_[D3DRS_LIGHTING], rs_[D3DRS_AMBIENT], rs_[D3DRS_COLORVERTEX],
				rs_[D3DRS_DIFFUSEMATERIALSOURCE], rs_[D3DRS_AMBIENTMATERIALSOURCE]);
			fprintf(f, " tfactor %08lx", rs_[D3DRS_TEXTUREFACTOR]);
#ifdef XI12_SCENE_DEBUG
			// Alpha test and colour write mask: whether a full-screen copy (the menu picture onto the window) covers what is there.
			fprintf(f, " atest %lu:%lu:%lu cwrite %lx", rs_[D3DRS_ALPHATESTENABLE], rs_[D3DRS_ALPHAFUNC], rs_[D3DRS_ALPHAREF] & 0xFF, rs_[D3DRS_COLORWRITEENABLE]);
#endif
            if(tss_[0][D3DTSS_TEXTURETRANSFORMFLAGS]) {
                fprintf(f," texmatrix0[");for(unsigned i=0;i<16;++i)fprintf(f,"%s%.9g",i?",":"",reinterpret_cast<const float *>(&xf_[2])[i]);fprintf(f,"]");
            }
#if defined(XI12_SCENE_DEBUG)
			if (vso)
			{
				for (unsigned i = 0; i <= 18; ++i)
					fprintf(f, " c%u(%.8g %.8g %.8g %.8g)", i, vsc_[i][0], vsc_[i][1], vsc_[i][2], vsc_[i][3]);
				fprintf(f, "\n    VS code:");
				for (DWORD token : vso->code)
					fprintf(f, " %08lX", token);
				if (pso)
				{
					fprintf(f, "\n    PS code:");
					for (DWORD token : pso->code)
						fprintf(f, " %08lX", token);
				}
			}
#endif
			for (UINT s = 0; s < 4; ++s)
				if (const Image *img = image_of(tex_[s]))
					fprintf(f, " tex%u(%ux%u f%u%s)", s, img->width, img->height, static_cast<unsigned>(img->format), img == rt_->img ? " =RT" : "");
			if (rs_[D3DRS_LIGHTING] && !vso)
			{
				fprintf(f, " mat d(%.2f %.2f %.2f) a(%.2f %.2f %.2f) e(%.2f %.2f %.2f)", material_.Diffuse.r, material_.Diffuse.g, material_.Diffuse.b,
					material_.Ambient.r, material_.Ambient.g, material_.Ambient.b, material_.Emissive.r, material_.Emissive.g, material_.Emissive.b);
				for (size_t i = 0; i < lights_.size(); ++i)
					if (lights_[i].defined && lights_[i].enabled)
					{
						const D3DLIGHT8 &L = lights_[i].light;
						fprintf(f, " L%zu[t%d d(%.2f %.2f %.2f) a(%.2f %.2f %.2f) p(%.1f %.1f %.1f) dir(%.2f %.2f %.2f) r%.1f att %.3f %.3f %.3f]", i, L.Type,
							L.Diffuse.r, L.Diffuse.g, L.Diffuse.b, L.Ambient.r, L.Ambient.g, L.Ambient.b, L.Position.x, L.Position.y, L.Position.z,
							L.Direction.x, L.Direction.y, L.Direction.z, L.Range, L.Attenuation0, L.Attenuation1, L.Attenuation2);
					}
			}
			fputc('\n', f);
		}

		// The game's sky dome: strips of a position and a colour round the eye (fixed-function, no depth writes, a view that
		// only turns, the world untouched; 52 430 units out), each joining two rings of one colour each: the sky's colours by
		// height as the game blended them for this hour and weather. Their rings this frame, for the sky's light by direction
		// (look_helper.inl's slot); a frame without a dome (indoors) has none.
		struct SkyRing { float height; uint32_t colour; };   // the sine of its elevation (0 the horizon, 1 overhead); 0x00RRGGBB
		SkyRing sky_rings_[16]{};
		unsigned sky_ring_count_ = 0;
		uint64_t sky_rings_frame_ = UINT64_MAX;
		void sky_dome_strip(const uint8_t *v, UINT stride, UINT count)
		{
			if (count < 4 || rs_[D3DRS_ZWRITEENABLE])
				return;
			const D3DMATRIX &view = xf_[0], &world = xf_[10];
			if (view._41 != 0 || view._42 != 0 || view._43 != 0 || (view._11 == 1 && view._22 == 1 && view._33 == 1))
				return;
			if (world._11 != 1 || world._22 != 1 || world._33 != 1 || world._41 != 0 || world._42 != 0 || world._43 != 0)
				return;
			if (sky_rings_frame_ != r_.frame) { sky_rings_frame_ = r_.frame; sky_ring_count_ = 0; }
			for (UINT i = 0; i < 2; ++i)   // (a strip's first two corners: its lower ring's and its upper ring's)
			{
				float p[3];
				uint32_t c;
				memcpy(p, v + SIZE_T(i) * stride, 12);
				memcpy(&c, v + SIZE_T(i) * stride + 12, 4);
				const float r = sqrtf(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]);
				if (!(r > 1.f))
					return;
				const float height = -p[1] / r;   // (+y is down)
				bool known = false;
				for (unsigned k = 0; k < sky_ring_count_; ++k)
					known = known || fabsf(sky_rings_[k].height - height) < 1e-3f;
				if (!known && sky_ring_count_ < 16)
					sky_rings_[sky_ring_count_++] = {height, c & 0xFFFFFF};
			}
		}

		void dump_vertices(const uint8_t *p, UINT stride, UINT count)
		{
			for (UINT v = 0; v < count; ++v)
			{
				fprintf(dump_, "    v%u:", v);
				for (UINT d = 0; d < stride / 4 && d < 12; ++d)
				{
					const uint32_t u = reinterpret_cast<const uint32_t *>(p + SIZE_T(v) * stride)[d];
					float fl;
					memcpy(&fl, &u, 4);
					fprintf(dump_, " %08x(%.3g)", u, fl);
				}
				fputc('\n', dump_);
			}
		}

		struct LightSlot { bool defined = false, enabled = false; D3DLIGHT8 light = {}; };
		struct Stream { VertexBuffer8 *vb = nullptr; UINT stride = 0; };

		LONG refs_ = 1;
		Direct3D8 *d3d_;
		UINT adapter_;
		D3DDEVTYPE type_;
		HWND focus_;
		DWORD behavior_;
		D3DPRESENT_PARAMETERS8 pp_ = {};
		Renderer r_;
		Pipeline pipe_;
		StereoViews stereo_;
		VrCamera vr_camera_;
		VrLabels vr_labels_;
		UiWindows ui_windows_;
		VrPad vr_pad_;
		PadSearch pad_search_;
		GameTime game_time_;
		uint32_t player_id_ = 0, player_index_ = 0;   // your character as last named outside an event (Present)
        VrNames vr_names_;
        VrCursor vr_cursor_;
        bool vr_cursor_installed_=false,vr_cursor_draw_=false;
        VrOptions vr_options_;
        bool vr_ui_backbuffer_ready_=false;
        bool mouse_confined_=false;
        uint32_t vr_skip_=0,eye_class_=0;
        // What prepare() last bound on the main list, so an eye draw can bind the same on the eye list.
        D3D12_GPU_DESCRIPTOR_HANDLE cur_srv_table_{},cur_sampler_table_{};
        D3D12_VERTEX_BUFFER_VIEW cur_vb_[16]{};
        D3D12_INDEX_BUFFER_VIEW cur_ib_{};
        uint32_t cur_stream_mask_=0;
        bool cur_pixel_shader_=false,cur_stencil_=false;
        D3D12_GPU_VIRTUAL_ADDRESS cur_bounce_=0;   // a draw reading the light meters: its constants and pictures
        D3D12_GPU_DESCRIPTOR_HANDLE cur_bounce_table_{};
        // What is bound on the eye list (reset with every new list).
        struct EyeBound {
            uint64_t epoch=0; UINT targets=0; ID3D12PipelineState *pso=nullptr; D3D12_GPU_VIRTUAL_ADDRESS cbv[4]{},bounce=0;
            UINT64 bounce_table=0;
            UINT64 srv=0,sampler=0; D3D12_VERTEX_BUFFER_VIEW vb[16]{}; D3D12_INDEX_BUFFER_VIEW ib{};
            D3D12_PRIMITIVE_TOPOLOGY topo=D3D_PRIMITIVE_TOPOLOGY_UNDEFINED; UINT stencil=~0u; float min_z=-1,max_z=-1;
        } eye_bound_;
        uint64_t vr_class_draws_[7]{},vr_class_frame_=0;
        uint64_t vr_ui_overlay_draws_=0,vr_ui_outside_draws_=0;
        Image pointer_image_;
        std::vector<uint8_t> pointer_pixels_;
        UINT pointer_width_=0,pointer_height_=0,pointer_hot_x_=0,pointer_hot_y_=0;
		ZoneEnvironment environment_;
		std::string memory_notice_;   // (empty unless the game has only 2 GB of address space)
#ifdef XI12_ACTOR_HANDOFF
        std::unique_ptr<CharacterEyeVisibility> eye_visibility_;
        const CharacterEyeAnswer *eye_draw_condition_=nullptr;
#endif
        struct SceneryState {
            SceneRegistry registry;
            LampRegistry lamps;
            SceneryRenderer color;
#ifdef XI12_ACTOR_HANDOFF
            OwnedActorRenderer actor_color;
            DirectX::XMFLOAT4X4 main_view{},main_projection{}; // the main camera of this frame's scenery pass
            bool original_actor_covered=false;   // our copy covers the body the game is drawing (picture or pair image)
            bool original_actor_in_picture=false; // ... and was drawn into the game's own picture, so the game's draws stay out
            unsigned original_actor_eyes=0; // Per-eye coverage, including partial independent-view failure.
#endif
#ifdef XI12_SCENE_DEBUG
            // Same-frame pair (m1-pair): an image of its own, kept for the capture frame only. When the picture shows
            // ours it collects the game's own draws; when the picture is the game's (m1-original) it gets ours.
            Image comparison,comparison_depth;
            uint64_t pair_frame=UINT64_MAX;
            bool pair_holds_original=false;
#endif
            Microsoft::WRL::ComPtr<Surface8> reference;
            uint64_t rendered_frame=UINT64_MAX;
            bool enabled=false,fixed_patched=false,rigid_patched=false,original_covered=false,original_eye_covered=false;
            std::vector<uintptr_t> state_pass_calls;   // patched calls of the game's state pass
            bool vr_lean=false;   // headset active: the flat owned-scenery image is not drawn
            uint64_t snapshot_frame=UINT64_MAX,material_frame=UINT64_MAX;
#ifdef XI12_SCENE_DEBUG
            uintptr_t original_placement=0;
#endif
#ifdef XI12_SCENE_DEBUG
            SceneDebugView inspection{registry, color};
#endif
            ActorScheduler actors;
            ~SceneryState() {
                actors.shutdown();
#ifdef XI12_ACTOR_HANDOFF
                actor_color.shutdown();
#endif
                color.shutdown();
#ifdef XI12_SCENE_DEBUG
                inspection.shutdown();
#endif
            }
        };
        std::unique_ptr<SceneryState> scenery_;
#ifndef XI12_SCENE_DEBUG
        struct InspectionState {
            SceneRegistry registry;
            SceneryRenderer color;
            SceneDebugView view{registry,color};
            ~InspectionState() { view.shutdown(); color.shutdown(); }
        };
        std::unique_ptr<InspectionState> inspection_;
        bool inspection_environment_active_=false, inspection_environment_owned_=false;
        uint32_t inspection_previous_position_slot_=0;
        WorldCasterLayout inspection_layout_{};
        TransportCasterLayout inspection_transport_{};
#endif
		DirectionalShadows shadows_;
		SceneWind scene_wind_;   // the ordinary scene's wind; the parked sun map uses the same
		bool sun_installed_ = false;
		std::vector<ActorShadowDraw> sun_actor_draws_;
#ifdef XI12_ACTOR_HANDOFF
		std::unique_ptr<ActorHandoff> sun_player_shadow_;
		struct RemoteShadow {
			std::unique_ptr<ActorHandoff> handoff;
			uint64_t seen = 0, prepared = UINT64_MAX;
			bool npc = false;
		};
		std::unordered_map<uint32_t, RemoteShadow> sun_remote_shadows_;
		uint64_t sun_remote_visits_ = 0, sun_remote_draws_ = 0;
		uint64_t sun_npc_visits_ = 0, sun_npc_draws_ = 0;
		bool sun_local_caster_ = false, sun_share_skin_ = false, sun_local_prepared_ = false;
		bool sun_positions_only_ = false;
		bool sun_depth_appearance_ = false;
		unsigned sun_share_pose_ = 0;
		bool sun_remote_enabled_ = false, sun_npc_enabled_ = false;
		bool sun_initial_pose_ = false;
#endif
		bool environment_installed_ = false, torn_down_ = false;
		bool sun_moon_receivers_ = false, sun_moon_view_active_ = false, sun_moon_projection_active_ = false;
		bool sun_terrain_precision_ = false, sun_clip_xyw_ = false;
		bool ff_shadow_bound_ = false, vs_shadow_bound_ = false;
		D3DMATRIX sun_moon_view_{}, sun_moon_projection_{};
		DirectX::XMFLOAT4X4 view_to_shadow_{}, clip_to_shadow_{};
		uint64_t sun_moon_receiver_draws_ = 0, sun_moon_terrain_draws_ = 0;
		Microsoft::WRL::ComPtr<IDirect3DSurface8> stereo_scene_, stereo_scene_depth_;
		Microsoft::WRL::ComPtr<IDirect3DSurface8> vr_ui_target_, vr_ui_candidate_;
		ID3D12PipelineState *stereo_pso_ = nullptr, *panel_pso_ = nullptr, *framegen_layer_pso_ = nullptr;
		bool stereo_selected_ = false, stereo_projection_dirty_ = true, vr_camera_installed_ = false;
		bool vr_labels_installed_ = false, vr_ui_enabled_ = false;
        bool invisible_eye_body_ = false;
		bool stereo_label_valid_ = false, stereo_label_constants_ = false, stereo_sprite_constants_ = false;
        bool name_card_on_=false;
        uint64_t name_card_serial_=0;
        D3DMATRIX name_card_clip_{};
        // A name's card (VrNames::draw_eye): from its layout's pixels (the game's viewport, as pretransformed draws map
        // them) to this eye's clip space: each pixel on the plane through the name, square to its card camera, then the
        // eye's camera. The VR name size (labelscale) scales the card around the name's own point.
        D3DMATRIX name_card_clip() const {
            using namespace DirectX;
            const auto &n=vr_names_;
            const auto load=[](const D3DMATRIX &m) { return XMLoadFloat4x4(reinterpret_cast<const XMFLOAT4X4 *>(&m)); };
            const XMMATRIX card=load(n.card_view), K=XMMatrixInverse(nullptr,card)*load(n.eye_view)*load(n.eye_projection);
            const D3DMATRIX &P=n.card_projection;
            const XMVECTOR at=XMVector3Transform(XMVectorSet(n.anchor_world[0],n.anchor_world[1],n.anchor_world[2],1),card);
            const float z=XMVectorGetZ(at),w=z*P._34+P._44,W=float((std::max)(1ul,vp_.Width)),H=float((std::max)(1ul,vp_.Height));
            // Card space x = (ndc x * w - z P31 - P41) / P11 (y alike), ndc from pixels as the pretransformed path maps them.
            float ax=2.f/W*w/P._11,bx=(((.5f-float(vp_.X))*2.f/W-1.f)*w-z*P._31-P._41)/P._11;
            float ay=-2.f/H*w/P._22,by=((1.f-(.5f-float(vp_.Y))*2.f/H)*w-z*P._32-P._42)/P._22;
            // The name's own pixel, and the card scaled around it.
            const float s=n.labelscale,px=(XMVectorGetX(at)*P._11+z*P._31+P._41)/w,py=(XMVectorGetY(at)*P._22+z*P._32+P._42)/w;
            const float x0=(px+1)*.5f*W+float(vp_.X)-.5f,y0=(1-py)*.5f*H+float(vp_.Y)-.5f;
            bx+=(1-s)*ax*x0; by+=(1-s)*ay*y0; ax*=s; ay*=s;
            XMFLOAT4X4 k,m{}; XMStoreFloat4x4(&k,K);
            for(int j=0;j<4;++j) {
                m.m[0][j]=ax*k.m[0][j]; m.m[1][j]=ay*k.m[1][j];
                m.m[3][j]=bx*k.m[0][j]+by*k.m[1][j]+z*k.m[2][j]+k.m[3][j];
            }
            D3DMATRIX out; memcpy(&out,&m,sizeof out);
            return out;
        }
		D3DMATRIX camera_view_{};   // last view with a camera position (SetTransform); see the damage-number labels
		D3DMATRIX stereo_world_projection_{}, stereo_label_from_screen_{};
		uint64_t stereo_eye_start_ = 0;
		uint64_t stereo_label_scope_ = 0, vr_ui_unsupported_blends_ = 0;
		std::unordered_set<uint32_t> vr_ui_blends_logged_;   // (the blends turned away from the panel, logged once each)
		static constexpr uint8_t legacy_shadow_off_[2]{0x90, 0xe9};
		std::array<uint8_t, 6> legacy_shadow_original_{};
		uintptr_t legacy_shadow_branch_ = 0;
		HMODULE legacy_shadow_module_ = nullptr;
		bool legacy_shadows_asked_ = true;   // the game's own state until set_legacy_shadows runs
		uintptr_t detail_select_ = 0;            // the game's scenery detail choice (discover_scenery_detail)
		HMODULE detail_module_ = nullptr;
		uint8_t detail_original_[2]{}, detail_near_ = 0;
		bool detail_asked_ = false;
		// What the game's detail choice says now: "on" (near slot only, ours), "off" (the game's), "changed" (neither:
		// another tool) or "unavailable" (not found).
		const char *scenery_detail_state() const
		{
			if (!detail_select_ || GetModuleHandleW(L"FFXiMain.dll") != detail_module_)
				return "unavailable";
			const auto *code = reinterpret_cast<const uint8_t *>(detail_select_);
			if (code[28] == detail_near_ && code[52] == detail_near_)
				return "on";
			return code[28] == detail_original_[0] && code[52] == detail_original_[1] ? "off" : "changed";
		}
		// What the game's character-shadow branch says now: "on" (the game's own code), "off" (ours), "changed" (neither,
		// another tool patched it) or "unavailable" (not found).
		const char *legacy_shadows_state() const
		{
			if (!legacy_shadow_branch_ || GetModuleHandleW(L"FFXiMain.dll") != legacy_shadow_module_)
				return "unavailable";
			const auto *now = reinterpret_cast<const uint8_t *>(legacy_shadow_branch_);
			if (std::memcmp(now, legacy_shadow_off_, sizeof legacy_shadow_off_) == 0)
				return "off";
			return std::memcmp(now, legacy_shadow_original_.data(), sizeof legacy_shadow_off_) == 0 ? "on" : "changed";
		}
		bool has4444_ = false;
		BOOL cursor_ = FALSE;
		D3DGAMMARAMP gamma_ = {};
		PALETTEENTRY palette_[256][256] = {};
		UINT palette_index_ = 0;

		DWORD rs_[256] = {};
		DWORD game_fill_ = D3DFILL_SOLID;
		DWORD tss_[8][32] = {};
		D3DMATRIX xf_[14] = {};   // view, projection, texture 0-7, world 0-3
		D3DMATERIAL8 material_ = {};
		std::vector<LightSlot> lights_;
#ifdef XI12_ACTOR_HANDOFF
		std::vector<LightSlot> actor_lights_;
        std::unordered_map<uint64_t,Microsoft::WRL::ComPtr<IDirect3DTexture8>> fade_targets_; // one offscreen per view size (fading bodies)
        std::unordered_map<uint64_t,Microsoft::WRL::ComPtr<IDirect3DTexture8>> glow_targets_; // by size: the picture a body's glow is taken from
        GlowPass glow_pass_;
        float body_gain_=1,body_own_light_=0;   // the body's pass being drawn (FFVSConstants::body)
#endif
        const SceneryTarget *independent_view_target_=nullptr;
		D3DVIEWPORT8 vp_ = {};
		float clip_[6][4] = {};
		IDirect3DBaseTexture8 *tex_[8] = {};
		Stream streams_[16];
		IndexBuffer8 *ib_ = nullptr;
		UINT base_vertex_ = 0;
		DWORD vs_ = D3DFVF_XYZ, ps_ = 0;
		float vsc_[96][4] = {};
		float psc_[8][4] = {};
		Surface8 *rt_ = nullptr, *ds_ = nullptr, *backbuffer_ = nullptr, *auto_ds_ = nullptr;

		std::unordered_map<DWORD, ShaderObj *> shaders_;
		DWORD next_shader_ = 0;
		std::unordered_map<DWORD, VertexDecl> fvf_decls_;
		std::unordered_map<DWORD, StateBlock *> blocks_;
		DWORD next_block_ = 0;
		StateBlock *recording_ = nullptr;

		bool ui_batch_ = cfg_int("native.ui_batch", 1) != 0;
		UINT ui_count_ = 0;
		uint64_t ui_quads_ = 0, ui_batches_ = 0;
		std::array<uint8_t, 256 * 6 * 28> ui_vertices_{};

		// draw-time caches
		uint32_t dirty_ = DIRTY_ALL;
		uint64_t epoch_ = 0;
		bool up_ = false, ff_bound_ = false;
		DXGI_FORMAT bound_rtv_format_ = DXGI_FORMAT_UNKNOWN, bound_dsv_format_ = DXGI_FORMAT_UNKNOWN;
		D3D12_CPU_DESCRIPTOR_HANDLE bound_dsv_{};   // the game's depth bound with its target (bind_targets; 0: none)
		// Lookup reuse survives command-list resets and compute dispatches.
		DrawKey last_pso_key_{};
		ID3D12PipelineState *last_pso_ = nullptr;
		ID3D12PipelineState *bound_pso_ = nullptr;
		D3D12_GPU_VIRTUAL_ADDRESS vsc_addr_ = 0, psc_addr_ = 0, ffvs_addr_ = 0, vscommon_addr_ = 0, pscommon_addr_ = 0;
		D3D12_CPU_DESCRIPTOR_HANDLE last_srvs_[8] = {};
		D3D12_GPU_VIRTUAL_ADDRESS bound_vb_[16] = {};
		UINT bound_stride_[16] = {};
		D3D12_GPU_VIRTUAL_ADDRESS bound_ib_ = 0;
		D3D12_PRIMITIVE_TOPOLOGY bound_topo_ = D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;
	};

	void flush_ui_image(Device *d, Image *image) { d->flush_ui_image(image); }
	bool read_surface_pixels(Device *d, Surface8 *surface, std::vector<uint8_t> &pixels)
	{
		UINT w = 0, h = 0;
		std::vector<uint8_t> real;
		if (!d->read_pixels(*surface->img, real, w, h))
			return false;
		const UINT sw = surface->width(), sh = surface->height();
		if (w == sw && h == sh) { pixels = std::move(real); return true; }
		pixels.resize(size_t(sw) * sh * 4);   // (the world picture at another real size: the nearest pixel)
		for (UINT y = 0; y < sh; ++y)
			for (UINT x = 0; x < sw; ++x)
				memcpy(&pixels[(size_t(y) * sw + x) * 4], &real[(size_t(UINT64(y) * h / sh) * w + size_t(UINT64(x) * w / sw)) * 4], 4);
		return true;
	}
	void look_forget_image(Device *d, Image *image) { d->look_forget(image); }
	MotionSink *motion_sink(Device *d) { return d->motion_sink_now(); }
	bool motion_keeps_previous(Device *d) { return d->motion_on(); }
	void motion_forget(Device *d, const void *owner) { d->motion_sink_.forget(owner); }
#ifdef XI12_SCENE_DEBUG
	void dump_lock(Device *d, const Image *image, UINT sub, const RECT *rc, DWORD flags) { d->dump_lock(image, sub, rc, flags); }
#endif


	Renderer &renderer_of(Device *d) { return d->renderer(); }
	const D3DMATRIX &view_of(Device *d) { return d->view_transform(); }
	IDirect3DDevice8 *iface_of(Device *d) { return d; }
    extern "C" __declspec(dllexport) void __cdecl xi12_scene_overlay() {
#ifndef XI12_SCENE_DEBUG
        if (!scene_inspection_poll()) return;
#endif
        if(play_device) play_device->scene_overlay();
    }
	bool supports_4444(Device *d) { return d->has4444(); }

	HRESULT create_device(Direct3D8 *d3d, UINT adapter, D3DDEVTYPE type, HWND focus, DWORD behavior, D3DPRESENT_PARAMETERS8 *pp, IDirect3DDevice8 **out)
	{
		if (!pp || !out)
			return D3DERR_INVALIDCALL;
		*out = nullptr;
		auto *d = new Device(d3d, adapter, type, focus, behavior);
		if (!d->init(pp))
		{
			log("native: device creation failed");
			d->Release();
			return D3DERR_NOTAVAILABLE;
		}
		*out = d;
        play_device = d;
#ifdef XI12_ACTOR_HANDOFF
		active_actor_device = d;
        if(cfg_int("native.m1_actor_entity",0) || d->bodies_on() || d->has_sun_actor_casters()) {
            const bool ready=install_actor_client(d->has_sun_actor_casters());
            if(!ready)d->disable_owned_actor_color();
            log("native: actor body observer %s",ready?"enabled":"unavailable");
        }
#endif
		if (const int answer = cfg_int("native.visibility_answer", 1); answer == 1 || answer == 2)
		{
			log("native: visibility answering %s", install_screen_visibility(d, unsigned(answer), cfg_inspection_int("native.visibility_every_frame", 1) != 0)
					? (answer == 2 ? "audit (the game's answers kept)" : "enabled") : "unavailable (the game's own test stays)");
		}
        d->finish_scene_actors();
		log("native: device ready");
		return D3D_OK;
	}
}

#ifdef XI12_ACTOR_HANDOFF
namespace xi12::native
{
	Device *actor_device() { return active_actor_device; }
    void restore_visibility_shader(Device *d,uint32_t shader) {d->restore_visibility_shader(shader);}
    void scene_actor_body_scope(Device *d,uintptr_t actor,const float *position,const float *direction,uint32_t body,uint32_t look,uint32_t color) { if(d)d->scene_actor_body_scope(actor,position,direction,body,look,color); }
#ifdef XI12_SCENE_DEBUG
    void dump_observed_camera(Device *d,FILE *f){if(d)d->dump_observed_camera(f);}
#endif
    const CharacterEyeAnswer *character_eye_visibility(Device *d,uintptr_t actor,unsigned eye){return d?d->eye_answer(actor,eye):nullptr;}
    void character_eye_glow(Device *d,uintptr_t element,const DirectX::XMFLOAT4X4 &matrix,const DirectX::XMFLOAT4 *corners,uintptr_t context){if(d)d->eye_glow(element,matrix,corners,context);}
    void character_eye_condition(Device *d,const CharacterEyeAnswer *answer){if(d)d->eye_condition(answer);}
#ifdef XI12_SCENE_DEBUG
    void character_eye_reference(Device *d,uintptr_t actor,const float *rect,float depth,uint32_t count){if(d)d->eye_reference(actor,rect,depth,count);}
#endif
    // UV (two floats a vertex) and 16-bit index buffers for meshes the game draws from dynamic buffers.
    bool scene_actor_buffers(const float *uv,uint32_t vertices,const uint16_t *indices,uint32_t count,
        Microsoft::WRL::ComPtr<IDirect3DVertexBuffer8> &uv_buffer,Microsoft::WRL::ComPtr<IDirect3DIndexBuffer8> &index_buffer) {
        auto *d=actor_device();
        if(!d || !vertices || !count)return false;
        BYTE *data=nullptr;
        if(FAILED(d->CreateVertexBuffer(vertices*8,D3DUSAGE_WRITEONLY,0,D3DPOOL_MANAGED,&uv_buffer)) ||
            FAILED(uv_buffer->Lock(0,0,&data,0)))return false;
        memcpy(data,uv,size_t(vertices)*8);uv_buffer->Unlock();
        if(FAILED(d->CreateIndexBuffer(count*2,D3DUSAGE_WRITEONLY,D3DFMT_INDEX16,D3DPOOL_MANAGED,&index_buffer)) ||
            FAILED(index_buffer->Lock(0,0,&data,0)))return false;
        memcpy(data,indices,size_t(count)*2);index_buffer->Unlock();
        return true;
    }
    bool scene_actor_replace_body(Device *d,uint32_t self,uint32_t actor,uint32_t body,uint32_t look) {return d && d->scene_actor_replace_body(self,actor,body,look);}
	bool actor_declaration(Device *d, DWORD handle) { return d->actor_declaration(handle); }
	bool draw_actor(Device *d, const scene::Material &material, const std::vector<ActorPartDraw> &parts, ActorLightTint tint, uint32_t game_device, bool write_depth, const ActorEnvironment *environment_transform, const ActorView *view, const ActorMaterialEffects *effects)
	{
		return d->draw_actor(material, parts, tint, game_device, write_depth, environment_transform, view,effects);
	}

	bool draw_actor_faded(Device *d, const scene::Material &material, const std::vector<ActorPartDraw> &parts, ActorLightTint tint, uint32_t game_device, const ActorView &view, uint8_t alpha, const ActorEnvironment *environment_transform, const ActorAura *aura, const ActorMaterialEffects *effects)
	{
		return d->draw_actor_faded(material, parts, tint, game_device, view, alpha, environment_transform, aura,effects);
	}
	void invalidate_actor_pipeline(Device *d) { d->invalidate_actor_pipeline(); }

	bool start_sun_cohort(uint32_t base)
	{
		auto *d = actor_device();
		if (!d || d->cohort_template)
			return false;
		auto prototype = std::make_unique<ActorHandoff>(d);
		if (!prototype->start(base))
			return false;
		d->cohort_template = std::move(prototype);
		return true;
	}

	void retire_sun_cohort(uint32_t actor)
	{
		if (auto *d = actor_device()) {
			d->retire_remote_sun(actor);
			if (!actor)
				d->cohort_template.reset();
		}
	}

}
#endif
