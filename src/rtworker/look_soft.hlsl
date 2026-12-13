// Soft shadow edges. The sun pass, with our own sun and moon light, traces each pixel's one ray to the NEAREST
// blocker and, instead of taking the term off, writes the hard shadow and that blocker's distance (`shade`) and marks
// its 16 x 16 tile lit or shadowed (`tiles`). The four small programs here turn that into a soft edge the way a real
// sun makes one: crisp where the thing that casts is close (feet, wall bases), wider the farther it is, by the light's
// size (the sun's and the moon's real 0.53 degrees by default). Our own code from the published idea (percentage-closer
// soft shadows, Fernando 2005: a blocker search, a penumbra from similar triangles, a filter of that width); nothing
// is random, so the same picture every frame.
//
// `tidy`: the tiles emptied, before the sun pass.
// `spread`: a tile is an edge tile when both lit and shadowed traced pixels lie within the widest penumbra of it; only
// edge tiles are filtered.
// `across`: along the row, in edge tiles: the shadowed pixels' blocker distances within the widest penumbra, averaged
// on the same surface; from that distance the penumbra's half-width in pixels there; the hard shadow averaged over it
// (a tent, 13 taps).
// `down` (in `compose`): the same along the column on `across`'s result, then the picture: the colour less the term
// times the shadow. A pixel the sun pass did not trace is the colour as it is.
// `occlude_across`, and contact shading's step in `compose`: (look_sun.hlsl's `occlusion`): `shade` is one short ray's
// answer a pixel (how near its blocker is; the pixel's view distance), 64 different ways in every 8 x 8 block. The mean
// of the 64 around a pixel, on the same surface (the view distance within 3 %), is how closed-in the spot is: along the
// row first (into its own `crossed`), then down the column; that share (soft.z, fading out toward the distance soft.w)
// of the pixel's light other than the sun's (the colour less the term) is taken off the picture. soft.x 1: the shading
// alone on white, a check.
// The lamps' step in `compose`: lamp shadows (look_sun.hlsl's `lamps` with a lamp width): `shade` is the share of the
// lamps' light something blocks and, as its distance, the penumbra's width in units (so soft.x is 1); the term is the
// lamps' whole light. The same filter (its own `crossed` and edge tiles); then the light that is left is ADDED.
// `compose`: those last steps and light shafts' (below) in one pass, in that order, each
// on its own filter's pictures; between steps the picture is rounded to 8 bits exactly as the passes that once wrote
// it in turn stored it, so the result is the same to the bit.
//
// The same surface: a tap counts when its depth is where the receiver's own slope along the row or column puts it,
// within 2 %; a cut-out's or a character's pixel (marked: its sun depth negated) only with other marked pixels at its
// own depth.
Texture2D<float4> colour : register(t0);
Texture2D<float> depth : register(t1);        // the world depth as stored (near 0, far 1)
Texture2DArray<float4> sun_term : register(t2);
Texture2DArray<float> sun_depth : register(t3);    // negative on marked pixels
Texture2D<float2> shade : register(t4);       // x: 1 shadowed, 0 lit, -1 not traced; y: the nearest blocker's distance
Texture2D<float2> crossed : register(t5);     // `across`'s result
Texture2D<uint> tiles : register(t6);         // bit 0: a lit traced pixel in the tile; bit 1: a shadowed one
Texture2D<uint> edges : register(t7);         // 1: an edge tile
// `compose`'s other inputs: the lamps' whole light, their filter's `crossed` and edge tiles, contact shading's `crossed`,
// light shafts' walks.
Texture2D<float4> lamp_term : register(t8);
Texture2D<float2> lamp_crossed : register(t9);
Texture2D<uint> lamp_edges : register(t10);
Texture2D<float2> ao_crossed : register(t11);
Texture2DArray<float4> shaft_walks : register(t12);   // (0: the walks; 1: the lamps' halos)
RWTexture2D<float4> lit : register(u0);
RWTexture2D<float2> crossed_out : register(u1);
RWTexture2D<uint> tiles_out : register(u2);
RWTexture2D<uint> edges_out : register(u3);
// One step's constants (the root's for the programs that run alone; four of them for `compose`).
struct Step {
    float4 depth_map;   // P._43, P._34*P._33, P._34, one step of the world depth
    float4 size;        // width, height, 1/width, 1/height
    float4 soft;        // x: 2 tan(half the light's size); y: the widest half-width, pixels; z: the shadow's strength;
                        // w: unused
    float4 pixel;       // x, y: a pixel's width and height in the world at view distance 1
};
cbuffer job : register(b0) { Step job; };
// `compose`'s steps: mask bit 0 the picture to start from is the one written so far (else the colour); bits 1 to 4 the
// sun's, the lamps', contact shading's and light shafts' steps.
// The air (air_light): `air_fog` the game's fog colour, w ground mist's strength (0: none); `air_up` the world's up in the
// view's space, w how thick the air is against the start (1); `air_sun` the sun's or moon's colour, w the screen
// streaks' strength (0: none). `air` (path tracing) reads the result's size from mask.yz.
// `hdr`: an HDR world's dials (1: as the game draws it): x the sun's or moon's share on a lit surface, y the open sky.
cbuffer steps : register(b1) { Step sun_step, lamp_step, ao_step, shaft_step; uint4 mask; float4 air_fog, air_up, air_sun, hdr; };
#define SEARCH 12   // taps each way in the blocker search
#define TENT 6      // taps each way in the filter
float view_w(float d, Step s) { return s.depth_map.x / (d - s.depth_map.y); }
// The picture rounded to 8 bits and read back, as a pass's store to it and the next pass's load (R8G8B8A8_UNORM), the
// way the RTX 5090 stores it (measured: not the nearest step): the value cut to 12 bits after the point,
// then the nearest step, an exact half down; then that step's exact value.
static const float kUnorm8[256] = {0.0, 0.003921568859368563, 0.007843137718737125, 0.0117647061124444, 0.01568627543747425, 0.019607843831181526, 0.0235294122248888, 0.027450980618596077, 0.0313725508749485, 0.03529411926865578, 0.03921568766236305, 0.04313725605607033, 0.0470588244497776, 0.05098039284348488, 0.054901961237192154, 0.05882352963089943, 0.062745101749897, 0.06666667014360428, 0.07058823853731155, 0.07450980693101883, 0.0784313753247261, 0.08235294371843338, 0.08627451211214066, 0.09019608050584793, 0.0941176488995552, 0.09803921729326248, 0.10196078568696976, 0.10588235408067703, 0.10980392247438431, 0.11372549086809158, 0.11764705926179886, 0.12156862765550613, 0.125490203499794, 0.12941177189350128, 0.13333334028720856, 0.13725490868091583, 0.1411764770746231, 0.14509804546833038, 0.14901961386203766, 0.15294118225574493, 0.1568627506494522, 0.16078431904315948, 0.16470588743686676, 0.16862745583057404, 0.1725490242242813, 0.1764705926179886, 0.18039216101169586, 0.18431372940540314, 0.1882352977991104, 0.1921568661928177, 0.19607843458652496, 0.20000000298023224, 0.20392157137393951, 0.2078431397676468, 0.21176470816135406, 0.21568627655506134, 0.21960784494876862, 0.2235294133424759, 0.22745098173618317, 0.23137255012989044, 0.23529411852359772, 0.239215686917305, 0.24313725531101227, 0.24705882370471954, 0.250980406999588, 0.2549019753932953, 0.25882354378700256, 0.26274511218070984, 0.2666666805744171, 0.2705882489681244, 0.27450981736183167, 0.27843138575553894, 0.2823529541492462, 0.2862745225429535, 0.29019609093666077, 0.29411765933036804, 0.2980392277240753, 0.3019607961177826, 0.30588236451148987, 0.30980393290519714, 0.3137255012989044, 0.3176470696926117, 0.32156863808631897, 0.32549020648002625, 0.3294117748737335, 0.3333333432674408, 0.33725491166114807, 0.34117648005485535, 0.3450980484485626, 0.3490196168422699, 0.3529411852359772, 0.35686275362968445, 0.3607843220233917, 0.364705890417099, 0.3686274588108063, 0.37254902720451355, 0.3764705955982208, 0.3803921639919281, 0.3843137323856354, 0.38823530077934265, 0.3921568691730499, 0.3960784375667572, 0.4000000059604645, 0.40392157435417175, 0.40784314274787903, 0.4117647111415863, 0.4156862795352936, 0.41960784792900085, 0.42352941632270813, 0.4274509847164154, 0.4313725531101227, 0.43529412150382996, 0.43921568989753723, 0.4431372582912445, 0.4470588266849518, 0.45098039507865906, 0.45490196347236633, 0.4588235318660736, 0.4627451002597809, 0.46666666865348816, 0.47058823704719543, 0.4745098054409027, 0.47843137383461, 0.48235294222831726, 0.48627451062202454, 0.4901960790157318, 0.4941176474094391, 0.49803921580314636, 0.501960813999176, 0.5058823823928833, 0.5098039507865906, 0.5137255191802979, 0.5176470875740051, 0.5215686559677124, 0.5254902243614197, 0.529411792755127, 0.5333333611488342, 0.5372549295425415, 0.5411764979362488, 0.545098066329956, 0.5490196347236633, 0.5529412031173706, 0.5568627715110779, 0.5607843399047852, 0.5647059082984924, 0.5686274766921997, 0.572549045085907, 0.5764706134796143, 0.5803921818733215, 0.5843137502670288, 0.5882353186607361, 0.5921568870544434, 0.5960784554481506, 0.6000000238418579, 0.6039215922355652, 0.6078431606292725, 0.6117647290229797, 0.615686297416687, 0.6196078658103943, 0.6235294342041016, 0.6274510025978088, 0.6313725709915161, 0.6352941393852234, 0.6392157077789307, 0.6431372761726379, 0.6470588445663452, 0.6509804129600525, 0.6549019813537598, 0.658823549747467, 0.6627451181411743, 0.6666666865348816, 0.6705882549285889, 0.6745098233222961, 0.6784313917160034, 0.6823529601097107, 0.686274528503418, 0.6901960968971252, 0.6941176652908325, 0.6980392336845398, 0.7019608020782471, 0.7058823704719543, 0.7098039388656616, 0.7137255072593689, 0.7176470756530762, 0.7215686440467834, 0.7254902124404907, 0.729411780834198, 0.7333333492279053, 0.7372549176216125, 0.7411764860153198, 0.7450980544090271, 0.7490196228027344, 0.7529411911964417, 0.7568627595901489, 0.7607843279838562, 0.7647058963775635, 0.7686274647712708, 0.772549033164978, 0.7764706015586853, 0.7803921699523926, 0.7843137383460999, 0.7882353067398071, 0.7921568751335144, 0.7960784435272217, 0.800000011920929, 0.8039215803146362, 0.8078431487083435, 0.8117647171020508, 0.8156862854957581, 0.8196078538894653, 0.8235294222831726, 0.8274509906768799, 0.8313725590705872, 0.8352941274642944, 0.8392156958580017, 0.843137264251709, 0.8470588326454163, 0.8509804010391235, 0.8549019694328308, 0.8588235378265381, 0.8627451062202454, 0.8666666746139526, 0.8705882430076599, 0.8745098114013672, 0.8784313797950745, 0.8823529481887817, 0.886274516582489, 0.8901960849761963, 0.8941176533699036, 0.8980392217636108, 0.9019607901573181, 0.9058823585510254, 0.9098039269447327, 0.9137254953384399, 0.9176470637321472, 0.9215686321258545, 0.9254902005195618, 0.929411768913269, 0.9333333373069763, 0.9372549057006836, 0.9411764740943909, 0.9450980424880981, 0.9490196108818054, 0.9529411792755127, 0.95686274766922, 0.9607843160629272, 0.9647058844566345, 0.9686274528503418, 0.9725490212440491, 0.9764705896377563, 0.9803921580314636, 0.9843137264251709, 0.9882352948188782, 0.9921568632125854, 0.9960784316062927, 1.0};
float3 q8(float3 v) {
    const uint3 k = (uint3(saturate(v) * 4096) * 255 + 2047) >> 12;
    return float3(kUnorm8[k.x], kUnorm8[k.y], kUnorm8[k.z]);
}
// An HDR world (mask.w bit 1): the picture is float, and nothing is clipped at white or rounded to 8 bits.
float3 stored(float3 v) { return (mask.w & 2) ? max(v, 0) : q8(v); }
float3 top(float3 v) { return (mask.w & 2) ? max(v, 0) : saturate(v); }

[numthreads(8, 8, 1)]
void tidy(uint3 id : SV_DispatchThreadID) { tiles_out[id.xy] = 0; }

[numthreads(8, 8, 1)]
void spread(uint3 id : SV_DispatchThreadID) {
    const int2 count = int2(ceil(job.size.xy / 16));
    if (any(int2(id.xy) >= count)) return;
    const int reach = int(ceil(job.soft.y / 16));
    uint seen = 0;
    for (int y = -reach; y <= reach; ++y)
        for (int x = -reach; x <= reach; ++x)
            seen |= tiles[clamp(int2(id.xy) + int2(x, y), int2(0, 0), count - 1)];
    edges_out[id.xy] = seen == 3 ? 1u : 0u;
}

// The shadow at pixel `px` softened along `way` (one pixel across or down): `here` its hard (or already half-softened)
// shadow and blocker distance, read from `source`, by step `s`'s constants. Returns the softened shadow and the distance
// used.
float2 soften(Texture2D<float2> source, int2 px, int2 way, float2 here, Step s) {
    const int2 last = int2(s.size.xy) - 1;
    const float w = view_w(depth[px], s);
    const bool marked = sun_depth[uint3(px, 0)] < 0;
    // The receiver's slope along the way: the neighbour nearer in depth (not across an edge).
    const float before = view_w(depth[max(px - way, int2(0, 0))], s), after = view_w(depth[min(px + way, last)], s);
    const float slope = abs(after - w) < abs(w - before) ? after - w : w - before;
    // A pixel's length on the surface along the way, in the world.
    const float span = sqrt(pow(w * dot(s.pixel.xy, float2(way)), 2) + slope * slope);
    const float step = s.soft.y / SEARCH;
    float shadowed = here.x > 0 ? here.x : 0, distance = shadowed * here.y;
    for (int i = -SEARCH; i <= SEARCH; ++i) {
        if (i == 0) continue;
        const int offset = int(round(i * step));
        const int2 at = clamp(px + way * offset, int2(0, 0), last);
        const float2 t = source[at];
        const float there = view_w(depth[at], s);
        const bool same = marked ? sun_depth[uint3(at, 0)] < 0 && abs(there - w) <= 0.02 * w
                                 : sun_depth[uint3(at, 0)] >= 0 && abs(there - (w + slope * offset)) <= 0.02 * w;
        if (t.x > 0 && same) {
            shadowed += t.x;
            distance += t.x * t.y;
        }
    }
    if (shadowed <= 0) return float2(0, 0);   // no shadow along here
    distance /= shadowed;
    const float half_width = min(0.5 * distance * s.soft.x / max(span, 1e-6), s.soft.y);
    if (half_width < 0.75) return float2(max(here.x, 0), distance);   // narrower than a pixel and a half: as it is
    float sum = max(here.x, 0) * (TENT + 1), weight = TENT + 1;
    for (int k = -TENT; k <= TENT; ++k) {
        if (k == 0) continue;
        const int offset = int(round(k * half_width / TENT));
        const int2 at = clamp(px + way * offset, int2(0, 0), last);
        const float2 t = source[at];
        const float there = view_w(depth[at], s);
        const bool same = marked ? sun_depth[uint3(at, 0)] < 0 && abs(there - w) <= 0.02 * w
                                 : sun_depth[uint3(at, 0)] >= 0 && abs(there - (w + slope * offset)) <= 0.02 * w;
        if (t.x >= 0 && same) {
            const float tent = TENT + 1 - abs(k);
            sum += tent * t.x;
            weight += tent;
        }
    }
    return float2(sum / weight, distance);
}

[numthreads(8, 8, 1)]
void across(uint3 id : SV_DispatchThreadID) {
    if (id.x >= (uint)job.size.x || id.y >= (uint)job.size.y) return;
    const float2 here = shade[id.xy];   // (outside edge tiles the hard shadow goes through, for the column step's taps)
    crossed_out[id.xy] = here.x < 0 || !edges[id.xy >> 4] ? here : soften(shade, int2(id.xy), int2(1, 0), here, job);
}

// The mean of `source`'s first number over the 8 pixels around `px` along `way`, among those on its own surface.
float mean8(Texture2D<float2> source, int2 px, int2 way, float2 here, Step s) {
    const int2 last = int2(s.size.xy) - 1;
    float sum = 0, count = 0;
    for (int i = -4; i <= 3; ++i) {
        const float2 t = source[clamp(px + way * i, int2(0, 0), last)];
        if (t.x >= 0 && abs(t.y - here.y) <= 0.03 * here.y + 0.05) {
            sum += t.x;
            count += 1;
        }
    }
    return sum / max(count, 1);
}

[numthreads(8, 8, 1)]
void occlude_across(uint3 id : SV_DispatchThreadID) {
    if (id.x >= (uint)job.size.x || id.y >= (uint)job.size.y) return;
    const float2 here = shade[id.xy];
    crossed_out[id.xy] = here.x < 0 ? here : float2(mean8(shade, int2(id.xy), int2(1, 0), here, job), here.y);
}

// The air's last step (look_sun.hlsl's `shafts`): `shaft_walks` is the small picture of the walks through the air
// (x: the lit share times the walk's length over 300 units; y: the walk's length; z: the lit share of the ground mist
// along it; w: the screen streaks gathered there, laid on last by the tent alone, whatever the pixel's own distance:
// they lie over the picture). The pixel at `rp` (in the walks' own picture: a pixel's centre is its number and a half) takes a tent
// over the 4 x 4 low pixels around it, each weighed by how alike its walk's length is to this pixel's own.
// Ground mist first (air_fog.w, its strength; 0: none; never on the sky): height fog in the game's fog colour, densest
// from 3 units below the eye and a twentieth thinner each unit up, worked out exactly for this pixel's own distance;
// brighter toward the sun or moon by the share of the mist their light reaches (the walks'), so it lies dark under
// trees and roofs. Then light shafts: the light's colour times the lit air's length (a glow that fills up with it), by
// a forward-leaning haze, strongest looking toward the light. The step's depth_map.zw are 1/P._11 and 1/P._22,
// soft.xyz the way toward the light in the view's space, soft.w how far the haze leans forward (0 to 0.9), pixel.rgb
// the light's colour times the shafts' dial.
float3 air_light(float2 rp, float3 c, Step s) {
    const float d = depth[uint2(rp)];
    const float2 ndc = float2(2 * rp.x * s.size.z - 1, 1 - 2 * rp.y * s.size.w);
    const float3 v = float3(ndc.x * s.depth_map.z, ndc.y * s.depth_map.w, 1);   // the view ray, a unit of view distance
    const float walk = d < 1 ? min(view_w(d, s) * length(v), 300.0) : 300.0;
    const int2 small_last = (int2(s.size.xy) + 3) / 4 - 1;
    const float2 at = (rp - 2.5) / 4;   // this pixel among the low pixels' centres
    const int2 first = int2(floor(at)) - 1;
    float sum = 0, weight = 0, mist_lit = 0, streak = 0, tent = 0;
    float3 halo = 0;
    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x) {
            const int2 tap = first + int2(x, y);
            const float4 t = shaft_walks[uint3(clamp(tap, int2(0, 0), small_last), 0)];
            const float2 away = abs(float2(tap) - at);
            const float w = max(2 - away.x, 0) * max(2 - away.y, 0) / (1 + abs(t.y - walk) / (0.1 * walk + 1));
            sum += w * t.x;
            mist_lit += w * t.z;
            weight += w;
            if (mask.w & 1) halo += w * shaft_walks[uint3(clamp(tap, int2(0, 0), small_last), 1)].rgb;
            streak += max(2 - away.x, 0) * max(2 - away.y, 0) * t.w;
            tent += max(2 - away.x, 0) * max(2 - away.y, 0);
        }
    if (weight <= 0) return c;
    const float g = s.soft.w, cosine = dot(normalize(v), s.soft.xyz);
    if (air_fog.w > 0 && d < 1) {
        const float far = view_w(d, s) * length(v);
        const float k = 0.05, h0 = 3, dh = dot(normalize(v), air_up.xyz) * far, h1 = h0 + dh;
        const float mean = abs(k * dh) > 1e-3 ? (exp(-k * h0) - exp(-k * h1)) / (k * dh) : exp(-k * h0);
        const float amount = 1 - exp(-0.012 * air_up.w * far * min(mean, 50.0));
        const float toward = 0.25 * (1 - 0.36) / pow(max(1.36 - 1.2 * cosine, 1e-4), 1.5);   // (Henyey-Greenstein, g 0.6)
        c = lerp(c, top(air_fog.rgb + air_sun.rgb * (toward * mist_lit / weight)), saturate(amount * air_fog.w));
    }
    // (1 toward the light, a fifth of that across it and behind.)
    const float lean = 0.2 + 0.8 * (1 - g) * (1 - g) * (1 - g) / pow(max(1 + g * g - 2 * g * cosine, 1e-4), 1.5);
    // The lit air's glow by its length: half of it within about 55 units, all of it by 300 (at the start's thickness).
    const float air = 1 - exp(-(sum / weight) * (300.0 / 80) * air_up.w);
    c = top(c + s.pixel.rgb * (air * lean));
    // The lamps' halos (the walk's second picture; mask.w's bit 0: there are some), more in thick air and in ground mist.
    c = top(c + halo / weight * (air_up.w * (1 + 2 * air_fog.w)));
    if (air_sun.w > 0 && tent > 0) c = top(c + air_sun.rgb * (air_sun.w * streak / tent));
    return c;
}

// The picture's last steps in one pass (see the top): the sun's shadow down the columns, the lamps' light, contact
// shading, light shafts, each where its step is on, rounded to 8 bits after each as its own pass once stored it.
[numthreads(8, 8, 1)]
void compose(uint3 id : SV_DispatchThreadID) {
    if (id.x >= (uint)sun_step.size.x || id.y >= (uint)sun_step.size.y) return;
    const float4 c = colour[id.xy];
    float4 p = (mask.x & 1) ? lit[id.xy] : c;
    if (mask.x & 2) {   // the sun's: a pixel the sun pass did not trace is the colour as it is
        const float2 here = crossed[id.xy];
        if (here.x >= 0) {
            float shadow = here.x;
            if (edges[id.xy >> 4])
                shadow = soften(crossed, int2(id.xy), int2(0, 1), here, sun_step).x;
            // (the share at the sun's dial, less the shadow's)
            p.rgb = stored(c.rgb + sun_term[uint3(id.xy, 0)].rgb * (hdr.x - 1 - hdr.x * sun_step.soft.z * shadow));
        } else if (hdr.y != 1 && depth[id.xy] >= 1)   // the open sky (nothing drawn there) at its dial
            p.rgb = stored(c.rgb * hdr.y);
    }
    if (mask.x & 4) {   // the lamps': where no lamp lights, the picture as it is
        const float2 here = lamp_crossed[id.xy];
        if (here.x >= 0) {
            float shadow = here.x;
            if (lamp_edges[id.xy >> 4])
                shadow = soften(lamp_crossed, int2(id.xy), int2(0, 1), here, lamp_step).x;
            p.rgb = stored(p.rgb + lamp_term[id.xy].rgb * (1 - lamp_step.soft.z * shadow));
        }
    }
    if (mask.x & 8) {   // contact shading's: where no ray went, the picture as it is
        const float2 here = ao_crossed[id.xy];
        if (here.x >= 0) {
            const float amount = ao_step.soft.z * mean8(ao_crossed, int2(id.xy), int2(0, 1), here, ao_step) *
                                 saturate(3 * (1 - here.y / ao_step.soft.w));
            if (ao_step.soft.x > 0.5)
                p.rgb = q8(float3(1 - amount, 1 - amount, 1 - amount));
            else {
                const float3 other = max(c.rgb - sun_term[uint3(id.xy, 0)].rgb, 0);
                p.rgb = stored(p.rgb - other * amount);
            }
        }
    }
    if (mask.x & 16)   // the air's: ground mist, light shafts
        p.rgb = air_light(float2(id.xy) + 0.5, p.rgb, shaft_step);
    lit[id.xy] = p;
}

// Path tracing: the air laid over the picture before the upscaler (`lit` here: the traced picture, its effects in it,
// before Ray Reconstruction, or our grain remover's before FSR; mask.yz its size, the render size), since the sun pass
// and its `compose` do not run there. The walks and the depth are at that size too (shaft_step.size).
[numthreads(8, 8, 1)]
void air(uint3 id : SV_DispatchThreadID) {
    if (id.x >= mask.y || id.y >= mask.z) return;
    float4 p = lit[id.xy];
    p.rgb = air_light((float2(id.xy) + 0.5) * shaft_step.size.xy / float2(mask.yz), p.rgb, shaft_step);
    lit[id.xy] = p;
}
