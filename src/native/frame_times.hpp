#pragma once
#include <Windows.h>
#include <d3d12.h>
#include <wrl/client.h>
#include <array>
#include <cstdint>
#include <cstdio>
#include <string>

namespace xi12::native {
// Allocated once only when enabled. No clock reads, file polls or storage when off.
class FrameTimes {
public:
    static constexpr size_t capacity=65536;
    // The game's light this frame: the zone light's first sample (direction, diffuse, the ambient DWORD) and how
    // many samples the frame had (0: no light, and the light columns stay empty).
    struct Light { float direction[3]{},diffuse[3]{}; uint32_t ambient=0,samples=0; };
    // The sun and moon's clock this frame (ZoneEnvironment's CelestialFrame): the last arc call's clock as the game
    // pushed it and as the arc routine got it (empty without a call), the smoothing (1 applied, 0 off, -1 unavailable),
    // the calls, those smoothed and those passed through while smoothing was on.
    struct Clock { int in=0,used=0,smooth=-1; uint32_t calls=0,smoothed=0,passed=0; };
    // Our renderer's CPU scopes this frame (HitchTimes, ms; they nest: uploads inside scenery count in both, the throttle
    // inside present): the scene snapshot, the registry, our scenery, our Present, texture uploads plus texture and
    // buffer creates, the GPU waits other than the present throttle (the allocator and upload rings, readbacks:
    // readback_wait_ms is their share) and the throttle. Set after the frame's Present (hitch_frame_end).
    struct Ours { float snapshot=0,registry=0,scenery=0,present=0,uploads=0,wait=0,throttle=0; bool set=false; };
    // cpu: game-thread CPU time (Windows' thread clock ticks every 15.6 ms: meaningful as a sum over many frames, not
    // per frame). readbacks: GPU readback waits this frame (each waits for all GPU work so far) and the time they took.
    // submits: ExecuteCommandLists calls after the last frame's Present submission up to this one's, itself included.
    // handoff: this frame's hand-off n to the look helper (0: none), the key to the helper's look-times.csv.
    struct Sample { uint64_t frame=0; int64_t qpc=0,interval=0,wall=0,cpu=0; uint64_t readbacks=0; double readback_us=0; Light light{}; Clock clock{};
                    uint32_t submits=0; uint64_t handoff=0; Ours ours{}; };
    explicit FrameTimes(const std::wstring &directory)
        : flag_(directory+L"\\frame-times.flag"), csv_(directory+L"\\frame-times.csv") {
        LARGE_INTEGER f;QueryPerformanceFrequency(&f);frequency_=f.QuadPart;
    }
    void start(uint64_t readbacks=0,double readback_us=0) {
        start_cpu_=cpu_ticks();LARGE_INTEGER q;QueryPerformanceCounter(&q);start_=q.QuadPart;
        start_readbacks_=readbacks;start_readback_us_=readback_us;
    }
    // GPU time of our owned scenery colour pass, the motion passes and the look helper's round trip
    // (from before the shared copies to the start of the frame's rest, after the queue's wait for the helper):
    // timestamps around each, resolved at the frame's last submit and read once that work has finished. Only exists
    // while the recorder is on. (ShadowBegin and ShadowEnd were the sun shadow map's that d3d8.dll once drew: nothing
    // marks them now, and their column, gpu_shadow_ms, stays empty for the readers that look it up.)
    // The frame's own points: FrameBegin, the first command of the frame's first submission (on
    // Renderer's pre list, which runs first in each); CutBegin, the cut's start (flat: before the motion passes; VR: after
    // the eyes' pending draws); InputsReady, the last command before the hand-off's Signal(inputs), and FrameEnd, the last
    // before the Present submit (both on the eye list when it has draws: it runs last in a submission); HandoffEnd, the
    // first command after the queue's wait for the helper (the pre list again). VR: EyeSceneryBegin/End around both eyes'
    // scenery and characters (on the main list, which runs before the eye list's pending draws); WindowEnd after the
    // window pass that takes the helper's result back (flat: into W; VR: into each eye). The rest go on the main list.
    enum GpuPoint : unsigned { ShadowBegin, ShadowEnd, ColorBegin, ColorEnd, MotionBegin, MotionEnd, HandoffBegin, HandoffEnd,
                               FrameBegin, CutBegin, InputsReady, FrameEnd, EyeSceneryBegin, EyeSceneryEnd, WindowEnd, GpuPoints };
    void gpu_init(ID3D12Device *device,ID3D12CommandQueue *queue) {
        const D3D12_QUERY_HEAP_DESC q{D3D12_QUERY_HEAP_TYPE_TIMESTAMP,gpu_slots*GpuPoints,0};
        D3D12_HEAP_PROPERTIES hp{};hp.Type=D3D12_HEAP_TYPE_READBACK;
        D3D12_RESOURCE_DESC bd{};bd.Dimension=D3D12_RESOURCE_DIMENSION_BUFFER;bd.Width=gpu_slots*GpuPoints*8;bd.Height=1;
        bd.DepthOrArraySize=1;bd.MipLevels=1;bd.SampleDesc.Count=1;bd.Layout=D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        UINT64 f=0;
        if(!device || !queue || FAILED(queue->GetTimestampFrequency(&f)) || !f || FAILED(device->CreateQueryHeap(&q,IID_PPV_ARGS(&gpu_heap_))) ||
           FAILED(device->CreateCommittedResource(&hp,D3D12_HEAP_FLAG_NONE,&bd,D3D12_RESOURCE_STATE_COPY_DEST,nullptr,IID_PPV_ARGS(&gpu_readback_)))) {
            gpu_heap_.Reset();gpu_readback_.Reset();return;
        }
        gpu_frequency_=f;
    }
    // Right after the Present submission of the frame before: the GPU marks from here on are this frame's.
    void gpu_frame(uint64_t frame) { frame_=frame;auto &slot=gpu_slots_[frame%gpu_slots];slot.frame=frame;slot.mask=0;slot.pending=false; }
    void gpu_mark(ID3D12GraphicsCommandList *list,GpuPoint point) {
        if(!gpu_heap_ || !list) return;
        list->EndQuery(gpu_heap_.Get(),D3D12_QUERY_TYPE_TIMESTAMP,UINT(frame_%gpu_slots)*GpuPoints+point);
        gpu_slots_[frame_%gpu_slots].mask|=1u<<point;
    }
    bool gpu() const { return gpu_heap_!=nullptr; }   // the GPU marks work (gpu_init succeeded)
    // A list opened: FrameBegin still to mark this frame.
    bool gpu_unbegun() const { return gpu_heap_ && !((gpu_slots_[frame_%gpu_slots].mask>>FrameBegin)&1); }
    // Before the frame's last submit (the one that signals fence_after_submit).
    void gpu_resolve(ID3D12GraphicsCommandList *list,uint64_t completed,uint64_t fence_after_submit) {
        if(!gpu_heap_ || !list) return;
        for(unsigned i=0;i<gpu_slots;++i) {
            auto &slot=gpu_slots_[i];
            if(!slot.pending || slot.fence>completed) continue;
            slot.pending=false;
            const D3D12_RANGE read{SIZE_T(i)*GpuPoints*8,SIZE_T(i+1)*GpuPoints*8},none{};void *ptr=nullptr;
            if(FAILED(gpu_readback_->Map(0,&read,&ptr))) continue;
            const auto *ticks=static_cast<const uint64_t *>(ptr)+size_t(i)*GpuPoints;
            const auto span=[&](unsigned a,unsigned b){return ((slot.mask>>a)&1) && ((slot.mask>>b)&1) && ticks[b]>=ticks[a]?
                double(ticks[b]-ticks[a])*1e6/double(gpu_frequency_):-1.;};
            gpu_ring_[slot.frame%capacity]={slot.frame,span(ShadowBegin,ShadowEnd),span(ColorBegin,ColorEnd),span(MotionBegin,MotionEnd),
                span(HandoffBegin,HandoffEnd),{float(span(FrameBegin,FrameEnd)),float(span(FrameBegin,CutBegin)),float(span(CutBegin,InputsReady)),
                float(span(InputsReady,HandoffEnd)),float(span(HandoffEnd,FrameEnd)),float(span(EyeSceneryBegin,EyeSceneryEnd)),
                float(span(HandoffEnd,WindowEnd))}};
            gpu_readback_->Unmap(0,&none);
        }
        auto &slot=gpu_slots_[frame_%gpu_slots];
        for(unsigned point=0,end;point<GpuPoints;point=end+1) {   // each run of marked points in one resolve
            for(end=point;end<GpuPoints && ((slot.mask>>end)&1);) ++end;
            if(end==point) continue;
            const UINT index=UINT(frame_%gpu_slots)*GpuPoints+point;
            list->ResolveQueryData(gpu_heap_.Get(),D3D12_QUERY_TYPE_TIMESTAMP,index,end-point,gpu_readback_.Get(),UINT64(index)*8);
        }
        slot.pending=slot.mask!=0;slot.fence=fence_after_submit;
    }
    // During the frame: the zone light (its first sample is kept, the rest counted) and, before the frame's submit, the
    // arc calls' clock. Both go into the frame's row at submitted.
    void light(const float (&direction)[3],const float (&diffuse)[3],uint32_t ambient) {
        if(!light_.samples++) {
            for(unsigned i=0;i<3;++i) { light_.direction[i]=direction[i]; light_.diffuse[i]=diffuse[i]; }
            light_.ambient=ambient;
        }
    }
    void clock(const Clock &c) { clock_=c; }
    void handoff(uint64_t n) { handoff_=n; }   // this frame's hand-off went (its n)
    void submitted(uint64_t frame,uint64_t readbacks=0,double readback_us=0,uint64_t submits=0) {
        LARGE_INTEGER q;QueryPerformanceCounter(&q);const auto cpu=cpu_ticks();
        if(start_ && previous_) append({frame,q.QuadPart,q.QuadPart-previous_,q.QuadPart-start_,cpu-start_cpu_,
            readbacks-start_readbacks_,readback_us-start_readback_us_,light_,clock_,uint32_t(submits-previous_submits_),handoff_});
        previous_=q.QuadPart;previous_submits_=submits;
        light_={}; clock_={}; handoff_=0;
    }
    // After the frame's Present: our CPU scopes into the row submitted() appended for it.
    void ours(uint64_t frame,const Ours &o) { auto &s=samples_[(next_+capacity-1)%capacity]; if(count_ && s.frame==frame) s.ours=o; }
    void poll(uint64_t frame) {
        if(frame%30 || GetFileAttributesW(flag_.c_str())==INVALID_FILE_ATTRIBUTES) return;
        if(dump()) DeleteFileW(flag_.c_str());
    }
    void append(Sample s) { samples_[next_]=s;next_=(next_+1)%capacity;if(count_<capacity) ++count_; }
    bool dump() const {
        FILE *f=_wfopen(csv_.c_str(),L"w");if(!f) return false;
        // Columns are only ever added at the end: the readers look them up by name.
        fprintf(f,"frame,qpc,qpc_frequency,interval_ms,frame_wall_ms,thread_cpu_ms,readback_waits,readback_wait_ms,gpu_shadow_ms,gpu_owned_color_ms,gpu_motion_ms,gpu_handoff_ms,"
            "light_x,light_y,light_z,light_r,light_g,light_b,ambient,light_samples,clock_in,clock_used,smooth,arc_calls,arc_smoothed,arc_passed,"
            "cpu_snapshot_ms,cpu_registry_ms,cpu_scenery_ms,cpu_present_ms,cpu_uploads_ms,cpu_wait_ms,cpu_throttle_ms,submits,"
            "gpu_frame_ms,gpu_precut_ms,gpu_cut_ms,gpu_wait_ms,gpu_post_ms,handoff_n,gpu_eye_scenery_ms,gpu_window_ms\n");
        const auto first=(next_+capacity-count_)%capacity;
        for(size_t n=0;n<count_;++n) {
            const auto &s=samples_[(first+n)%capacity];
            const auto &g=gpu_ring_[s.frame%capacity];const bool gpu=g.frame==s.frame;
            char shadow[32]="",color[32]="",motion[32]="",handoff[32]="",light[160]=",,,,,,",clock[32]=",";
            if(gpu && g.shadow_us>=0) snprintf(shadow,sizeof shadow,"%.6f",g.shadow_us/1000.);
            if(gpu && g.color_us>=0) snprintf(color,sizeof color,"%.6f",g.color_us/1000.);
            if(gpu && g.motion_us>=0) snprintf(motion,sizeof motion,"%.6f",g.motion_us/1000.);
            if(gpu && g.handoff_us>=0) snprintf(handoff,sizeof handoff,"%.6f",g.handoff_us/1000.);
            // %.9g: each float32 reads back to the same bits (the receive rule compares directions exactly).
            const auto &l=s.light;
            if(l.samples) snprintf(light,sizeof light,"%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%u",l.direction[0],l.direction[1],l.direction[2],
                l.diffuse[0],l.diffuse[1],l.diffuse[2],l.ambient);
            const auto &c=s.clock;
            if(c.calls) snprintf(clock,sizeof clock,"%d,%d",c.in,c.used);
            fprintf(f,"%llu,%lld,%lld,%.6f,%.6f,%.6f,%llu,%.6f,%s,%s,%s,%s,%s,%u,%s,%d,%u,%u,%u",s.frame,s.qpc,frequency_,s.interval*1000./frequency_,s.wall*1000./frequency_,s.cpu/10000.,
                s.readbacks,s.readback_us/1000.,shadow,color,motion,handoff,light,l.samples,clock,c.smooth,c.calls,c.smoothed,c.passed);
            const auto &o=s.ours;
            if(o.set) fprintf(f,",%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f",o.snapshot,o.registry,o.scenery,o.present,o.uploads,o.wait,o.throttle);
            else fputs(",,,,,,,",f);
            fprintf(f,",%u",s.submits);
            const auto span=[&](unsigned i){ if(gpu && g.frame_us[i]>=0) fprintf(f,",%.6f",g.frame_us[i]/1000.); else fputs(",",f); };
            for(unsigned i=0;i<5;++i) span(i);
            if(s.handoff) fprintf(f,",%llu",s.handoff); else fputs(",",f);
            span(5); span(6); fputs("\n",f);
        }
        const bool ok=!ferror(f);return fclose(f)==0 && ok;
    }
private:
    static int64_t cpu_ticks() {
        FILETIME creation,exit,kernel,user;
        if(!GetThreadTimes(GetCurrentThread(),&creation,&exit,&kernel,&user)) return 0;
        return int64_t((uint64_t(kernel.dwHighDateTime)<<32)|kernel.dwLowDateTime)+
            int64_t((uint64_t(user.dwHighDateTime)<<32)|user.dwLowDateTime);
    }
    static constexpr unsigned gpu_slots=16;
    struct GpuSlot { uint64_t frame=UINT64_MAX,fence=0; unsigned mask=0; bool pending=false; };
    // frame_us: FrameBegin to FrameEnd, to CutBegin, CutBegin to InputsReady, InputsReady to HandoffEnd (the queue's
    // wait for the helper), HandoffEnd to FrameEnd; VR's eye scenery; HandoffEnd to WindowEnd.
    struct GpuSample { uint64_t frame=UINT64_MAX; double shadow_us=-1,color_us=-1,motion_us=-1,handoff_us=-1; float frame_us[7]{-1,-1,-1,-1,-1,-1,-1}; };
    // Not `{}`: MSVC expands a braced array's 65536 elements one by one, in every file that includes this (10 s and
    // 9.8 GB per compile). Every member has its own initialiser, so they start the same.
    std::array<Sample,capacity> samples_;
    std::array<GpuSample,capacity> gpu_ring_;
    std::array<GpuSlot,gpu_slots> gpu_slots_{};
    Microsoft::WRL::ComPtr<ID3D12QueryHeap> gpu_heap_;
    Microsoft::WRL::ComPtr<ID3D12Resource> gpu_readback_;
    uint64_t frame_=0,gpu_frequency_=1;
    size_t next_=0,count_=0;
    int64_t frequency_=0,start_=0,start_cpu_=0,previous_=0;
    uint64_t start_readbacks_=0,previous_submits_=0,handoff_=0;double start_readback_us_=0;
    Light light_{}; Clock clock_{};
    std::wstring flag_,csv_;
};
}
