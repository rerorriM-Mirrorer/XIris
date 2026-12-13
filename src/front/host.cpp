// XIris front end host: config, log, back-end creation.

#include "d3d8to9.hpp"
#include "log_trim.hpp"
#include "file_layout.hpp"
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <share.h>
#include <vector>

namespace xi12
{
	// ---- paths, log, config ----------------------------------------------------------------------------------
	static std::wstring dll_path()
	{
		HMODULE self = nullptr;
		GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
			reinterpret_cast<LPCWSTR>(&dll_path), &self);
		wchar_t path[MAX_PATH] = {};
		GetModuleFileNameW(self, path, MAX_PATH);
		return path;
	}

	std::wstring dll_dir()
	{
		const std::wstring s = dll_path();
		const size_t slash = s.find_last_of(L"\\/");
		return slash == std::wstring::npos ? L"." : s.substr(0, slash);
	}

	// The release's number from our own version resource (res/d3d8to9.rc), so a log names the files it came from.
	static std::string dll_version()
	{
		const std::wstring path = dll_path();
		std::vector<char> info(GetFileVersionInfoSizeW(path.c_str(), nullptr));
		VS_FIXEDFILEINFO *f = nullptr;
		UINT size = 0;
		if (info.empty() || !GetFileVersionInfoW(path.c_str(), 0, DWORD(info.size()), info.data()) ||
			!VerQueryValueW(info.data(), L"\\", reinterpret_cast<void **>(&f), &size) || !f)
			return "(version unknown)";
		return std::to_string(HIWORD(f->dwProductVersionMS)) + "." + std::to_string(LOWORD(f->dwProductVersionMS)) + "." +
			std::to_string(HIWORD(f->dwProductVersionLS));
	}

	// The Windower panel's way to its own game's command file (look-command-<id>.txt in xiris\commands, look_settings.cpp):
	// Windower's Lua has no call for the process id or for where the game loaded d3d8.dll from (beside pol.exe, a server's
	// loader, anywhere), but its os.getenv reads the environment, copied when Windower's Lua loads, after this. XIRIS_DIR
	// is the command files' folder, which the panels since 1.0.8 follow wherever it is (up to 1.0.14: d3d8.dll's own).
	// XIRIS_LOG_DIR is d3d8.dll's folder, where the helper writes its log beside ours (look_role.cpp).
	static const BOOL g_game_id = SetEnvironmentVariableW(L"XIRIS_GAME", std::to_wstring(GetCurrentProcessId()).c_str());
	static const BOOL g_game_dir = SetEnvironmentVariableW(L"XIRIS_DIR", layout::folder(dll_dir(), L"commands").c_str());
	static const BOOL g_log_dir = SetEnvironmentVariableW(L"XIRIS_LOG_DIR", (dll_dir() + L"\\").c_str());

	static FILE *g_log = nullptr;
	static wchar_t g_log_name[16];   // xiris, or xiris-2 ... (a plain array: ready before any constructor runs)
	static std::mutex g_log_mutex;

	// (g_log_mutex held) The first of xiris.log, xiris-2.log ... xiris-9.log that no other game is writing, opened so none can
	// write into it (several games from one folder: multiboxing). Its number is passed on to the helper through XIRIS_LOG
	// (inherited when the helper starts, as XIRIS_LOG_DIR is), so xiris-2.log goes with xiris-helper-2.log.
	static FILE *open_log(const std::wstring &dir)
	{
		for (int n = 1; n <= 9; ++n)
		{
			const std::wstring name = n == 1 ? L"xiris" : L"xiris-" + std::to_wstring(n);
			if (FILE *f = _wfsopen((dir + name + L".log").c_str(), L"w", _SH_DENYWR))
			{
				wcscpy_s(g_log_name, name.c_str());
				SetEnvironmentVariableW(L"XIRIS_LOG", n == 1 ? nullptr : (L"-" + std::to_wstring(n)).c_str());
				return f;
			}
		}
		return nullptr;
	}

	static bool g_trimming = false;   // (g_log_mutex held) a cut is queued or running

	// A pool thread's: the cut (log_trim.hpp, about 10 ms) off the thread that wrote the line, usually the one that draws
	// the game. Lines written meanwhile wait for the lock and follow the kept ones.
	static void CALLBACK trim_aside(PTP_CALLBACK_INSTANCE, void *)
	{
		std::lock_guard<std::mutex> lock(g_log_mutex);
		try {
			trim_log(g_log, (dll_dir() + L"\\" + g_log_name + L".log").c_str());
		} catch (...) {}   // (no memory for the name: tried again at the next line)
		g_trimming = false;
	}

	// (g_log_mutex held) xiris.log starts fresh at each launch. Within a session it is capped (log_trim.hpp): past 10 MB
	// (about two hours of play) it keeps its newest 8 MB, the lines a crash report needs, in the same file.
	// `trim`: false from the crash record, which must take no memory (the cut reads the log's newest 8 MB into a string).
	static void write_line(const char *fmt, va_list ap, bool trim = true)
	{
		if (!g_log)
		{
			g_log = open_log(dll_dir() + L"\\");
			if (!g_log)
				return;
		}
		SYSTEMTIME t;
		GetLocalTime(&t);
		fprintf(g_log, "%02d:%02d:%02d.%03d ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
		vfprintf(g_log, fmt, ap);
		fputc('\n', g_log);
		fflush(g_log);
		if (trim && !g_trimming && ftell(g_log) >= log_cap)
			g_trimming = TrySubmitThreadpoolCallback(trim_aside, nullptr, nullptr) != FALSE;
	}

	void log(const char *fmt, ...)
	{
		std::lock_guard<std::mutex> lock(g_log_mutex);
		va_list ap;
		va_start(ap, fmt);
		write_line(fmt, ap);
		va_end(ap);
	}

	// For the crash record: the crashing thread may itself be inside log, so this waits at most 0.2 s for the lock and
	// then gives up (MSVC's mutex answers try_lock "busy", without blocking, even to the thread that holds it).
	bool log_unless_busy(const char *fmt, ...)
	{
		std::unique_lock<std::mutex> lock(g_log_mutex, std::defer_lock);
		for (int i = 0; !lock.try_lock(); ++i)
		{
			if (i == 100)
				return false;
			Sleep(2);
		}
		va_list ap;
		va_start(ap, fmt);
		write_line(fmt, ap, false);
		va_end(ap);
		return true;
	}

	static std::map<std::string, std::string> g_cfg;
	static bool g_cfg_loaded = false;
	static Backend g_backend = Backend::D3D12;

	static std::string trim(const std::string &s)
	{
		const size_t a = s.find_first_not_of(" \t\r\n");
		if (a == std::string::npos)
			return {};
		return s.substr(a, s.find_last_not_of(" \t\r\n") - a + 1);
	}


	// Keys that are no longer settings of the build you play. A package or document may still set them: each such line
	// is named in the log, so none changes meaning silently. Switch gone: its fix is always on. Removed: the feature
	// left the renderer (step 4). Inspection: a development switch only the inspection build reads. Moved: the feature
	// is now switched by another key (`instead`), so the old line is never read. Always: a look setting the lighting
	// overrode every frame, now what it always does (look_always_on), whatever the line says.
	struct SettingClass { const char *key; const char *what; int value; const char *instead = nullptr; };
	static const SettingClass kNotSettings[] = {
		{"native.scene_texture_completion", "gone", 1}, {"native.vr_actor_subarea_continuity", "gone", 1},
		{"native.vr_eye_fog", "gone", 1}, {"native.vr_query_state_restore", "gone", 1}, {"native.scene_wind_group", "gone", 1},
		{"native.actor_handoff", "removed", 0}, {"native.object_visibility", "removed", 0}, {"native.visibility_async", "removed", 0},
		{"native.visibility_async_audit", "removed", 0}, {"native.effect_probe_reuse", "removed", 0}, {"native.vr_head_camera", "removed", 0},
		{"native.vr_name_pass", "removed", 0}, {"native.vr_names_timing", "removed", 0},
		{"native.effect_billboards", "inspection", 1}, {"native.effect_crossfade", "inspection", 1}, {"native.effect_depth", "inspection", 1},
		{"native.effect_distortion", "inspection", 1}, {"native.effect_eye_batches", "inspection", 1},
		{"native.effect_eye_texcoords", "inspection", 1}, {"native.effect_full_distortion", "inspection", 1},
		{"native.effect_history", "inspection", 1}, {"native.effect_mesh_own", "inspection", 2}, {"native.effect_mesh_view", "inspection", 1},
		{"native.effect_screen", "inspection", 1}, {"native.effect_view_elements", "inspection", 1},
		{"native.effect_view_generators", "inspection", 1}, {"native.effect_viewspace", "inspection", 1},
		{"native.m1_actor_body", "inspection", 1}, {"native.m1_actor_consumers", "inspection", 1}, {"native.m1_actor_schedule", "inspection", 1},
		{"native.m1_actor_shared_pose", "inspection", 1}, {"native.m1_moving_zones", "inspection", 1}, {"native.m1_view_select", "inspection", 1},
		{"native.visibility_every_frame", "inspection", 1}, {"native.vr_door_visibility", "inspection", 1},
		{"native.vr_glow_visibility", "inspection", 1}, {"native.invisible_body", "inspection", 1}, {"native.vr_model_visibility", "inspection", 1},
		{"native.vr_invisible_body", "moved", 0, "native.invisible_body = 0 | 1 (inspection builds; the flat view and the headset)"},
		// The parked continuous celestial clock (and its first name) is the live smooth sun and moon now.
		{"native.zone_continuous_time", "moved", 0, "native.rt_sun_smooth = on | off (default on, inside the look), live: /look sun smooth"},
		{"native.sun_moon_continuous_time", "moved", 0, "native.rt_sun_smooth = on | off (default on, inside the look), live: /look sun smooth"},
		// The sun shadow map d3d8.dll once drew itself (the helper lights the scene now: Sun & Moon Shadows in the panel).
		{"native.sun_moon", "removed", 0},
		{"native.rt_sun_cutouts", "always", 0}, {"native.rt_sun_characters", "always", 0}, {"native.rt_sun_layers", "always", 0},
		{"native.rt_sun_layers_drawn", "always", 0}, {"native.rt_sun_all", "always", 0}, {"native.rt_sun_plantself", "always", 0},
		{"native.rt_characters_pixel", "always", 0}, {"native.rt_ao_characters", "always", 0}, {"native.rt_bounce_lamps", "always", 0},
		{"native.rt_bounce_speed", "always", 0}, {"native.rt_lamps_characters", "always", 0}, {"native.rt_lamps_place", "always", 0},
		{"native.rt_lamps_add", "always", 0}, {"native.rt_lamps_single", "always", 0}, {"native.rt_lamps_models", "always", 0},
		{"native.rt_traced_sky", "always", 0}, {"native.rt_traced_dome", "always", 0},
		{"native.rt_sun_turned", "always", 0}, {"native.rt_sun_turned_gate", "always", 0},
		{"native.rt_sun_path", "always", 0}, {"native.rt_sun_lowest", "always", 0}, {"native.rt_sun_hold", "removed", 0},
		{"native.rt_lamp_keep", "gone", 1}, {"native.eyes", "removed", 0}, {"native.eyes_strength", "removed", 0}, {"native.eyes_speed", "removed", 0},
	};
	static void name_settings_that_changed_class()
	{
		for (const auto &k : kNotSettings) {
			const auto it = g_cfg.find(k.key);
			if (it == g_cfg.end()) continue;
			const int v = atoi(it->second.c_str());
			const bool same = v == k.value;
			if (!strcmp(k.what, "inspection")) {
#ifdef XI12_SCENE_DEBUG
				continue; // read by this build
#else
				log(same ? "native: setting %s = %d is the built-in value; an inspection-build switch (line unnecessary)"
					: "native: setting %s = %d IGNORED: an inspection-build switch; this build keeps %d", k.key, v, k.value);
#endif
			} else if (!strcmp(k.what, "always"))
				log("native: setting %s = %s IGNORED: the lighting always has it (line unnecessary)", k.key, it->second.c_str());
			else if (!strcmp(k.what, "moved"))
				log("native: setting %s = %s IGNORED: moved; use %s", k.key, it->second.c_str(), k.instead);
			else if (!strcmp(k.what, "gone"))
				log(same ? "native: setting %s = %d: switch retired, its fix is always on (line unnecessary)"
					: "native: setting %s = %d IGNORED: switch retired, its fix is always on (%d)", k.key, v, k.value);
			else
				log(same ? "native: setting %s = %d: the feature left the renderer (line unnecessary)"
					: "native: setting %s = %d IGNORED: the feature left the renderer (as %d)", k.key, v, k.value);
		}
	}

	static void load_config()
	{
		if (g_cfg_loaded)
			return;
		g_cfg_loaded = true;
		if (FILE *f = _wfopen((dll_dir() + L"\\xiris.ini").c_str(), L"r"))
		{
			char line[1024];
			while (fgets(line, sizeof(line), f))
			{
				std::string s = trim(line);
				if (s.empty() || s[0] == ';' || s[0] == '#' || s[0] == '[')
					continue;
				const size_t eq = s.find('=');
				if (eq == std::string::npos)
					continue;
				std::string v = trim(s.substr(eq + 1));
				const size_t c = v.find_first_of(";#");
				if (c != std::string::npos)
					v = trim(v.substr(0, c));
				g_cfg[trim(s.substr(0, eq))] = v;
			}
			fclose(f);
		}
		char env[64] = {};
		if (GetEnvironmentVariableA("XI12_BACKEND", env, sizeof(env)))
			g_cfg["backend"] = env;
		// Our own renderer unless Windows' own D3D8 is asked for. (The d3d9, d3d9ex, 9on12 and remix back ends are gone.)
		const std::string asked = cfg("backend", "d3d12");
		g_backend = asked == "native" ? Backend::Native : Backend::D3D12;
		if (g_backend == Backend::D3D12)
		{
			if (asked != "d3d12")
				log("back end %s is gone: our own renderer (d3d12) instead", asked.c_str());
			// Each default lives where its key is read. The lighting choice sets one key and nothing else: the game's own
			// round character shadows, off with "enhanced"; an explicit line for that key still wins.
			const bool enhanced = cfg("native.lighting", "original") == "enhanced";
			g_cfg.emplace("native.legacy_shadows", enhanced ? "0" : "1");
			log("native: lighting %s (explicit small switches override defaults)", enhanced ? "enhanced" : "original");
			name_settings_that_changed_class();
		}
	}

	std::string cfg(const char *key, const char *def)
	{
		load_config();
		const auto it = g_cfg.find(key);
		return it == g_cfg.end() ? std::string(def) : it->second;
	}
	int cfg_int(const char *key, int def) { const std::string v = cfg(key, ""); return v.empty() ? def : atoi(v.c_str()); }
	int cfg_inspection_int(const char *key, int def)
	{
#ifdef XI12_SCENE_DEBUG
		return cfg_int(key, def);
#else
		(void)key;
		return def;
#endif
	}
	Backend backend() { load_config(); return g_backend; }

	const char *backend_name()
	{
		return backend() == Backend::Native ? "native" : "d3d12";
	}

	static HMODULE load_d3d9(const std::wstring &path)
	{
		HMODULE m = LoadLibraryW(path.c_str());
		log("d3d9 module %ls -> %p", path.c_str(), m);
		return m;
	}

	static std::wstring system_dll(const wchar_t *name)
	{
		wchar_t sys[MAX_PATH] = {};
		GetSystemDirectoryW(sys, MAX_PATH);
		return std::wstring(sys) + L"\\" + name;
	}

	IDirect3D8 *create(UINT sdk_version, IDirect3D9 **out9)
	{
		load_config();
		*out9 = nullptr;
		char exe[MAX_PATH] = {};
		GetModuleFileNameA(nullptr, exe, MAX_PATH);
		log("XIris %s d3d8.dll front end (d3d8to9 6cdb8a8 + src/front), built %s %s", dll_version().c_str(), __DATE__, __TIME__);
		const char *name = strrchr(exe, '\\');   // (the program's name only: its folder can hold the Windows user's name)
		log("process %s (id %lu), Direct3DCreate8(%u), backend=%s", name ? name + 1 : exe, GetCurrentProcessId(), sdk_version, backend_name());
		if (backend() == Backend::Native)
		{
			HMODULE m = LoadLibraryW(system_dll(L"d3d8.dll").c_str());
			using PFN = IDirect3D8 *(WINAPI *)(UINT);
			PFN fn = m ? reinterpret_cast<PFN>(GetProcAddress(m, "Direct3DCreate8")) : nullptr;
			log("native: Windows d3d8.dll %p, Direct3DCreate8 %p (front end steps aside)", m, fn);
			return fn ? fn(sdk_version) : nullptr;
		}

		// Our own D3D12 device (docs/HOW-IT-WORKS.md). Adapter, format and caps queries go through a D3D9 object (d3d8to9's
		// Direct3D8); its CreateDevice hands over to src/native.
		using PFN9 = IDirect3D9 *(WINAPI *)(UINT);
		HMODULE m = load_d3d9(system_dll(L"d3d9.dll"));
		auto fn = m ? reinterpret_cast<PFN9>(GetProcAddress(m, "Direct3DCreate9")) : nullptr;
		IDirect3D9 *d3d = fn ? fn(D3D_SDK_VERSION) : nullptr;
		log("d3d12: our own device on D3D12; adapter, format and caps queries through a D3D9 object %p", d3d);
		*out9 = d3d;
		return nullptr;
	}
}
