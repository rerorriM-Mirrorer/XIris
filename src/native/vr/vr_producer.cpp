#include "vr_producer.hpp"
#include "xi.hpp"

namespace xi12::native
{
	VrProducer::~VrProducer() { close(); }

	void VrProducer::init(Renderer &renderer)
	{
		r_ = &renderer;
		LARGE_INTEGER frequency;
		QueryPerformanceFrequency(&frequency);
		max_pose_age_ = frequency.QuadPart / 2;
		max_kept_age_ = frequency.QuadPart / 10;   // (100 ms: host_read.hpp)
		generation_ = GetTickCount();
	}

	bool VrProducer::open_mapping()
	{
		mapping_ = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, vr::mapping_name);
		if (!mapping_)
			return false;
		header_ = static_cast<vr::Header *>(MapViewOfFile(mapping_, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(vr::Header)));
		if (header_ && header_->magic_value == vr::magic && header_->version_value == vr::version)
			return true;
		if (header_) UnmapViewOfFile(header_);
		CloseHandle(mapping_);
		header_ = nullptr;
		mapping_ = nullptr;
		return false;
	}

	void VrProducer::release_resources()
	{
		for (unsigned i = 0; i < vr::slot_count; ++i)
		{
			if (eye_handles_[i]) CloseHandle(eye_handles_[i]);
			eye_handles_[i] = nullptr;
			if (eyes_[i]) r_->release_later(eyes_[i].Detach());
			if (ui_handles_[i]) CloseHandle(ui_handles_[i]);
			ui_handles_[i] = nullptr;
			if (ui_[i]) r_->release_later(ui_[i].Detach());
			for (auto *h : {&depth_handles_[i], &motion_handles_[i], &names_handles_[i]}) { if (*h) CloseHandle(*h); *h = nullptr; }
			if (depth_[i]) r_->release_later(depth_[i].Detach());
			if (motion_[i]) r_->release_later(motion_[i].Detach());
			if (names_[i]) r_->release_later(names_[i].Detach());
		}
		if (ready_handle_) CloseHandle(ready_handle_);
		ready_handle_ = nullptr;
		if (ready_) r_->release_later(ready_.Detach());
		producer_ = {};
	}

	void VrProducer::close()
	{
		if (header_)
		{
			if (producer_.pid)
			{
				const vr::ProducerState closed{};
				vr::publish(header_->producer_sequence, header_->producer, closed);
			}
			release_resources();
			UnmapViewOfFile(header_);
			CloseHandle(mapping_);
			header_ = nullptr;
			mapping_ = nullptr;
		}
	}

	bool VrProducer::connect(const vr::HostState &host)
	{
		// (the last connection's pictures go now: the headset program must not read them as ready if this one fails)
		if (producer_.pid)
			vr::publish(header_->producer_sequence, header_->producer, vr::ProducerState{});
		release_resources();
		host_pid_ = host.pid;
		host_generation_ = host.generation;
		// The sizes this try is for: a failed one is tried again once, when one of them changes (begin_frame).
		const bool warping = warp_on_ && warp_width_ && warp_height_;
		tried_ui_width_ = ui_width_;
		tried_ui_height_ = ui_height_;
		tried_warp_width_ = warping ? warp_width_ : 0;
		tried_warp_height_ = warping ? warp_height_ : 0;
		if (host.adapter_luid != vr::luid_bits(r_->dev->GetAdapterLuid()))
		{
			log("native: VR presenter adapter does not match the renderer");
			return false;
		}
		if (!host.width || !host.height || host.width > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION ||
			host.height > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION ||
			(host.format != DXGI_FORMAT_B8G8R8A8_UNORM && host.format != DXGI_FORMAT_R8G8B8A8_UNORM))
		{
			log("native: VR presenter requested unsupported eye size/format");
			return false;
		}

		if (++generation_ == 0) ++generation_;
		const uint32_t pid = GetCurrentProcessId();
		D3D12_RESOURCE_DESC desc{};
		desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
		desc.Width = host.width;
		desc.Height = host.height;
		desc.DepthOrArraySize = 2;
		desc.MipLevels = 1;
		desc.Format = static_cast<DXGI_FORMAT>(host.format);
		desc.SampleDesc.Count = 1;
		const D3D12_HEAP_PROPERTIES heap{D3D12_HEAP_TYPE_DEFAULT};
		wchar_t name[128];
		HRESULT hr = r_->dev->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(&ready_));
		if (SUCCEEDED(hr))
		{
			vr::resource_name(name, pid, generation_, L"ready");
			hr = r_->dev->CreateSharedHandle(ready_.Get(), nullptr, GENERIC_ALL, name, &ready_handle_);
		}
		for (unsigned i = 0; i < vr::slot_count && SUCCEEDED(hr); ++i)
		{
			hr = r_->dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_SHARED, &desc,
				D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&eyes_[i]));
			if (SUCCEEDED(hr))
			{
				vr::resource_name(name, pid, generation_, L"eyes", i);
				hr = r_->dev->CreateSharedHandle(eyes_[i].Get(), nullptr, GENERIC_ALL, name, &eye_handles_[i]);
			}
		}
		if (ui_width_ && ui_height_)
		{
			desc.Width = ui_width_;
			desc.Height = ui_height_;
			desc.DepthOrArraySize = 1;
			for (unsigned i = 0; i < vr::slot_count && SUCCEEDED(hr); ++i)
			{
				hr = r_->dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_SHARED, &desc,
					D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&ui_[i]));
				if (SUCCEEDED(hr))
				{
					vr::resource_name(name, pid, generation_, L"ui", i);
					hr = r_->dev->CreateSharedHandle(ui_[i].Get(), nullptr, GENERIC_ALL, name, &ui_handles_[i]);
				}
			}
		}
		// Spacewarp: each eye's depth and motion, a slice each, at the size the eyes are drawn at (the look's motion size).
		if (warping)
		{
			desc.Width = warp_width_;
			desc.Height = warp_height_;
			desc.DepthOrArraySize = 2;
			for (unsigned i = 0; i < vr::slot_count && SUCCEEDED(hr); ++i)
			{
				desc.Format = DXGI_FORMAT_R32_FLOAT;
				hr = r_->dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_SHARED, &desc,
					D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&depth_[i]));
				if (SUCCEEDED(hr))
				{
					vr::resource_name(name, pid, generation_, L"depth", i);
					hr = r_->dev->CreateSharedHandle(depth_[i].Get(), nullptr, GENERIC_ALL, name, &depth_handles_[i]);
				}
				desc.Format = DXGI_FORMAT_R16G16_FLOAT;
				if (SUCCEEDED(hr))
					hr = r_->dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_SHARED, &desc,
						D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&motion_[i]));
				if (SUCCEEDED(hr))
				{
					vr::resource_name(name, pid, generation_, L"motion", i);
					hr = r_->dev->CreateSharedHandle(motion_[i].Get(), nullptr, GENERIC_ALL, name, &motion_handles_[i]);
				}
			}
			// The eyes' names, when they go apart: the eyes' own size and format.
			desc.Width = host.width;
			desc.Height = host.height;
			desc.Format = static_cast<DXGI_FORMAT>(host.format);
			for (unsigned i = 0; i < vr::slot_count && SUCCEEDED(hr); ++i)
			{
				hr = r_->dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_SHARED, &desc,
					D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&names_[i]));
				if (SUCCEEDED(hr))
				{
					vr::resource_name(name, pid, generation_, L"names", i);
					hr = r_->dev->CreateSharedHandle(names_[i].Get(), nullptr, GENERIC_ALL, name, &names_handles_[i]);
				}
			}
		}
		if (FAILED(hr))
		{
			log("native: VR producer could not create shared eye resources (0x%08X)", hr);
			release_resources();
			return false;
		}

		producer_ = {pid, generation_, host.generation, host.width, host.height, host.format, ui_width_, ui_height_,panel_,
			warping ? warp_width_ : 0, warping ? warp_height_ : 0, warp_on_ ? 1u : 0u, 0};
		ready_value_ = 0;
		next_slot_ = 0;
		vr::publish(header_->producer_sequence, header_->producer, producer_);
		++connected_;
		log("native: VR producer generation=%u presenter=%u host_generation=%u eyes=%ux%u format=%u UI=%ux%u spacewarp=%u depth and motion %ux%u",
			generation_, host.pid, host.generation, host.width, host.height, host.format, ui_width_, ui_height_,
			producer_.warp, producer_.motion_width, producer_.motion_height);
		return true;
	}

	bool VrProducer::begin_frame()
	{
		vr::HostState host{};
		const int64_t started = render_qpc_;
		render_qpc_ = vr::qpc_now();
		const auto got = (header_ || (r_->frame % 30 == 0 && open_mapping())) ?
			host_read_.read(*header_, render_qpc_, max_kept_age_, host) : HostRead::None;
		if (got != HostRead::Kept && host_read_.run)   // (one line for a run of them)
		{
			log("native: VR presenter's view caught mid-write %u frame(s) in a row: the last view kept%s", host_read_.run,
				got == HostRead::Fresh ? "" : ", then none (over 100 ms old)");
			host_read_.run = 0;
		}
		const bool reachable = got != HostRead::None && host.pid && render_qpc_ - host.qpc <= max_pose_age_;
		// (Spacewarp's pair made, resized or dropped: a new generation, the presenter opening it afresh. A changed size
		// also gives a failed connection one new try: spacewarp turned off again brings the headset back.)
		const bool warping = warp_on_ && warp_width_ && warp_height_;
		if (reachable && (host.pid != host_pid_ || host.generation != host_generation_ ||
			tried_ui_width_ != ui_width_ || tried_ui_height_ != ui_height_ ||
			tried_warp_width_ != (warping ? warp_width_ : 0) || tried_warp_height_ != (warping ? warp_height_ : 0)))
			connect(host);
		if(reachable && producer_.pid) {
            if(producer_.panel.revision!=panel_.revision || producer_.warp!=(warp_on_ ? 1u : 0u)) {
                producer_.panel=panel_;producer_.warp=warp_on_ ? 1u : 0u;
                vr::publish(header_->producer_sequence,header_->producer,producer_);
            }
            if(requests_){InterlockedOr(&header_->requests,requests_);requests_=0;}
        }
        const bool next = reachable && host.enabled && ready_ &&
			static_cast<uint32_t>(InterlockedCompareExchange(&header_->consumer_generation, 0, 0)) == generation_;
		if (next != active_ || (next && host.space_generation != view_.space_generation))
			log("native: VR presenter %s frame=%llu host_generation=%u space_generation=%u yaw_qy=%.5f eye0_x=%.4f",
				next ? "active" : "inactive", r_->frame, host.generation, host.space_generation, host.eyes[0].pose.y, host.eyes[0].pose.px);
		if (next)   // (the last frame's eyes: this frame's motion runs from them)
		{
			for (unsigned i = 0; i < 2; ++i) previous_[i] = view_.eyes[i].pose;
			previous_qpc_ = started;
		}
		active_ = next;
		if (active_) view_ = host;
		return active_;
	}

	void VrProducer::warp(bool on, const Warp *frame)
	{
		warp_on_ = on;
		warp_ = on ? frame : nullptr;
		if (warp_) { warp_width_ = warp_->width; warp_height_ = warp_->height; }
	}

	bool VrProducer::record_copy(ID3D12Resource *eyes, D3D12_RESOURCE_STATES &state,
		ID3D12Resource *ui, D3D12_RESOURCE_STATES &ui_state)
	{
		for (unsigned offset = 0; offset < vr::slot_count; ++offset)
		{
			const unsigned i = (next_slot_ + offset) % vr::slot_count;
			if (InterlockedCompareExchange(&header_->slots[i].state, vr::Writing, vr::Free) != vr::Free)
				continue;
			next_slot_ = (i + 1) % vr::slot_count;
			writing_ = i;
			auto shared_state = D3D12_RESOURCE_STATE_COMMON;
			r_->transition(eyes, state, D3D12_RESOURCE_STATE_COPY_SOURCE);
			r_->transition(eyes_[i].Get(), shared_state, D3D12_RESOURCE_STATE_COPY_DEST);
			r_->list->CopyResource(eyes_[i].Get(), eyes);
			r_->transition(eyes_[i].Get(), shared_state, D3D12_RESOURCE_STATE_COMMON);
			r_->transition(eyes, state, D3D12_RESOURCE_STATE_RENDER_TARGET);
			writing_ui_ = ui && ui_[i];
			if (writing_ui_)
			{
				r_->transition(ui, ui_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
				r_->transition(ui_[i].Get(), shared_state, D3D12_RESOURCE_STATE_COPY_DEST);
				r_->list->CopyResource(ui_[i].Get(), ui);
				r_->transition(ui_[i].Get(), shared_state, D3D12_RESOURCE_STATE_COMMON);
				r_->transition(ui, ui_state, D3D12_RESOURCE_STATE_RENDER_TARGET);
			}
			writing_warp_ = 0;
			const Warp *w = warp_;
			if (w && depth_[i] && w->width == producer_.motion_width && w->height == producer_.motion_height &&
				w->depth[0] && w->depth[1] && w->motion[0] && w->motion[1])
			{
				for (unsigned e = 0; e < 2; ++e)
					for (auto [from, to] : {std::pair{w->depth[e], depth_[i].Get()}, std::pair{w->motion[e], motion_[i].Get()}})
					{
						auto from_state = D3D12_RESOURCE_STATE_COMMON, to_state = D3D12_RESOURCE_STATE_COMMON;
						r_->transition(from, from_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
						r_->transition(to, to_state, D3D12_RESOURCE_STATE_COPY_DEST);
						D3D12_TEXTURE_COPY_LOCATION src{}, dst{};
						src.pResource = from; src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX; src.SubresourceIndex = 0;
						dst.pResource = to; dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX; dst.SubresourceIndex = e;
						r_->list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
						r_->transition(to, to_state, D3D12_RESOURCE_STATE_COMMON);
						r_->transition(from, from_state, D3D12_RESOURCE_STATE_COMMON);
					}
				writing_warp_ = vr::WarpPictures | (w->valid[0] ? vr::LeftMotion : 0u) | (w->valid[1] ? vr::RightMotion : 0u);
				if (w->names[0] && w->names[1] && w->names_state[0] && w->names_state[1])
				{
					for (unsigned e = 0; e < 2; ++e)
					{
						const auto was = *w->names_state[e];
						auto to_state = D3D12_RESOURCE_STATE_COMMON;
						r_->transition(w->names[e], *w->names_state[e], D3D12_RESOURCE_STATE_COPY_SOURCE);
						r_->transition(names_[i].Get(), to_state, D3D12_RESOURCE_STATE_COPY_DEST);
						D3D12_TEXTURE_COPY_LOCATION src{}, dst{};
						src.pResource = w->names[e]; src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX; src.SubresourceIndex = 0;
						dst.pResource = names_[i].Get(); dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX; dst.SubresourceIndex = e;
						r_->list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
						r_->transition(names_[i].Get(), to_state, D3D12_RESOURCE_STATE_COMMON);
						r_->transition(w->names[e], *w->names_state[e], was);
					}
					writing_warp_ |= vr::NamesApart;
				}
			}
			return true;
		}
		++no_slot_;
		return false;
	}

	void VrProducer::publish_copy()
	{
		auto &slot = header_->slots[writing_];
		writing_ = -1;
		const auto value = ++ready_value_;
		const HRESULT hr = r_->queue->Signal(ready_.Get(), value);
		if (FAILED(hr))
		{
			log("native: VR producer could not signal its ready fence (0x%08X)", hr);
			InterlockedExchange(&slot.state, vr::Free);
			const vr::ProducerState closed{};
			vr::publish(header_->producer_sequence, header_->producer, closed);
			release_resources();
			return;
		}
		slot.frame_id = static_cast<uint32_t>(r_->frame + 1);
		slot.ready_value = value;
		slot.render_qpc = render_qpc_;
		slot.space_generation = view_.space_generation;
		slot.has_ui = writing_ui_;
		memcpy(slot.eyes, view_.eyes, sizeof slot.eyes);
		const float up[4]{world_up_.x, world_up_.y, world_up_.z, 0};
		memcpy(slot.world_up, up, sizeof up);
		memcpy(slot.previous, previous_, sizeof slot.previous);
		slot.previous_qpc = previous_qpc_;
		if (writing_warp_) memcpy(slot.projection, warp_->projection, sizeof slot.projection);
		slot.warp = writing_warp_;
		InterlockedExchange(&slot.state, vr::Ready);
		++published_;
		if (writing_ui_) ++ui_published_;
		if (writing_warp_) ++warp_published_;
	}

	void VrProducer::log_stats() const
	{
		if (configured())
			log("native: VR producer frame=%llu connections=%llu published=%llu no_free_slot=%llu ui_published=%llu with_depth_and_motion=%llu",
				r_->frame, connected_, published_, no_slot_, ui_published_, warp_published_);
	}
}
