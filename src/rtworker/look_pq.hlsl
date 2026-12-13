// HDR10's own form of an HDR world's result, for NVIDIA's frame generation (look_protocol.hpp, between_pq): the result
// holds light gamma encoded (2.2), 1 at between_pq_white nits; this writes PQ of that light into R10G10B10A2. The
// renderer's window pass turns NVIDIA's made frames back the same way (look_passes.cpp, from_pq).
cbuffer Job : register(b0) { float white; };   // between_pq_white / 10000
Texture2D<float4> result : register(t0);
RWTexture2D<float4> pq : register(u0);

[numthreads(8, 8, 1)]
void main(uint2 p : SV_DispatchThreadID) {
    uint w, h;
    pq.GetDimensions(w, h);
    if (p.x >= w || p.y >= h)
        return;
    const float4 c = result[p];
    const float3 m = pow(pow(max(c.rgb, 0), 2.2) * white, 0.1593017578125);
    pq[p] = float4(pow((0.8359375 + 18.8515625 * m) / (1 + 18.6875 * m), 78.84375), c.a);
}
