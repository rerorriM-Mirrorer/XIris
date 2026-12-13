#pragma once

#include "pipeline.hpp"
#include "vr_producer.hpp"
#include "vr_depth.hpp"
#include <DirectXMath.h>

namespace xi12::native
{
    struct SceneryTarget;
	struct StereoVSConstants
	{
		VSCommon common;
		D3DMATRIX clip[2];
		D3DMATRIX label_from_screen; // RHW label map; for scoped 3D TCI, rows 0/1 hold camera-to-eye quaternions.
	};
	static_assert(sizeof(StereoVSConstants) == D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT);

	// The eye images do not alias game targets. Legacy readbacks and queries keep
	// the original target, render order and camera.
	class StereoViews
	{
	public:
		bool init(Renderer &renderer, Pipeline &pipeline);
		bool begin_frame();
		VrProducer *export_frame();
		void reset(bool defer_resources = false);
		bool set_targets(ID3D12Resource *color, DXGI_FORMAT depth);
		void clear(const float *color, D3D12_CLEAR_FLAGS depth_flags, float depth, UINT8 stencil, UINT rect_count, const D3D12_RECT *rects);
		// zoom_forward: how far the eyes move along the game camera's view (vr_zoom_forward), in view-space z
		void set_camera_basis(const D3DMATRIX &view, const D3DMATRIX *room_from_view, float zoom_forward);
		void set_projection(const D3DMATRIX &projection, const D3DMATRIX &reference_projection);
		void scenery_eye_centers(const D3DMATRIX &reference_view, DirectX::XMFLOAT3 (&eyes)[2]) const;
#ifdef XI12_SCENE_DEBUG
        void test_pose(float yaw, float pitch, float ipd = -1.f);
        void test_lookat(DirectX::XMFLOAT3 eye,DirectX::XMFLOAT3 target) { test_eye_=eye;test_target_=target;test_world_=true; }
#endif
		bool sky_card_matrices(const D3DMATRIX &view,const D3DMATRIX &world,D3DMATRIX (&result)[2]) const;
		bool sky_dome_matrices(const D3DMATRIX &view,const D3DMATRIX &world,D3DMATRIX (&result)[2]) const;
		// An effect billboard (built screen-aligned in game-camera space): its own rotation and scale at its centre
		// carried into each eye, so it faces that eye.
		void billboard_matrices(const D3DMATRIX &view,const D3DMATRIX &world,D3DMATRIX (&result)[2],float depth_offset=0,
			const EffectDepthRule &depth_rule={}) const;
        void billboard_eye_matrices(unsigned eye,const D3DMATRIX &view,const D3DMATRIX &world,D3DMATRIX &world_view,
            D3DMATRIX &projection,float depth_offset,const EffectDepthRule &depth_rule) const;
		D3DMATRIX effect_projection(unsigned eye,float game_z,float eye_z,float offset,const EffectDepthRule &rule) const;
        void effect_camera_clips(uint32_t flags,bool batch,DirectX::XMFLOAT3 centre,D3DMATRIX (&result)[2],
            float depth_offset,const EffectDepthRule &rule) const;
		void set_viewport(float min_depth, float max_depth);
		void bind(unsigned descriptor);
		//... with `count` more targets beside the eyes' colour (both eyes' sun pictures, whole).
		void bind(unsigned descriptor, const D3D12_CPU_DESCRIPTOR_HANDLE *more, unsigned count);
		void capture(ID3D12Resource *reference, D3D12_RESOURCE_STATES &reference_state);
		// Ordered feedback for a recognized drawing recipe; snapshot this eye at the current scene point.
		bool snapshot_eye(unsigned eye, Image &destination);
		// The look in the eyes (look_eyes.inl): this eye's colour into `colour` (2D, the eyes' format and size) and its
		// depth's first plane into `depth` (2D, the eyes' depth format family, made for depth), each in and out of
		// COPY_DEST through the given states. Pending eye work is submitted first (the transition does it).
		// `colour` or `depth` may be null (the depth alone: the names' depth; the colour alone: a resize; look_eyes.inl).
		bool copy_eye(unsigned eye, ID3D12Resource *colour, D3D12_RESOURCE_STATES &colour_state, ID3D12Resource *depth,
			D3D12_RESOURCE_STATES &depth_state);
		// This eye's colour as a render target (the image left as one): the look's result drawn back into it.
		bool eye_target(unsigned eye, D3D12_CPU_DESCRIPTOR_HANDLE &rtv);
		// The look in the eyes: the camera shift DLSS needs (pixels of the eye images, x right, y down; 0 0: none), applied
		// to every eye projection from the next set_projection on; the eyes' projections without it (motion, the helper).
		void set_jitter(float x, float y) { jitter_[0] = x; jitter_[1] = y; }
		// ... DLSS upscaling: the eyes drawn at this share of the headset's size each way from the next begin_frame (1: the
		// headset's own). Below 1 the headset gets a picture of its own size (`out`), which the look draws into (DLSS's
		// result) or, when the look did not run, the eyes resized; export hands that over in place of the eye images.
		void set_render_scale(float scale) { render_scale_ = scale; }
		bool scaled() const { return export_ != nullptr; }
		bool out_target(unsigned eye, D3D12_CPU_DESCRIPTOR_HANDLE &rtv);
		void mark_out(uint64_t frame) { out_frame_ = frame; }
		uint64_t out_frame() const { return out_frame_; }
		UINT out_width = 0, out_height = 0;
		const D3DMATRIX &plain_projection(unsigned eye) const { return plain_projection_[eye & 1]; }
		const D3DMATRIX &plain_clip(unsigned eye) const { return plain_clip_[eye & 1]; }   // (clip without DLSS's shift)
		void level(bool enabled) { level_=enabled; }
        DXGI_FORMAT depth_format() const { return depth_format_; }
        ID3D12Resource *depth() const { return depth_.Get(); }   // both eyes' depth, left in DEPTH_WRITE between uses
        bool prepare_panel(UINT width, UINT height);
		void bind_panel();
		void mark_panel_draw();
        bool draw_pointer(Device *device, Pipeline &pipeline, Image &image, float x, float y, float w, float h);
        bool visibility_depth(unsigned eye, Image &borrowed) const;
        bool scenery_view(unsigned eye, const D3DMATRIX &reference_view, SceneryTarget &target,
            DirectX::XMFLOAT4X4 &view, DirectX::XMFLOAT4X4 &projection);

		unsigned mode = 0;
		UINT width = 0, height = 0;
		DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
		D3DMATRIX clip[2]{};
        bool eye_texcoords=false;
        D3DMATRIX texture_rotations{};
		VrProducer producer;
		UINT64 fixed_draws = 0, translated_draws = 0, actor_draws = 0;
		UINT64 eye_commands = 0, reference_commands = 0;
		UINT64 panel_commands = 0, label_commands = 0;

	private:
		void ensure_frame_clear();
#ifdef XI12_SCENE_DEBUG
        void capture_depth(const std::wstring &base);
#endif
		void reset_panel(bool defer_resources);
		Renderer *r_ = nullptr;
		ID3D12GraphicsCommandList *eye_list() const;   // where a mirrored game clear of the eye images goes
	public:
		bool eye_target(D3D12_CPU_DESCRIPTOR_HANDLE &rtv, D3D12_CPU_DESCRIPTOR_HANDLE &dsv) const;
	private:
		Microsoft::WRL::ComPtr<ID3D12Resource> color_, depth_;
		Microsoft::WRL::ComPtr<ID3D12Resource> export_;   // DLSS upscaling: the headset's picture (see set_render_scale)
		D3D12_RESOURCE_STATES export_state_ = D3D12_RESOURCE_STATE_RENDER_TARGET;
		UINT export_rtv_[2]{UINT(-1), UINT(-1)};
		float render_scale_ = 1;
		bool export_failed_ = false;   // the headset's own-size picture could not be made: the eyes at the headset's size since
		// The eye pictures could not be made at this size, for this start of the headset program (0: none failed).
		UINT failed_width_ = 0, failed_height_ = 0;
		uint32_t failed_generation_ = 0;
		uint64_t out_frame_ = UINT64_MAX;
		bool make_export();
		Microsoft::WRL::ComPtr<ID3D12Resource> panel_;
		D3D12_RESOURCE_STATES color_state_ = D3D12_RESOURCE_STATE_RENDER_TARGET;
		D3D12_RESOURCE_STATES panel_state_ = D3D12_RESOURCE_STATE_RENDER_TARGET;
		UINT rt_[3]{UINT(-1), UINT(-1), UINT(-1)};
		UINT ds_[3]{UINT(-1), UINT(-1), UINT(-1)};
		DXGI_FORMAT depth_format_ = DXGI_FORMAT_UNKNOWN;
		DXGI_FORMAT panel_format_ = DXGI_FORMAT_UNKNOWN;
		UINT panel_rtv_ = UINT(-1), panel_width_ = 0, panel_height_ = 0;
        ID3D12PipelineState *pointer_pso_ = nullptr; // Owned by Pipeline; invalidated with panel format.
		uint64_t panel_cleared_frame_ = UINT64_MAX, panel_drawn_frame_ = UINT64_MAX;
		UINT source_width_ = 0, source_height_ = 0;
		uint64_t color_cleared_frame_ = UINT64_MAX, depth_cleared_frame_ = UINT64_MAX;
		uint32_t projection_host_generation_ = 0;
		D3DMATRIX eye_from_camera_[2]{};
        D3DMATRIX view_from_camera_[2]{}, eye_projection_[2]{}, plain_projection_[2]{}, plain_clip_[2]{};
		float jitter_[2]{};
		D3DMATRIX game_projection_{};
		EyeDepthDelta eye_depth_{};
		D3DMATRIX room_from_view_{};
		DirectX::XMFLOAT3 world_up_{0,1,0};
#ifdef XI12_SCENE_DEBUG
        float synthetic_half_ipd_=.032f;
        bool test_world_=false;
        DirectX::XMFLOAT3 test_eye_{},test_target_{};
#endif
		float level_pitch_ = 0;
		bool head_centered_reference_ = false, level_ = false;
	};
}
