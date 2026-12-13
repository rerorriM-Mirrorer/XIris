// XIris native back end: vertex declarations, fixed-function HLSL, shader translation glue, PSO cache.

#include "pipeline.hpp"
#include "xi.hpp"
#include "file_layout.hpp"
#include "sm1.hpp"
#include <sstream>
#include <string_view>

namespace xi12::native
{
	uint64_t fnv1a(const void *data, size_t n, uint64_t h)
	{
		const uint8_t *b = static_cast<const uint8_t *>(data);
		for (size_t i = 0; i < n; ++i)
			h = (h ^ b[i]) * 1099511628211ull;
		return h;
	}

	const char *kHlslContract = R"(
struct VSOut { float4 pos : SV_Position; float4 d0 : COLOR0; float4 d1 : COLOR1; float4 t[8] : TEXCOORD0; float fog : TEXCOORD8; };
Texture2D tex2d0 : register(t0); Texture2D tex2d1 : register(t1); Texture2D tex2d2 : register(t2); Texture2D tex2d3 : register(t3);
TextureCube texcube0 : register(t4); TextureCube texcube1 : register(t5); TextureCube texcube2 : register(t6); TextureCube texcube3 : register(t7);
SamplerState samp0 : register(s0); SamplerState samp1 : register(s1); SamplerState samp2 : register(s2); SamplerState samp3 : register(s3);
)";

	static const char *kVSC = "cbuffer VSC : register(b0) { float4 c[96]; };\n";
	// Bounce light: how the light meters are read (the helper's own text; src/d3d8/CMakeLists.txt writes it out).
	static const char kBounceRead[] =
#include "look_bounce_read.inc"
		;
	static const char *kPSC = "cbuffer PSC : register(b1) { float4 pc[8]; };\n";
	static const char *kVSCommon = "cbuffer VSCommon : register(b3) { float4 vpr; float4 depthr; float4 hp; float4 fogp; };\n";
	static const char *kStereoVSCommon = R"(
cbuffer VSCommon : register(b3) {
	float4 vpr, depthr, hp, fogp;
	row_major float4x4 eye_clip[2];
	row_major float4x4 label_from_screen;
};
)";
	static const char *kPSCommon = "cbuffer PSCommon : register(b2) { float4 tfactor; float4 fogcolor; float4 aref; };\n";

	// `lamps` (with the sun's term; stage_misc[0] bit 7): lamps and torches as our own lights on a character: what a
	// quarter unit of light adds to its vertex colour, and its normal in the view's space.
	// `pixel` (FFVS_SUN_PIXEL): the per-pixel light's inputs: the view-space normal and its length (D3D8 lights with the
	// normal's own length unless NORMALIZENORMALS), the view-space position, the diffuse and specular material (a vertex
	// colour or the material) and the bounce light's closed-in share (w).
	// `term` (FFVS_SUN_TERM): the colours without the sun copies' light (shade_diffuse, shade_specular). shadow_pos is
	// read by nothing; it stays so these shaders' text, and with it their place in the shader cache, does not change.
	static void emit_shadow_contract(std::ostringstream &s, bool term, bool lamps = false, bool pixel = false)
	{
		if (!term)
		{
			s << kHlslContract;
			return;
		}
		const std::string_view contract(kHlslContract);
		const auto end = contract.find("};");
		s << contract.substr(0, end)
		  << "float3 shadow_pos : TEXCOORD9; float3 shade_diffuse : TEXCOORD10; float3 shade_specular : TEXCOORD11; "
		  << (lamps ? "float4 lamp_unit : TEXCOORD12; float4 lamp_n : TEXCOORD13;" : "")
		  << (pixel ? "float4 pp_n : TEXCOORD14; float3 pp_p : TEXCOORD15; float4 pp_md : TEXCOORD16; float3 pp_ms : TEXCOORD17; " : "")
		  << contract.substr(end);
	}

	// ---- vertex declarations ------------------------------------------------------------------------------------
	static DXGI_FORMAT vsdt_format(DWORD type)
	{
		switch (type)
		{
		case 0: return DXGI_FORMAT_R32_FLOAT;            // D3DVSDT_FLOAT1
		case 1: return DXGI_FORMAT_R32G32_FLOAT;         // FLOAT2
		case 2: return DXGI_FORMAT_R32G32B32_FLOAT;      // FLOAT3
		case 3: return DXGI_FORMAT_R32G32B32A32_FLOAT;   // FLOAT4
		case 4: return DXGI_FORMAT_B8G8R8A8_UNORM;       // D3DCOLOR
		case 5: return DXGI_FORMAT_R8G8B8A8_UNORM;       // UBYTE4 (values arrive /255: not used by FFXI)
		case 6: return DXGI_FORMAT_R16G16_SNORM;         // SHORT2 (scaled: not used by FFXI)
		case 7: return DXGI_FORMAT_R16G16B16A16_SNORM;   // SHORT4
		default: return DXGI_FORMAT_UNKNOWN;
		}
	}
	static UINT vsdt_size(DWORD type)
	{
		static const UINT s[] = { 4, 8, 12, 16, 4, 4, 4, 8 };
		return type < 8 ? s[type] : 0;
	}

	static void finish_decl(VertexDecl &d)
	{
		d.stream_mask = 0;
		uint64_t h = 1469598103934665603ull;
		for (const auto &e : d.elems)
		{
			d.stream_mask |= 1u << e.stream;
			h = fnv1a(&e, sizeof(e), h);
		}
		h = fnv1a(&d.rhw, sizeof(d.rhw), h);
		d.hash = h;
	}

	bool decl_from_fvf(DWORD fvf, VertexDecl &d)
	{
		d = VertexDecl();
		UINT off = 0;
		const DWORD pos = fvf & D3DFVF_POSITION_MASK;
		auto add = [&](UINT reg, DXGI_FORMAT f, UINT size) { d.elems.push_back({ 0, off, reg, f }); off += size; };
		switch (pos)
		{
		case D3DFVF_XYZ: add(0, DXGI_FORMAT_R32G32B32_FLOAT, 12); break;
		case D3DFVF_XYZRHW: add(0, DXGI_FORMAT_R32G32B32A32_FLOAT, 16); d.rhw = true; break;
		default:
			if (pos >= D3DFVF_XYZB1 && pos <= D3DFVF_XYZB5)
			{
				add(0, DXGI_FORMAT_R32G32B32_FLOAT, 12);
				const UINT betas = (pos - D3DFVF_XYZB1) / 2 + 1;
				off += betas * 4;   // blend weights not used by fixed function here (no vertex blending)
			}
			break;
		}
		if (fvf & D3DFVF_NORMAL) add(3, DXGI_FORMAT_R32G32B32_FLOAT, 12);
		if (fvf & D3DFVF_PSIZE) add(4, DXGI_FORMAT_R32_FLOAT, 4);
		if (fvf & D3DFVF_DIFFUSE) add(5, DXGI_FORMAT_B8G8R8A8_UNORM, 4);
		if (fvf & D3DFVF_SPECULAR) add(6, DXGI_FORMAT_B8G8R8A8_UNORM, 4);
		const UINT tex = (fvf & D3DFVF_TEXCOUNT_MASK) >> D3DFVF_TEXCOUNT_SHIFT;
		for (UINT i = 0; i < tex && i < 8; ++i)
		{
			const UINT fmt = (fvf >> (16 + i * 2)) & 3;   // 0 = 2 floats, 1 = 3, 2 = 4, 3 = 1
			static const UINT n[] = { 2, 3, 4, 1 };
			static const DXGI_FORMAT f[] = { DXGI_FORMAT_R32G32_FLOAT, DXGI_FORMAT_R32G32B32_FLOAT, DXGI_FORMAT_R32G32B32A32_FLOAT, DXGI_FORMAT_R32_FLOAT };
			add(7 + i, f[fmt], n[fmt] * 4);
		}
		finish_decl(d);
		return true;
	}

	bool decl_from_d3d8(const DWORD *t, VertexDecl &d)
	{
		d = VertexDecl();
		UINT stream = 0;
		UINT off[16] = {};
		for (int guard = 0; guard < 4096; ++guard)
		{
			const DWORD tok = *t++;
			if (tok == 0xFFFFFFFF)
				break;
			const DWORD kind = tok >> 29;
			switch (kind)
			{
			case 0: break;   // NOP
			case 1: stream = tok & 0xF; break;   // STREAM (tessellator streams ignored)
			case 2:
				if (tok & 0x10000000)   // SKIP: count DWORDs
					off[stream] += ((tok >> 16) & 0xF) * 4;
				else
				{
					const DWORD type = (tok >> 16) & 0xF, reg = tok & 0x1F;
					d.elems.push_back({ stream, off[stream], reg, vsdt_format(type) });
					off[stream] += vsdt_size(type);
				}
				break;
			case 3: break;   // TESSELLATOR: not supported
			case 4:
			{
				const DWORD count = (tok >> 25) & 0xF, addr = tok & 0x7F;
				std::vector<float> v(count * 4);
				memcpy(v.data(), t, count * 16);
				t += count * 4;
				d.consts.emplace_back(addr, std::move(v));
				break;
			}
			case 5: t += (tok >> 24) & 0x1F; break;   // EXT: skip its data
			default: break;
			}
		}
		finish_decl(d);
		return true;
	}

	// ---- shader compilation ---------------------------------------------------------------------------------------
	bool Pipeline::init(Renderer *r)
	{
		r_ = r;
		r->shaders = this;
		HMODULE m = LoadLibraryW(L"d3dcompiler_47.dll");
		d3dcompile_ = m ? reinterpret_cast<pD3DCompile>(GetProcAddress(m, "D3DCompile")) : nullptr;
		create_blob_ = m ? reinterpret_cast<HRESULT(WINAPI *)(SIZE_T, ID3DBlob **)>(GetProcAddress(m, "D3DCreateBlob")) : nullptr;

		// Shader cache pack (xiris\cache\shader-cache.bin; its layout: file_layout.hpp). The key hashes the full HLSL
		// source, entry point and target, so a changed generator simply misses and appends.
		const std::wstring path = layout::folder(dll_dir(), L"cache") + L"shader-cache.bin";
		const bool clean = layout::read_shaders(path, disk_);   // the whole file parsed; otherwise (e.g. the game died mid-write) it is rewritten
		// Several games started from one folder (multiboxing) add to the same file: it is opened for appending only and each
		// shader goes in with one write, which Windows puts whole at the end, so two games' shaders never interleave.
		const DWORD share = FILE_SHARE_READ | FILE_SHARE_WRITE;
		if (disk_.empty() || !clean)
		{
			std::vector<uint8_t> all(layout::kCacheMagic, layout::kCacheMagic + 8);
			for (const auto &e : disk_)
				layout::append_shader(all, e.first, e.second.data(), static_cast<uint32_t>(e.second.size()));
			HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, share, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
			DWORD written = 0;
			if (f != INVALID_HANDLE_VALUE)
			{
				WriteFile(f, all.data(), static_cast<DWORD>(all.size()), &written, nullptr);
				CloseHandle(f);
			}
		}
		pack_ = CreateFileW(path.c_str(), FILE_APPEND_DATA, share, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
		log("native: shader cache %ls: %zu shaders loaded%s", path.substr(path.find_last_of(L"\\/") + 1).c_str(), disk_.size(), clean ? "" : " (damaged tail dropped, file rewritten)");
		return d3dcompile_ != nullptr;
	}

	bool Pipeline::init_stereo()
	{
		D3D12_FEATURE_DATA_D3D12_OPTIONS3 options = {};
		D3D12_FEATURE_DATA_SHADER_MODEL shader_model = {D3D_SHADER_MODEL_6_1};
		const auto options_hr = r_->dev->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS3, &options, sizeof options);
		const auto shader_hr = r_->dev->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &shader_model, sizeof shader_model);
		log("native: stereo capability tier=%u (0x%08X) shader model=0x%X (0x%08X)",
			options.ViewInstancingTier, options_hr, shader_model.HighestShaderModel, shader_hr);
		if (FAILED(options_hr) || options.ViewInstancingTier == D3D12_VIEW_INSTANCING_TIER_NOT_SUPPORTED ||
			FAILED(shader_hr) || shader_model.HighestShaderModel < D3D_SHADER_MODEL_6_1 ||
			FAILED(r_->dev->QueryInterface(IID_PPV_ARGS(&stream_device_))))
			return false;

		// DXC is optional and belongs beside the renderer. Ordinary mode uses the existing DXBC path.
		const auto path = dll_dir() + L"\\dxcompiler.dll";
		HMODULE module = LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
		if (!module)
		{
			log("native: stereo DXC could not load %ls (error %lu)", path.substr(path.find_last_of(L"\\/") + 1).c_str(), GetLastError());
			return false;
		}
		const auto create = reinterpret_cast<DxcCreateInstanceProc>(GetProcAddress(module, "DxcCreateInstance"));
		if (create && SUCCEEDED(create(CLSID_DxcCompiler, IID_PPV_ARGS(&dxc_))))
			return true;
		log("native: stereo DXC compiler interface unavailable");
		FreeLibrary(module);
		return false;
	}

	HRESULT Pipeline::compile_dxil(const std::string &src, const wchar_t *entry, const wchar_t *target, ID3DBlob **code, ID3DBlob **errors)
	{
		const DxcBuffer source = {src.data(), src.size(), DXC_CP_UTF8};
		const wchar_t *args[] = {L"-E", entry, L"-T", target, L"-O2", L"-HV", L"2018"};
		Microsoft::WRL::ComPtr<IDxcResult> result;
		HRESULT hr = dxc_->Compile(&source, args, static_cast<UINT32>(std::size(args)), nullptr, IID_PPV_ARGS(&result));
		if (FAILED(hr))
			return hr;
		result->GetStatus(&hr);
		Microsoft::WRL::ComPtr<IDxcBlob> blob;
		if (SUCCEEDED(hr))
		{
			hr = result->GetResult(&blob);
			if (SUCCEEDED(hr))
				hr = create_blob_(blob->GetBufferSize(), code);
			if (SUCCEEDED(hr))
				memcpy((*code)->GetBufferPointer(), blob->GetBufferPointer(), blob->GetBufferSize());
		}
		else if (SUCCEEDED(result->GetOutput(DXC_OUT_ERRORS, IID_PPV_ARGS(&blob), nullptr)) &&
			SUCCEEDED(create_blob_(blob->GetBufferSize() + 1, errors)))
		{
			memcpy((*errors)->GetBufferPointer(), blob->GetBufferPointer(), blob->GetBufferSize());
			static_cast<char *>((*errors)->GetBufferPointer())[blob->GetBufferSize()] = 0;
		}
		return hr;
	}

	ID3DBlob *Pipeline::compile(const std::string &src, const char *entry, const char *target, const wchar_t *dxil_target, UINT flags)
	{
		uint64_t h = fnv1a(src.data(), src.size());
		h = fnv1a(entry, strlen(entry), h);
		h = fnv1a(target, strlen(target), h);
		if (flags != D3DCOMPILE_OPTIMIZATION_LEVEL2)   // (the game's shaders keep their keys)
			h = fnv1a(&flags, sizeof flags, h);
		auto it = blobs_.find(h);
		if (it != blobs_.end())
			return it->second;
		// Compiled earlier (this run or a previous one): the shader cache pack.
		auto dk = disk_.find(h);
		if (dk != disk_.end() && create_blob_)
		{
			ID3DBlob *b = nullptr;
			if (SUCCEEDED(create_blob_(dk->second.size(), &b)))
			{
				memcpy(b->GetBufferPointer(), dk->second.data(), dk->second.size());
				blobs_[h] = b;
				++from_disk;
				return b;
			}
		}
		LARGE_INTEGER t0, t1, qf;
		QueryPerformanceCounter(&t0);
		ID3DBlob *code = nullptr, *err = nullptr;
		const HRESULT hr = dxil_target
			? compile_dxil(src, entry[0] == 'v' ? L"vs_main" : L"ps_main", dxil_target, &code, &err)
			: d3dcompile_(src.data(), src.size(), "xi12", nullptr, nullptr, entry, target, flags, 0, &code, &err);
		QueryPerformanceCounter(&t1);
		QueryPerformanceFrequency(&qf);
		compile_ms += 1000.0 * static_cast<double>(t1.QuadPart - t0.QuadPart) / static_cast<double>(qf.QuadPart);
		++compiled;
		if (SUCCEEDED(hr) && code && pack_ != INVALID_HANDLE_VALUE)
		{
			std::vector<uint8_t> entry;
			layout::append_shader(entry, h, code->GetBufferPointer(), static_cast<uint32_t>(code->GetBufferSize()));
			DWORD written = 0;
			WriteFile(pack_, entry.data(), static_cast<DWORD>(entry.size()), &written, nullptr);
		}
		if (FAILED(hr))
		{
			static int logged = 0;
			if (logged++ < 20)
			{
				log("native: compiling %s failed: %s", entry, err ? static_cast<const char *>(err->GetBufferPointer()) : "?");
				log("native: source was:\n%s", src.c_str());
			}
			if (err)
				err->Release();
			blobs_[h] = nullptr;
			return nullptr;
		}
		if (err)
			err->Release();
		blobs_[h] = code;
		return code;
	}

	// ---- fixed-function vertex shader ------------------------------------------------------------------------------
	static const char *src_expr(UINT src)
	{
		switch (src)
		{
		case 1: return "vd";
		case 2: return "vsp";
		default: return nullptr;
		}
	}

	std::string Pipeline::ff_vs_source(const DrawKey &k, const VertexDecl &decl)
	{
		std::ostringstream s;
		// The sun's term: the weighted (sun) lights split from the rest.
		const bool term = (k.ff_vs & FFVS_SUN_TERM) != 0;
		// Lamps and torches as our own lights on a character (stage_misc[0] bit 7, with the sun's term): the lights marked
		// as ours (position.w 2: the helper lights by them) are left out, and the lamp surface gets the draw's own colour.
		const bool lamp_surface = term && (k.stage_misc[0] & 128);
		// A character's directional lights per pixel (FFVS_SUN_PIXEL): left out here, added in emit_sun_term_ps.
		const bool pixel = term && (k.ff_vs & FFVS_SUN_PIXEL) && (k.ff_vs & FFVS_LIGHTING) && !(k.ff_vs & FFVS_RHW);
		emit_shadow_contract(s, term, lamp_surface, pixel);
		s << (k.stereo || k.name_card ? kStereoVSCommon : kVSCommon);
		s << "struct Light { float4 diffuse, specular, ambient, position, direction, rfa, acc; };\n"
			 "cbuffer FFVS : register(b0) { row_major float4x4 world_view; row_major float4x4 proj; row_major float4x4 normal_m; "
			 "row_major float4x4 texm[4]; float4 mat_diffuse, mat_ambient, mat_specular, mat_emissive, global_ambient, misc, body; Light lights[8]; };\n";
		if (k.stage_misc[0] & 16) s << "ByteAddressBuffer eye_flare : register(t10);\n";
		// Bounce light (stage_misc[0] bit 6): a lit draw of the game's own
		// (a character, one of its see-through scenery layers) reads the helper's light meters at each vertex, and their
		// light takes the place of the draw's flat ambient as on our scenery (never less than either least light), times the
		// body's own brightness as the flat ambient has it (body.x); a glowing body keeps a share of it (body.y). Where the
		// meters see no open sky (closed.x: the edge, 0 off) it keeps the game's light: nothing of it traced (no sun copy's
		// share), our added sun or moon (misc.w: the last light) gone, no meters' light in the ambient's place.
		const bool bounce = (k.stage_misc[0] & 64) && (k.ff_vs & FFVS_LIGHTING) && !(k.ff_vs & FFVS_RHW);
		if (bounce)
			s << "Texture2D<float4> bounce_light : register(t11); Texture2D<float2> bounce_reach : register(t12);\n"
			     "SamplerState bounce_linear : register(s5);\n"
			     "cbuffer FFBounce : register(b4) { row_major float4x4 view_to_world; float4 bounce; float4 bounce_grid[3]; float4 bounce_middle; float4 closed; float4 least; };\n"
			  << kBounceRead;
		s << "struct VSIn {";
		uint32_t present = 0;
		for (const auto &e : decl.elems)
			if (!(present & (1u << e.reg)))
			{
				present |= 1u << e.reg;
				s << " float4 v" << e.reg << " : V" << e.reg << ";";
			}
		if (!present || k.name_card || (k.stereo && (k.ff_vs & FFVS_EYE_LABEL)))
			s << " uint vid : SV_VertexID;";
		s << " };\n";
		const uint32_t f = k.ff_vs;
		s << "VSOut vs_main(VSIn v" << (k.stereo ? ", uint view : SV_ViewID" : "")
		  << ") {\n VSOut o; o.d0 = 1; o.d1 = 0; o.fog = 1;\n [unroll] for (int ti = 0; ti < 8; ++ti) o.t[ti] = float4(0,0,0,1);\n";
		if (f & FFVS_RHW)
		{
			s << " float rhw = v.v0.w; float w = (rhw != 0) ? 1.0 / rhw : 1.0;\n"
				 " float2 ndc = float2(((v.v0.x + 0.5 - vpr.x) / vpr.z) * 2 - 1, 1 - ((v.v0.y + 0.5 - vpr.y) / vpr.w) * 2);\n"
				 " float zz = depthr.y > depthr.x ? (v.v0.z - depthr.x) / (depthr.y - depthr.x) : 0;\n"
				 " o.pos = float4(ndc * w, zz * w, w);\n"
				 " float3 P = float3(0, 0, w); float3 N = 0;\n";
			if (k.stereo)
				s << " if (depthr.z != 0) {\n"
				     "  o.pos = mul(mul(float4(v.v0.xy, 0, 1), label_from_screen), eye_clip[view]);\n"
				  // The whole label at its anchor's depth (the unused row carries the anchor), each quad of a draw a step
				  // nearer than the one before: overlapping letters and outlines (Overhead's) must not fight.
				  << ((f & FFVS_EYE_LABEL) ? "  float4 anchor = mul(label_from_screen[2], eye_clip[view]);\n"
				     "  if (anchor.w > 0) o.pos.z = (anchor.z / anchor.w - (v.vid / 6) * 2e-7) * o.pos.w;\n" : "")
				  << "  o.pos.xy += hp.zw * o.pos.w;\n }\n";
			else if (k.name_card)   // a name's card in the world, straight into this eye's clip space
				s << " o.pos = mul(float4(v.v0.xy, 0, 1), label_from_screen);\n"   // (a label's own depth, as above; none: w 0)
				     " if (label_from_screen[2].w > 0) o.pos.z = (label_from_screen[2].z / label_from_screen[2].w - (v.vid / 6) * 2e-7) * o.pos.w;\n";
		}
		else
		{
            const bool batch=k.stereo && (f&FFVS_EYE_BATCH);
            if(batch) s << " float4 bq=label_from_screen[view]; float3 br=v.v0.xyz-v.v3.xyz;"
                " br += 2*cross(-bq.xyz,cross(-bq.xyz,br)+bq.w*br); float3 bp=v.v3.xyz+br;\n";
            s << " float4 P4 = mul(float4(" << ((present & 1) ? "v.v0.xyz" : "0,0,0") << ", 1), world_view); float3 P = P4.xyz;\n";
            if(batch) s << " o.pos = mul(mul(float4(bp,1),world_view),proj);\n";
            else s << " o.pos = mul(P4, proj);\n";
			if (k.stereo)
				s << " o.pos = depthr.w != 0 ? mul(float4(v.v0.xyz, 1), eye_clip[view]) : mul(o.pos, eye_clip[view]);\n";
			s << " o.pos.xy += " << (k.stereo ? "hp.zw" : "hp.xy") << " * o.pos.w;\n";
			if (f & FFVS_NORMAL)
			{
				s << " float3 N = mul(v.v3.xyz, (float3x3)normal_m);\n";
				if (f & FFVS_NORMALIZE)
					s << " N = dot(N, N) > 0 ? normalize(N) : N;\n";
			}
			else
				s << " float3 N = 0;\n";
		}
		s << " float4 vd = " << ((f & FFVS_DIFFUSE) ? "v.v5" : "float4(1,1,1,1)") << ";\n";
        if (k.stage_misc[0] & 16)
            s << " vd.a = min(255, (uint(round(vd.a * 255)) * eye_flare.Load(0)) >> 8) / 255.0;\n";
		s << " float4 vsp = " << ((f & FFVS_SPECULAR) ? "v.v6" : "float4(0,0,0,0)") << ";\n";
		if ((f & FFVS_LIGHTING) && !(f & FFVS_RHW))
		{
			auto src = [&](UINT shift, const char *mat) {
				const char *e = src_expr((f >> shift) & 3);
				return std::string(e ? e : mat);
			};
			s << " float4 md = " << src(FFVS_SRC_DIFFUSE_SHIFT, "mat_diffuse") << ", ma = " << src(FFVS_SRC_AMBIENT_SHIFT, "mat_ambient")
			  << ", ms = " << src(FFVS_SRC_SPECULAR_SHIFT, "mat_specular") << ", me = " << src(FFVS_SRC_EMISSIVE_SHIFT, "mat_emissive") << ";\n";
			s << " float3 amb = global_ambient.rgb, dif = 0, spe = 0;\n";
			if (term)
				s << " float3 sun_dif = 0, sun_spe = 0;\n";
			if (term && bounce)
				s << " float3 ours = 0;\n";
			if (pixel)
				s << " float pp_inside = 0;\n";
			if (lamp_surface)   // (the target flash under path tracing: how much brighter the game's flash makes this light)
				s << " float flash_boost = 0;\n";
			s << " int nl = (int)misc.y;\n"
				 " [loop] for (int li = 0; li < nl; ++li) {\n"
				 "  Light L = lights[li]; float att = 1; float3 ld;\n"
			  << (lamp_surface ? "  if (L.position.w == 2) continue;\n" : "")
			  << "  if (L.direction.w == 3) { ld = -L.direction.xyz; }\n"
				 "  else {\n"
				 "   float3 dv = L.position.xyz - P; float dist = length(dv); ld = dv / max(dist, 1e-12);\n"
				 "   float den = L.rfa.z + L.rfa.w * dist + L.acc.x * dist * dist;\n"
				 "   att = (dist > L.rfa.x) ? 0 : (den > 0 ? 1.0 / den : 1.0);\n"
				 "   if (L.direction.w == 2) { float rho = dot(-ld, L.direction.xyz);\n"
				 "    att *= rho > L.acc.y ? 1 : (rho <= L.acc.z ? 0 : pow(saturate((rho - L.acc.z) / max(L.acc.y - L.acc.z, 1e-12)), L.rfa.y)); }\n"
				 "  }\n"
				 "  amb += L.ambient.rgb * att;\n"
			  << (pixel ? "  if (L.direction.w == 3) continue;   // (per pixel: emit_sun_term_ps)\n" : "")
			  << "  float ndl = dot(N, ld);\n"
				 "  if (ndl > 0) {\n"
				 "   dif += L.diffuse.rgb * ndl * att;\n";
			if (term)
				s << "   sun_dif += L.diffuse.rgb * ndl * att * L.acc.w;\n";
			if (term && bounce)
				s << "   if (misc.w > 0.5 && li == nl - 1) ours += L.diffuse.rgb * ndl * att;\n";
			if (f & FFVS_SPECULAR_ON)
			{
				s << "   float3 hv = normalize(ld + " << ((f & FFVS_LOCALVIEWER) ? "-normalize(P)" : "float3(0,0,1)") << ");\n"
					 "   spe += L.specular.rgb * pow(max(dot(N, hv), 0), misc.x) * att;\n";
				if (term)
					s << "   sun_spe += L.specular.rgb * pow(max(dot(N, hv), 0), misc.x) * att * L.acc.w;\n";
			}
			s << "  }\n }\n";
			if (bounce)   // (a vertex without a normal asks as a face turned to the camera)
				s << " { float3 wn = normalize(mul(float4(dot(N, N) > 0 ? normalize(N) : float3(0, 0, -1), 0), view_to_world).xyz);\n"
				     "   float sky; float4 met = bounce_read(mul(float4(P, 1), view_to_world).xyz, wn, wn, sky);\n"
				     "   float inside = closed.x > 0 ? bounce_closed(met, sky, closed.x) : 0;\n"
				     "   float3 flat = met.a * global_ambient.rgb, peak = amb - global_ambient.rgb + min(1, 220.0 / 255 * body.x); amb += (lerp(max(max(met.rgb * bounce.y, least.rgb) * body.x * body.z, bounce.z * flat), flat, body.y) - flat) * (1 - inside);\n"
				     // (the target flash, as the game pulls its flat light toward 220, times the body's light factor, by the flash's
				     // strength; under path tracing (body.w negative) none: path tracing lights it, so mirrors never show it)
				     "   amb = lerp(amb, peak, max(body.w, 0));\n"
				  << (lamp_surface ? "   flash_boost = -min(body.w, 0) * max(dot(peak, 1) / max(dot(amb, 1), 1e-3) - 1, 0);\n" : "")				  << (term ? "   dif -= inside * ours; sun_dif *= 1 - inside; sun_spe *= 1 - inside;\n" : "")
				  << (pixel ? "   pp_inside = inside;\n" : "") << " }\n";
			if (pixel)   // the sums without the directional lights, unsaturated: the pixel shader adds them and saturates
				s << " o.d0 = float4(me.rgb + ma.rgb * amb + md.rgb * dif, saturate(md.a));\n"
				     " o.d1 = float4(ms.rgb * spe, saturate(vsp.a));\n"
				     " o.shade_diffuse = me.rgb + ma.rgb * amb + md.rgb * (dif - sun_dif);\n"
				     " o.shade_specular = ms.rgb * (spe - sun_spe);\n"
				     " o.pp_n = float4(N, length(N)); o.pp_p = P; o.pp_md = float4(md.rgb, pp_inside); o.pp_ms = ms.rgb;\n";
			else
			{
			s << " o.d0 = saturate(float4(me.rgb + ma.rgb * amb + md.rgb * dif, md.a));\n";
			s << " o.d1 = saturate(float4(ms.rgb * spe, vsp.a));\n";
			if (term)
				s << " o.shade_diffuse = saturate(me.rgb + ma.rgb * amb + md.rgb * (dif - sun_dif));\n"
				     " o.shade_specular = saturate(ms.rgb * (spe - sun_spe));\n";
			}
			if (term)
				s << " o.shadow_pos = 0;\n";
			// (a body's own brightness factor, body.x, as the game gives its lights; w: the share of its light path tracing
			// keeps as drawn, a glowing body's own light, body.y; lamp_n.w: a target's flash under path tracing, an eighth of how
			// much brighter the game's flash makes this light, as GI shows it)
			if (lamp_surface)
				s << " o.lamp_unit = float4(0.25 * md.rgb * misc.z * body.x, body.y); o.lamp_n = float4(N, flash_boost / 8);\n";
		}
		else
		{
			s << " o.d0 = vd; o.d1 = vsp;\n";
			if (term)   // unlit: nothing to take off
				s << " o.shade_diffuse = o.d0.rgb; o.shade_specular = o.d1.rgb; o.shadow_pos = 0;\n";
			if (lamp_surface)   // ... and no light to give
				s << " o.lamp_unit = 0; o.lamp_n = 0;\n";
		}

		// fog factor (1 = no fog)
		if (k.fog_mode >= 1 && k.fog_mode <= 3)
		{
			// D3D8 vertex fog runs on view depth. An eye's depth is its clip w; the game camera's (P.z) would fog the
			// sky layers, backdrop and horizon by where the game camera looks, not where the eye looks.
			const bool eye_depth = k.stereo && !(f & FFVS_RHW);
			s << (eye_depth ? " float fd = abs(o.pos.w);\n" : " float fd = abs(P.z);\n");
			if (k.fog_mode == 1)
				s << " o.fog = fogp.y != fogp.x ? saturate((fogp.y - fd) / (fogp.y - fogp.x)) : (fd < fogp.x ? 1 : 0);\n";
			else if (k.fog_mode == 2)
				s << " o.fog = saturate(exp(-fogp.z * fd));\n";
			else
				s << " o.fog = saturate(exp(-(fogp.z * fd) * (fogp.z * fd)));\n";
		}
		else if (k.fog_mode == 4)
			s << " o.fog = o.d1.a;\n";

		// texture coordinates per stage
		const UINT stages = (f >> FFVS_STAGES_SHIFT) & 7;
		for (UINT st = 0; st < stages && st < 4; ++st)
		{
			const uint32_t tc = k.ff_tc[st];
			const UINT set = tc & 0xFF, gen = (tc >> 8) & 3, count = (tc >> 10) & 7, insize = (tc >> 14) & 7;
			if(k.stereo && gen==1 && (tc&0xc0000000u)) {
                s << " { float4 eq=label_from_screen[view]; float3 en=N;";
                if(tc&(1u<<30)) s << " en += 2*cross(eq.xyz,cross(eq.xyz,en)+eq.w*en);";
                s << " float4 tc=float4(en,1);";
            } else s << " { float4 tc = ";
			if (gen == 1) {
                if(!(k.stereo && (tc&0xc0000000u))) s << "float4(N, 1)";
            }
			else if (gen == 2)
				s << "float4(P, 1)";
			else if (gen == 3)
				s << "float4(reflect(" << ((f & FFVS_LOCALVIEWER) ? "normalize(P)" : "float3(0,0,1)") << ", N), 1)";
			else
			{
				const UINT reg = 7 + set;
				if (!(present & (1u << reg)) || insize == 0)
					s << "float4(0,0,0,1)";
				else if (insize == 1)
					s << "float4(v.v" << reg << ".x, 1, 0, 0)";
				else if (insize == 2)
					s << "float4(v.v" << reg << ".xy, 1, 0)";
				else if (insize == 3)
					s << "float4(v.v" << reg << ".xyz, 1)";
				else
					s << "v.v" << reg;
			}
			s << ";";
			if (count)
				s << " tc = mul(tc, texm[" << st << "]);";
			if(k.stereo && gen==1 && (tc&(1u<<31)))
                s << " tc.xyz += 2*cross(eq.xyz,cross(eq.xyz,tc.xyz)+eq.w*tc.xyz);";
            s << " o.t[" << st << "] = tc; }\n";
		}
		s << " return o;\n}\n";
		return s.str();
	}

	// ---- fixed-function pixel stage ------------------------------------------------------------------------------
	static std::string arg_expr(UINT a)
	{
		std::string b;
		switch (a & 0xF)
		{
		case D3DTA_DIFFUSE: b = "i.d0"; break;
		case D3DTA_CURRENT: b = "cur"; break;
		case D3DTA_TEXTURE: b = "tex"; break;
		case D3DTA_TFACTOR: b = "tfactor"; break;
		case D3DTA_SPECULAR: b = "i.d1"; break;
		case 5: b = "temp"; break;   // D3DTA_TEMP
		default: b = "cur"; break;
		}
		if (a & D3DTA_ALPHAREPLICATE)
			b = b + ".aaaa";
		if (a & D3DTA_COMPLEMENT)
			b = "(1 - " + b + ")";
		return b;
	}

	// Expression for one combiner op on component selector `c` (".rgb" or ".a").
	static std::string op_expr(UINT op, const std::string &a1, const std::string &a2, const std::string &a0, const char *c, bool color)
	{
		const std::string x1 = "(" + a1 + ")" + c, x2 = "(" + a2 + ")" + c, x0 = "(" + a0 + ")" + c;
		switch (op)
		{
		case D3DTOP_SELECTARG1: return x1;
		case D3DTOP_SELECTARG2: return x2;
		case D3DTOP_MODULATE: return x1 + " * " + x2;
		case D3DTOP_MODULATE2X: return x1 + " * " + x2 + " * 2";
		case D3DTOP_MODULATE4X: return x1 + " * " + x2 + " * 4";
		case D3DTOP_ADD: return x1 + " + " + x2;
		case D3DTOP_ADDSIGNED: return x1 + " + " + x2 + " - 0.5";
		case D3DTOP_ADDSIGNED2X: return "(" + x1 + " + " + x2 + " - 0.5) * 2";
		case D3DTOP_SUBTRACT: return x1 + " - " + x2;
		case D3DTOP_ADDSMOOTH: return x1 + " + " + x2 + " - " + x1 + " * " + x2;
		case D3DTOP_BLENDDIFFUSEALPHA: return "lerp(" + x2 + ", " + x1 + ", i.d0.a)";
		case D3DTOP_BLENDTEXTUREALPHA: return "lerp(" + x2 + ", " + x1 + ", tex.a)";
		case D3DTOP_BLENDFACTORALPHA: return "lerp(" + x2 + ", " + x1 + ", tfactor.a)";
		case D3DTOP_BLENDTEXTUREALPHAPM: return x1 + " + " + x2 + " * (1 - tex.a)";
		case D3DTOP_BLENDCURRENTALPHA: return "lerp(" + x2 + ", " + x1 + ", cur.a)";
		case D3DTOP_PREMODULATE: return x1;
		case D3DTOP_MODULATEALPHA_ADDCOLOR: return color ? "(" + a1 + ").rgb + (" + a1 + ").a * (" + a2 + ").rgb" : x1;
		case D3DTOP_MODULATECOLOR_ADDALPHA: return color ? "(" + a1 + ").rgb * (" + a2 + ").rgb + (" + a1 + ").a" : x1;
		case D3DTOP_MODULATEINVALPHA_ADDCOLOR: return color ? "(1 - (" + a1 + ").a) * (" + a2 + ").rgb + (" + a1 + ").rgb" : x1;
		case D3DTOP_MODULATEINVCOLOR_ADDALPHA: return color ? "(1 - (" + a1 + ").rgb) * (" + a2 + ").rgb + (" + a1 + ").a" : x1;
		case D3DTOP_DOTPRODUCT3: return std::string("dot((") + a1 + ").rgb - 0.5, (" + a2 + ").rgb - 0.5) * 4";
		case D3DTOP_MULTIPLYADD: return x0 + " + " + x1 + " * " + x2;
		case D3DTOP_LERP: return "lerp(" + x2 + ", " + x1 + ", " + x0 + ")";
		default: return std::string("cur") + c;   // bump mapping ops etc.: pass through
		}
	}

	static void emit_specular_fog(std::ostringstream &s, const DrawKey &k)
	{
		if (k.specular_add)
			s << " cur.rgb = saturate(cur.rgb + i.d1.rgb);\n";
		if (k.fog_mode)
			s << " cur.rgb = lerp(fogcolor.rgb, cur.rgb, saturate(i.fog));\n";
	}

	static void emit_alpha_test(std::ostringstream &s, const DrawKey &k)
	{
		if (k.alpha_func && k.alpha_func != D3DCMP_ALWAYS)
		{
			static const char *cmp[] = { "", "false", "a < r", "a == r", "a <= r", "a > r", "a != r", "a >= r", "true" };
			s << " { float a = floor(saturate(cur.a) * 255 + 0.5); float r = aref.x; if (!(" << cmp[k.alpha_func] << ")) discard; }\n";
		}
	}

	static void emit_fog_alpha(std::ostringstream &s, const DrawKey &k)
	{
		emit_specular_fog(s, k);
		emit_alpha_test(s, k);
	}

	static void emit_panel_alpha(std::ostringstream &s, const DrawKey &k)
	{
		if (k.panel == 3) { s << " cur.rgb *= cur.a;\n"; return; }
        if (k.panel != 1)
			return;
		if (!k.blend)
			s << " cur.a = 1;\n";
		else if (k.dst == D3DBLEND_ONE)
		{
			// Legacy UI fonts are additive. Preserve their emitted RGB
			// and derive premultiplied coverage without the world color.
			if (k.src == D3DBLEND_SRCALPHA)
				s << " cur.rgb *= cur.a;\n";
			s << " cur.a = max(cur.r, max(cur.g, cur.b));\n";
		}
	}

	static void emit_eye_label_coverage(std::ostringstream &s, const DrawKey &k)
	{
		if (((k.ff_vs & FFVS_EYE_LABEL) || k.name_card) && k.blend)
			s << " clip(cur.a - (0.5 / 255.0));\n";
	}

	// The fixed-function texture stages, from `cur` = the diffuse colour, into `cur` (and `temp`).
	static void emit_stages(std::ostringstream &s, const DrawKey &k)
	{
		for (UINT st = 0; st < 4; ++st)
		{
			const uint8_t *p = k.ff_ps[st];
			const UINT cop = p[0];
			if (cop == D3DTOP_DISABLE || cop == 0)
				break;
			const bool proj = (k.stage_misc[st] & 2) != 0;
			const std::string coord = proj ? "(i.t[" + std::to_string(st) + "] / i.t[" + std::to_string(st) + "].w)" : "i.t[" + std::to_string(st) + "]";
			if (k.stage_type[st] == 1)
				s << " tex = tex2d" << st << ".Sample(samp" << st << ", " << coord << ".xy);\n";
			else if (k.stage_type[st] == 2)
				s << " tex = texcube" << st << ".Sample(samp" << st << ", " << coord << ".xyz);\n";
			else
				s << " tex = float4(0,0,0,1);\n";
			const std::string c1 = arg_expr(p[1]), c2 = arg_expr(p[2]), c0 = arg_expr(p[3]);
			const std::string a1 = arg_expr(p[5]), a2 = arg_expr(p[6]), a0 = arg_expr(p[7]);
			const char *dst = (k.stage_misc[st] & 1) ? "temp" : "cur";
			if (cop == D3DTOP_DOTPRODUCT3)
				s << " { float d3 = saturate(" << op_expr(cop, c1, c2, c0, ".rgb", true) << "); " << dst << " = float4(d3, d3, d3, d3); }\n";
			else
			{
				s << " { float3 rc = " << op_expr(cop, c1, c2, c0, ".rgb", true) << ";";
				if (p[4] == D3DTOP_DISABLE || p[4] == 0)
					s << " float ra = cur.a;";
				else
					s << " float ra = " << op_expr(p[4], a1, a2, a0, ".a", false) << ";";
				s << " " << dst << " = saturate(float4(rc, ra)); }\n";
			}
		}
	}

	// (FFVS_SUN_TERM): the colour, and beside it the sun share and the depth (pipeline.hpp). The stages,
	// the specular add and the fog run once with the vertex colours and once with them less the sun copies' light
	// (shade_diffuse, shade_specular: the vertex shader's split, each clamped as the colour is); the share is the
	// difference, its alpha the colour's; the alpha test is the colour's own. FFVS_SUN_TERM_FADED (a fading body's
	// offscreen pass): the share's alpha is the colour's times aref.y (twice the body's alpha byte over 255), the
	// alpha the game's quad lays that pass's colour over the picture by, so the share goes over the share below the same
	// way (Pipeline::get blends it by its alpha). The depth is the depth buffer's: the pixel
	// shader's SV_Position.z already carries the draw's depth bias (Pipeline::get: DepthBias = -zbias; a GPU check on
	// an RTX 5090: with zbias 3 it is 3 steps of D24 nearer and within a step of the depth buffer read
	// back), so nothing is added to it here, in D16 or D24; negated, the helper traces a character's pixel from its own
	// point.
	// Characters never carry the eye tint or the glow (Device::sun_body_draw), so neither is emitted.
	static void emit_sun_term_ps(std::ostringstream &s, const DrawKey &k)
	{
		const char *term_alpha = (k.ff_vs & FFVS_SUN_TERM_FADED) ? "cur.a * aref.y" : "cur.a";
		const bool pixel = (k.ff_vs & FFVS_SUN_PIXEL) && (k.ff_vs & FFVS_LIGHTING) && !(k.ff_vs & FFVS_RHW);
		const bool bounce = pixel && (k.stage_misc[0] & 64);
		if (pixel)   // (the vertex shader's FFVS, the same layout)
			s << "struct Light { float4 diffuse, specular, ambient, position, direction, rfa, acc; };\n"
			     "cbuffer FFVS : register(b0) { row_major float4x4 world_view; row_major float4x4 proj; row_major float4x4 normal_m; "
			     "row_major float4x4 texm[4]; float4 mat_diffuse, mat_ambient, mat_specular, mat_emissive, global_ambient, misc, body; Light lights[8]; };\n";
		s << "float4 ff_colour(VSOut i) {\n float4 cur = i.d0; float4 temp = 0; float4 tex;\n";
		emit_stages(s, k);
		emit_specular_fog(s, k);
		// Lamps and torches as our own lights (stage_misc[0] bit 7): the lamp surface as a fourth target, as our scenery
		// writes it (scenery_renderer.cpp): the draw's own colour, half of what a light of 1 shows: twice the colour of
		// a quarter unit of light alone on its vertex colour less the colour of none, through the same stages and fog
		// (so the fog's share is in it: 255; measured from black, where no stage caps a colour), laid over by the pass's
		// alpha as its colour is; and its smooth normal (view space). The top byte: 255, a fading body's (FADED) 254, by
		// which path tracing leaves its pixels as the picture has them (what is behind shows through it), and a glowing
		// body's 128 + 125 times the share of its light that is its own (look_bounce.hlsl keeps that share of the picture's).
		// In the lowest 4 bits of the normal's first half: the gear's shine here, the share the game adds its reflection
		// picture by (Device's actor passes: stage 1 adds it by the alpha stage 0 leaves), in quarters (0 to 60 of 255: path
		// tracing's shine is whole from 64), which path tracing takes as metal and mirrors, as its light cancels the game's
		// picture (look_bounce.hlsl's truth_pixel); in the second half's: the picture's material there (its kind, 0 to 12).
		// In the next 4 bits of each half: a target's flash under path tracing, how much brighter it makes the body, 0 to 8
		// in 255ths (look_bounce.hlsl; the top byte stays as it was, which a pixel taken for a card reads as its fog share).
		const bool lamp_surface = (k.stage_misc[0] & 128) != 0;
		const bool over = k.blend && k.src == D3DBLEND_SRCALPHA && k.dst == D3DBLEND_INVSRCALPHA && k.op == D3DBLENDOP_ADD;
		s << " return cur;\n}\n";
		const bool gear_shine = lamp_surface && k.ff_ps[1][0] == D3DTOP_MODULATEALPHA_ADDCOLOR && k.ff_ps[1][1] == D3DTA_CURRENT;
		if (gear_shine)
		{
			DrawKey first = k;
			first.ff_ps[1][0] = D3DTOP_DISABLE;
			s << "float ff_shine(VSOut i) {\n float4 cur = i.d0; float4 temp = 0; float4 tex;\n";
			emit_stages(s, first);
			s << " return cur.a;\n}\n";
		}
		if (lamp_surface)
			s << XI12_HLSL_OCT16;
		s << "struct SunOut { float4 colour : SV_Target0; float4 term : SV_Target1; float depth : SV_Target2;"
		  << (lamp_surface ? " uint2 lamps : SV_Target3;" : "") << " };\n"
			 "SunOut ps_main(VSOut i) {\n";
		if (pixel)   // the directional lights as the vertex shader would, at this pixel's normal (as long as the vertices')
		{
			s << " { const float3 N = dot(i.pp_n.xyz, i.pp_n.xyz) > 0 ? normalize(i.pp_n.xyz) * "
			  << ((k.ff_vs & FFVS_NORMALIZE) ? "1" : "i.pp_n.w") << " : 0;\n"
				 "   float3 dif = 0, spe = 0, sun_dif = 0, sun_spe = 0, ours = 0; const int nl = (int)misc.y;\n"
				 "   [loop] for (int li = 0; li < nl; ++li) {\n"
				 "    const Light L = lights[li]; if (L.direction.w != 3) continue;\n"
				 "    const float3 ld = -L.direction.xyz; const float ndl = dot(N, ld);\n"
				 "    if (ndl > 0) {\n"
				 "     dif += L.diffuse.rgb * ndl; sun_dif += L.diffuse.rgb * ndl * L.acc.w;\n";
			if (bounce)
				s << "     if (misc.w > 0.5 && li == nl - 1) ours += L.diffuse.rgb * ndl;\n";
			if (k.ff_vs & FFVS_SPECULAR_ON)
				s << "     const float3 hv = normalize(ld + " << ((k.ff_vs & FFVS_LOCALVIEWER) ? "-normalize(i.pp_p)" : "float3(0,0,1)") << ");\n"
					 "     const float sp = pow(max(dot(N, hv), 0), misc.x); spe += L.specular.rgb * sp; sun_spe += L.specular.rgb * sp * L.acc.w;\n";
			s << "    }\n   }\n";
			if (bounce)
				s << "   dif -= i.pp_md.w * ours; sun_dif *= 1 - i.pp_md.w; sun_spe *= 1 - i.pp_md.w;\n";
			s << "   i.d0.rgb = saturate(i.d0.rgb + i.pp_md.rgb * dif); i.d1.rgb = saturate(i.d1.rgb + i.pp_ms * spe);\n"
				 "   i.shade_diffuse = saturate(i.shade_diffuse + i.pp_md.rgb * (dif - sun_dif));\n"
				 "   i.shade_specular = saturate(i.shade_specular + i.pp_ms * (spe - sun_spe)); }\n";
		}
		s << " float4 cur = ff_colour(i);\n"
			 " VSOut dark = i; dark.d0.rgb = i.shade_diffuse; dark.d1.rgb = i.shade_specular;\n"
			 " const float3 shaded = ff_colour(dark).rgb;\n";
		if (lamp_surface)
			s << " VSOut more = i; more.d0.rgb = i.lamp_unit.rgb; VSOut none = i; none.d0.rgb = 0;\n"
				 " const float3 unit = saturate(2 * (ff_colour(more).rgb - ff_colour(none).rgb))"
			  << (over && lamp_surface ? " * saturate(cur.a)" : "") << ((k.ff_vs & FFVS_SUN_TERM_FADED) ? " * saturate(aref.y)" : "") << ";\n";
		emit_alpha_test(s, k);
		emit_panel_alpha(s, k);
		emit_eye_label_coverage(s, k);
		s << " SunOut o; o.colour = cur; o.term = float4(max(cur.rgb - shaded, 0), " << term_alpha << ");\n"
			 " o.depth = -saturate(i.pos.z);\n";
		if (lamp_surface)
			s << " const uint3 lq = uint3(unit * 255 + .5);\n"
				 " const uint fq = uint(round(saturate(i.lamp_n.w) * 255)), flash_q = ((fq & 15) << 4) | ((fq >> 4) << 20);\n"
				 " const float3 ln = dot(i.lamp_n.xyz, i.lamp_n.xyz) > 0 ? normalize(i.lamp_n.xyz) : float3(0, 0, -1);\n"
			  << (gear_shine ? " const uint gs = uint(round(saturate(ff_shine(i)) * 255));\n" : " const uint gs = 0;\n")
			  // A character's picture's material (device.cpp's char_material_, in aref.z: its finish grid's one-based tile
			  // times 16, plus its kind): the grid's cell at the texel (columns of 512 grids, as scenery_renderer.cpp's
			  // ps_sun_own), else the picture's kind.
			  << " uint ck = uint(aref.z + .5);\n"
				 " [branch] if (ck >= 16) {\n"
				 "  const int t = int(ck >> 4) - 1, left = (t >> 9) * 32, top = (t & 511) * 32;\n"
				 "  const int2 at = min(int2(frac(i.t[0].xy) * 32), 31);\n"
				 "  const uint cell = uint(tex2d3.Load(int3(at.x + left, at.y + top, 0)).a * 255 + .5);\n"
				 "  ck = cell ? cell : ck & 15;\n"
				 " } else ck &= 15;\n"
			  << " o.lamps = uint2(lq.x | (lq.y << 8) | (lq.z << 16) | "
			  << ((k.ff_vs & FFVS_SUN_TERM_FADED) ? "0xFE000000u"
			      : "(i.lamp_unit.w > 0 ? (128u + uint(round(saturate(i.lamp_unit.w) * 125))) << 24 : 0xFF000000u)")
			  << ", (oct16(ln) & 0xFF00FF00u) | min(15u, (gs + 2) / 4) | (min(ck, 15u) << 16) | flash_q);\n";
		s << " return o;\n}\n";
	}

	std::string Pipeline::ff_ps_source(const DrawKey &k)
	{
		std::ostringstream s;
		const bool term = (k.ff_vs & FFVS_SUN_TERM) != 0;
		emit_shadow_contract(s, term, term && (k.stage_misc[0] & 128), term && (k.ff_vs & FFVS_SUN_PIXEL) && (k.ff_vs & FFVS_LIGHTING) && !(k.ff_vs & FFVS_RHW));
		s << kPSCommon;
		if (term)
		{
			emit_sun_term_ps(s, k);
			return s.str();
		}
        // This specialization reconstructs the native alpha before quantization.
        // The count stays on the GPU; ordinary shaders and their root bindings are unchanged.
        const bool glow = (k.stage_misc[0] & 4) != 0;
        if (k.stage_misc[0] & 32) s << "ByteAddressBuffer eye_tint : register(t10);\n";
        if (glow) s << "ByteAddressBuffer eye_glow : register(t10);\nfloat3 halo_rgb() { return tfactor.rgb; }\n";
		s << "float4 ps_main(VSOut i) : SV_Target {\n";
        if (k.stage_misc[0] & 32) s << " uint tint = eye_tint.Load(0); i.d0.rgb = float3((tint >> 16) & 255, (tint >> 8) & 255, tint & 255) / 255.0;\n";
        if (glow) {
            s << " precise float visibility = eye_glow.Load(0) / 256.0;\n"
                 " precise float opacity = visibility * aref.z; opacity = opacity * aref.w;\n"
                 " float alpha = opacity >= 1 ? aref.y : floor(max(0, aref.y * opacity));\n";
            if (k.stage_misc[0] & 8) s << " if (alpha >= 127) alpha = 255;\n";
            // Shadow the global name so every fixed-function TFACTOR use follows the native rule.
            s << " float4 tfactor = float4(halo_rgb(), alpha / 255.0);\n";
        }
		s << " float4 cur = i.d0; float4 temp = 0; float4 tex;\n";
		emit_stages(s, k);
		emit_fog_alpha(s, k);
		emit_panel_alpha(s, k);
		emit_eye_label_coverage(s, k);
		s << " return cur;\n}\n";
		return s.str();
	}

	// ---- translated shaders -----------------------------------------------------------------------------------------
	std::string Pipeline::vs_wrapper(const DrawKey &k, ShaderObj *vs)
	{
		std::ostringstream s;
		s << kHlslContract << kVSC;
		s << (k.stereo ? kStereoVSCommon : kVSCommon) << vs->hlsl << "\n";
		s << "VSOut vs_main(VSIn v" << (k.stereo ? ", uint view : SV_ViewID" : "") << ") {\n VSOut o = vs_body(v);\n";
		if (k.stereo)
			s << " o.pos = mul(o.pos, eye_clip[view]);\n";
		if (k.fog_table)
		{
			s << " float fd = abs(o.pos.w);\n";
			if (k.fog_mode == 1)
				s << " o.fog = fogp.y != fogp.x ? saturate((fogp.y - fd) / (fogp.y - fogp.x)) : (fd < fogp.x ? 1 : 0);\n";
			else if (k.fog_mode == 2)
				s << " o.fog = saturate(exp(-fogp.z * fd));\n";
			else if (k.fog_mode == 3)
				s << " o.fog = saturate(exp(-(fogp.z * fd) * (fogp.z * fd)));\n";
		}
		s << " o.pos.xy += " << (k.stereo ? "hp.zw" : "hp.xy") << " * o.pos.w;\n return o;\n}\n";
		return s.str();
	}

	std::string Pipeline::ps_wrapper(const DrawKey &k, ShaderObj *ps)
	{
		std::ostringstream s;
		s << kHlslContract << kPSC << kPSCommon << ps->hlsl << "\n";
		// D3D8 hardware delivered r0 in [0,1]: clamp before fog and alpha test.
		s << "float4 ps_main(VSOut i) : SV_Target {\n";
		s << " float4 cur = saturate(ps_body(i));\n";
		emit_fog_alpha(s, k);
		emit_panel_alpha(s, k);
		emit_eye_label_coverage(s, k);
		s << " return cur;\n}\n";
		return s.str();
	}

	// ---- PSO ------------------------------------------------------------------------------------------------------
	static D3D12_BLEND blend_factor(UINT b, bool alpha)
	{
		switch (b)
		{
		case D3DBLEND_ZERO: return D3D12_BLEND_ZERO;
		case D3DBLEND_ONE: return D3D12_BLEND_ONE;
		case D3DBLEND_SRCCOLOR: return alpha ? D3D12_BLEND_SRC_ALPHA : D3D12_BLEND_SRC_COLOR;
		case D3DBLEND_INVSRCCOLOR: return alpha ? D3D12_BLEND_INV_SRC_ALPHA : D3D12_BLEND_INV_SRC_COLOR;
		case D3DBLEND_SRCALPHA: return D3D12_BLEND_SRC_ALPHA;
		case D3DBLEND_INVSRCALPHA: return D3D12_BLEND_INV_SRC_ALPHA;
		case D3DBLEND_DESTALPHA: return D3D12_BLEND_DEST_ALPHA;
		case D3DBLEND_INVDESTALPHA: return D3D12_BLEND_INV_DEST_ALPHA;
		case D3DBLEND_DESTCOLOR: return alpha ? D3D12_BLEND_DEST_ALPHA : D3D12_BLEND_DEST_COLOR;
		case D3DBLEND_INVDESTCOLOR: return alpha ? D3D12_BLEND_INV_DEST_ALPHA : D3D12_BLEND_INV_DEST_COLOR;
		case D3DBLEND_SRCALPHASAT: return alpha ? D3D12_BLEND_ONE : D3D12_BLEND_SRC_ALPHA_SAT;
		default: return D3D12_BLEND_ONE;
		}
	}

	// Each type tag and payload must match the alignment required by the pipeline stream ABI.
	template <D3D12_PIPELINE_STATE_SUBOBJECT_TYPE Type, class T>
	struct alignas(void *) StreamPart
	{
		D3D12_PIPELINE_STATE_SUBOBJECT_TYPE type = Type;
		T value;
		StreamPart(const T &v) : value(v) {}
	};

	static HRESULT create_stereo_pso(ID3D12Device2 *dev, const D3D12_GRAPHICS_PIPELINE_STATE_DESC &pd, ID3D12PipelineState **pso)
	{
		const D3D12_VIEW_INSTANCE_LOCATION locations[] = {{0, 0}, {0, 1}};
		D3D12_RT_FORMAT_ARRAY formats{};   // every target's (VR's covered-floor layers write three)
		memcpy(formats.RTFormats, pd.RTVFormats, sizeof formats.RTFormats);
		formats.NumRenderTargets = pd.NumRenderTargets;
		struct
		{
			StreamPart<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_ROOT_SIGNATURE, ID3D12RootSignature *> root;
			StreamPart<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VS, D3D12_SHADER_BYTECODE> vs;
			StreamPart<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PS, D3D12_SHADER_BYTECODE> ps;
			StreamPart<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_INPUT_LAYOUT, D3D12_INPUT_LAYOUT_DESC> input;
			StreamPart<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_BLEND, D3D12_BLEND_DESC> blend;
			StreamPart<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_MASK, UINT> sample_mask;
			StreamPart<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER, D3D12_RASTERIZER_DESC> raster;
			StreamPart<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL, D3D12_DEPTH_STENCIL_DESC> depth;
			StreamPart<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PRIMITIVE_TOPOLOGY, D3D12_PRIMITIVE_TOPOLOGY_TYPE> topology;
			StreamPart<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RENDER_TARGET_FORMATS, D3D12_RT_FORMAT_ARRAY> rt;
			StreamPart<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL_FORMAT, DXGI_FORMAT> ds;
			StreamPart<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_DESC, DXGI_SAMPLE_DESC> samples;
			StreamPart<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VIEW_INSTANCING, D3D12_VIEW_INSTANCING_DESC> views;
		} stream{
			{pd.pRootSignature}, {pd.VS}, {pd.PS}, {pd.InputLayout}, {pd.BlendState}, {pd.SampleMask},
			{pd.RasterizerState}, {pd.DepthStencilState}, {pd.PrimitiveTopologyType}, {formats}, {pd.DSVFormat},
			{pd.SampleDesc}, {{2, locations, D3D12_VIEW_INSTANCING_FLAG_NONE}}
		};
		const D3D12_PIPELINE_STATE_STREAM_DESC desc = {sizeof stream, &stream};
		return dev->CreatePipelineState(&desc, IID_PPV_ARGS(pso));
	}

	ID3D12PipelineState *Pipeline::get(const DrawKey &k, const VertexDecl &decl, ShaderObj *vs, ShaderObj *ps)
	{
		auto it = psos_.find(k);
		if (it != psos_.end())
			return it->second;

		ID3DBlob *vsb = compile(vs ? vs_wrapper(k, vs) : ff_vs_source(k, decl), "vs_main",
			k.stereo ? "vs_6_1" : "vs_5_0", k.stereo ? L"vs_6_1" : nullptr);
		ID3DBlob *psb = compile(ps ? ps_wrapper(k, ps) : ff_ps_source(k), "ps_main",
			k.stereo ? "ps_6_1" : "ps_5_0", k.stereo ? L"ps_6_1" : nullptr);
		if (!vsb || !psb)
		{
			psos_[k] = nullptr;
			return nullptr;
		}
		std::vector<D3D12_INPUT_ELEMENT_DESC> il;
		uint32_t seen = 0;
		for (const auto &e : decl.elems)
		{
			if (seen & (1u << e.reg))
				continue;   // a register declared twice: the first wins
			seen |= 1u << e.reg;
			il.push_back({ "V", e.reg, e.format, e.stream, e.offset, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 });
		}
		D3D12_GRAPHICS_PIPELINE_STATE_DESC pd = {};
		pd.pRootSignature = r_->root;
		pd.VS = { vsb->GetBufferPointer(), vsb->GetBufferSize() };
		pd.PS = { psb->GetBufferPointer(), psb->GetBufferSize() };
		pd.InputLayout = { il.data(), static_cast<UINT>(il.size()) };
		auto &bt = pd.BlendState.RenderTarget[0];
		bt.BlendEnable = k.blend;
		UINT src = k.src, dst = k.dst;
		if (src == D3DBLEND_BOTHSRCALPHA) { src = D3DBLEND_SRCALPHA; dst = D3DBLEND_INVSRCALPHA; }
		if (src == D3DBLEND_BOTHINVSRCALPHA) { src = D3DBLEND_INVSRCALPHA; dst = D3DBLEND_SRCALPHA; }
		bt.SrcBlend = blend_factor(src, false);
		bt.DestBlend = blend_factor(dst, false);
		bt.SrcBlendAlpha = blend_factor(src, true);
		bt.DestBlendAlpha = blend_factor(dst, true);
		bt.BlendOp = bt.BlendOpAlpha = static_cast<D3D12_BLEND_OP>(k.op >= 1 && k.op <= 5 ? k.op : 1);
		bt.RenderTargetWriteMask = k.write_mask;
		if (k.panel == 1)
		{
			bt.SrcBlend = k.dst == D3DBLEND_ONE || k.src == D3DBLEND_ONE ? D3D12_BLEND_ONE : D3D12_BLEND_SRC_ALPHA;   // (premultiplied text: as it comes)
			bt.DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
			bt.SrcBlendAlpha = D3D12_BLEND_ONE;
			bt.DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
			bt.BlendOp = bt.BlendOpAlpha = D3D12_BLEND_OP_ADD;
			bt.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
		}
        if(k.panel==2 || k.panel==3) {
            // A level after all windows changes premultiplied panel RGB, preserving coverage.
            // The additive arm emits C*a*coverage; together with the eye this applies C*a once.
            if(k.panel==3) { bt.SrcBlend=D3D12_BLEND_DEST_ALPHA;bt.DestBlend=D3D12_BLEND_ONE; }
            bt.RenderTargetWriteMask=D3D12_COLOR_WRITE_ENABLE_RED|D3D12_COLOR_WRITE_ENABLE_GREEN|D3D12_COLOR_WRITE_ENABLE_BLUE;
        }
		pd.SampleMask = UINT_MAX;
		pd.RasterizerState.FillMode = k.fill == D3DFILL_WIREFRAME ? D3D12_FILL_MODE_WIREFRAME : D3D12_FILL_MODE_SOLID;
		pd.RasterizerState.CullMode = k.cull == D3DCULL_CCW ? D3D12_CULL_MODE_BACK : k.cull == D3DCULL_CW ? D3D12_CULL_MODE_FRONT : D3D12_CULL_MODE_NONE;
		pd.RasterizerState.FrontCounterClockwise = FALSE;
		// D3D8 ZBIAS: Windows' D3D8 moves a draw one depth unit toward the camera per step (measured)
		pd.RasterizerState.DepthBias = -static_cast<INT>(k.zbias);
		pd.RasterizerState.DepthClipEnable = TRUE;
		const bool has_ds = k.dsv != DXGI_FORMAT_UNKNOWN;
		pd.DepthStencilState.DepthEnable = has_ds && k.zenable;
		pd.DepthStencilState.DepthWriteMask = k.zwrite ? D3D12_DEPTH_WRITE_MASK_ALL : D3D12_DEPTH_WRITE_MASK_ZERO;
		pd.DepthStencilState.DepthFunc = static_cast<D3D12_COMPARISON_FUNC>(k.zfunc >= 1 && k.zfunc <= 8 ? k.zfunc : 4);
		pd.DepthStencilState.StencilEnable = has_ds && k.stencil;
		pd.DepthStencilState.StencilReadMask = k.sread;
		pd.DepthStencilState.StencilWriteMask = k.swrite;
		D3D12_DEPTH_STENCILOP_DESC so = {};
		so.StencilFailOp = static_cast<D3D12_STENCIL_OP>(k.sfail ? k.sfail : 1);
		so.StencilDepthFailOp = static_cast<D3D12_STENCIL_OP>(k.szfail ? k.szfail : 1);
		so.StencilPassOp = static_cast<D3D12_STENCIL_OP>(k.spass ? k.spass : 1);
		so.StencilFunc = static_cast<D3D12_COMPARISON_FUNC>(k.sfunc ? k.sfunc : 8);
		pd.DepthStencilState.FrontFace = pd.DepthStencilState.BackFace = so;
		pd.PrimitiveTopologyType = static_cast<D3D12_PRIMITIVE_TOPOLOGY_TYPE>(k.topology);
		pd.NumRenderTargets = 1;
		pd.RTVFormats[0] = k.rtv;
		if ((k.ff_vs & FFVS_SUN_TERM) && !vs && !ps && k.stereo != 2)   // (stereo 1: VR's layers into both eyes, view instanced)
		{
			// a character's sun share (RGBA8) and depth (R32F) beside its colour, as our scenery writes them
			// (scenery_renderer.cpp, its sun pipelines). The share: an opaque pass replaces it; a pass blended over by
			// its alpha, and every pass of a fading body (its share's alpha is the game's quad's, ff_ps_source), lays it
			// over the share below by that alpha. The depth, unblended, so the helper traces the pixel from the pass's own
			// point: wherever an opaque pass draws, so a pass that writes no depth, in front of a surface that did,
			// matches nothing and is left as the game lit it, not traced from that surface; and wherever a blended pass
			// writes the depth buffer, which it then claims. Any other blend (additive) and a pass that writes no colour
			// leave both as they were.
			pd.NumRenderTargets = 3;
			pd.RTVFormats[1] = DXGI_FORMAT_R8G8B8A8_UNORM;
			pd.RTVFormats[2] = DXGI_FORMAT_R32_FLOAT;
			pd.BlendState.IndependentBlendEnable = TRUE;
			const bool colour = (k.write_mask & 7) != 0;
			const bool replace = !k.blend || (src == D3DBLEND_ONE && dst == D3DBLEND_ZERO && k.op == D3DBLENDOP_ADD);
			const bool over = k.blend && src == D3DBLEND_SRCALPHA && dst == D3DBLEND_INVSRCALPHA && k.op == D3DBLENDOP_ADD;
			const bool faded = (k.ff_vs & FFVS_SUN_TERM_FADED) != 0;
			auto &term = pd.BlendState.RenderTarget[1], &depth = pd.BlendState.RenderTarget[2];
			term.RenderTargetWriteMask = colour && (replace || over) ? D3D12_COLOR_WRITE_ENABLE_ALL : 0;
			depth.RenderTargetWriteMask = colour && (replace || (over && k.zwrite)) ? D3D12_COLOR_WRITE_ENABLE_ALL : 0;
			if (over || faded)
			{
				term.BlendEnable = TRUE;
				term.SrcBlend = term.SrcBlendAlpha = D3D12_BLEND_SRC_ALPHA;
				term.DestBlend = term.DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
				term.BlendOp = term.BlendOpAlpha = D3D12_BLEND_OP_ADD;
			}
			if (k.stage_misc[0] & 128)   // the lamp surface, written wherever the depth is (never blended)
			{
				pd.NumRenderTargets = 4;
				pd.RTVFormats[3] = DXGI_FORMAT_R32G32_UINT;
				pd.BlendState.RenderTarget[3].RenderTargetWriteMask = depth.RenderTargetWriteMask;
			}
		}
		pd.DSVFormat = k.dsv;
		pd.SampleDesc.Count = 1;
		ID3D12PipelineState *pso = nullptr;
		LARGE_INTEGER t0, t1, qf;
		QueryPerformanceCounter(&t0);
		const HRESULT hr = k.stereo == 1 ? create_stereo_pso(stream_device_.Get(), pd, &pso)
			: r_->dev->CreateGraphicsPipelineState(&pd, IID_PPV_ARGS(&pso));
		QueryPerformanceCounter(&t1);
		QueryPerformanceFrequency(&qf);
		pso_ms += 1000.0 * static_cast<double>(t1.QuadPart - t0.QuadPart) / static_cast<double>(qf.QuadPart);
		if (FAILED(hr))
		{
			static int logged = 0;
			if (logged++ < 20)
				log("native: PSO failed 0x%08X (rtv %d dsv %d, %zu inputs, vs %s, ps %s, stereo %u)", hr, k.rtv, k.dsv, il.size(), vs ? "translated" : "ff", ps ? "translated" : "ff", k.stereo);
		}
		psos_[k] = pso;
		return pso;
	}
}
