// XIris native back end: the D3D12 side (device, queue, command lists, upload ring, descriptor rings, swapchain).

#include "native.hpp"
#include "driver_keys.hpp"
#include "left_models.hpp"
#include "vr_producer.hpp"
#include "xi.hpp"
#include <algorithm>
#include <unordered_map>
#include <vector>
#include <dxcapi.h>

#pragma comment(lib, "d3d12.lib")
#pragma comment(lib, "dxgi.lib")

namespace xi12::native
{
	std::mutex g_alloc_mutex;
	HitchTimes g_hitch;
	static long long hitch_now() { LARGE_INTEGER n; QueryPerformanceCounter(&n); return n.QuadPart; }
	static double hitch_ms(long long ticks)
	{
		static const double per_tick = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return 1e3 / double(f.QuadPart); }();
		return double(ticks) * per_tick;
	}
	HitchScope::HitchScope(double &s) : slot(s) { if (g_hitch.on) started = hitch_now(); }
	HitchScope::~HitchScope() { if (g_hitch.on && started) slot += hitch_ms(hitch_now() - started); }
	// Called once per Present, after the present itself (`frame`: the one presented). The line is for real hitches only:
	// in VR every frame takes 8 ms or more, and a line (flushed) a frame would disturb the run it measures. Without the
	// recorder only a frame of a quarter second or more, and at most one line a second, so a slow stretch cannot flood
	// the log (the next line counts the ones left out).
	void hitch_frame_end(unsigned long long frame, FrameTimes *times)
	{
		if (!g_hitch.on) return;
		const auto now = hitch_now();
		const double total = g_hitch.last ? hitch_ms(now - g_hitch.last) : 0;
		long long logged = g_hitch.logged; unsigned unlogged = g_hitch.unlogged;
		if (total >= (times ? 8 : 250) && total >= 1.75 * g_hitch.typical) {
			if (!times && logged && hitch_ms(now - logged) < 1000)
				++unlogged;
			else {
				log("native: long frame %llu: %.1f ms (typical %.1f); ours: snapshot %.1f (registry %.1f), scenery %.1f, present %.1f, texture uploads %.1f (%u), texture creates %.1f (%u), buffer creates %.1f (%u), lamps %.1f (%u memory queries), waits for the GPU %.1f, the frame cap %.1f; %u more long frames since the last line",
					frame, total, g_hitch.typical, g_hitch.snapshot, g_hitch.registry, g_hitch.scenery, g_hitch.present, g_hitch.texture_upload, g_hitch.uploads,
					g_hitch.texture_create, g_hitch.textures, g_hitch.buffer_create, g_hitch.buffers, g_hitch.lamps, g_hitch.queries, g_hitch.wait, g_hitch.throttle, unlogged);
				logged = now; unlogged = 0;
			}
		}
		const auto &h = g_hitch;
		if (times)
			times->ours(frame, {float(h.snapshot), float(h.registry), float(h.scenery), float(h.present),
				float(h.texture_upload + h.texture_create + h.buffer_create), float(h.wait), float(h.throttle), true});
		HitchTimes next;
		next.on = true; next.last = now; next.logged = logged; next.unlogged = unlogged;
		// (fed at most twice itself: one long frame, a zone change say, would hide the hitches after it)
		next.typical = h.typical ? h.typical + ((total < 2 * h.typical ? total : 2 * h.typical) - h.typical) / 64 : total;
		g_hitch = next;
	}

	template <class T> static void safe_release(T *&p) { if (p) { p->Release(); p = nullptr; } }

	UINT DescriptorHeapCpu::alloc()
	{
		std::lock_guard<std::mutex> lock(g_alloc_mutex);
		if (!free_list.empty())
		{
			const UINT i = free_list.back();
			free_list.pop_back();
			return i;
		}
		if (next < capacity)
			return next++;
		if (!full_said)
		{
			full_said = true;
			log("native: a table of %u views is full: new ones are left out", capacity);
		}
		return UINT(-1);
	}

	void DescriptorHeapCpu::release(UINT i)
	{
		if (i == UINT(-1))
			return;
		std::lock_guard<std::mutex> lock(g_alloc_mutex);
		free_list.push_back(i);
	}

	static bool make_cpu_heap(ID3D12Device *dev, DescriptorHeapCpu &h, D3D12_DESCRIPTOR_HEAP_TYPE type, UINT n)
	{
		D3D12_DESCRIPTOR_HEAP_DESC d = {};
		d.Type = type;
		d.NumDescriptors = n + 1;   // one spare, for DescriptorHeapCpu::at
		if (FAILED(dev->CreateDescriptorHeap(&d, IID_PPV_ARGS(&h.heap))))
			return false;
		h.inc = dev->GetDescriptorHandleIncrementSize(type);
		h.capacity = n;
		return true;
	}

	// An upload buffer of `bytes`, mapped for as long as it lives. One that cannot be mapped (the 32-bit game out of
	// address space) is let go: kept with a null address, its pieces would be handed out as addresses near zero.
	static ID3D12Resource *mapped_upload(ID3D12Device *dev, UINT64 bytes, uint8_t *&cpu)
	{
		D3D12_HEAP_PROPERTIES hp = {};
		hp.Type = D3D12_HEAP_TYPE_UPLOAD;
		D3D12_RESOURCE_DESC rd = {};
		rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
		rd.Width = bytes;
		rd.Height = 1;
		rd.DepthOrArraySize = 1;
		rd.MipLevels = 1;
		rd.SampleDesc.Count = 1;
		rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
		ID3D12Resource *r = nullptr;
		cpu = nullptr;
		if (FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&r))))
			return nullptr;
		if (FAILED(r->Map(0, nullptr, reinterpret_cast<void **>(&cpu))) || !cpu)
		{
			r->Release();
			cpu = nullptr;
			return nullptr;
		}
		return r;
	}

	bool Renderer::init(HWND w, UINT wd, UINT ht, bool vsync)
	{
		hwnd = w;
		width = wd;
		height = ht;
		sync_interval = vsync ? 1 : 0;
		g_hitch.on = true;   // the long-frame line, always (native.hpp)
		if (cfg_int("native.frame_times", 0)) {
			frame_times = std::make_unique<FrameTimes>(dll_dir());
			look_link.times(true);   // the helper's per-pass timestamps too (look-times.csv)
		}
		// AMD's frame generation version, e.g. "3.1" (default "auto": AMD's loader picks; on a Radeon RX 9000 its newest).
		if (const std::string fg = cfg("native.fsr_framegen", "auto"); fg != "auto" && !fg.empty() && fg.size() < 16)
		{
			look_link.fsr_framegen(std::wstring(fg.begin(), fg.end()));
			log("native: AMD's frame generation asked for version %s (native.fsr_framegen)", fg.c_str());
		}
		// Readback waits poll the fence this long before sleeping on the event: FFXI's probe readbacks are short GPU
		// round trips, and the event's wake-up latency cost ~12% FPS in a crowd.
		spin_us = cfg_int("native.readback_spin_us", 2000);
		if (cfg_int("d3d12_debug"))
		{
			ID3D12Debug *dbg = nullptr;
			if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&dbg))))
			{
				dbg->EnableDebugLayer();
				dbg->Release();
				log("native: D3D12 debug layer on");
			}
		}
		// The black box for a hung graphics card (D3D12's DRED): each list's progress and the memory a fault hit, written to
		// the log when the device is lost (dred_report). Costs a little each command, so only when asked.
		if (cfg_int("dred"))
		{
			ID3D12DeviceRemovedExtendedDataSettings *dred = nullptr;
			if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&dred))))
			{
				dred->SetAutoBreadcrumbsEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
				dred->SetPageFaultEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
				dred->Release();
				log("native: DRED on (each list's progress and a fault's memory, for a lost device)");
			}
		}
		IDXGIFactory5 *factory = nullptr;
		if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))))
			return false;
		IDXGIAdapter1 *chosen = nullptr;
		SIZE_T best = 0;
		// Restrict this switch to isolated diagnostic builds; normal selection is unchanged.
#ifdef XI12_SCENE_DEBUG
		const UINT probe_vendor = UINT(cfg_int("native.m4_probe_adapter_vendor", 0));
#else
		const UINT probe_vendor = 0;
#endif
		for (UINT i = 0;; ++i)
		{
			IDXGIAdapter1 *a = nullptr;
			if (factory->EnumAdapters1(i, &a) == DXGI_ERROR_NOT_FOUND)
				break;
			DXGI_ADAPTER_DESC1 d = {};
			a->GetDesc1(&d);
			if (!(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) && (!probe_vendor || d.VendorId == probe_vendor) && (d.DedicatedVideoMemory > best || (probe_vendor && !chosen)))
			{
				safe_release(chosen);
				chosen = a;
				best = d.DedicatedVideoMemory;
			}
			else
				a->Release();
		}
		if (probe_vendor && !chosen) { log("native: m4 probe adapter vendor %04x unavailable", probe_vendor); factory->Release(); return false; }
		HRESULT hr = D3D12CreateDevice(chosen, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&dev));
		if (chosen)
		{
			DXGI_ADAPTER_DESC1 d = {};
			chosen->GetDesc1(&d);
			log("native: D3D12 device on %ls -> 0x%08X", d.Description, hr);
			chosen->QueryInterface(IID_PPV_ARGS(&adapter));
		}
		safe_release(chosen);
		if (dev && cfg_int("d3d12_debug") && SUCCEEDED(dev->QueryInterface(IID_PPV_ARGS(&info_))))
		{
			info_->SetMessageCountLimit(4096);
			// FFXI clears to changing fog colors; no creation-time optimized color can match them all.
			// Exclude only that expected performance warning, retaining all correctness and other messages.
			D3D12_MESSAGE_ID dynamic_clear = D3D12_MESSAGE_ID_CLEARRENDERTARGETVIEW_MISMATCHINGCLEARVALUE;
			D3D12_INFO_QUEUE_FILTER filter{};
			filter.DenyList.NumIDs = 1; filter.DenyList.pIDList = &dynamic_clear;
			info_->AddStorageFilterEntries(&filter);
			log("native: D3D12 debug excludes color-clear performance warning 820 (changing native fog clear); other messages retained");

			info_->SetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_CORRUPTION, FALSE);
			info_->SetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_ERROR, FALSE);
			info_->SetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_WARNING, FALSE);
		}
		if (FAILED(hr))
		{
			factory->Release();
			return false;
		}
		D3D12_COMMAND_QUEUE_DESC qd = {};
		qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
		bool made = SUCCEEDED(dev->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue))) && SUCCEEDED(dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_)));
		if (made && frame_times) frame_times->gpu_init(dev, queue);
		event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
		const auto closed_list = [&](ID3D12CommandAllocator *(&allocators)[kAllocators], ID3D12GraphicsCommandList *&l) {
			for (auto &a : allocators)
				made = made && SUCCEEDED(dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&a)));
			made = made && SUCCEEDED(dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocators[0], nullptr, IID_PPV_ARGS(&l))) && SUCCEEDED(l->Close());
		};
		closed_list(alloc_, list);
		closed_list(eye_alloc_, eye_list_);
		closed_list(pre_alloc_, pre_list_);
		if (!made)
		{
			log("native: the device's queue and command lists could not be made");
			factory->Release();
			return false;
		}

		// swapchain
		BOOL allow_tearing = FALSE;
		factory->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &allow_tearing, sizeof(allow_tearing));
		tearing = allow_tearing != FALSE;
		DXGI_SWAP_CHAIN_DESC1 sd = {};
		sd.Width = width;
		sd.Height = height;
		sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
		sd.SampleDesc.Count = 1;
		sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
		sd.BufferCount = 3;
		sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
		sd.Flags = tearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;
		IDXGISwapChain1 *s1 = nullptr;
		hr = factory->CreateSwapChainForHwnd(queue, hwnd, &sd, nullptr, nullptr, &s1);
		if (SUCCEEDED(hr))
		{
			factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES);
			s1->QueryInterface(IID_PPV_ARGS(&swap));
			s1->Release();
		}
		factory->Release();
		log("native: swapchain %ux%u on hwnd %p -> 0x%08X (tearing %d, vsync %d)", width, height, hwnd, hr, tearing, vsync);
		driver_keys::direct();   // the drivers are loaded by now
		if (!swap)
			return false;

		// upload ring
		ring_size_ = UINT64(cfg_int("native.upload_mb", 96)) << 20;
		ring_ = mapped_upload(dev, ring_size_, ring_cpu_);
		if (!ring_)
		{
			log("native: no memory for the %llu MB upload ring", static_cast<unsigned long long>(ring_size_ >> 20));
			return false;
		}

		// descriptor heaps
		D3D12_DESCRIPTOR_HEAP_DESC gd = {};
		gd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
		gd.NumDescriptors = srv_cap_ = 262144;
		gd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
		D3D12_DESCRIPTOR_HEAP_DESC sampler_heap = gd;
		sampler_heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER;
		sampler_heap.NumDescriptors = 2048;
		if (!make_cpu_heap(dev, srv_cpu, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 65536) || !make_cpu_heap(dev, rtv_cpu, D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 4096) ||
			!make_cpu_heap(dev, dsv_cpu, D3D12_DESCRIPTOR_HEAP_TYPE_DSV, 1024) ||
			FAILED(dev->CreateDescriptorHeap(&gd, IID_PPV_ARGS(&srv_gpu))) || FAILED(dev->CreateDescriptorHeap(&sampler_heap, IID_PPV_ARGS(&sampler_gpu))))
		{
			log("native: the device's view tables could not be made");
			return false;
		}
		srv_inc_ = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
		smp_inc_ = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);

		// null SRVs for unbound stages
		D3D12_SHADER_RESOURCE_VIEW_DESC nd = {};
		nd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
		nd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
		nd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
		nd.Texture2D.MipLevels = 1;
		null_srv_2d = srv_cpu.at(srv_cpu.alloc());
		dev->CreateShaderResourceView(nullptr, &nd, null_srv_2d);
		nd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURECUBE;
		nd.TextureCube.MipLevels = 1;
		null_srv_cube = srv_cpu.at(srv_cpu.alloc());
		dev->CreateShaderResourceView(nullptr, &nd, null_srv_cube);

		// root signature: b0 VS constants, b1 PS constants, b2 PS common, b3 VS common, t0-t7, s0-s3
		D3D12_DESCRIPTOR_RANGE ranges[2] = {};
		ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
		ranges[0].NumDescriptors = 8;
		ranges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER;
		ranges[1].NumDescriptors = 4;
		D3D12_ROOT_PARAMETER p[12] = {};
		for (int i = 0; i < 4; ++i)
		{
			p[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
			p[i].Descriptor.ShaderRegister = i;
			// b0 (the fixed-function constants) also to the pixel shader: a character's per-pixel light (FFVS_SUN_PIXEL)
			p[i].ShaderVisibility = i == 0 ? D3D12_SHADER_VISIBILITY_ALL : (i == 1 || i == 2) ? D3D12_SHADER_VISIBILITY_PIXEL : D3D12_SHADER_VISIBILITY_VERTEX;
		}
		p[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
		p[4].DescriptorTable.NumDescriptorRanges = 1;
		p[4].DescriptorTable.pDescriptorRanges = &ranges[0];
		p[4].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
		p[5].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
		p[5].DescriptorTable.NumDescriptorRanges = 1;
		p[5].DescriptorTable.pDescriptorRanges = &ranges[1];
		p[5].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
		D3D12_ROOT_SIGNATURE_DESC rsd = {};
		rsd.NumParameters = 6;
        if (cfg_int("native.vr_stereo",0) && (cfg_int("native.vr_glow_consumer",1) || cfg_int("native.vr_flare_visibility",1))) {
            glow_root = rsd.NumParameters++;
            p[glow_root] = {};
            p[glow_root].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
            p[glow_root].Descriptor.ShaderRegister = 10;
            p[glow_root].ShaderVisibility = cfg_int("native.vr_flare_visibility",1) ? D3D12_SHADER_VISIBILITY_ALL : D3D12_SHADER_VISIBILITY_PIXEL;
        }
		// Bounce light: the light meters for the vertex shader of the game's
		// own lit draws (characters, its see-through scenery layers): constants, the two pictures, a linear clamped sampler.
		D3D12_DESCRIPTOR_RANGE bounce_pictures{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 2, 11, 0, 0};
		bounce_root = rsd.NumParameters;
		rsd.NumParameters += 2;
		p[bounce_root] = {};
		p[bounce_root].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
		p[bounce_root].Descriptor.ShaderRegister = 4;
		p[bounce_root].ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;
		p[bounce_root + 1] = {};
		p[bounce_root + 1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
		p[bounce_root + 1].DescriptorTable = {1, &bounce_pictures};
		p[bounce_root + 1].ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;
		D3D12_STATIC_SAMPLER_DESC meters{};
		meters.Filter = D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT;
		meters.AddressU = meters.AddressV = meters.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
		meters.MaxAnisotropy = 1;
		meters.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
		meters.MaxLOD = D3D12_FLOAT32_MAX;
		meters.ShaderRegister = 5;
		meters.ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;
		rsd.pParameters = p;
		rsd.NumStaticSamplers = 1;
		rsd.pStaticSamplers = &meters;
		rsd.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
		ID3DBlob *blob = nullptr, *err = nullptr;
		hr = D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &err);
		if (SUCCEEDED(hr))
			hr = dev->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root));
		else
			log("native: root signature: %s", err ? static_cast<const char *>(err->GetBufferPointer()) : "?");
		safe_release(blob);
		safe_release(err);
		return root != nullptr;
	}

	uint64_t Renderer::gpu_bytes()
	{
		DXGI_QUERY_VIDEO_MEMORY_INFO mi = {};
		if (adapter && SUCCEEDED(adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &mi)))
			return mi.CurrentUsage;
		return 0;
	}

	void Renderer::drain_debug_messages()
	{
		if (!info_)
			return;
		const UINT64 n = info_->GetNumStoredMessages();
		for (UINT64 i = 0; i < n; ++i)
		{
			SIZE_T len = 0;
			if (FAILED(info_->GetMessage(i, nullptr, &len)) || !len)
				continue;
			std::vector<uint8_t> buf(len);
			auto *m = reinterpret_cast<D3D12_MESSAGE *>(buf.data());
			if (FAILED(info_->GetMessage(i, m, &len)))
				continue;
			// Each distinct message is logged a few times, then only counted (same message every draw floods the log).
			static std::unordered_map<int, int> seen;
			const int count = ++seen[m->ID];
			if (count <= 3)
				log("native: d3d12 debug [sev %d, id %d, frame %llu]: %.*s", m->Severity, m->ID, static_cast<unsigned long long>(frame),
					static_cast<int>(m->DescriptionByteLength), m->pDescription);
			else if (count == 4)
				log("native: d3d12 debug id %d repeats; not logging it again", m->ID);
		}
		info_->ClearStoredMessages();
	}

	void Renderer::check_removed(HRESULT hr, const char *where)
	{
		if (hr != DXGI_ERROR_DEVICE_REMOVED && hr != DXGI_ERROR_DEVICE_RESET && hr != DXGI_ERROR_DEVICE_HUNG)
			return;
		if (lost_)
			return;
		lost_ = true;
		log("native: device lost at %s (0x%08X), reason 0x%08X, frame %llu", where, hr, dev ? dev->GetDeviceRemovedReason() : 0,
			static_cast<unsigned long long>(frame));
		log("native: the graphics card stopped this game's drawing, and XIris sends it nothing more. The game keeps running: "
			"close it with /shutdown and start it again");
		for (const auto &line : left_models().loss_report(left_models_clock()))   // (issue 46)
			log("%s", line.c_str());
		drain_debug_messages();
		dred_report();
	}

	// With `dred = 1` (device creation): the lists the graphics card had not finished, the steps around where each stopped
	// (D3D12_AUTO_BREADCRUMB_OP numbers), and the memory a page fault hit, live or lately freed.
	void Renderer::dred_report()
	{
		ID3D12DeviceRemovedExtendedData *d = nullptr;
		if (!dev || FAILED(dev->QueryInterface(IID_PPV_ARGS(&d))))
			return;
		D3D12_DRED_AUTO_BREADCRUMBS_OUTPUT crumbs{};
		if (SUCCEEDED(d->GetAutoBreadcrumbsOutput(&crumbs)))
		{
			unsigned lists = 0;
			for (auto *n = crumbs.pHeadAutoBreadcrumbNode; n && lists < 16; n = n->pNext)
			{
				const UINT done = n->pLastBreadcrumbValue ? *n->pLastBreadcrumbValue : 0;
				if (done >= n->BreadcrumbCount)
					continue;
				++lists;
				log("native: DRED: list %p '%ls' on queue '%ls': %u of %u steps done", static_cast<void *>(n->pCommandList),
					n->pCommandListDebugNameW ? n->pCommandListDebugNameW : L"", n->pCommandQueueDebugNameW ? n->pCommandQueueDebugNameW : L"",
					done, n->BreadcrumbCount);
				char steps[512];
				int at = 0;
				for (UINT i = done > 8 ? done - 8 : 0; i < n->BreadcrumbCount && i < done + 8 && at < 480; ++i)
					at += snprintf(steps + at, sizeof steps - at, i == done ? " [%d]" : " %d", int(n->pCommandHistory[i]));
				log("native: DRED:   steps %u on:%s", done > 8 ? done - 8 : 0, steps);
			}
			log("native: DRED: %u lists unfinished", lists);
		}
		D3D12_DRED_PAGE_FAULT_OUTPUT fault{};
		if (SUCCEEDED(d->GetPageFaultAllocationOutput(&fault)))
		{
			log("native: DRED: page fault at 0x%llx", static_cast<unsigned long long>(fault.PageFaultVA));
			unsigned shown = 0;
			for (auto *a = fault.pHeadExistingAllocationNode; a && shown < 16; a = a->pNext, ++shown)
				log("native: DRED:   live there: '%ls' (type %d)", a->ObjectNameW ? a->ObjectNameW : L"", int(a->AllocationType));
			for (auto *a = fault.pHeadRecentFreedAllocationNode; a && shown < 32; a = a->pNext, ++shown)
				log("native: DRED:   freed there lately: '%ls' (type %d)", a->ObjectNameW ? a->ObjectNameW : L"", int(a->AllocationType));
		}
		d->Release();
	}

	uint64_t Renderer::completed() { return fence_->GetCompletedValue(); }

	void Renderer::wait(uint64_t value, bool spin, double &into)
	{
		if (!value || fence_->GetCompletedValue() >= value)
			return;
		HitchScope hitch(into);   // (the recorder on: the time this wait took)
		if (spin && spin_us > 0)
		{
			// Short GPU round trips (readbacks): polling avoids the event's wake-up latency.
			static LARGE_INTEGER qf = {};
			if (!qf.QuadPart)
				QueryPerformanceFrequency(&qf);
			LARGE_INTEGER t0, now;
			QueryPerformanceCounter(&t0);
			const LONGLONG limit = qf.QuadPart * spin_us / 1000000;
			do
			{
				YieldProcessor();
				if (fence_->GetCompletedValue() >= value)
					return;
				QueryPerformanceCounter(&now);
			} while (now.QuadPart - t0.QuadPart < limit);
		}
		LookLink::wait(&look_link, fence_, event_, value);
	}

	bool Renderer::hand_off(look::Slot &slot)
	{
		if (frame_times) frame_times->gpu_mark(last_list(), FrameTimes::InputsReady);
		submit();   // the inputs' copies
		++handoffs_;
		return look_link.hand_off(queue, slot, fence_value + 1);
	}

	void Renderer::wait_idle()
	{
		// A start that failed before the queue and fence were made has no GPU work to wait for.
		if (!queue || !fence_)
			return;
		if (open_)
			submit();
		// Present queues work after submit's fence. Include that work before releasing or resizing its buffers.
		queue->Signal(fence_, ++fence_value);
		wait(fence_value);
		retire();
	}

	void Renderer::ensure_open()
	{
		if (open_)
			return;
		alloc_index_ = (alloc_index_ + 1) % (headset_ahead ? kAllocators : kFlatAllocators);
		wait(alloc_fence_[alloc_index_]);
		alloc_[alloc_index_]->Reset();
		list->Reset(alloc_[alloc_index_], nullptr);
		ID3D12DescriptorHeap *heaps[] = { srv_gpu, sampler_gpu };
		list->SetDescriptorHeaps(2, heaps);
		list->SetGraphicsRootSignature(root);
		open_ = true;
		++epoch;
		// The frame's first list: FrameBegin on the pre list, which runs first in a submission (the game's buffer copies)
		if (frame_times && frame_times->gpu_unbegun()) frame_times->gpu_mark(pre(), FrameTimes::FrameBegin);
	}

	ID3D12GraphicsCommandList *Renderer::eye()
	{
		ensure_open();
		if (!eye_open_)
		{
			// Same ring slot as `list`: both are submitted together, so the slot's fence covers both allocators.
			eye_alloc_[alloc_index_]->Reset();
			eye_list_->Reset(eye_alloc_[alloc_index_], nullptr);
			ID3D12DescriptorHeap *heaps[] = { srv_gpu, sampler_gpu };
			eye_list_->SetDescriptorHeaps(2, heaps);
			eye_list_->SetGraphicsRootSignature(root);
			eye_open_ = true;
		}
		return eye_list_;
	}

	void Renderer::eye_reference(ID3D12Resource *r)
	{
		if (r && std::find(eye_refs_.begin(), eye_refs_.end(), r) == eye_refs_.end())
			eye_refs_.push_back(r);
	}

	UploadAlloc Renderer::dyn_alloc(UINT size, UINT &size_class)
	{
		std::lock_guard<std::mutex> lock(lists_mutex_);
		UINT cls = 256;
		while (cls < size)
			cls <<= 1;
		size_class = cls;
		auto &fl = dyn_free_[cls];
		const uint64_t done = completed();
		if (!fl.empty() && fl.front().first <= done)
		{
			UploadAlloc a = fl.front().second;
			fl.pop_front();
			return a;
		}
		constexpr UINT64 kPage = 4u << 20;
		UploadAlloc a;
		if (cls > kPage)
		{
			// Dedicated slice for very large buffers (its own buffer: the open page below stays the open page).
			if ((a.res = mapped_upload(dev, cls, a.cpu)) != nullptr)
				a.gpu = a.res->GetGPUVirtualAddress();
			return a;
		}
		if (dyn_pages_.empty() || dyn_pages_.back().used + cls > kPage)
		{
			uint8_t *cpu = nullptr;
			ID3D12Resource *r = mapped_upload(dev, kPage, cpu);
			if (!r)
				return a;
			dyn_pages_.push_back({ r, cpu, 0 });
		}
		DynPage &p = dyn_pages_.back();
		a.res = p.res;
		a.offset = p.used;
		a.cpu = p.cpu + p.used;
		a.gpu = p.res->GetGPUVirtualAddress() + p.used;
		p.used += cls;
		return a;
	}

	void Renderer::dyn_free(const UploadAlloc &a, UINT size_class)
	{
		std::lock_guard<std::mutex> lock(lists_mutex_);
		if (a.res)
			dyn_free_[size_class].emplace_back(pending_value(), a);
	}

	uint64_t Renderer::submit()
	{
		if (!open_)
			return fence_value;
		list->Close();
		ID3D12CommandList *lists[3];
		UINT count = 0;
		if (pre_open_)
		{
			// Back to the common state: the draws after the copies read these blocks by implicit promotion, and
			// buffers decay to common between submissions anyway, so every submission starts from the same state.
			D3D12_RESOURCE_BARRIER back[64];
			UINT n = 0;
			for (ID3D12Resource *res : pre_blocks_)
			{
				D3D12_RESOURCE_BARRIER &b = back[n++] = {};
				b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
				b.Transition.pResource = res;
				b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
				b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
				b.Transition.StateAfter = D3D12_RESOURCE_STATE_COMMON;
				if (n == std::size(back))
				{
					pre_list_->ResourceBarrier(n, back);
					n = 0;
				}
			}
			if (n)
				pre_list_->ResourceBarrier(n, back);
			pre_blocks_.clear();
			pre_list_->Close();
			lists[count++] = pre_list_;
			pre_open_ = false;
		}
		lists[count++] = list;
		if (eye_open_)
		{
			eye_list_->Close();
			lists[count++] = eye_list_;
		}
		// A lost device (its fence reads UINT64_MAX) gets no more work: the driver keeps every list sent to it, hundreds of
		// MB a minute until the game's address space runs out (issue 87).
		if (!lost_ && fence_->GetCompletedValue() == UINT64_MAX)
			check_removed(DXGI_ERROR_DEVICE_REMOVED, "submit");
		if (!lost_)
			queue->ExecuteCommandLists(count, lists);
		eye_open_ = false;
		eye_commands = 0;
		eye_refs_.clear();
		queue->Signal(fence_, ++fence_value);
		for (ID3D12Fence *f : signal_after_)
		{
			queue->Signal(f, 1);
			f->Release();
		}
		signal_after_.clear();
		alloc_fence_[alloc_index_] = fence_value;
		ring_marks_.emplace_back(fence_value, ring_head_);
		srv_marks_.emplace_back(fence_value, srv_head_);
		open_ = false;
		++stats_submits;
		retire();
		return fence_value;
	}

	void Renderer::retire()
	{
		const uint64_t done = fence_->GetCompletedValue();
		while (!ring_marks_.empty() && ring_marks_.front().first <= done)
		{
			ring_tail_ = ring_marks_.front().second;
			ring_marks_.pop_front();
		}
		while (!srv_marks_.empty() && srv_marks_.front().first <= done)
		{
			srv_tail_ = srv_marks_.front().second;
			srv_marks_.pop_front();
		}
		std::lock_guard<std::mutex> lock(lists_mutex_);
		while (!releases_.empty() && releases_.front().first <= done)
		{
			releases_.front().second->Release();
			releases_.pop_front();
		}
		std::lock_guard<std::mutex> arena_lock(arena_mutex_);
		while (!arena_frees_.empty() && arena_frees_.front().first <= done)
		{
			arena_release(arena_frees_.front().second);
			arena_frees_.pop_front();
		}
	}

	// ---- buffer memory --------------------------------------------------------------------------------------------
	// Blocks of 32 MB, carved best-fit at 256-byte alignment; a buffer over 8 MB gets a block of its own. Blocks are kept
	// for the session: a freed range is reused by the next zone or sub-area, so the game's streaming never waits for
	// the OS to create or free graphics memory, only the first time the total grows.
	static constexpr UINT64 kArenaBlock = 32ull << 20, kArenaDedicated = 8ull << 20, kArenaAlign = 256;

	GpuRange Renderer::buffer_alloc(UINT64 size)
	{
		const UINT64 need = ((std::max)(size, UINT64(4)) + kArenaAlign - 1) & ~(kArenaAlign - 1);
		std::lock_guard<std::mutex> lock(arena_mutex_);
		UINT best = UINT(-1);
		std::multimap<UINT64, UINT64>::iterator best_it;
		if (need <= kArenaDedicated)
			for (UINT i = 0; i < arena_.size(); ++i)
			{
				ArenaBlock &b = arena_[i];
				if (!b.res || b.dedicated)
					continue;
				const auto it = b.free_by_size.lower_bound(need);
				if (it != b.free_by_size.end() && (best == UINT(-1) || it->first < best_it->first))
				{
					best = i;
					best_it = it;
					if (it->first == need)
						break;
				}
			}
		if (best == UINT(-1))
		{
			const bool dedicated = need > kArenaDedicated;
			const UINT64 bytes = dedicated ? need : kArenaBlock;
			D3D12_HEAP_PROPERTIES hp = {};
			hp.Type = D3D12_HEAP_TYPE_DEFAULT;
			D3D12_RESOURCE_DESC rd = {};
			rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
			rd.Width = bytes;
			rd.Height = 1;
			rd.DepthOrArraySize = 1;
			rd.MipLevels = 1;
			rd.SampleDesc.Count = 1;
			rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
			ID3D12Resource *res = nullptr;
			// Not zeroed: every range is written before anything reads it. Older runtimes without the flag: zeroed.
			if (FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_CREATE_NOT_ZEROED, &rd, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&res))) &&
				FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&res))))
			{
				static int failures = 0;
				if (failures++ < 10)
					log("native: buffer memory: no %llu MB block (out of graphics memory?)", static_cast<unsigned long long>(bytes >> 20));
				return {};
			}
			UINT slot = 0;
			while (slot < arena_.size() && arena_[slot].res)
				++slot;
			if (slot == arena_.size())
				arena_.emplace_back();
			ArenaBlock &b = arena_[slot];
			b = {};
			b.res = res;
			b.size = bytes;
			b.dedicated = dedicated;
			if (dedicated)
			{
				b.used = bytes;
				return { res, 0, bytes, res->GetGPUVirtualAddress(), slot };
			}
			b.free_at.emplace(0, bytes);
			best_it = b.free_by_size.emplace(bytes, 0);
			best = slot;
			UINT64 reserved = 0;
			for (const ArenaBlock &a : arena_)
				reserved += a.size;
			log("native: buffer memory grew to %llu MB", static_cast<unsigned long long>(reserved >> 20));
		}
		ArenaBlock &b = arena_[best];
		const UINT64 at = best_it->second, have = best_it->first;
		b.free_by_size.erase(best_it);
		b.free_at.erase(at);
		if (have > need)
		{
			b.free_at.emplace(at + need, have - need);
			b.free_by_size.emplace(have - need, at + need);
		}
		b.used += need;
		return { b.res, at, need, b.res->GetGPUVirtualAddress() + at, best };
	}

	void Renderer::buffer_free(const GpuRange &range)
	{
		if (!range.res)
			return;
		std::lock_guard<std::mutex> lock(arena_mutex_);
		arena_frees_.emplace_back(pending_value(), range);
	}

	// arena_mutex_ held
	void Renderer::arena_release(const GpuRange &range)
	{
		if (range.block >= arena_.size() || arena_[range.block].res != range.res)
			return;
		ArenaBlock &b = arena_[range.block];
		if (b.dedicated)
		{
			b.res->Release();
			b = {};
			return;
		}
		const auto forget_size = [&b](UINT64 size, UINT64 at)
		{
			for (auto [it, end] = b.free_by_size.equal_range(size); it != end; ++it)
				if (it->second == at)
				{
					b.free_by_size.erase(it);
					return;
				}
		};
		UINT64 at = range.offset, n = range.size;
		b.used -= n;
		auto next = b.free_at.lower_bound(at);
		if (next != b.free_at.end() && next->first == at + n)
		{
			n += next->second;
			forget_size(next->second, next->first);
			next = b.free_at.erase(next);
		}
		if (next != b.free_at.begin())
		{
			const auto prev = std::prev(next);
			if (prev->first + prev->second == at)
			{
				at = prev->first;
				n += prev->second;
				forget_size(prev->second, prev->first);
				b.free_at.erase(prev);
			}
		}
		b.free_at.emplace(at, n);
		b.free_by_size.emplace(n, at);
	}

	ID3D12GraphicsCommandList *Renderer::pre()
	{
		ensure_open();
		if (!pre_open_)
		{
			// Same ring slot as `list`: submitted together, so the slot's fence covers this allocator too.
			pre_alloc_[alloc_index_]->Reset();
			pre_list_->Reset(pre_alloc_[alloc_index_], nullptr);
			pre_open_ = true;
		}
		return pre_list_;
	}

	bool Renderer::buffer_write(const GpuRange &range, UINT64 offset, const void *data, UINT64 size)
	{
		uint8_t *to = buffer_fill(range, offset, size);
		if (!to)
			return false;
		memcpy(to, data, size_t(size));
		return true;
	}

	uint8_t *Renderer::buffer_fill(const GpuRange &range, UINT64 offset, UINT64 size)
	{
		if (!range.res || !size || offset + size > range.size)
			return nullptr;
		const UploadAlloc up = upload(size, 16);   // first: when the ring is full it submits
		if (!up.cpu)
			return nullptr;
		ID3D12GraphicsCommandList *copies = pre();
		bool first = false;
		{
			std::lock_guard<std::mutex> lock(arena_mutex_);
			ArenaBlock &b = arena_[range.block];
			first = b.copy_epoch != epoch;
			b.copy_epoch = epoch;
		}
		if (first)
		{
			// Every submission starts with the blocks in the common state (see submit).
			D3D12_RESOURCE_BARRIER b = {};
			b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
			b.Transition.pResource = range.res;
			b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
			b.Transition.StateBefore = D3D12_RESOURCE_STATE_COMMON;
			b.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_DEST;
			copies->ResourceBarrier(1, &b);
			pre_blocks_.push_back(range.res);
		}
		copies->CopyBufferRegion(range.res, range.offset + offset, up.res, up.offset, size);
		return up.cpu;
	}

	void Renderer::buffer_stats(UINT &blocks, UINT64 &reserved, UINT64 &used)
	{
		std::lock_guard<std::mutex> lock(arena_mutex_);
		blocks = 0;
		reserved = used = 0;
		for (const ArenaBlock &b : arena_)
			if (b.res)
			{
				++blocks;
				reserved += b.size;
				used += b.used;
			}
	}

	void Renderer::release_later(IUnknown *obj)
	{
		std::lock_guard<std::mutex> lock(lists_mutex_);
		if (obj)
			releases_.emplace_back(pending_value(), obj);
	}

	UploadAlloc Renderer::upload(UINT64 size, UINT64 align)
	{
		UploadAlloc a;
		if (size > ring_size_)
			return a;
		for (;;)
		{
			UINT64 pos = (ring_head_ + align - 1) / align * align;
			if (pos % ring_size_ + size > ring_size_)
				pos = (pos / ring_size_ + 1) * ring_size_;   // don't straddle the end
			if (pos + size - ring_tail_ <= ring_size_)
			{
				ring_head_ = pos + size;
				a.res = ring_;
				a.offset = pos % ring_size_;
				a.cpu = ring_cpu_ + a.offset;
				a.gpu = ring_->GetGPUVirtualAddress() + a.offset;
				return a;
			}
			retire();
			if (pos + size - ring_tail_ <= ring_size_)
				continue;
			if (!ring_marks_.empty())
			{
				// Lists in flight hold the room: wait for the oldest. The open list, and what its caller bound, stays.
				++stats_upload_waits;
				wait(ring_marks_.front().first);
				continue;
			}
			// The open list alone has filled the ring, and only submitting it frees any. That ends it under what its
			// caller bound (targets, pipeline), so a per-draw piece comes from the slices instead (free for another
			// use once this list has run) ...
			if (size <= 65536)
			{
				UINT slice_class = 0;
				a = dyn_alloc(UINT(size + align), slice_class);
				if (a.cpu)
				{
					dyn_free(a, slice_class);
					const UINT64 pad = (align - a.offset % align) % align;   // (a slice's place in its page: any multiple of 256)
					a.offset += pad;
					a.cpu += pad;
					a.gpu += pad;
					++stats_upload_slices;
					return a;
				}
			}
			// ... and a large one (a texture level, a buffer's contents) does end it: the caller opens the next list
			// and binds again (the device by `epoch`). With no list open the ring holds what no list has used yet.
			if (!open_)
				break;
			++stats_upload_ends;
			submit();
			wait(fence_value);
			retire();
			ring_head_ = ring_tail_ = 0;   // empty now: from its start, so that any size up to the ring fits
		}
		log("native: upload ring exhausted (%llu bytes)", static_cast<unsigned long long>(size));
		return a;
	}

	void Renderer::reserve_upload(UINT64 bytes)
	{
		bytes = (std::min)(bytes, ring_size_);
		while (ring_head_ + bytes - ring_tail_ > ring_size_)
		{
			retire();
			if (ring_head_ + bytes - ring_tail_ <= ring_size_)
				return;
			if (open_)
				submit();
			if (ring_marks_.empty())
				return;
			wait(ring_marks_.front().first);
		}
	}

	D3D12_GPU_DESCRIPTOR_HANDLE Renderer::gpu_srv_table(const D3D12_CPU_DESCRIPTOR_HANDLE *src, UINT count)
	{
		UINT64 pos = srv_head_;
		if (pos % srv_cap_ + count > srv_cap_)
			pos = (pos / srv_cap_ + 1) * srv_cap_;
		while (pos + count - srv_tail_ > srv_cap_)
		{
			if (open_)
			{
				// Can't submit in the middle of a draw's setup without the device knowing; wait for older work.
				if (!srv_marks_.empty())
					wait(srv_marks_.front().first);
				retire();
				if (srv_marks_.empty() && pos + count - srv_tail_ > srv_cap_)
					break;
			}
			else
			{
				retire();
				break;
			}
		}
		srv_head_ = pos + count;
		const UINT slot = static_cast<UINT>(pos % srv_cap_);
		D3D12_CPU_DESCRIPTOR_HANDLE dst = srv_gpu->GetCPUDescriptorHandleForHeapStart();
		dst.ptr += SIZE_T(slot) * srv_inc_;
		for (UINT i = 0; i < count; ++i)
		{
			D3D12_CPU_DESCRIPTOR_HANDLE d = dst;
			d.ptr += SIZE_T(i) * srv_inc_;
			dev->CopyDescriptorsSimple(1, d, src[i], D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
		}
		D3D12_GPU_DESCRIPTOR_HANDLE g = srv_gpu->GetGPUDescriptorHandleForHeapStart();
		g.ptr += UINT64(slot) * srv_inc_;
		return g;
	}

	D3D12_GPU_DESCRIPTOR_HANDLE Renderer::gpu_sampler_table(const D3D12_SAMPLER_DESC *descs, UINT count)
	{
		sampler_key_.assign(reinterpret_cast<const char *>(descs), sizeof(D3D12_SAMPLER_DESC) * count);
		auto it = sampler_cache_.find(sampler_key_);
		if (it == sampler_cache_.end())
		{
			if (sampler_next_ + count > 2048)
			{
				// Full (unlikely: FFXI uses a handful of combinations). Start over once the GPU is idle.
				wait_idle();
				sampler_cache_.clear();
				sampler_next_ = 0;
				ensure_open();
			}
			const UINT slot = sampler_next_;
			sampler_next_ += count;
			for (UINT i = 0; i < count; ++i)
			{
				D3D12_CPU_DESCRIPTOR_HANDLE d = sampler_gpu->GetCPUDescriptorHandleForHeapStart();
				d.ptr += SIZE_T(slot + i) * smp_inc_;
				dev->CreateSampler(&descs[i], d);
			}
			it = sampler_cache_.emplace(sampler_key_, slot).first;
		}
		D3D12_GPU_DESCRIPTOR_HANDLE g = sampler_gpu->GetGPUDescriptorHandleForHeapStart();
		g.ptr += UINT64(it->second) * smp_inc_;
		return g;
	}

	void Renderer::transition(ID3D12Resource *r, D3D12_RESOURCE_STATES &state, D3D12_RESOURCE_STATES to)
	{
		if (state == to || !r)
			return;
		if (eye_commands)
		{
			constexpr auto writes = D3D12_RESOURCE_STATE_RENDER_TARGET | D3D12_RESOURCE_STATE_DEPTH_WRITE |
				D3D12_RESOURCE_STATE_COPY_DEST | D3D12_RESOURCE_STATE_UNORDERED_ACCESS | D3D12_RESOURCE_STATE_RESOLVE_DEST;
			if (r == eye_owned_[0] || r == eye_owned_[1] ||
				((to & writes) && std::find(eye_refs_.begin(), eye_refs_.end(), r) != eye_refs_.end()))
			{
				++stats_eye_flushes;
				submit();   // the pending eye commands run before this change
			}
		}
		ensure_open();
		D3D12_RESOURCE_BARRIER b = {};
		b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
		b.Transition.pResource = r;
		b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
		b.Transition.StateBefore = state;
		b.Transition.StateAfter = to;
		list->ResourceBarrier(1, &b);
		state = to;
	}

	void Renderer::present(ID3D12Resource *backbuffer, D3D12_RESOURCE_STATES &bb_state, VrProducer *producer)
	{
		ensure_open();
		ID3D12Resource *target = nullptr;
		if (swap && SUCCEEDED(swap->GetBuffer(swap->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&target))) && target) {   // (none: a lost card)
			D3D12_RESOURCE_STATES target_state = D3D12_RESOURCE_STATE_PRESENT;
			if (hdr) {   // (screen_hdr.cpp)
				transition(backbuffer, bb_state, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
				const D3D12_CPU_DESCRIPTOR_HANDLE view = srv_cpu.at(screen_srv_);
				dev->CreateShaderResourceView(backbuffer, nullptr, view);
				const D3D12_GPU_DESCRIPTOR_HANDLE picture = gpu_srv_table(&view, 1);
				to_screen(list, target, rtv_cpu.at(screen_rtv_), picture, hdr_world.ptr ? gpu_srv_table(&hdr_world, 1) : D3D12_GPU_DESCRIPTOR_HANDLE{});
			} else {
				transition(backbuffer, bb_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
				transition(target, target_state, D3D12_RESOURCE_STATE_COPY_DEST);
				list->CopyResource(target, backbuffer);
				transition(target, target_state, D3D12_RESOURCE_STATE_PRESENT);
			}
			target->Release();
			hdr_world = {};   // (each frame's own)
		}
		if (frame_times) {   // (on the eye list when it has draws: it runs last)
			ID3D12GraphicsCommandList *last = last_list();
			frame_times->gpu_mark(last, FrameTimes::FrameEnd);
			frame_times->gpu_resolve(last, fence_->GetCompletedValue(), fence_value + 1);
		}
		submit();
		if (producer)
			producer->publish_copy();
		if (frame_times) frame_times->submitted(frame, stats_readback_waits, stats_readback_us, stats_submits);
		const HRESULT hr = swap ? swap->Present(sync_interval, (sync_interval == 0 && tearing) ? DXGI_PRESENT_ALLOW_TEARING : 0)
		                        : DXGI_ERROR_DEVICE_REMOVED;   // (none: swap_onto could not make one)
		static int failures = 0;
		if (FAILED(hr) && failures++ < 10)
			log("native: Present failed 0x%08X", hr);
		check_removed(hr, "Present");
		frame_end();
	}

	void Renderer::frame_end()
	{
		if (const uint64_t waits = stats_readback_waits - frame_waits_before) {
			const double us = stats_readback_us - frame_wait_us_before;
			++stats_wait_frames;
			if (us > stats_wait_worst_us) { stats_wait_worst_us = us; stats_wait_worst_count = waits; }
		}
		frame_waits_before = stats_readback_waits; frame_wait_us_before = stats_readback_us;
		drain_debug_messages();
		++frame;   // (the frame limit: game_time.cpp, at the end of the device's Present)
		if (frame_times) frame_times->gpu_frame(frame);
		// Keep the CPU at most two frames ahead of the GPU: two submissions back, plus the extra submission of each
		// hand-off to the look helper in those two frames (none with the helper off: today's wait).
		const uint64_t extra = handoffs_ + handoffs_last_;
		handoffs_last_ = handoffs_;
		handoffs_ = 0;
		// The headset (headset_ahead): the frame before this one done, so one frame ahead at most, however many lists.
		const uint64_t last_frame = frame_fence_;
		frame_fence_ = fence_value;
		wait(headset_ahead ? last_frame : LookLink::throttle(fence_value, extra), false, g_hitch.throttle);
	}

	bool Renderer::resize(UINT w, UINT h)
	{
		wait_idle();
		const HRESULT hr = swap ? swap->ResizeBuffers(3, w, h, hdr ? DXGI_FORMAT_R10G10B10A2_UNORM : DXGI_FORMAT_B8G8R8A8_UNORM,
		                                              tearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0)
		                        : DXGI_ERROR_DEVICE_REMOVED;
		log("native: swapchain resized to %ux%u -> 0x%08X", w, h, hr);
		if (FAILED(hr))
			return false;   // (the old size stays the known one: the next Reset to this size tries again)
		width = w;
		height = h;
		return true;
	}

	bool Renderer::swap_onto(ID3D12CommandQueue *onto)
	{
		wait_idle();
		if (!swap || !onto)
			return false;
		DXGI_SWAP_CHAIN_DESC1 sd{};
		swap->GetDesc1(&sd);
		swap->Release();   // (DXGI allows one swap chain a window: the old one goes first)
		swap = nullptr;
		IDXGIFactory2 *factory = nullptr;
		HRESULT hr = CreateDXGIFactory1(IID_PPV_ARGS(&factory));
		IDXGISwapChain1 *s1 = nullptr;
		if (SUCCEEDED(hr))
			hr = factory->CreateSwapChainForHwnd(onto, hwnd, &sd, nullptr, nullptr, &s1);
		HRESULT back = S_OK;
		if (FAILED(hr) && factory && onto != queue)   // back on our own queue, as it was
			back = factory->CreateSwapChainForHwnd(queue, hwnd, &sd, nullptr, nullptr, &s1);
		if (s1) {
			factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES);
			s1->QueryInterface(IID_PPV_ARGS(&swap));
			s1->Release();
			if (hdr && FAILED(hdr_space())) {   // (the new swap chain keeps the format, not the colour space)
				hdr = false;
				swap->ResizeBuffers(3, width, height, DXGI_FORMAT_B8G8R8A8_UNORM, tearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0);
				log("native: HDR: the remade swap chain refused HDR10; back to SDR");
			}
		}
		if (factory)
			factory->Release();
		log("native: swapchain made again on %s -> 0x%08X%s", onto == queue ? "our own queue" : "frame generation's queue", hr,
			FAILED(hr) ? (SUCCEEDED(back) && swap ? " (kept on our own queue)" : " (none: the device reports itself lost)") : "");
		driver_keys::direct();   // (any driver file loaded since the first swapchain)
		return SUCCEEDED(hr) && swap;
	}
}
