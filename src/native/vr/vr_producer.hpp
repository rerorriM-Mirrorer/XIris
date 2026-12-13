#pragma once

#include "native.hpp"
#include "../../vr/transport.hpp"
#include "host_read.hpp"
#include <wrl/client.h>
#include <DirectXMath.h>

namespace xi12::native
{
	class VrProducer
	{
	public:
		~VrProducer();
		void init(Renderer &renderer);
		void set_ui_size(UINT width, UINT height) { ui_width_ = width; ui_height_ = height; }
        void settings(const vr::PanelSettings &panel,LONG requests) { panel_=panel;requests_|=requests; }
		bool begin_frame();
		// Spacewarp's inputs this frame (Device, at Present, before export): each eye's depth and motion (the look helper's
		// shared pair, in COMMON, at `width` x `height`), whether each eye's motion is the frame's own, and each eye's
		// projection (transport.hpp's FrameSlot::projection). Null: none this frame. `on`: the setting.
		struct Warp {
			ID3D12Resource *depth[2]{}, *motion[2]{};
			uint32_t width = 0, height = 0;
			bool valid[2]{};
			float projection[2][8]{};
			// The eyes' names layers (the headset's size), when they were left out of the eyes this frame (names apart).
			ID3D12Resource *names[2]{};
			D3D12_RESOURCE_STATES *names_state[2]{};
		};
		void warp(bool on, const Warp *frame);
		// Whether this frame's depth and motion at this size can go with the eyes (so their names can go apart).
		bool warp_fits(uint32_t width, uint32_t height) const { return warp_on_ && depth_[0] && producer_.motion_width == width && producer_.motion_height == height; }
		bool record_copy(ID3D12Resource *eyes, D3D12_RESOURCE_STATES &state,
			ID3D12Resource *ui, D3D12_RESOURCE_STATES &ui_state);
		void publish_copy();
		void world_up(const DirectX::XMFLOAT3 &up) { world_up_ = up; }
		void close();
		void log_stats() const;

		bool configured() const { return r_ != nullptr; }
		bool active() const { return active_; }
		const vr::HostState &view() const { return view_; }

	private:
		bool open_mapping();
		bool connect(const vr::HostState &host);
		void release_resources();

		Renderer *r_ = nullptr;
		HANDLE mapping_ = nullptr;
		vr::Header *header_ = nullptr;
		vr::HostState view_{};
		vr::ProducerState producer_{};
        vr::PanelSettings panel_{};
        LONG requests_=0;
		Microsoft::WRL::ComPtr<ID3D12Resource> eyes_[vr::slot_count];
		Microsoft::WRL::ComPtr<ID3D12Resource> ui_[vr::slot_count];
		Microsoft::WRL::ComPtr<ID3D12Resource> depth_[vr::slot_count], motion_[vr::slot_count], names_[vr::slot_count];
		Microsoft::WRL::ComPtr<ID3D12Fence> ready_;
		HANDLE eye_handles_[vr::slot_count]{};
		HANDLE ui_handles_[vr::slot_count]{};
		HANDLE depth_handles_[vr::slot_count]{}, motion_handles_[vr::slot_count]{}, names_handles_[vr::slot_count]{};
		const Warp *warp_ = nullptr;
		bool warp_on_ = false;
		uint32_t warp_width_ = 0, warp_height_ = 0, writing_warp_ = 0;   // (the size the slots' pair is wanted at)
		vr::Pose previous_[2]{};
		int64_t previous_qpc_ = 0;
		uint64_t warp_published_ = 0;
		HANDLE ready_handle_ = nullptr;
		uint32_t host_pid_ = 0, host_generation_ = 0, generation_ = 0, next_slot_ = 0;
		HostRead host_read_;
		int64_t max_pose_age_ = 0, max_kept_age_ = 0, render_qpc_ = 0;
		int writing_ = -1;
		bool active_ = false, writing_ui_ = false;
		DirectX::XMFLOAT3 world_up_{0, 1, 0};
		UINT ui_width_ = 0, ui_height_ = 0;
		UINT tried_ui_width_ = 0, tried_ui_height_ = 0;   // the sizes the last connect was for, failed or not
		uint32_t tried_warp_width_ = 0, tried_warp_height_ = 0;
		uint64_t ready_value_ = 0, connected_ = 0, published_ = 0, no_slot_ = 0, ui_published_ = 0;
	};
}
