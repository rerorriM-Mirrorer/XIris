// XIris front end: configuration, the log and the back end (src/front/host.cpp).
#pragma once

#include <d3d9.h>
#include <cstdint>
#include <string>
#include "d3d8.hpp"

namespace xi12
{
	enum class Backend { Native, D3D12 };   // Windows' own D3D8 (comparisons), or our own device (src/native)

	// ---- config (xiris.ini beside the DLL: key = value, ';' or '#' comments) ------------------------------
	std::string cfg(const char *key, const char *def = "");
	int cfg_int(const char *key, int def = 0);
	// A development switch read only by the inspection build (XI12_SCENE_DEBUG); the build you play keeps `def`.
	int cfg_inspection_int(const char *key, int def);
	Backend backend();
	const char *backend_name();
	void log(const char *fmt, ...);
	std::wstring dll_dir();

	// ---- back end ---------------------------------------------------------------------------------------------
	// Returns Windows' own IDirect3D8 for Backend::Native, else nullptr with the IDirect3D9 to wrap in *out9 (our own
	// device asks it for adapters, formats and caps).
	IDirect3D8 *create(UINT sdk_version, IDirect3D9 **out9);
}
