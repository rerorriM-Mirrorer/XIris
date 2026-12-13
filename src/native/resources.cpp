// XIris native back end: textures, cube textures, surfaces, vertex and index buffers.
// D3D8 semantics kept: MANAGED / SYSTEMMEM / DYNAMIC data live in a CPU copy and reach the GPU at the next use;
// render targets are GPU-only; locking a lockable render target reads it back and waits for the GPU.

#include "native.hpp"
#include "screen_visibility.hpp"
#include "client_discovery.hpp"
#include "xi.hpp"
#include <cstring>
#include <new>

namespace xi12::native
{
	template <class T> static void safe_release(T *&p) { if (p) { p->Release(); p = nullptr; } }

	static DXGI_FORMAT dsv_format(DXGI_FORMAT srv)
	{
		switch (srv)
		{
		case DXGI_FORMAT_R24_UNORM_X8_TYPELESS: return DXGI_FORMAT_D24_UNORM_S8_UINT;
		case DXGI_FORMAT_R16_UNORM: return DXGI_FORMAT_D16_UNORM;
		case DXGI_FORMAT_R32_FLOAT: return DXGI_FORMAT_D32_FLOAT;
		default: return srv;
		}
	}

	// ---- Image ----------------------------------------------------------------------------------------------------
	bool Image::create(Device *d, UINT w, UINT h, UINT lv, UINT fc, DWORD use, D3DFORMAT fmt, D3DPOOL pl,
		bool lockable_rt, const D3D12_CLEAR_VALUE *clear_value)
	{
		const FormatInfo &fi = format_info(fmt);
		if (fi.dxgi == DXGI_FORMAT_UNKNOWN)
		{
			log("native: unsupported format %u", static_cast<unsigned>(fmt));
			return false;
		}
		width = w;
		height = h;
		faces = fc;
		format = fmt;
		pool = pl;
		usage = use;
		rt = (use & D3DUSAGE_RENDERTARGET) != 0;
		ds = (use & D3DUSAGE_DEPTHSTENCIL) != 0 || fi.depth;
		lockable = lockable_rt;
		if (lv == 0)
		{
			lv = 1;
			UINT m = (std::max)(w, h);
			while (m > 1) { m >>= 1; ++lv; }
		}
		levels = lv;
		const bool cpu_copy = pool != D3DPOOL_DEFAULT || (use & D3DUSAGE_DYNAMIC) || lockable || (!rt && !ds);
		if (cpu_copy)
		{
			// (No room left in the 32-bit game for the copy: the create fails, as D3D8's would, and nothing is thrown through the game.)
			try
			{
				shadow.resize(SIZE_T(faces) * levels);
				dirty.assign(SIZE_T(faces) * levels, 0);
				for (UINT f = 0; f < faces; ++f)
					for (UINT l = 0; l < levels; ++l)
						shadow[sub(f, l)].assign(SIZE_T(row_pitch(fmt, level_width(l))) * row_count(fmt, level_height(l)), 0);
			}
			catch (const std::bad_alloc &)
			{
				log("native: no memory for a %ux%u texture's CPU copy (format %u, %u levels)", w, h, unsigned(fmt), lv);
				shadow.clear();
				return false;
			}
		}
		if (pool == D3DPOOL_SYSTEMMEM || pool == D3DPOOL_SCRATCH)
			return true;   // CPU only
		Renderer &r = renderer_of(d);
		const bool expand = (fmt == D3DFMT_A4R4G4B4 || fmt == D3DFMT_X4R4G4B4) && !supports_4444(d);
		D3D12_HEAP_PROPERTIES hp = {};
		hp.Type = D3D12_HEAP_TYPE_DEFAULT;
		D3D12_RESOURCE_DESC rd = {};
		rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
		rd.Width = w;
		rd.Height = h;
		rd.DepthOrArraySize = static_cast<UINT16>(faces);
		rd.MipLevels = static_cast<UINT16>(levels);
		rd.Format = expand ? DXGI_FORMAT_B8G8R8A8_UNORM : fi.dxgi;
		rd.SampleDesc.Count = 1;
		if (rt)
			rd.Flags |= D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
		if (ds)
			rd.Flags |= D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
		// The game's depth clears use one. Color clears follow changing fog colors, so they have no fixed hint.
		D3D12_CLEAR_VALUE depth_clear{};
		if (!clear_value && ds) {
			depth_clear.Format = dsv_format(fi.srv);
			depth_clear.DepthStencil.Depth = 1.f;
			clear_value = &depth_clear;
		}
		state = D3D12_RESOURCE_STATE_COMMON;
		HRESULT hr = r.dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, state, clear_value, IID_PPV_ARGS(&res));
		if (FAILED(hr))
		{
			log("native: texture %ux%u levels %u faces %u format %u usage 0x%X failed 0x%08X", w, h, levels, faces, fmt, use, hr);
			return false;
		}
		++r.live_images;
		srv = r.srv_cpu.alloc();
		if (srv != UINT(-1))
		{
			D3D12_SHADER_RESOURCE_VIEW_DESC sd = {};
			sd.Format = expand ? DXGI_FORMAT_B8G8R8A8_UNORM : fi.srv;
			sd.Shader4ComponentMapping = fi.mapping;
			if (faces == 6)
			{
				sd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURECUBE;
				sd.TextureCube.MipLevels = levels;
			}
			else
			{
				sd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
				sd.Texture2D.MipLevels = levels;
			}
			r.dev->CreateShaderResourceView(res, &sd, r.srv_cpu.at(srv));
		}
		if (cpu_copy)
		{
			// D3D8 gives managed textures zeroed memory until written; upload that so sampling before a lock is defined.
			for (auto &dd : dirty)
				dd = 1;
			any_dirty = true;
		}
		return true;
	}

	bool Image::reback(Device *d, UINT w, UINT h, bool as_float)
	{
		if (!res || levels != 1 || faces != 1 || !(rt || ds) || lockable || !shadow.empty() || !w || !h || (as_float && !rt))
			return false;
		if (w == real_width() && h == real_height() && as_float == wide())
			return true;
		Renderer &r = renderer_of(d);
		D3D12_RESOURCE_DESC rd = res->GetDesc();
		rd.Width = w;
		rd.Height = h;
		const FormatInfo &fi = format_info(format);
		if (as_float != wide())
			rd.Format = as_float ? DXGI_FORMAT_R16G16B16A16_FLOAT : fi.dxgi;
		D3D12_CLEAR_VALUE depth_clear{};
		if (ds) {
			depth_clear.Format = dsv_format(fi.srv);
			depth_clear.DepthStencil.Depth = 1.f;
		}
		D3D12_HEAP_PROPERTIES hp = {};
		hp.Type = D3D12_HEAP_TYPE_DEFAULT;
		ID3D12Resource *fresh = nullptr;
		const HRESULT hr = r.dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COMMON,
			ds ? &depth_clear : nullptr, IID_PPV_ARGS(&fresh));
		if (FAILED(hr))
		{
			log("native: re-back %ux%u -> %ux%u format %u (DXGI %u) failed 0x%08X", width, height, w, h, format, rd.Format, hr);
			return false;
		}
		r.release_later(res);   // lists in flight keep the old resource until they finish
		res = fresh;
		state = D3D12_RESOURCE_STATE_COMMON;
		res_w = (w == width && h == height) ? 0 : w;
		res_h = (w == width && h == height) ? 0 : h;
		if (srv != UINT(-1))
		{
			// Same slot: the device clears its descriptor-table cache (DIRTY_ALL) after every re-back.
			D3D12_SHADER_RESOURCE_VIEW_DESC sd = {};
			sd.Format = rd.Format == fi.dxgi ? fi.srv : rd.Format;   // a 4444 texture expanded to 8888 keeps its 8888 view
			sd.Shader4ComponentMapping = fi.mapping;
			sd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
			sd.Texture2D.MipLevels = 1;
			r.dev->CreateShaderResourceView(res, &sd, r.srv_cpu.at(srv));
		}
		for (UINT i : rtv)
			r.rtv_cpu.release(i);
		rtv.clear();                 // recreated on next use (rtv_handle, dsv_handle)
		r.dsv_cpu.release(dsv);
		dsv = UINT(-1);
		return true;
	}

	void Image::destroy(Device *d)
	{
		if (look_tracked)
			look_forget_image(d, this);
		res_w = res_h = 0;
		Renderer &r = renderer_of(d);
		if (res)
			--r.live_images;
		r.release_later(res);
		r.release_later(rb);
		res = nullptr;
		rb = nullptr;
		r.srv_cpu.release(srv);
		for (UINT i : rtv)
			r.rtv_cpu.release(i);
		r.dsv_cpu.release(dsv);
		srv = dsv = UINT(-1);
		rtv.clear();
		shadow.clear();
	}

	static void expand_4444(const uint8_t *src, uint8_t *dst, UINT pixels, bool x)
	{
		const uint16_t *s = reinterpret_cast<const uint16_t *>(src);
		for (UINT i = 0; i < pixels; ++i)
		{
			const uint16_t v = s[i];
			const uint8_t a = static_cast<uint8_t>(((v >> 12) & 0xF) * 17), rr = static_cast<uint8_t>(((v >> 8) & 0xF) * 17);
			const uint8_t g = static_cast<uint8_t>(((v >> 4) & 0xF) * 17), b = static_cast<uint8_t>((v & 0xF) * 17);
			dst[i * 4 + 0] = b;
			dst[i * 4 + 1] = g;
			dst[i * 4 + 2] = rr;
			dst[i * 4 + 3] = x ? 255 : a;
		}
	}

	void Image::upload_dirty(Device *d)
	{
		if (!any_dirty || !res)
			return;
		HitchScope hitch(g_hitch.texture_upload); ++g_hitch.uploads;
		Renderer &r = renderer_of(d);
		const bool expand = (format == D3DFMT_A4R4G4B4 || format == D3DFMT_X4R4G4B4) && !supports_4444(d);
		const D3D12_RESOURCE_DESC rd = res->GetDesc();
		for (UINT s = 0; s < dirty.size(); ++s)
		{
			if (!dirty[s])
				continue;
			D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp = {};
			UINT rows = 0;
			UINT64 row_bytes = 0, total = 0;
			r.dev->GetCopyableFootprints(&rd, s, 1, 0, &fp, &rows, &row_bytes, &total);
			UploadAlloc up = r.upload(total, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT);
			if (!up.cpu)
				return;
			const UINT level = s % levels;
			const UINT src_pitch = row_pitch(format, level_width(level));
			const uint8_t *src = shadow[s].data();
			for (UINT y = 0; y < rows; ++y)
			{
				uint8_t *dst = up.cpu + fp.Footprint.RowPitch * y;
				if (expand)
					expand_4444(src + SIZE_T(src_pitch) * y, dst, level_width(level), format == D3DFMT_X4R4G4B4);
				else
					memcpy(dst, src + SIZE_T(src_pitch) * y, (std::min)(SIZE_T(src_pitch), SIZE_T(row_bytes)));
			}
			r.ensure_open();   // a full ring ended the list in upload(): with the image already in COPY_DEST nothing else opens one
			r.transition(res, state, D3D12_RESOURCE_STATE_COPY_DEST);
			D3D12_TEXTURE_COPY_LOCATION dl = {}, sl = {};
			dl.pResource = res;
			dl.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
			dl.SubresourceIndex = s;
			sl.pResource = up.res;
			sl.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
			sl.PlacedFootprint = fp;
			sl.PlacedFootprint.Offset = up.offset;
			r.list->CopyTextureRegion(&dl, 0, 0, 0, &sl, nullptr);
			dirty[s] = 0;
			if (s == 0) {
				material_state = 0;   // its top level written anew: its material maps looked up again
				material_grid = -1;
				material_picture = -1;
			}

		}
		any_dirty = false;
	}

	// The game's occlusion test (query -> impl -> readback): the stack slots of the active query frame, or null.
	// Matches the two active return addresses together, not arbitrary stale CALL addresses; the anchors are
	// discovered from the loaded instructions, never build RVAs. p[12] = the consumer's return address, p[13] = its
	// rectangle pointer, p[2] = the depth the test used, p[20] = its use-depth flag, p[-5] = the query object.
	static const uintptr_t *occlusion_query_frame()
	{
		static const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(L"FFXiMain.dll"));
		static const auto text = ClientText::loaded(base);
		static const auto query = text.find("A1 ?? ?? ?? ?? 53 56 8B F1 8A 98 28 08 00 00 C6 80 28 08 00 00 00");
		static const auto impl = text.branch(query + 0x55);
		static const bool contract = text.matches(query + 0x6c, "88 98 28 08 00 00 8B C6 5E 5B C2 24 00") &&
			text.matches(impl, "83 EC 18 53 55 56 57 8B 7C 24 2C 89 4C 24 14 D9 07") &&
			text.matches(impl + 0x1dc, "8B F0 A1 ?? ?? ?? ?? 6A 01 6A 07 8B 80 BC 0E 00 00");
		if (!contract)
			return nullptr;
		ULONG_PTR low, high; GetCurrentThreadStackLimits(&low, &high);
		const auto *scan = reinterpret_cast<const uintptr_t *>(&low);
		const auto *end = reinterpret_cast<const uintptr_t *>((std::min)(uintptr_t(high), reinterpret_cast<uintptr_t>(scan) + 4096));
		for (auto p = scan + 12; p + 21 < end; ++p)
			if (*p == query + 0x5a && p[-12] == impl + 0x1dc)
				return p;
		return nullptr;
	}

#ifdef XI12_SCENE_DEBUG
	static bool safe_copy(void *dst, uintptr_t src, size_t n)
	{
		__try { memcpy(dst, reinterpret_cast<const void *>(src), n); return true; }
		__except (EXCEPTION_EXECUTE_HANDLER) { return false; }
	}

	// One row per occlusion test while probe-answers.flag asks for it: the game's own answer, decoded from the 16x16
	// image exactly as its reader does (rows and columns 0, 2, .., 14; bit 7 of blue; 4 per passing sample, 0..256).
	static void record_probe_answer(Renderer &r, const Image &img, UINT s)
	{
		if (!r.probe_answers_until || r.frame >= r.probe_answers_until || img.width != 16 || img.height != 16 ||
			s >= img.shadow.size() || img.shadow[s].size() < 16 * 16 * 4)
			return;
		const uintptr_t *p = occlusion_query_frame();
		if (!p)
			return;
		Renderer::ProbeAnswer a{};
		static const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(L"FFXiMain.dll"));
		a.frame = r.frame; a.consumer = uint32_t(p[12] - base); a.object = uint32_t(p[-5]); a.use_depth = uint32_t(p[20] & 0xFF);
		memcpy(&a.depth, &p[2], 4);
		safe_copy(a.rect, p[13], sizeof a.rect);
		// Name for the report: characters keep the query object at actor+0x8F0, doors and lamps at +0x88C; the
		// actor's entity is at +0x70 with its name at +0x7C (the old local-build tracer's layout; labels only).
		uint32_t entity = 0;
		for (const uintptr_t offset : {0x8F0u, 0x88Cu})
			if (safe_copy(&entity, a.object - offset + 0x70, 4) && entity && safe_copy(a.name, entity + 0x7C, 28) && a.name[0] > 32 && a.name[0] < 127)
				break;
			else
				memset(a.name, 0, sizeof a.name);
		for (char &c : a.name) if (c && (c < 32 || c > 126 || c == ',')) c = '?';
		const uint8_t *px = img.shadow[s].data();
		for (int y = 0; y < 16; y += 2)
			for (int x = 0; x < 16; x += 2)
				a.answer += px[(y * 16 + x) * 4] & 0x80 ? 4 : 0;
		r.probe_answers.push_back(a);
	}
#endif

	void Image::readback(Device *d, UINT s)
	{
		if (!res || s >= shadow.size())
			return;
		colour_known = 0;   // (its pixels from the card, or the visibility test's answer)
		// The game's visibility test reading its 16 x 16 result: answered from an earlier frame's copy, no wait.
		// Check 9's record is the answer the game goes on to use (here the earlier frame's result).
		if (visibility_readback_begin(d, *this, s)) {
#ifdef XI12_SCENE_DEBUG
			record_probe_answer(renderer_of(d), *this, s);
#endif
			return;
		}
		Renderer &r = renderer_of(d);
		// Opt-in attribution only: no stack walking in ordinary rendering.
		static const bool trace = cfg_int("native.readback_trace", 0) != 0;
		if (trace) {
			static const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(L"FFXiMain.dll"));
			static const auto text = ClientText::loaded(base);
			uintptr_t consumer = 0, object = 0;
			const uintptr_t *frame = occlusion_query_frame();
			const bool contract = frame != nullptr;
			if (frame) { consumer = frame[12]; object = frame[-5]; }
			else {
				// Not the occlusion test: name the reader by the first two return addresses into the game's code on
				// the stack (a value just after a CALL instruction), so every other readback consumer is identified.
				ULONG_PTR low, high; GetCurrentThreadStackLimits(&low, &high);
				const auto *p = reinterpret_cast<const uintptr_t *>(&low);
				const auto *end = reinterpret_cast<const uintptr_t *>((std::min)(uintptr_t(high), reinterpret_cast<uintptr_t>(p) + 8192));
				const auto called = [&](uintptr_t a) {
					const auto *b = reinterpret_cast<const uint8_t *>(a);
					return text.contains(a - 6, 6) && (b[-5] == 0xE8 || (b[-6] == 0xFF && b[-5] == 0x15) || (b[-2] == 0xFF && (b[-1] & 0xF8) == 0xD0) || (b[-3] == 0xFF && (b[-2] & 0x38) == 0x10));
				};
				for (; p < end && !object; ++p)
					if (called(*p)) { if (!consumer) consumer = *p; else if (*p != consumer) object = *p; }
			}
			struct Source { uintptr_t caller = 0; uint64_t calls = 0; };
			static Source sources[32]{};
			for (auto &source : sources) if (!source.calls || source.caller == consumer) {
				source.caller = consumer; ++source.calls;
				if (source.calls == 1 || source.calls % 1024 == 0)
					log("native: readback source frame=%llu image=%p surface=%ux%u fmt=%u sub=%u calls=%llu query_object=%p consumer=%p game_rva=%X caller_rva=%X contract=%u",
						r.frame, this, width, height, unsigned(format), s, source.calls, reinterpret_cast<void *>(object), reinterpret_cast<void *>(consumer),
						text.contains(consumer) ? unsigned(consumer - base) : 0, !contract && text.contains(object) ? unsigned(object - base) : 0, unsigned(contract));
				break;
			}
		}
		const D3D12_RESOURCE_DESC rd = res->GetDesc();
		D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp = {};
		UINT rows = 0;
		UINT64 row_bytes = 0, total = 0;
		r.dev->GetCopyableFootprints(&rd, s, 1, 0, &fp, &rows, &row_bytes, &total);
		if (!rb || rb_size < total)
		{
			r.release_later(rb);
			D3D12_HEAP_PROPERTIES hp = {};
			hp.Type = D3D12_HEAP_TYPE_READBACK;
			D3D12_RESOURCE_DESC bd = {};
			bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
			bd.Width = total;
			bd.Height = 1;
			bd.DepthOrArraySize = 1;
			bd.MipLevels = 1;
			bd.SampleDesc.Count = 1;
			bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
			rb = nullptr;
			if (FAILED(r.dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&rb))))
				return;
			rb_size = total;
		}
		r.ensure_open();   // (a second read in a row finds the picture in COPY_SOURCE already: no transition to open the list)
		r.transition(res, state, D3D12_RESOURCE_STATE_COPY_SOURCE);
		D3D12_TEXTURE_COPY_LOCATION sl = {}, dl = {};
		sl.pResource = res;
		sl.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
		sl.SubresourceIndex = s;
		dl.pResource = rb;
		dl.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
		dl.PlacedFootprint = fp;
		dl.PlacedFootprint.Offset = 0;
		r.list->CopyTextureRegion(&dl, 0, 0, 0, &sl, nullptr);
		// Native D3D8 behaviour: the lock waits for everything the GPU has been given.
		LARGE_INTEGER t0, t1, qf;
		QueryPerformanceCounter(&t0);
		r.wait(r.submit(), true);
		QueryPerformanceCounter(&t1);
		QueryPerformanceFrequency(&qf);
		r.stats_readback_us += 1e6 * static_cast<double>(t1.QuadPart - t0.QuadPart) / static_cast<double>(qf.QuadPart);
		r.stats_readback_bytes += total;
		++r.stats_readback_waits;
		uint8_t *p = nullptr;
		D3D12_RANGE range = { 0, SIZE_T(total) };
		if (SUCCEEDED(rb->Map(0, &range, reinterpret_cast<void **>(&p))))
		{
			const UINT level = s % levels;
			const UINT pitch = row_pitch(format, level_width(level));
			for (UINT y = 0; y < rows; ++y)
				memcpy(shadow[s].data() + SIZE_T(pitch) * y, p + SIZE_T(fp.Footprint.RowPitch) * y, (std::min)(SIZE_T(pitch), SIZE_T(row_bytes)));
			D3D12_RANGE none = { 0, 0 };
			rb->Unmap(0, &none);
			visibility_readback_end(d, *this, s);
#ifdef XI12_SCENE_DEBUG
			record_probe_answer(r, *this, s);
#endif
		}
	}

	D3D12_CPU_DESCRIPTOR_HANDLE Image::rtv_handle(Device *d, UINT s)
	{
		Renderer &r = renderer_of(d);
		if (rtv.size() < SIZE_T(faces) * levels)
			rtv.resize(SIZE_T(faces) * levels, UINT(-1));
		if (rtv[s] == UINT(-1))
		{
			rtv[s] = r.rtv_cpu.alloc();
			D3D12_RENDER_TARGET_VIEW_DESC vd = {};
			vd.Format = res->GetDesc().Format;
			if (faces == 6)
			{
				vd.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2DARRAY;
				vd.Texture2DArray.MipSlice = s % levels;
				vd.Texture2DArray.FirstArraySlice = s / levels;
				vd.Texture2DArray.ArraySize = 1;
			}
			else
			{
				vd.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
				vd.Texture2D.MipSlice = s % levels;
			}
			r.dev->CreateRenderTargetView(res, &vd, r.rtv_cpu.at(rtv[s]));
		}
		return r.rtv_cpu.at(rtv[s]);
	}

	D3D12_CPU_DESCRIPTOR_HANDLE Image::dsv_handle(Device *d)
	{
		Renderer &r = renderer_of(d);
		if (dsv == UINT(-1))
		{
			dsv = r.dsv_cpu.alloc();
			D3D12_DEPTH_STENCIL_VIEW_DESC vd = {};
			vd.Format = dsv_format(format_info(format).srv);
			vd.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
			r.dev->CreateDepthStencilView(res, &vd, r.dsv_cpu.at(dsv));
		}
		return r.dsv_cpu.at(dsv);
	}

	static void lock_pointer(const Image &img, UINT s, const RECT *rc, D3DLOCKED_RECT *out)
	{
		const UINT level = s % img.levels;
		const UINT pitch = row_pitch(img.format, img.level_width(level));
		uint8_t *base = const_cast<uint8_t *>(img.shadow[s].data());
		if (rc)
		{
			const FormatInfo &fi = format_info(img.format);
			if (fi.block)
				base += SIZE_T(rc->top / 4) * pitch + SIZE_T(rc->left / 4) * fi.bytes;
			else
				base += SIZE_T(rc->top) * pitch + SIZE_T(rc->left) * fi.bytes;
		}
		out->pBits = base;
		out->Pitch = static_cast<INT>(pitch);
	}

	static void fill_desc(const Image &img, UINT level, D3DRESOURCETYPE type, D3DSURFACE_DESC8 *d)
	{
		d->Format = img.format;
		d->Type = type;
		d->Usage = img.usage;
		d->Pool = img.pool;
		d->MultiSampleType = D3DMULTISAMPLE_NONE;
		d->Width = img.level_width(level);
		d->Height = img.level_height(level);
		d->Size = row_pitch(img.format, d->Width) * row_count(img.format, d->Height);
	}

	// ---- Surface8 --------------------------------------------------------------------------------------------------
	Surface8::Surface8(Device *d, Image *i, UINT f, UINT l, IUnknown *c) : device(d), img(i), face(f), level(l), container(c), owns(false) {}
	Surface8::Surface8(Device *d, Image *own) : device(d), img(own), face(0), level(0), container(nullptr), owns(true) {}
	Surface8::~Surface8()
	{
		if (owns && img)
		{
			img->destroy(device);
			delete img;
		}
	}

	HRESULT STDMETHODCALLTYPE Surface8::QueryInterface(REFIID riid, void **ppv)
	{
		if (!ppv)
			return E_POINTER;
		if (riid == __uuidof(IUnknown) || riid == __uuidof(IDirect3DSurface8))
		{
			AddRef();
			*ppv = static_cast<IDirect3DSurface8 *>(this);
			return S_OK;
		}
		*ppv = nullptr;
		return E_NOINTERFACE;
	}
	// A texture's level surfaces share the texture's lifetime: references go to the container.
	ULONG STDMETHODCALLTYPE Surface8::AddRef() { return container ? container->AddRef() : static_cast<ULONG>(InterlockedIncrement(&refs)); }
	ULONG STDMETHODCALLTYPE Surface8::Release()
	{
		if (container)
			return container->Release();
		const LONG n = InterlockedDecrement(&refs);
		if (n == 0)
			delete this;
		return static_cast<ULONG>(n);
	}
	HRESULT STDMETHODCALLTYPE Surface8::GetDevice(IDirect3DDevice8 **pp)
	{
		if (!pp)
			return D3DERR_INVALIDCALL;
		*pp = iface_of(device);
		(*pp)->AddRef();
		return D3D_OK;
	}
	HRESULT STDMETHODCALLTYPE Surface8::GetContainer(REFIID riid, void **pp)
	{
		if (!pp)
			return D3DERR_INVALIDCALL;
		if (container)
			return container->QueryInterface(riid, pp);
		return iface_of(device)->QueryInterface(riid, pp);
	}
	HRESULT STDMETHODCALLTYPE Surface8::GetDesc(D3DSURFACE_DESC8 *d)
	{
		if (!d)
			return D3DERR_INVALIDCALL;
		fill_desc(*img, level, D3DRTYPE_SURFACE, d);
		return D3D_OK;
	}
	HRESULT STDMETHODCALLTYPE Surface8::LockRect(D3DLOCKED_RECT *out, const RECT *rc, DWORD flags)
	{
		if (!out)
			return D3DERR_INVALIDCALL;
		flush_ui_image(device, img);
		const UINT s = subresource();
#ifdef XI12_SCENE_DEBUG
		dump_lock(device, img, s, rc, flags);
#endif
		if (img->shadow.empty() || s >= img->shadow.size())
		{
			// A render target keeps no CPU copy. Locked to be read (Ashita's screenshot plugin locks the back buffer), its
			// pixels are read back for the length of the lock; what is written through such a lock is not kept. Depth
			// buffers and other formats are refused, as D3D8 refuses a target not made lockable.
			if (s != 0 || !img->rt || !read_surface_pixels(device, this, lock_pixels_))
				return D3DERR_INVALIDCALL;
			const LONG left = rc ? (std::max)(rc->left, 0L) : 0, top = rc ? (std::max)(rc->top, 0L) : 0;
			if (left >= LONG(width()) || top >= LONG(height())) { lock_pixels_.clear(); return D3DERR_INVALIDCALL; }
			out->Pitch = INT(width() * 4);
			out->pBits = lock_pixels_.data() + size_t(top) * width() * 4 + size_t(left) * 4;
			return D3D_OK;
		}
		if (img->res && (img->rt || img->ds) && !(flags & D3DLOCK_DISCARD))
			img->readback(device, s);    // GPU-written: bring the CPU copy up to date (waits, as D3D8 does)
		lock_pointer(*img, s, rc, out);
		if (!(flags & D3DLOCK_READONLY))
		{
			img->dirty[s] = 1;
			img->any_dirty = img->res != nullptr;
			img->colour_known = 0;
#ifdef XI12_SCENE_DEBUG
            if (img->m4_track_texture) ++img->m4_texture_revision;
#endif
		}
		return D3D_OK;
	}
	HRESULT STDMETHODCALLTYPE Surface8::UnlockRect() { std::vector<uint8_t>().swap(lock_pixels_); return D3D_OK; }

	// ---- Texture8 -------------------------------------------------------------------------------------------------
	Texture8::Texture8(Device *d) : device(d) {}
	Texture8::~Texture8()
	{
		if (device) note_texture_freed(device);   // (A's fork: log a burst, an add-on unloading)
		for (Surface8 *s : surfaces)
			if (s)
			{
				s->container = nullptr;   // so its destructor doesn't call back
				delete s;
			}
		img.destroy(device);
	}
	HRESULT STDMETHODCALLTYPE Texture8::QueryInterface(REFIID riid, void **ppv)
	{
		if (!ppv)
			return E_POINTER;
		if (riid == __uuidof(IUnknown) || riid == __uuidof(IDirect3DResource8) || riid == __uuidof(IDirect3DBaseTexture8) || riid == __uuidof(IDirect3DTexture8))
		{
			AddRef();
			*ppv = static_cast<IDirect3DTexture8 *>(this);
			return S_OK;
		}
		*ppv = nullptr;
		return E_NOINTERFACE;
	}
	ULONG STDMETHODCALLTYPE Texture8::AddRef() { return static_cast<ULONG>(InterlockedIncrement(&refs)); }
	ULONG STDMETHODCALLTYPE Texture8::Release()
	{
		const LONG n = InterlockedDecrement(&refs);
		if (n == 0)
			delete this;
		return static_cast<ULONG>(n);
	}
	HRESULT STDMETHODCALLTYPE Texture8::GetDevice(IDirect3DDevice8 **pp)
	{
		if (!pp)
			return D3DERR_INVALIDCALL;
		*pp = iface_of(device);
		(*pp)->AddRef();
		return D3D_OK;
	}
	HRESULT STDMETHODCALLTYPE Texture8::GetLevelDesc(UINT level, D3DSURFACE_DESC8 *d)
	{
		if (!d || level >= img.levels)
			return D3DERR_INVALIDCALL;
		fill_desc(img, level, D3DRTYPE_SURFACE, d);
		return D3D_OK;
	}
	HRESULT STDMETHODCALLTYPE Texture8::GetSurfaceLevel(UINT level, IDirect3DSurface8 **pp)
	{
		if (!pp || level >= img.levels)
			return D3DERR_INVALIDCALL;
		if (surfaces.size() < img.levels)
			surfaces.resize(img.levels, nullptr);
		if (!surfaces[level])
			surfaces[level] = new Surface8(device, &img, 0, level, static_cast<IDirect3DTexture8 *>(this));
		surfaces[level]->AddRef();
		*pp = surfaces[level];
		return D3D_OK;
	}
	HRESULT STDMETHODCALLTYPE Texture8::LockRect(UINT level, D3DLOCKED_RECT *out, const RECT *rc, DWORD flags)
	{
		if (!out || level >= img.levels || img.shadow.empty())
			return D3DERR_INVALIDCALL;
		flush_ui_image(device, &img);
#ifdef XI12_SCENE_DEBUG
		dump_lock(device, &img, level, rc, flags);
#endif
		lock_pointer(img, level, rc, out);
		if (!(flags & D3DLOCK_READONLY))
		{
			img.dirty[level] = 1;
			img.any_dirty = img.res != nullptr;
			img.colour_known = 0;
#ifdef XI12_SCENE_DEBUG
            if (img.m4_track_texture) ++img.m4_texture_revision;
#endif
		}
		return D3D_OK;
	}
	HRESULT STDMETHODCALLTYPE Texture8::UnlockRect(UINT) { return D3D_OK; }

	// ---- CubeTexture8 ---------------------------------------------------------------------------------------------
	CubeTexture8::CubeTexture8(Device *d) : device(d) {}
	CubeTexture8::~CubeTexture8()
	{
		for (Surface8 *s : surfaces)
			if (s)
			{
				s->container = nullptr;
				delete s;
			}
		img.destroy(device);
	}
	HRESULT STDMETHODCALLTYPE CubeTexture8::QueryInterface(REFIID riid, void **ppv)
	{
		if (!ppv)
			return E_POINTER;
		if (riid == __uuidof(IUnknown) || riid == __uuidof(IDirect3DResource8) || riid == __uuidof(IDirect3DBaseTexture8) || riid == __uuidof(IDirect3DCubeTexture8))
		{
			AddRef();
			*ppv = static_cast<IDirect3DCubeTexture8 *>(this);
			return S_OK;
		}
		*ppv = nullptr;
		return E_NOINTERFACE;
	}
	ULONG STDMETHODCALLTYPE CubeTexture8::AddRef() { return static_cast<ULONG>(InterlockedIncrement(&refs)); }
	ULONG STDMETHODCALLTYPE CubeTexture8::Release()
	{
		const LONG n = InterlockedDecrement(&refs);
		if (n == 0)
			delete this;
		return static_cast<ULONG>(n);
	}
	HRESULT STDMETHODCALLTYPE CubeTexture8::GetDevice(IDirect3DDevice8 **pp)
	{
		if (!pp)
			return D3DERR_INVALIDCALL;
		*pp = iface_of(device);
		(*pp)->AddRef();
		return D3D_OK;
	}
	HRESULT STDMETHODCALLTYPE CubeTexture8::GetLevelDesc(UINT level, D3DSURFACE_DESC8 *d)
	{
		if (!d || level >= img.levels)
			return D3DERR_INVALIDCALL;
		fill_desc(img, level, D3DRTYPE_SURFACE, d);
		return D3D_OK;
	}
	HRESULT STDMETHODCALLTYPE CubeTexture8::GetCubeMapSurface(D3DCUBEMAP_FACES face, UINT level, IDirect3DSurface8 **pp)
	{
		if (!pp || level >= img.levels || static_cast<UINT>(face) >= 6)
			return D3DERR_INVALIDCALL;
		const UINT s = img.sub(face, level);
		if (surfaces.size() < SIZE_T(6) * img.levels)
			surfaces.resize(SIZE_T(6) * img.levels, nullptr);
		if (!surfaces[s])
			surfaces[s] = new Surface8(device, &img, face, level, static_cast<IDirect3DCubeTexture8 *>(this));
		surfaces[s]->AddRef();
		*pp = surfaces[s];
		return D3D_OK;
	}
	HRESULT STDMETHODCALLTYPE CubeTexture8::LockRect(D3DCUBEMAP_FACES face, UINT level, D3DLOCKED_RECT *out, const RECT *rc, DWORD flags)
	{
		if (!out || level >= img.levels || static_cast<UINT>(face) >= 6 || img.shadow.empty())
			return D3DERR_INVALIDCALL;
		flush_ui_image(device, &img);
		const UINT s = img.sub(face, level);
		lock_pointer(img, s, rc, out);
		if (!(flags & D3DLOCK_READONLY))
		{
			img.dirty[s] = 1;
			img.any_dirty = img.res != nullptr;
		}
		return D3D_OK;
	}
	HRESULT STDMETHODCALLTYPE CubeTexture8::UnlockRect(D3DCUBEMAP_FACES, UINT) { return D3D_OK; }

	// ---- buffers ----------------------------------------------------------------------------------------------
	bool BufferStore::create(Device *d, UINT sz, DWORD use, D3DPOOL pl, bool idx)
	{
		size = sz;
		usage = use;
		pool = pl;
		index = idx;
		dynamic = (use & D3DUSAGE_DYNAMIC) && pool == D3DPOOL_DEFAULT;
		if (dynamic)
		{
			slice = renderer_of(d).dyn_alloc(size, slice_class);
			if (slice.cpu)
				++renderer_of(d).live_buffers;
			return slice.cpu != nullptr;
		}
		// Managed, default and system-memory buffers alike: a CPU copy plus device-local memory to draw from (D3D8
		// would pull system memory over the bus).
		try { shadow.assign(size, 0); }
		catch (const std::bad_alloc &) { log("native: no memory for a %u-byte buffer's CPU copy", size); return false; }   // (as Image::create)
		Renderer &r = renderer_of(d);
		range = r.buffer_alloc(size);
		if (!range.res)
			return false;
		++r.live_buffers;
		dirty_lo = 0;
		dirty_hi = size;
		return true;
	}

	void BufferStore::destroy(Device *d)
	{
		Renderer &r = renderer_of(d);
		if ((dynamic && slice.cpu) || range.res)
			--r.live_buffers;
		if (dynamic)
			r.dyn_free(slice, slice_class);
		r.buffer_free(range);
		range = {};
		shadow.clear();
	}

	HRESULT BufferStore::lock(Device *d, UINT offset, UINT sz, BYTE **data, DWORD flags)
	{
		if (!data || offset > size)
			return D3DERR_INVALIDCALL;
		if (sz == 0 || sz > size - offset)   // (not offset + sz: a size near 0xFFFFFFFF would wrap past the test)
			sz = size - offset;
		if (dynamic)
		{
			Renderer &r = renderer_of(d);
			if (flags & D3DLOCK_DISCARD)
			{
				r.dyn_free(slice, slice_class);
				slice = r.dyn_alloc(size, slice_class);
			}
			else if (!(flags & (D3DLOCK_NOOVERWRITE | D3DLOCK_READONLY)))
			{
				// A plain lock may touch data the GPU still reads: rename, keeping the old contents.
				UploadAlloc old = slice;
				UINT old_class = slice_class;
				slice = r.dyn_alloc(size, slice_class);
				if (slice.cpu && old.cpu)
					memcpy(slice.cpu, old.cpu, size);
				r.dyn_free(old, old_class);
			}
			if (!slice.cpu)
				return D3DERR_OUTOFVIDEOMEMORY;
			*data = slice.cpu + offset;
			return D3D_OK;
		}
		*data = shadow.data() + offset;
		if (!(flags & D3DLOCK_READONLY))
		{
			++content_version;
			dirty_lo = (std::min)(dirty_lo, offset);
			dirty_hi = (std::max)(dirty_hi, offset + sz);
		}
		return D3D_OK;
	}

	D3D12_GPU_VIRTUAL_ADDRESS BufferStore::gpu_address(Device *d)
	{
		if (dynamic)
			return slice.gpu;
		if (!range.res)
			return 0;
		Renderer &r = renderer_of(d);
		r.ensure_open();
		if (dirty_lo < dirty_hi)
		{
			// Changed contents are copied before this submission's draws. When a draw earlier in the submission already
			// read this buffer, that draw keeps the old contents and the new ones go to a new range (as D3D8 renames).
			if (used_epoch == r.epoch)
			{
				const GpuRange fresh = r.buffer_alloc(size);
				if (fresh.res)
				{
					r.buffer_free(range);
					range = fresh;
					dirty_lo = 0;
					dirty_hi = size;
					++r.stats_buffer_renames;
				}
			}
			r.buffer_write(range, dirty_lo, shadow.data() + dirty_lo, dirty_hi - dirty_lo);
			dirty_lo = UINT(-1);
			dirty_hi = 0;
		}
		used_epoch = r.epoch;
		return range.gpu;
	}

	// ---- VertexBuffer8 / IndexBuffer8 -----------------------------------------------------------------------------
	VertexBuffer8::VertexBuffer8(Device *d, DWORD f) : device(d), fvf(f) {}
	VertexBuffer8::~VertexBuffer8() { buf.destroy(device); }
	HRESULT STDMETHODCALLTYPE VertexBuffer8::QueryInterface(REFIID riid, void **ppv)
	{
		if (!ppv)
			return E_POINTER;
		if (riid == __uuidof(IUnknown) || riid == __uuidof(IDirect3DResource8) || riid == __uuidof(IDirect3DVertexBuffer8))
		{
			AddRef();
			*ppv = static_cast<IDirect3DVertexBuffer8 *>(this);
			return S_OK;
		}
		*ppv = nullptr;
		return E_NOINTERFACE;
	}
	ULONG STDMETHODCALLTYPE VertexBuffer8::AddRef() { return static_cast<ULONG>(InterlockedIncrement(&refs)); }
	ULONG STDMETHODCALLTYPE VertexBuffer8::Release()
	{
		const LONG n = InterlockedDecrement(&refs);
		if (n == 0)
			delete this;
		return static_cast<ULONG>(n);
	}
	HRESULT STDMETHODCALLTYPE VertexBuffer8::GetDevice(IDirect3DDevice8 **pp)
	{
		if (!pp)
			return D3DERR_INVALIDCALL;
		*pp = iface_of(device);
		(*pp)->AddRef();
		return D3D_OK;
	}
	HRESULT STDMETHODCALLTYPE VertexBuffer8::Lock(UINT off, UINT sz, BYTE **data, DWORD flags) { return buf.lock(device, off, sz, data, flags); }
	HRESULT STDMETHODCALLTYPE VertexBuffer8::GetDesc(D3DVERTEXBUFFER_DESC *d)
	{
		if (!d)
			return D3DERR_INVALIDCALL;
		d->Format = D3DFMT_VERTEXDATA;
		d->Type = D3DRTYPE_VERTEXBUFFER;
		d->Usage = buf.usage;
		d->Pool = buf.pool;
		d->Size = buf.size;
		d->FVF = fvf;
		return D3D_OK;
	}

	IndexBuffer8::IndexBuffer8(Device *d, D3DFORMAT f) : device(d), format(f) {}
	IndexBuffer8::~IndexBuffer8() { buf.destroy(device); }
	HRESULT STDMETHODCALLTYPE IndexBuffer8::QueryInterface(REFIID riid, void **ppv)
	{
		if (!ppv)
			return E_POINTER;
		if (riid == __uuidof(IUnknown) || riid == __uuidof(IDirect3DResource8) || riid == __uuidof(IDirect3DIndexBuffer8))
		{
			AddRef();
			*ppv = static_cast<IDirect3DIndexBuffer8 *>(this);
			return S_OK;
		}
		*ppv = nullptr;
		return E_NOINTERFACE;
	}
	ULONG STDMETHODCALLTYPE IndexBuffer8::AddRef() { return static_cast<ULONG>(InterlockedIncrement(&refs)); }
	ULONG STDMETHODCALLTYPE IndexBuffer8::Release()
	{
		const LONG n = InterlockedDecrement(&refs);
		if (n == 0)
			delete this;
		return static_cast<ULONG>(n);
	}
	HRESULT STDMETHODCALLTYPE IndexBuffer8::GetDevice(IDirect3DDevice8 **pp)
	{
		if (!pp)
			return D3DERR_INVALIDCALL;
		*pp = iface_of(device);
		(*pp)->AddRef();
		return D3D_OK;
	}
	HRESULT STDMETHODCALLTYPE IndexBuffer8::Lock(UINT off, UINT sz, BYTE **data, DWORD flags) { return buf.lock(device, off, sz, data, flags); }
	HRESULT STDMETHODCALLTYPE IndexBuffer8::GetDesc(D3DINDEXBUFFER_DESC *d)
	{
		if (!d)
			return D3DERR_INVALIDCALL;
		d->Format = format;
		d->Type = D3DRTYPE_INDEXBUFFER;
		d->Usage = buf.usage;
		d->Pool = buf.pool;
		d->Size = buf.size;
		return D3D_OK;
	}
}
