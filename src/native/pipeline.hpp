// XIris native back end: shader generation (fixed function), shader translation glue, PSO cache.
#pragma once

#include "native.hpp"
#include <d3dcompiler.h>
#include <dxcapi.h>
#include <wrl/client.h>
#include <cstdio>

// Shader text more than one of our programs has, written into each where its own copy stood. A program's whole text is
// its key in the shader cache, so a program that takes one of these as it was keeps its place there.
// A unit vector in 16 + 16 bits, octahedral (x low, y high): the lamp surface's smooth normal and our scenery's true
// face, which the helper reads with look_common.hlsli's unoct.
#define XI12_HLSL_OCT16 \
	"uint oct16(float3 n) {\n n /= abs(n.x) + abs(n.y) + abs(n.z);\n" \
	" const float2 e = n.z >= 0 ? n.xy : (1 - abs(n.yx)) * float2(n.x >= 0 ? 1 : -1, n.y >= 0 ? 1 : -1);\n" \
	" const int2 q = int2(round(clamp(e, -1, 1) * 32767));\n return (uint(q.x) & 0xFFFF) | (uint(q.y) << 16);\n}\n"
// A pass over the whole picture: one triangle from three vertices without a buffer.
#define XI12_HLSL_WHOLE_PICTURE \
	"float4 vs_main(uint id : SV_VertexID) : SV_Position {\n" \
	"    float2 p = float2((id << 1) & 2, id & 2);\n" \
	"    return float4(p * float2(2, -2) + float2(-1, 1), 0, 1);\n" \
	"}\n"

namespace xi12::native
{
	// Constant buffer layouts shared by the HLSL generator and the device (16-byte aligned, row-major matrices).
	struct FFLight
	{
		float diffuse[4], specular[4], ambient[4];
		float position[4];    // view space, w = 1
		float direction[4];   // view space, normalized; w = type (1 point, 2 spot, 3 directional)
		float range_falloff_att01[4];   // range, falloff, attenuation0, attenuation1
		float att2_cost_cosp[4];        // attenuation2, cos(theta/2), cos(phi/2), zone light match
	};
	struct FFVSConstants   // b0 for the fixed-function vertex shader
	{
		float world_view[16];
		float proj[16];
		float normal[16];     // inverse transpose of world*view (3x3 used)
		float tex[4][16];     // texture transforms, stages 0-3
		float mat_diffuse[4], mat_ambient[4], mat_specular[4], mat_emissive[4];
		float global_ambient[4];
		float misc[4];        // x = material power, y = active light count, z = 1: the lamp surface gets this draw's own colour,
		                      // w = 1: the last light is our sun or moon added (kSunBodyAdd)
		float body[4];        // a body's own brightness (what the game multiplies its flat light by; 1), and the share of its
		                      // flat light it keeps in the meters' light's place (a glowing body; 0); z: the share of the meters' light it keeps (Character
		                      // Shadow Darkness under GI; 1); w: the target flash's strength, the flat light pulled toward the game's peak by it;
		                      // negative under path tracing: the picture drawn at the peak, path tracing keeping that share of it (0)
		FFLight lights[8];
	};
	struct VSCommon        // b3
	{
		float viewport[4];    // x, y, width, height (for pretransformed vertices)
		float depth[4];       // min z, max z
		float half_pixel[4];  // clip-space offset per unit w: (1/width, -1/height)
		float fog[4];         // start, end, density, 0
	};
	struct PSCommon        // b2
	{
		float tfactor[4];
		float fog_color[4];
		float alpha_ref[4];   // x = ref / 255
	};

	struct DrawKey
	{
		// everything that selects shaders and the PSO; hashed byte for byte
		uint64_t decl_hash = 0;
		uint64_t vs_hash = 0, ps_hash = 0;   // 0 = fixed function
		uint32_t ff_vs = 0;     // fixed-function vertex flags (FFVS_*)
		uint32_t ff_tc[4] = {}; // per stage: texcoord index (8), generation (2), transform count (3), projected (1), input size (3)
		uint8_t ff_ps[4][8] = {};   // per stage: colorop, carg1, carg2, carg0, alphaop, aarg1, aarg2, aarg0
		uint8_t stage_type[4] = {}; // 0 none, 1 2D, 2 cube
		uint8_t stage_misc[4] = {}; // bit0 result to temp, bit1 projected
		uint8_t fog_mode = 0;   // 0 off, 1 linear, 2 exp, 3 exp2, 4 vertex fog value (specular alpha / oFog)
		uint8_t fog_table = 0;  // fog from depth (table fog) rather than the vertex shader's oFog
		uint8_t alpha_func = 0; // 0 = no alpha test, else D3DCMP_*
		uint8_t specular_add = 0;
		// output merger / raster
		uint8_t blend = 0, src = 0, dst = 0, op = 0, write_mask = 0;
		uint8_t zenable = 0, zwrite = 0, zfunc = 0;
		uint8_t stencil = 0, sfail = 0, szfail = 0, spass = 0, sfunc = 0, sread = 0, swrite = 0;
		uint8_t cull = 0, fill = 0, topology = 0;
		int8_t zbias = 0;
		uint8_t panel = 0;      // transparent VR UI output, otherwise the reference blend contract
		// A label's glyphs in one eye's names layer (the look in the eyes, pretransformed): a card in the world, its pixels mapped to
		// the eye's clip space by the VR constants' label_from_screen (Device's name card).
		uint8_t name_card = 0;
		uint8_t reserved[7] = {};   // (no implicit padding: the key is hashed byte for byte)
		DXGI_FORMAT rtv = DXGI_FORMAT_UNKNOWN, dsv = DXGI_FORMAT_UNKNOWN;
		uint32_t stereo = 0;  // 0 reference, 1 view instanced, 2 sequential eye comparison
	};
	static_assert(std::has_unique_object_representations_v<DrawKey>, "DrawKey must have no implicit padding");

	enum : uint32_t
	{
		FFVS_RHW = 1u << 0, FFVS_NORMAL = 1u << 1, FFVS_DIFFUSE = 1u << 2, FFVS_SPECULAR = 1u << 3,
		FFVS_LIGHTING = 1u << 4, FFVS_SPECULAR_ON = 1u << 5, FFVS_LOCALVIEWER = 1u << 6, FFVS_NORMALIZE = 1u << 7,
		FFVS_EYE_LABEL = 1u << 9,
        FFVS_EYE_BATCH = 1u << 28, // input normal carries the native camera-space particle centre
		// with FFVS_SUN_TERM on a character: its directional lights (the sun, the moon, the game's lamps made directional for
		// it) added per pixel, not per vertex (ff_vs_source, emit_sun_term_ps)
		FFVS_SUN_PIXEL = 1u << 29,
		// material sources, 2 bits each: 0 material, 1 vertex diffuse, 2 vertex specular
		FFVS_SRC_DIFFUSE_SHIFT = 10, FFVS_SRC_AMBIENT_SHIFT = 12, FFVS_SRC_SPECULAR_SHIFT = 14, FFVS_SRC_EMISSIVE_SHIFT = 16,
		FFVS_STAGES_SHIFT = 18,   // number of texture coordinate outputs (0-4), 3 bits
		// a lit character draw into the world
		// picture writes, beside its colour, its sun share (the colour minus the same colour without the lights weighted
		// as sun copies, through the same stages and fog) and its depth as the depth buffer gets it, negated: three
		// targets (ff_ps_source; the targets' writes and blends follow the draw's own, Pipeline::get). _FADED: a fading
		// body's offscreen pass, whose share goes over the share below by the alpha the game's quad lays the body over
		// the picture by (its alpha times aref.y, the fade); its depth as an opaque pass's.
		FFVS_SUN_TERM = 1u << 25,
		FFVS_SUN_TERM_FADED = 1u << 26,
	};

	class Pipeline
	{
	public:
		bool init(Renderer *r);
		bool init_stereo();
		ID3D12PipelineState *get(const DrawKey &k, const VertexDecl &decl, ShaderObj *vs, ShaderObj *ps);
		size_t pso_count() const { return psos_.size(); }
		double compile_ms = 0, pso_ms = 0;          // D3DCompile time, CreateGraphicsPipelineState time
		uint64_t compiled = 0, from_disk = 0;
		// A shader through the cache pack (xiris\cache\shader-cache.bin): compiled once per install, not once per
		// session. Null when it fails (logged). The blob stays the cache's. Our own passes' too, by Renderer::shaders.
		ID3DBlob *compile(const std::string &src, const char *entry, const char *target, const wchar_t *dxil_target = nullptr,
			UINT flags = D3DCOMPILE_OPTIMIZATION_LEVEL2);
	private:
		Renderer *r_ = nullptr;
		// By the whole key, hashed four bytes a step (fnv1a's 128 byte steps of 64-bit multiplies were most of a lookup)
		struct KeyHash { size_t operator()(const DrawKey &k) const noexcept { return hash_words(&k, sizeof k); } };
		struct KeyEq { bool operator()(const DrawKey &a, const DrawKey &b) const noexcept { return memcmp(&a, &b, sizeof a) == 0; } };
		std::unordered_map<DrawKey, ID3D12PipelineState *, KeyHash, KeyEq> psos_;
		std::unordered_map<uint64_t, ID3DBlob *> blobs_;
		HRESULT compile_dxil(const std::string &src, const wchar_t *entry, const wchar_t *target, ID3DBlob **code, ID3DBlob **errors);
		std::string ff_vs_source(const DrawKey &k, const VertexDecl &decl);
		std::string ff_ps_source(const DrawKey &k);
		std::string vs_wrapper(const DrawKey &k, ShaderObj *vs);
		std::string ps_wrapper(const DrawKey &k, ShaderObj *ps);
		pD3DCompile d3dcompile_ = nullptr;
		HRESULT(WINAPI *create_blob_)(SIZE_T, ID3DBlob **) = nullptr;
		Microsoft::WRL::ComPtr<IDxcCompiler3> dxc_;
		Microsoft::WRL::ComPtr<ID3D12Device2> stream_device_;
		std::unordered_map<uint64_t, std::vector<uint8_t>> disk_;
		HANDLE pack_ = INVALID_HANDLE_VALUE;   // appended only: games started from one folder share the cache
	};

	uint64_t fnv1a(const void *data, size_t n, uint64_t h = 1469598103934665603ull);
	extern const char *kHlslContract;
}
