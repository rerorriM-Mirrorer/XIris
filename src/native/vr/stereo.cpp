#include "stereo.hpp"
#include "scenery_renderer.hpp"
#include "vr_depth.hpp"
#include "vr_sky_card.hpp"
#include "vr_camera_math.hpp"
#include "effect_texcoords.hpp"
#include "effect_coordinates.hpp"
#include "xi.hpp"
#include <DirectXMath.h>
#include <algorithm>
#include <cmath>

namespace xi12::native
{
	using namespace DirectX;
	using Microsoft::WRL::ComPtr;

	static void store_matrix(D3DMATRIX &dest, FXMMATRIX matrix)
	{
		XMFLOAT4X4 storage;
		XMStoreFloat4x4(&storage, matrix);
		memcpy(&dest, &storage, sizeof dest);
	}

	static XMMATRIX load_matrix(const D3DMATRIX &matrix)
	{
		XMFLOAT4X4 storage;
		memcpy(&storage, &matrix, sizeof storage);
		return XMLoadFloat4x4(&storage);
	}

	bool StereoViews::init(Renderer &renderer, Pipeline &pipeline)
	{
		const int requested = cfg_int("native.vr_stereo");
		if (requested < 1 || requested > 3)
			return false;
		if (!pipeline.init_stereo())
		{
			log("native: stereo unavailable, retaining reference display");
			return false;
		}
		r_ = &renderer;
		level_ = cfg_int("native.vr_level", 0) != 0;
		if (requested == 3)
		{
			producer.init(renderer);
			begin_frame();
			log("native: VR presenter mode configured");
			return true;
		}
		mode = requested;
		width = (std::clamp)(cfg_int("native.vr_eye_width", 1280), 1, D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION);
		height = (std::clamp)(cfg_int("native.vr_eye_height", 720), 1, D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION);
		const float yaw = XMConvertToRadians(static_cast<float>(cfg_int("native.vr_test_yaw_degrees")));
		const float x = 0.001f * static_cast<float>(cfg_int("native.vr_test_translate_mm"));
		const XMMATRIX head = XMMatrixRotationY(yaw) * XMMatrixTranslation(x, 0, 0);
		for (unsigned i = 0; i < 2; ++i)
		{
			#ifdef XI12_SCENE_DEBUG
            synthetic_half_ipd_=cfg_int("native.vr_test_ipd_mm",64)*.0005f;
            const float eye_x=i==0?-synthetic_half_ipd_:synthetic_half_ipd_;
#else
            const float eye_x=i==0?-.032f:.032f;
#endif
			const XMMATRIX eye_to_camera = XMMatrixTranslation(eye_x, 0, 0) * head;
			store_matrix(eye_from_camera_[i], XMMatrixInverse(nullptr, eye_to_camera));
			store_matrix(clip[i], XMMatrixIdentity());
		}
		log("native: stereo mode=%u, synthetic yaw %.3f rad, translation %.3f game units, IPD 0.064 game units", mode, yaw, x);
		return true;
	}

#ifdef XI12_SCENE_DEBUG
    void StereoViews::test_pose(float yaw,float pitch,float ipd) {
        if(producer.configured()) return; // Synthetic eyes only; never override headset tracking.
        test_world_=false;
        const auto head=XMMatrixRotationRollPitchYaw(XMConvertToRadians(pitch),XMConvertToRadians(yaw),0);
        for(unsigned i=0;i<2;++i)
            store_matrix(eye_from_camera_[i],XMMatrixInverse(nullptr,XMMatrixTranslation((i?.5f:-.5f)*(ipd<0?2*synthetic_half_ipd_:ipd),0,0)*head));
    }
#endif

	bool StereoViews::begin_frame()
	{
		if (!producer.configured())
			return false;
		mode = producer.begin_frame() ? 1 : 0;
		// Draws into the eye images go to their own command list (native.vr_eye_list = 0: the single-list path).
		static const bool eye_list_allowed = cfg_int("native.vr_eye_list", 1) != 0;
		r_->eye_enabled = eye_list_allowed && mode != 0;
		if (!mode)
			return false;
		const auto &host = producer.view();
		out_width = host.width;
		out_height = host.height;
		// DLSS upscaling (set_render_scale): the eyes at a share of the headset's size.
		const float scale = !export_failed_ && render_scale_ > 0.3f && render_scale_ < 0.999f ? render_scale_ : 1.f;
		width = scale < 1 ? (std::max)(64u, UINT(host.width * scale + .5f)) : host.width;
		height = scale < 1 ? (std::max)(64u, UINT(host.height * scale + .5f)) : host.height;
		format = static_cast<DXGI_FORMAT>(host.format);
		for (unsigned i = 0; i < 2; ++i)
		{
			const auto &p = host.eyes[i].pose;
			const float scale = host.units_per_metre;
			const auto eye_to_camera = XMMatrixRotationQuaternion(XMVectorSet(p.x, p.y, p.z, p.w)) *
				XMMatrixTranslation(scale * p.px, scale * p.py, scale * p.pz);
			store_matrix(eye_from_camera_[i], XMMatrixInverse(nullptr, eye_to_camera));
		}
		return true;
	}

	VrProducer *StereoViews::export_frame()
	{
		auto *ui = panel_drawn_frame_ == r_->frame ? panel_.Get() : nullptr;
		if (export_)   // (scaled: the headset's own-size picture, filled this frame by the look's cut)
			return producer.configured() && producer.record_copy(export_.Get(), export_state_, ui, panel_state_) ? &producer : nullptr;
		return producer.configured() && producer.record_copy(color_.Get(), color_state_, ui, panel_state_) ? &producer : nullptr;
	}

	void StereoViews::set_camera_basis(const D3DMATRIX &view, const D3DMATRIX *room_from_view, float zoom_forward)
	{
		const auto zoom = XMMatrixTranslation(0, 0, zoom_forward);
#ifdef XI12_SCENE_DEBUG
        if(test_world_ && !producer.configured()) {
            XMFLOAT4X4 reference;memcpy(&reference,&view,64);
            const auto desired=XMMatrixLookAtRH(XMLoadFloat3(&test_eye_),XMLoadFloat3(&test_target_),XMVectorSet(0,-1,0,0));
            for(unsigned i=0;i<2;++i)
                store_matrix(eye_from_camera_[i],XMMatrixInverse(nullptr,XMLoadFloat4x4(&reference))*desired*XMMatrixTranslation(i?-synthetic_half_ipd_:synthetic_half_ipd_,0,0));
        }
#endif
		const float up_sign = view._22 < 0 ? -1.f : 1.f;
		world_up_={view._21*up_sign,view._22*up_sign,view._23*up_sign};
		// The room is the game camera's space (levelled when asked): the headset's panels stand with the game's world.
		producer.world_up(level_ || room_from_view ? DirectX::XMFLOAT3{0,1,0} : world_up_);
		head_centered_reference_ = room_from_view != nullptr;
		if (room_from_view)
		{
			store_matrix(room_from_view_, zoom * load_matrix(*room_from_view));
			level_pitch_ = 0;
			return;
		}
		// VR-C defaults: retain the game's orbit and apply the head on top.
		const auto level = vr_level_from_camera(view._22, view._23, level_);
		level_pitch_ = level_ ? std::atan2(-view._23 * (view._22 < 0 ? -1.f : 1.f), std::abs(view._22)) : 0.f;
		store_matrix(room_from_view_, zoom * level);
	}
	bool StereoViews::sky_card_matrices(const D3DMATRIX &view,const D3DMATRIX &world,D3DMATRIX (&result)[2]) const {
		return sky_card_matrix(view,world,view_from_camera_[0],eye_projection_[0],world_up_,result[0]) &&
			sky_card_matrix(view,world,view_from_camera_[1],eye_projection_[1],world_up_,result[1]);
	}

	// The sky is drawn with a rotation-only view, about 52,000 units out and a few float steps inside the far
	// plane. The ordinary eye path undoes the game's projection first; at that distance the cancellation can put
	// single triangles beyond the far plane for one frame, leaving holes that show the clear colour. Build each
	// eye's matrix from the local vertices instead and pin the depth just inside the far plane.
	bool StereoViews::sky_dome_matrices(const D3DMATRIX &view, const D3DMATRIX &world, D3DMATRIX (&result)[2]) const
	{
		if (view._41 != 0 || view._42 != 0 || view._43 != 0 || view._44 != 1)
			return false;
		// Effects and other camera-space draws use an identity view and keep the ordinary path and their own depth.
		if (view._11 == 1 && view._22 == 1 && view._33 == 1)
			return false;
		for (unsigned i = 0; i < 2; ++i)
		{
			XMFLOAT4X4 m;
			XMStoreFloat4x4(&m, load_matrix(world) * load_matrix(view) * load_matrix(view_from_camera_[i]) * load_matrix(eye_projection_[i]));
			constexpr float inside = 0.99999f;
			m._13 = m._14 * inside; m._23 = m._24 * inside; m._33 = m._34 * inside; m._43 = m._44 * inside;
			memcpy(&result[i], &m, sizeof m);
		}
		return true;
	}

	D3DMATRIX StereoViews::effect_projection(unsigned eye,float game_z,float eye_z,float offset,const EffectDepthRule &rule) const
	{
		auto result=eye_projection_[eye];
		if(!offset || !rule.valid) return result;
		auto corrected=rule.for_eye(game_projection_,game_z,eye_z,offset);
		eye_depth_.apply(corrected);
		result._33=corrected._33; result._43=corrected._43;
		return result;
	}
	void StereoViews::billboard_matrices(const D3DMATRIX &view, const D3DMATRIX &world, D3DMATRIX (&result)[2],
		float depth_offset,const EffectDepthRule &depth_rule) const
	{
		const XMMATRIX camera = load_matrix(world) * load_matrix(view);
		XMMATRIX rotation = camera;
		rotation.r[3] = XMVectorSet(0, 0, 0, 1);
		for (unsigned i = 0; i < 2; ++i)
		{
			const XMVECTOR centre = XMVector3TransformCoord(camera.r[3], load_matrix(view_from_camera_[i]));
			const auto projection=effect_projection(i,XMVectorGetZ(camera.r[3]),XMVectorGetZ(centre),depth_offset,depth_rule);
			XMFLOAT4X4 m;
			XMStoreFloat4x4(&m, rotation * XMMatrixTranslationFromVector(centre) * load_matrix(projection));
			memcpy(&result[i], &m, sizeof m);
		}
	}

    void StereoViews::billboard_eye_matrices(unsigned eye,const D3DMATRIX &view,const D3DMATRIX &world,
        D3DMATRIX &world_view,D3DMATRIX &projection,float offset,const EffectDepthRule &rule) const {
        const auto camera=load_matrix(world)*load_matrix(view);
        auto rotation=camera;rotation.r[3]=XMVectorSet(0,0,0,1);
        const auto centre=XMVector3TransformCoord(camera.r[3],load_matrix(view_from_camera_[eye]));
        store_matrix(world_view,rotation*XMMatrixTranslationFromVector(centre));
        projection=effect_projection(eye,XMVectorGetZ(camera.r[3]),XMVectorGetZ(centre),offset,rule);
    }

	static XMMATRIX xr_projection(const D3DMATRIX &game, const vr::Fov &fov, EyeDepthDelta depth)
	{
		const float left = std::tan(fov.left), right = std::tan(fov.right);
		const float up = std::tan(fov.up), down = std::tan(fov.down);
		const float forward = game._34 > 0 ? 1.f : -1.f;
		D3DMATRIX eye = game;
		eye._11 = 2.f / (right - left);
		eye._22 = 2.f / (up - down);
		eye._31 = -forward * (right + left) / (right - left);
		eye._32 = -forward * (up + down) / (up - down);
		eye._21 = eye._41 = eye._12 = eye._42 = 0;

		// Use the same near/far adjustment for every pass. Rebuilding each
		// projection independently can erase depth offsets between materials.
		depth.apply(eye);
		return load_matrix(eye);
	}

	void StereoViews::set_projection(const D3DMATRIX &projection, const D3DMATRIX &reference_projection)
	{
		const auto p = load_matrix(projection);
		const auto inverse = XMMatrixInverse(nullptr, p);
		const auto &host = producer.view();
		const auto depth = producer.configured()
			? eye_depth_delta(reference_projection, host.near_z * host.units_per_metre) : EyeDepthDelta{};
		game_projection_=projection; eye_depth_=depth;
		if (producer.configured() && projection_host_generation_ != host.generation)
		{
			projection_host_generation_ = host.generation;
			log("native: VR projection host_generation=%u w_from_z=%.3f head_centered=%u pitch=%.3f near=%.3f eye0_fov=[%.4f %.4f %.4f %.4f] eye1_fov=[%.4f %.4f %.4f %.4f]",
				host.generation, projection._34, head_centered_reference_, level_pitch_, host.near_z * host.units_per_metre,
				host.eyes[0].fov.left, host.eyes[0].fov.right, host.eyes[0].fov.up, host.eyes[0].fov.down,
				host.eyes[1].fov.left, host.eyes[1].fov.right, host.eyes[1].fov.up, host.eyes[1].fov.down);
		}
		for (unsigned i = 0; i < 2; ++i)
		{
			auto camera_to_eye = load_matrix(eye_from_camera_[i]);
			if (producer.configured())
			{
				// FFXI and OpenXR both look along -Z. Mirror the pose only
				// for a projection that explicitly uses the +Z convention.
				if (projection._34 > 0)
				{
					const auto flip = XMMatrixScaling(1, 1, -1);
					camera_to_eye = flip * camera_to_eye * flip;
				}
				auto eye = xr_projection(projection, host.eyes[i].fov, depth);
				store_matrix(view_from_camera_[i],load_matrix(room_from_view_)*camera_to_eye);
				store_matrix(plain_projection_[i],eye);
				store_matrix(plain_clip_[i], inverse * load_matrix(room_from_view_) * camera_to_eye * eye);
				if ((jitter_[0] || jitter_[1]) && width && height)
				{
					// The shift moves the picture by `jitter_` pixels: a perspective's x and y in clip space gain
					// _34 * 2 * shift / size each (w is z * _34), so it is added to _31 and _32 (y down, so subtracted).
					XMFLOAT4X4 e; XMStoreFloat4x4(&e, eye);
					e._31 += e._34 * 2.f * jitter_[0] / float(width);
					e._32 -= e._34 * 2.f * jitter_[1] / float(height);
					eye = XMLoadFloat4x4(&e);
				}
				store_matrix(eye_projection_[i],eye);
				store_matrix(clip[i], inverse * load_matrix(room_from_view_) * camera_to_eye * eye);
			}
			else {
				store_matrix(view_from_camera_[i],camera_to_eye);
				eye_projection_[i]=plain_projection_[i]=projection;
				store_matrix(clip[i], inverse * camera_to_eye * p);
				plain_clip_[i] = clip[i];
			}
            if(eye_texcoords) {
                DirectX::XMFLOAT4 q;XMStoreFloat4(&q,effect_texture_rotation(load_matrix(view_from_camera_[i])));
                memcpy(reinterpret_cast<float *>(&texture_rotations)+i*4,&q,sizeof q);
            }

		}
	}

    void StereoViews::scenery_eye_centers(const D3DMATRIX &reference,XMFLOAT3 (&eyes)[2]) const {
        for(unsigned i=0;i<2;++i) {
            const auto view=load_matrix(reference)*load_matrix(view_from_camera_[i]);
            XMStoreFloat3(&eyes[i],XMMatrixInverse(nullptr,view).r[3]);
        }
    }

    void StereoViews::effect_camera_clips(uint32_t flags,bool batch,XMFLOAT3 centre,D3DMATRIX (&result)[2],
        float offset,const EffectDepthRule &rule) const {
        const auto inverse=XMMatrixInverse(nullptr,load_matrix(game_projection_));
        for(unsigned eye=0;eye<2;++eye) {
            const auto map=effect_camera_map(flags,batch,XMLoadFloat3(&centre),load_matrix(view_from_camera_[eye]));
            const auto target=XMVector3TransformCoord(XMLoadFloat3(&centre),map);
            const auto projection=effect_projection(eye,centre.z,XMVectorGetZ(target),offset,rule);
            store_matrix(result[eye],inverse*map*load_matrix(projection));
        }
    }
    bool StereoViews::visibility_depth(unsigned eye,Image &borrowed) const {
        if(!depth_ || eye>1)return false;
        borrowed.res=depth_.Get();borrowed.state=D3D12_RESOURCE_STATE_DEPTH_WRITE;
        borrowed.width=width;borrowed.height=height;borrowed.ds=true;borrowed.dsv=ds_[eye+1];
        borrowed.format=depth_format_==DXGI_FORMAT_D16_UNORM?D3DFMT_D16:depth_format_==DXGI_FORMAT_D32_FLOAT?D3DFMT_D32:D3DFMT_D24S8;
        return true;
    }
    bool StereoViews::scenery_view(unsigned eye,const D3DMATRIX &reference,SceneryTarget &target,XMFLOAT4X4 &view,XMFLOAT4X4 &projection) {
        if(!color_ || !depth_ || eye>1) return false;
        ensure_frame_clear();
        r_->transition(color_.Get(),color_state_,D3D12_RESOURCE_STATE_RENDER_TARGET);
        target={width,height,color_->GetDesc().Format,depth_format_,r_->rtv_cpu.at(rt_[eye+1]),r_->dsv_cpu.at(ds_[eye+1])};
        target.view_id=eye+1;
        XMStoreFloat4x4(&view,load_matrix(reference)*load_matrix(view_from_camera_[eye]));
        memcpy(&projection,&eye_projection_[eye],64);
        return true;
    }

	void StereoViews::reset(bool defer_resources)
	{
		reset_panel(defer_resources);
		failed_width_ = 0;   // (a reset may have freed memory: the eye pictures are tried again)
		if (!color_)
			return;
		r_->eye_own(nullptr, nullptr);
		if (defer_resources)
		{
			r_->release_later(color_.Detach());
			r_->release_later(depth_.Detach());
		}
		else
		{
			color_.Reset();
			depth_.Reset();
		}
		color_cleared_frame_ = depth_cleared_frame_ = UINT64_MAX;
		for (unsigned i = 0; i < 3; ++i)
		{
			r_->rtv_cpu.release(rt_[i]);
			r_->dsv_cpu.release(ds_[i]);
		}
		if (export_)
		{
			if (defer_resources) r_->release_later(export_.Detach()); else export_.Reset();
			for (UINT &v : export_rtv_) { r_->rtv_cpu.release(v); v = UINT(-1); }
		}
	}

	void StereoViews::reset_panel(bool defer_resources)
	{
		if (!panel_)
			return;
		if (defer_resources)
			r_->release_later(panel_.Detach());
		else
			panel_.Reset();
		r_->rtv_cpu.release(panel_rtv_);
		panel_rtv_ = UINT(-1);
        pointer_pso_ = nullptr;
		panel_cleared_frame_ = panel_drawn_frame_ = UINT64_MAX;
	}

	bool StereoViews::prepare_panel(UINT width, UINT height)
	{
		if (!panel_ || width != panel_width_ || height != panel_height_ || format != panel_format_)
		{
			reset_panel(true);
			D3D12_RESOURCE_DESC desc{};
			desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
			desc.Width = width;
			desc.Height = height;
			desc.DepthOrArraySize = desc.MipLevels = 1;
			desc.Format = format;
			desc.SampleDesc.Count = 1;
			desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
			const D3D12_HEAP_PROPERTIES heap{D3D12_HEAP_TYPE_DEFAULT};
			D3D12_CLEAR_VALUE clear{};
			clear.Format = format;
			panel_state_ = D3D12_RESOURCE_STATE_RENDER_TARGET;
			const auto hr = r_->dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
				panel_state_, &clear, IID_PPV_ARGS(&panel_));
			if (FAILED(hr))
			{
				log("native: VR UI panel allocation failed 0x%08X", hr);
				return false;
			}
			panel_rtv_ = r_->rtv_cpu.alloc();
			r_->dev->CreateRenderTargetView(panel_.Get(), nullptr, r_->rtv_cpu.at(panel_rtv_));
			panel_width_ = width;
			panel_height_ = height;
			panel_format_ = format;
			log("native: VR UI panel %ux%u format=%u", width, height, format);
		}
		if (panel_cleared_frame_ != r_->frame)
		{
			r_->ensure_open();
			const float transparent[4]{};
			r_->list->ClearRenderTargetView(r_->rtv_cpu.at(panel_rtv_), transparent, 0, nullptr);
			panel_cleared_frame_ = r_->frame;
		}
		return true;
	}

	void StereoViews::bind_panel()
	{
		const auto rtv = r_->rtv_cpu.at(panel_rtv_);
		r_->list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
	}

	void StereoViews::mark_panel_draw()
	{
		panel_drawn_frame_ = r_->frame;
		++panel_commands;
	}

    bool StereoViews::draw_pointer(Device *device, Pipeline &pipeline, Image &image, float x, float y, float w, float h)
    {
        if (!panel_) return false;
        if (!pointer_pso_) {
            VertexDecl decl;
            if (!decl_from_fvf(D3DFVF_XYZRHW | D3DFVF_TEX1, decl)) return false;
            DrawKey key{};
            key.decl_hash = decl.hash;
            key.ff_vs = FFVS_RHW | (1u << FFVS_STAGES_SHIFT);
            key.ff_tc[0] = 2u << 14;
            key.ff_ps[0][0] = key.ff_ps[0][4] = D3DTOP_SELECTARG1;
            key.ff_ps[0][1] = key.ff_ps[0][5] = D3DTA_TEXTURE;
            key.stage_type[0] = 1;
            key.blend = 1;
            key.src = D3DBLEND_SRCALPHA;
            key.dst = D3DBLEND_INVSRCALPHA;
            key.op = D3DBLENDOP_ADD;
            key.write_mask = 15;
            key.cull = D3DCULL_NONE;
            key.fill = D3DFILL_SOLID;
            key.topology = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
            key.panel = 1;
            key.rtv = panel_format_;
            pointer_pso_ = pipeline.get(key, decl, nullptr, nullptr);
            if (!pointer_pso_) return false;
        }
        struct Vertex { float x, y, z, rhw, u, v; };
        const Vertex vertices[] = {{x,y,0,1,0,0}, {x+w,y,0,1,1,0}, {x,y+h,0,1,0,1}, {x+w,y+h,0,1,1,1}};
        const auto va = r_->upload(sizeof vertices, 16);
        if (!va.cpu) return false;
        memcpy(va.cpu, vertices, sizeof vertices);
        VSCommon common{};
        common.viewport[2] = float(panel_width_);
        common.viewport[3] = float(panel_height_);
        common.depth[1] = 1;
        common.half_pixel[0] = 1.f / panel_width_;
        common.half_pixel[1] = -1.f / panel_height_;
        const auto constants = r_->upload(sizeof common, 256);
        if (!constants.cpu) return false;
        memcpy(constants.cpu, &common, sizeof common);
        image.upload_dirty(device);
        r_->transition(image.res, image.state, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        D3D12_CPU_DESCRIPTOR_HANDLE srvs[8];
        for (auto &srv : srvs) srv = r_->null_srv_2d;
        srvs[0] = r_->srv_cpu.at(image.srv);
        D3D12_SAMPLER_DESC samplers[4]{};
        for (auto &s : samplers) {
            s.Filter = D3D12_FILTER_MIN_MAG_MIP_POINT;
            s.AddressU = s.AddressV = s.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
            s.MaxLOD = D3D12_FLOAT32_MAX;
            s.MaxAnisotropy = 1;
            s.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
        }
        auto *list = r_->list;
        list->SetGraphicsRootSignature(r_->root);
        list->SetPipelineState(pointer_pso_);
        list->SetGraphicsRootConstantBufferView(3, constants.gpu);
        list->SetGraphicsRootDescriptorTable(4, r_->gpu_srv_table(srvs, 8));
        list->SetGraphicsRootDescriptorTable(5, r_->gpu_sampler_table(samplers, 4));
        bind_panel();
        const D3D12_VIEWPORT viewport{0, 0, float(panel_width_), float(panel_height_), 0, 1};
        const D3D12_RECT scissor{0, 0, LONG(panel_width_), LONG(panel_height_)};
        list->RSSetViewports(1, &viewport);
        list->RSSetScissorRects(1, &scissor);
        const D3D12_VERTEX_BUFFER_VIEW vb{va.gpu, sizeof vertices, sizeof(Vertex)};
        list->IASetVertexBuffers(0, 1, &vb);
        list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
        list->DrawInstanced(4, 1, 0, 0);
        mark_panel_draw();
        return true;
    }

	bool StereoViews::set_targets(ID3D12Resource *color, DXGI_FORMAT depth)
	{
		auto desc = color->GetDesc();
		source_width_ = static_cast<UINT>(desc.Width);
		source_height_ = desc.Height;
		desc.Width = width;
		desc.Height = height;
		if (format != DXGI_FORMAT_UNKNOWN)
			desc.Format = format;
		if (color_)
		{
			const auto current = color_->GetDesc();
			const bool want_export = producer.configured() && (width != out_width || height != out_height);
			const bool export_ok = want_export ? export_ && export_->GetDesc().Width == out_width && export_->GetDesc().Height == out_height &&
				export_->GetDesc().Format == desc.Format : !export_;
			if (current.Width == desc.Width && current.Height == desc.Height && current.Format == desc.Format && depth == depth_format_ && export_ok)
			{
				if (producer.configured()) ensure_frame_clear();
				return true;
			}
			reset(true);
		}
		// A size that failed is not tried (or logged) again each frame: only after the size, the headset program or a reset changes.
		if (failed_width_ == width && failed_height_ == height && failed_generation_ == producer.view().generation)
		{
			mode = 0;
			return false;
		}
		desc.DepthOrArraySize = 2;
		desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
		const D3D12_HEAP_PROPERTIES heap{D3D12_HEAP_TYPE_DEFAULT};
		color_state_ = D3D12_RESOURCE_STATE_RENDER_TARGET;
		ComPtr<ID3D12Resource> new_color, new_depth;
		D3D12_CLEAR_VALUE color_clear{};
		color_clear.Format = desc.Format;
		color_clear.Color[3] = 1;
		HRESULT hr = r_->dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, color_state_, &color_clear, IID_PPV_ARGS(&new_color));
		if (SUCCEEDED(hr))
		{
			DXGI_FORMAT family = depth, read;   // readable where it can be (a body's glow: Device::draw_body_glow)
			eye_depth_formats(depth, family, read);
			desc.Format = family;
			desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
			D3D12_CLEAR_VALUE depth_clear{};
			depth_clear.Format = depth;
			depth_clear.DepthStencil.Depth = 1;
			hr = r_->dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_DEPTH_WRITE, &depth_clear, IID_PPV_ARGS(&new_depth));
		}
		if (FAILED(hr))
		{
			log("native: stereo targets failed 0x%08X; retaining reference display", hr);
			failed_width_ = width;
			failed_height_ = height;
			failed_generation_ = producer.view().generation;
			mode = 0;
			return false;
		}
		color_ = std::move(new_color);
		depth_ = std::move(new_depth);
		r_->eye_own(color_.Get(), depth_.Get());
		depth_format_ = depth;
		const auto color_format = color_->GetDesc().Format;
		for (unsigned i = 0; i < 3; ++i)
		{
			D3D12_RENDER_TARGET_VIEW_DESC rtv{};
			rtv.Format = color_format;
			rtv.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2DARRAY;
			rtv.Texture2DArray.FirstArraySlice = i == 2 ? 1 : 0;
			rtv.Texture2DArray.ArraySize = i ? 1 : 2;
			rt_[i] = r_->rtv_cpu.alloc();
			r_->dev->CreateRenderTargetView(color_.Get(), &rtv, r_->rtv_cpu.at(rt_[i]));
			D3D12_DEPTH_STENCIL_VIEW_DESC dsv{};
			dsv.Format = depth;
			dsv.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2DARRAY;
			dsv.Texture2DArray.FirstArraySlice = rtv.Texture2DArray.FirstArraySlice;
			dsv.Texture2DArray.ArraySize = rtv.Texture2DArray.ArraySize;
			ds_[i] = r_->dsv_cpu.alloc();
			r_->dev->CreateDepthStencilView(depth_.Get(), &dsv, r_->dsv_cpu.at(ds_[i]));
		}
		ensure_frame_clear();
		if (producer.configured() && (width != out_width || height != out_height) && !make_export())
		{   // (the presenter takes only its own size: this frame shows the reference, the next ones the eyes at that size)
			log("native: stereo: the headset's own-size picture could not be made; the eyes are drawn at the headset's size from the next frame (no DLSS upscaling)");
			export_failed_ = true;
			mode = 0;
			return false;
		}
		log("native: stereo targets %llux%u x2 format %u depth %u%s", desc.Width, desc.Height, color_format, depth, export_ ? " (DLSS upscales to the headset's size)" : "");
		return true;
	}

	bool StereoViews::make_export()
	{
		D3D12_RESOURCE_DESC d = color_->GetDesc();
		d.Width = out_width; d.Height = out_height;
		const D3D12_HEAP_PROPERTIES heap{D3D12_HEAP_TYPE_DEFAULT};
		D3D12_CLEAR_VALUE clear{}; clear.Format = d.Format; clear.Color[3] = 1;
		export_state_ = D3D12_RESOURCE_STATE_RENDER_TARGET;
		if (FAILED(r_->dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d, export_state_, &clear, IID_PPV_ARGS(&export_))))
		{
			export_.Reset();
			return false;
		}
		for (unsigned i = 0; i < 2; ++i)
		{
			D3D12_RENDER_TARGET_VIEW_DESC rtv{};
			rtv.Format = d.Format; rtv.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2DARRAY;
			rtv.Texture2DArray.FirstArraySlice = i; rtv.Texture2DArray.ArraySize = 1;
			export_rtv_[i] = r_->rtv_cpu.alloc();
			r_->dev->CreateRenderTargetView(export_.Get(), &rtv, r_->rtv_cpu.at(export_rtv_[i]));
		}
		out_frame_ = UINT64_MAX;
		return true;
	}

	bool StereoViews::out_target(unsigned eye, D3D12_CPU_DESCRIPTOR_HANDLE &rtv)
	{
		if (!export_) return eye_target(eye, rtv);
		if (eye > 1) return false;
		r_->transition(export_.Get(), export_state_, D3D12_RESOURCE_STATE_RENDER_TARGET);
		rtv = r_->rtv_cpu.at(export_rtv_[eye]);
		return true;
	}

	void StereoViews::ensure_frame_clear()
	{
		// A pose change can expose pixels the game's reference camera didn't
		// draw. Never present an uncovered pixel from an earlier head pose.
		if (color_cleared_frame_ != r_->frame)
		{
			r_->ensure_open();
			const float black[4] = {0, 0, 0, 1};
			r_->list->ClearRenderTargetView(r_->rtv_cpu.at(rt_[0]), black, 0, nullptr);
			color_cleared_frame_ = r_->frame;
		}
		if (depth_cleared_frame_ != r_->frame)
		{
			r_->ensure_open();
			auto flags = D3D12_CLEAR_FLAG_DEPTH;
			if (depth_format_ == DXGI_FORMAT_D24_UNORM_S8_UINT) flags |= D3D12_CLEAR_FLAG_STENCIL;
			r_->list->ClearDepthStencilView(r_->dsv_cpu.at(ds_[0]), flags, 1, 0, 0, nullptr);
			depth_cleared_frame_ = r_->frame;
		}
	}

	void StereoViews::clear(const float *color, D3D12_CLEAR_FLAGS depth_flags, float depth, UINT8 stencil, UINT rect_count, const D3D12_RECT *rects)
	{
		if (!color_)
			return;
		std::vector<D3D12_RECT> scaled;
		if (rect_count == 1 && rects[0].left == 0 && rects[0].top == 0 &&
			rects[0].right == static_cast<LONG>(source_width_) && rects[0].bottom == static_cast<LONG>(source_height_))
		{
			rect_count = 0;
			rects = nullptr;
		}
		else if (rect_count)
		{
			scaled.reserve(rect_count);
			for (UINT i = 0; i < rect_count; ++i)
			{
				const auto &src = rects[i];
				scaled.push_back({
					static_cast<LONG>(src.left * width / source_width_),
					static_cast<LONG>(src.top * height / source_height_),
					static_cast<LONG>((src.right * width + source_width_ - 1) / source_width_),
					static_cast<LONG>((src.bottom * height + source_height_ - 1) / source_height_)
				});
			}
			rects = scaled.data();
		}
		if (producer.configured() && rect_count)
			ensure_frame_clear();
		if (color)
		{
			eye_list()->ClearRenderTargetView(r_->rtv_cpu.at(rt_[0]), color, rect_count, rects);
			if (!rect_count) color_cleared_frame_ = r_->frame;
		}
		if (depth_flags)
		{
			eye_list()->ClearDepthStencilView(r_->dsv_cpu.at(ds_[0]), depth_flags, depth, stencil, rect_count, rects);
			if (!rect_count && (depth_flags & D3D12_CLEAR_FLAG_DEPTH)) depth_cleared_frame_ = r_->frame;
		}
	}

	void StereoViews::set_viewport(float min_depth, float max_depth)
	{
		if (max_depth < min_depth)
			std::swap(min_depth, max_depth);
		const D3D12_VIEWPORT viewport{0, 0, static_cast<float>(width), static_cast<float>(height), min_depth, max_depth};
		const D3D12_RECT scissor{0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};
		r_->list->RSSetViewports(1, &viewport);
		r_->list->RSSetScissorRects(1, &scissor);
	}

	void StereoViews::bind(unsigned descriptor)
	{
		const auto rtv = r_->rtv_cpu.at(rt_[descriptor]);
		const auto dsv = r_->dsv_cpu.at(ds_[descriptor]);
		r_->list->OMSetRenderTargets(1, &rtv, FALSE, &dsv);
	}
	void StereoViews::bind(unsigned descriptor, const D3D12_CPU_DESCRIPTOR_HANDLE *more, unsigned count)
	{
		D3D12_CPU_DESCRIPTOR_HANDLE rtvs[4]{r_->rtv_cpu.at(rt_[descriptor])};
		for (unsigned i = 0; i < count && i < 3; ++i) rtvs[1 + i] = more[i];
		const auto dsv = r_->dsv_cpu.at(ds_[descriptor]);
		r_->list->OMSetRenderTargets(1 + (count < 3 ? count : 3), rtvs, FALSE, &dsv);
	}

	// A clear the game issues after eye draws are pending has to stay in order with them. Before any eye draw it
	// belongs with the frame-start clear and the scenery passes on the main list, which runs first.
	ID3D12GraphicsCommandList *StereoViews::eye_list() const
	{
		if (!r_->eye_enabled || !r_->eye_commands)
			return r_->list;
		++r_->eye_commands;
		return r_->eye();
	}

	bool StereoViews::eye_target(D3D12_CPU_DESCRIPTOR_HANDLE &rtv, D3D12_CPU_DESCRIPTOR_HANDLE &dsv) const
	{
		if (!color_ || !depth_) return false;
		rtv = r_->rtv_cpu.at(rt_[0]); dsv = r_->dsv_cpu.at(ds_[0]);
		return true;
	}

	static void save_bmp(const std::wstring &path, const uint8_t *data, const D3D12_SUBRESOURCE_FOOTPRINT &layout)
	{
		BITMAPINFOHEADER info{};
		info.biSize = sizeof info;
		info.biWidth = layout.Width;
		info.biHeight = -static_cast<LONG>(layout.Height);
		info.biPlanes = 1;
		info.biBitCount = 32;
		info.biSizeImage = layout.Width * layout.Height * 4;
		BITMAPFILEHEADER file{};
		file.bfType = 0x4d42;
		file.bfOffBits = sizeof file + sizeof info;
		file.bfSize = file.bfOffBits + info.biSizeImage;
		if (FILE *f = _wfopen(path.c_str(), L"wb"))
		{
			fwrite(&file, sizeof file, 1, f);
			fwrite(&info, sizeof info, 1, f);
			for (UINT y = 0; y < layout.Height; ++y)
				fwrite(data + SIZE_T(y) * layout.RowPitch, layout.Width * 4, 1, f);
			fclose(f);
		}
	}

	bool StereoViews::snapshot_eye(unsigned eye, Image &destination)
	{
		if (!color_ || eye > 1 || !destination.res) return false;
		const auto source = color_->GetDesc(), target = destination.res->GetDesc();
		if (source.Width != target.Width || source.Height != target.Height || source.Format != target.Format ||
			target.DepthOrArraySize != 1 || target.MipLevels != 1) return false;
		// transition flushes pending eye commands before reading their image. Subsequent eye work follows this copy.
		r_->transition(color_.Get(), color_state_, D3D12_RESOURCE_STATE_COPY_SOURCE);
		r_->transition(destination.res, destination.state, D3D12_RESOURCE_STATE_COPY_DEST);
		D3D12_TEXTURE_COPY_LOCATION from{}, to{};
		from.pResource = color_.Get(); from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX; from.SubresourceIndex = eye;
		to.pResource = destination.res; to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
		r_->list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
		r_->transition(color_.Get(), color_state_, D3D12_RESOURCE_STATE_RENDER_TARGET);
		return true;
	}

	bool StereoViews::copy_eye(unsigned eye, ID3D12Resource *colour, D3D12_RESOURCE_STATES &colour_state, ID3D12Resource *depth,
		D3D12_RESOURCE_STATES &depth_state)
	{
		if (!color_ || !depth_ || eye > 1 || (!depth && !colour)) return false;
		if (depth) {
			const auto d = depth->GetDesc();
			if (d.Width != width || d.Height != height || d.DepthOrArraySize != 1) return false;
		}
		if (colour) {
			const auto c = colour->GetDesc();
			if (c.Width != width || c.Height != height || c.DepthOrArraySize != 1) return false;
		}
		if (colour) r_->transition(color_.Get(), color_state_, D3D12_RESOURCE_STATE_COPY_SOURCE);
		auto eye_depth = D3D12_RESOURCE_STATE_DEPTH_WRITE;
		if (depth) r_->transition(depth_.Get(), eye_depth, D3D12_RESOURCE_STATE_COPY_SOURCE);
		if (colour) r_->transition(colour, colour_state, D3D12_RESOURCE_STATE_COPY_DEST);
		if (depth) r_->transition(depth, depth_state, D3D12_RESOURCE_STATE_COPY_DEST);
		D3D12_TEXTURE_COPY_LOCATION from{}, to{};
		from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
		to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX; to.SubresourceIndex = 0;
		if (colour) {
			from.pResource = color_.Get(); from.SubresourceIndex = eye;
			to.pResource = colour;
			r_->list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
		}
		if (depth) {
			from.pResource = depth_.Get(); from.SubresourceIndex = eye;   // plane 0 (depth) of this eye's slice
			to.pResource = depth; to.SubresourceIndex = 0;
			r_->list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
			r_->transition(depth_.Get(), eye_depth, D3D12_RESOURCE_STATE_DEPTH_WRITE);
		}
		if (colour) r_->transition(color_.Get(), color_state_, D3D12_RESOURCE_STATE_RENDER_TARGET);
		return true;
	}

	bool StereoViews::eye_target(unsigned eye, D3D12_CPU_DESCRIPTOR_HANDLE &rtv)
	{
		if (!color_ || eye > 1) return false;
		r_->transition(color_.Get(), color_state_, D3D12_RESOURCE_STATE_RENDER_TARGET);
		rtv = r_->rtv_cpu.at(rt_[eye + 1]);
		return true;
	}

#ifdef XI12_SCENE_DEBUG
    void StereoViews::capture_depth(const std::wstring &base)
    {
        if(!depth_ || !DeleteFileW((base+L"\\vr-capture-depth.flag").c_str())) return;
        const auto desc=depth_->GetDesc();
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout[2]{};UINT64 bytes=0;
        r_->dev->GetCopyableFootprints(&desc,0,2,0,layout,nullptr,nullptr,&bytes);
        // Plane zero contains depth for D16, D24S8 and D32; retain its native format in the file header.
        D3D12_RESOURCE_DESC buffer{};buffer.Dimension=D3D12_RESOURCE_DIMENSION_BUFFER;buffer.Width=bytes;
        buffer.Height=buffer.DepthOrArraySize=buffer.MipLevels=buffer.SampleDesc.Count=1;
        buffer.Layout=D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        const D3D12_HEAP_PROPERTIES heap{D3D12_HEAP_TYPE_READBACK};ComPtr<ID3D12Resource> readback;
        if(FAILED(r_->dev->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&buffer,
            D3D12_RESOURCE_STATE_COPY_DEST,nullptr,IID_PPV_ARGS(&readback)))) return;
        auto state=D3D12_RESOURCE_STATE_DEPTH_WRITE;
        r_->transition(depth_.Get(),state,D3D12_RESOURCE_STATE_COPY_SOURCE);
        for(UINT eye=0;eye<2;++eye) {
            D3D12_TEXTURE_COPY_LOCATION from{},to{};
            from.pResource=depth_.Get();from.Type=D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;from.SubresourceIndex=eye;
            to.pResource=readback.Get();to.Type=D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;to.PlacedFootprint=layout[eye];
            r_->list->CopyTextureRegion(&to,0,0,0,&from,nullptr);
        }
        r_->transition(depth_.Get(),state,D3D12_RESOURCE_STATE_DEPTH_WRITE);
        r_->wait(r_->submit());
        const D3D12_RANGE range{0,SIZE_T(bytes)};uint8_t *data=nullptr;
        if(FAILED(readback->Map(0,&range,reinterpret_cast<void **>(&data))))return;
        for(UINT eye=0;eye<2;++eye) {
            FILE *file=nullptr;
            if(!_wfopen_s(&file,(base+(eye?L"\\vr-right-depth.bin":L"\\vr-left-depth.bin")).c_str(),L"wb")) {
                const uint32_t header[]{0x44323158,1,UINT(desc.Width),desc.Height,UINT(depth_format_),
                    UINT(layout[eye].Footprint.Format),layout[eye].Footprint.RowPitch};
                fwrite(header,sizeof header,1,file);
                fwrite(data+layout[eye].Offset,layout[eye].Footprint.RowPitch,desc.Height,file);fclose(file);
            }
        }
        const D3D12_RANGE no_write{};readback->Unmap(0,&no_write);
    }
#endif
	void StereoViews::capture(ID3D12Resource *reference, D3D12_RESOURCE_STATES &reference_state)
	{
		if (!color_)
			return;
		// A test tool's request: its flag looked for at the first call and then only after a file was made or removed in
		// this folder (a file call every frame cost about 50 us), in the same frame as before. Without the watch: every frame.
		static HANDLE watch = nullptr;
		if (!watch)
			watch = FindFirstChangeNotificationW(dll_dir().c_str(), FALSE, FILE_NOTIFY_CHANGE_FILE_NAME);
		else if (watch != INVALID_HANDLE_VALUE)
		{
			if (WaitForSingleObject(watch, 0) != WAIT_OBJECT_0)
				return;
			FindNextChangeNotification(watch);   // (watching again first, so a flag made from here on is seen)
		}
		const auto base = dll_dir();
		const auto flag = base + L"\\vr-capture.flag";
		if (!DeleteFileW(flag.c_str()))
			return;

		// Diagnostic only. One explicit readback of both eyes, reference and UI layer.
		ID3D12Resource *shown = export_ && out_frame_ == r_->frame ? export_.Get() : color_.Get();   // (scaled: the headset's)
		auto &shown_state = shown == export_.Get() ? export_state_ : color_state_;
		const auto eyes = shown->GetDesc(), flat = reference->GetDesc();
		D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout[4]{};
        const UINT count=panel_ && panel_drawn_frame_==r_->frame ? 4:3;
		UINT64 eye_bytes = 0, total_bytes = 0;
		r_->dev->GetCopyableFootprints(&eyes, 0, 2, 0, layout, nullptr, nullptr, &eye_bytes);
		const UINT64 flat_offset = (eye_bytes + D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT - 1) & ~(UINT64(D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT) - 1);
		UINT64 flat_bytes = 0;
		r_->dev->GetCopyableFootprints(&flat, 0, 1, flat_offset, layout + 2, nullptr, nullptr, &flat_bytes);
		total_bytes = flat_offset + flat_bytes;
        if(count==4) {
            const auto panel=panel_->GetDesc();UINT64 bytes=0;
            const auto offset=(total_bytes+511)&~UINT64(511);
            r_->dev->GetCopyableFootprints(&panel,0,1,offset,layout+3,nullptr,nullptr,&bytes);
            total_bytes=offset+bytes;
        }
		D3D12_RESOURCE_DESC buffer{};
		buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
		buffer.Width = total_bytes;
		buffer.Height = buffer.DepthOrArraySize = buffer.MipLevels = buffer.SampleDesc.Count = 1;
		buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
		const D3D12_HEAP_PROPERTIES heap{D3D12_HEAP_TYPE_READBACK};
		ComPtr<ID3D12Resource> readback;
		if (FAILED(r_->dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback))))
			return;
		r_->transition(shown, shown_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
		r_->transition(reference, reference_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
        if(count==4)r_->transition(panel_.Get(),panel_state_,D3D12_RESOURCE_STATE_COPY_SOURCE);
		for (UINT i = 0; i < count; ++i)
		{
			D3D12_TEXTURE_COPY_LOCATION src{}, dst{};
			src.pResource = i < 2 ? shown : (i==2 ? reference:panel_.Get());
			src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
			src.SubresourceIndex = i < 2 ? i : 0;
			dst.pResource = readback.Get();
			dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
			dst.PlacedFootprint = layout[i];
			r_->list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
		}
		r_->transition(shown, shown_state, D3D12_RESOURCE_STATE_RENDER_TARGET);
        if(count==4)r_->transition(panel_.Get(),panel_state_,D3D12_RESOURCE_STATE_RENDER_TARGET);
		r_->wait(r_->submit());
		const D3D12_RANGE range{0, static_cast<SIZE_T>(total_bytes)};
		uint8_t *data = nullptr;
		if (SUCCEEDED(readback->Map(0, &range, reinterpret_cast<void **>(&data))))
		{
			const wchar_t *names[]{L"\\vr-left.bmp", L"\\vr-right.bmp", L"\\vr-reference.bmp",L"\\vr-ui.bmp"};
			for (UINT i = 0; i < count; ++i)
				save_bmp(base + names[i], data + layout[i].Offset, layout[i].Footprint);
			const D3D12_RANGE no_write{};
			readback->Unmap(0, &no_write);
		}
#ifdef XI12_SCENE_DEBUG
        capture_depth(base);
#endif
	}
}
