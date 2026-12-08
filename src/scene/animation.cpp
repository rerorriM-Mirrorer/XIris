#include "animation.hpp"
#include <algorithm>
#include <cmath>
namespace xi12::scene {
namespace {
using Mat = std::array<float, 16>;
using Row = std::array<float, 13>;
template <class T> T read(const Bytes &b, size_t offset) {
    if (offset + sizeof(T) > b.size())
        throw std::runtime_error("Motion sample outside owned clip");
    T v;
    std::memcpy(&v, b.data() + offset, sizeof v);
    return v;
}
namespace motion {
using Pose = std::array<float, 10>;
struct Node {
    uint32_t layer;
    float time, weight, amount, next;
    const Bytes *clip;
};
struct Sample {
    std::vector<uint8_t> mask;
    std::vector<Node> nodes;
};
static Pose identity() { return {0, 0, 0, 1, 0, 0, 0, 1, 1, 1}; }
// The native helper does sign-corrected linear mixing without normalization.
// Its inverse weight is stored as float, unlike the Vec3 path below. Preserve
// those observed x87 rounding points for the original-output comparison.
static void qlerp(float *out, const float *a, const float *b, float t) {
    if (t == 1) {
        std::copy_n(b, 4, out);
        return;
    }
    double dot = double(a[3]) * b[3];
    for (int i = 2; i >= 0; i--)
        dot += double(a[i]) * b[i];
    float inv = float(1.0 - double(t));
    float q[4];
    for (int i = 0; i < 4; i++)
        q[i] = float(double(inv) * a[i] + double(t) * (dot < 0 ? -b[i] : b[i]));
    std::copy_n(q, 4, out);
}
static float lerp(float a, float b, float t) { return float(double(b) * t + double(a) * (1.0 - double(t))); }
static bool track(Pose &out, const Bytes &clip, uint32_t index, uint32_t bone, uint32_t layer, float time,
                  float weight, bool live) {
    const size_t t = 0x3a + index * 84;
    const int frame = int(time);
    const float fraction = float(double(time) - frame);
    bool absent = false;
    for (unsigned i = 0; i < 4; i++)
        absent |= int32_t(read<uint32_t>(clip, t + 4 + i * 4)) < 0;
    if (layer && absent) {
        if (layer < 5) {
            auto base = identity();
            if (live) {
                qlerp(out.data(), out.data(), base.data(), weight);
                for (int i = 4; i < 10; i++)
                    out[i] = lerp(out[i], base[i], weight);
                if (!bone)
                    for (int i = 7; i < 10; i++)
                        out[i] = 1;
            } else
                out = base;
        }
        return false;
    }
    float a[4], b[4];
    for (unsigned i = 0; i < 4; i++) {
        auto k = read<uint32_t>(clip, t + 4 + i * 4) & 0x7fffffff;
        size_t p = k ? 0x3a + (k + frame) * 4 : t + 20 + i * 4;
        a[i] = read<float>(clip, p);
        b[i] = k ? read<float>(clip, p + 4) : a[i];
    }
    Pose sampled{};
    qlerp(sampled.data(), a, b, fraction);
    const bool missing_translation = !live && layer && int32_t(read<uint32_t>(clip, t + 36)) < 0;
    for (unsigned i = 0; i < 6; i++) {
        const unsigned offset = i < 3 ? 36 + i * 4 : 60 + (i - 3) * 4,
                       constant = i < 3 ? 48 + i * 4 : 72 + (i - 3) * 4;
        auto k = read<uint32_t>(clip, t + offset) & 0x7fffffff;
        size_t p = k ? 0x3a + (k + frame) * 4 : t + constant;
        const float first = read<float>(clip, p),
                    delta = k ? float(double(read<float>(clip, p + 4)) - first) : 0;
        sampled[4 + i] = float(double(fraction) * delta + first);
    }
    if (missing_translation)
        for (int i = 4; i < 7; i++)
            sampled[i] = 0;
    if (!bone)
        for (int i = 7; i < 10; i++)
            sampled[i] = 1;
    if (live) {
        qlerp(out.data(), out.data(), sampled.data(), weight);
        for (int i = 4; i < 10; i++)
            out[i] = lerp(out[i], sampled[i], weight);
        if (!bone)
            for (int i = 7; i < 10; i++)
                out[i] = 1;
    } else
        out = sampled;
    return !missing_translation;
}
static void slot(const Sample &s, unsigned layer, std::vector<Pose> &pose, std::vector<uint8_t> &mask) {
    bool first = true;
    for (const auto &n : s.nodes) {
        if (n.layer != layer)
            continue;
        // The motion sample (vtable +0x38): the first node of a blend slot (5 and 6) samples at full weight.
        const float weight = first && layer >= 5 ? 1.f : n.weight;
        first = false;
        if (n.next != 1 && bool(n.clip) && weight >= 0.0001f) {
            const auto tracks = read<uint16_t>(*n.clip, 0x32);
            for (unsigned k = 0; k < tracks; k++) {
                auto bone = read<uint32_t>(*n.clip, 0x3a + k * 84);
                if (bone >= pose.size())
                    throw std::runtime_error("bone index");
                auto &m = mask[bone];
                if (!(m & 128) || (m & 64))
                    continue;
                if ((m & 63) == 0) {
                    if (track(pose[bone], *n.clip, k, bone, layer, n.time, weight, false))
                        m |= 1;
                } else if ((m & 63) == 1)
                    track(pose[bone], *n.clip, k, bone, layer, n.time, weight, true);
            }
        }
    }
}
// The game's MotionQueue_UpdateAllChannels (0x1001A430 in build 0x6A7297F5): the five base slots 4..0 sampled
// into one pose, slot 0 winning; then the two blend slots 5 and 6, each sampled on its own and mixed into the bones
// it touched by the slot's weight, which every node of the slot folds in as amount (+0x1C) times weight (+0x10).
static std::vector<Pose> evaluate(const Sample &s) {
    std::vector<Pose> pose(s.mask.size(), identity());
    auto mask = s.mask;
    const auto present = [&](unsigned layer) {
        return std::any_of(s.nodes.begin(), s.nodes.end(), [&](const Node &n) { return n.layer == layer; });
    };
    for (int layer = 4; layer >= 0; layer--)
        if (present(unsigned(layer))) {
            slot(s, unsigned(layer), pose, mask);
            for (auto &m : mask)
                if (m & 63)
                    m |= 64;
        }
    for (unsigned layer = 5; layer < 7; layer++) {
        if (!present(layer))
            continue;
        float weight = 0;
        for (const auto &n : s.nodes)
            if (n.layer == layer)
                weight = float(double(n.amount) * n.weight + (1.0 - double(n.weight)) * weight);
        for (auto &m : mask)
            m &= 128;
        std::vector<Pose> blend(pose.size(), identity());
        slot(s, layer, blend, mask);
        for (size_t bone = 0; bone < pose.size(); ++bone)
            if ((mask[bone] & 128) && (mask[bone] & 63)) {
                qlerp(pose[bone].data(), pose[bone].data(), blend[bone].data(), weight);
                for (int i = 4; i < 10; i++)
                    pose[bone][i] = lerp(pose[bone][i], blend[bone][i], weight);
            }
    }
    return pose;
}

} // namespace motion
static Mat identity() {
    Mat a{};
    a[0] = a[5] = a[10] = a[15] = 1;
    return a;
}
static Mat multiply(const Mat &a, const Mat &b) {
    static constexpr int order[4][4] = {{2, 1, 0, 3}, {1, 2, 0, 3}, {2, 0, 3, 1}, {0, 3, 2, 1}};
    Mat out{};
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++) {
            double sum = double(a[r * 4 + order[r][0]]) * b[order[r][0] * 4 + c];
            for (int j = 1; j < 4; j++)
                sum += double(a[r * 4 + order[r][j]]) * b[order[r][j] * 4 + c];
            out[r * 4 + c] = float(sum);
        }
    return out;
}
static Mat rotation(const Row &q) {
    double xx = double(q[0]) * q[0], yy = double(q[1]) * q[1], zz = double(q[2]) * q[2],
           xy = double(q[1]) * q[0], zw = double(q[2]) * q[3];
    float yz = float(double(q[2]) * q[1]), xz = float(double(q[2]) * q[0]), yw = float(double(q[1]) * q[3]),
          xw = float(double(q[3]) * q[0]);
    auto m = identity();
    m[0] = float(1 - 2 * (zz + yy));
    m[1] = float(2 * (zw + xy));
    m[2] = float(2 * (double(xz) - yw));
    m[4] = float(2 * (xy - zw));
    m[5] = float(1 - 2 * (zz + xx));
    m[6] = float(2 * (double(xw) + yz));
    m[8] = float(2 * (double(yw) + xz));
    m[9] = float(2 * (double(yz) - xw));
    m[10] = float(1 - 2 * (yy + xx));
    return m;
}
static void bind(std::vector<Row> &rows, const RigData &rig) {
    for (unsigned i = 0; i < rig.bones; i++) {
        auto &a = rows[i];
        float b[4];
        for (int j = 0; j < 4; j++)
            b[j] = read<float>(rig.bind, i * 30 + 2 + j * 4);
        const double crossx = double(a[1]) * b[2] - double(b[1]) * a[2],
                     crossy = double(b[0]) * a[2] - double(a[0]) * b[2];
        const float crossz = float(double(b[1]) * a[0] - double(a[1]) * b[0]);
        float q[4];
        q[0] = float((double(b[3]) * a[0] + double(b[0]) * a[3]) + crossx);
        q[1] = float((double(b[1]) * a[3] + double(b[3]) * a[1]) + crossy);
        q[2] = float((double(b[3]) * a[2] + double(b[2]) * a[3]) + crossz);
        q[3] =
            float(double(b[3]) * a[3] - ((double(b[0]) * a[0] + double(b[1]) * a[1]) + double(b[2]) * a[2]));
        double norm = 0;
        for (int j = 0; j < 4; j++)
            norm += double(q[j]) * q[j];
        double inv = norm > 0 ? 1 / std::sqrt(norm) : 1;
        for (int j = 0; j < 4; j++)
            a[j] = float(inv * q[j]);
        for (int j = 0; j < 3; j++)
            a[j + 4] = float(double(read<float>(rig.bind, i * 30 + 18 + j * 4)) + a[j + 4]);
        if (!i) {
            uint32_t bits = 0x4096cbe4;
            float angle;
            std::memcpy(&angle, &bits, 4);
            float sn = float(std::sin(double(angle))), cs = float(std::cos(double(angle)));
            float x = a[4], z = a[6];
            a[4] = float(double(sn) * z + double(cs) * x);
            a[6] = float(double(cs) * z + double(-sn) * x);
        }
    }
}
} // namespace

std::array<float, 16> animation_body_root(const Animation &input) {
    auto m = identity();
    for (int j = 0; j < 3; j++)
        m[j * 5] = input.scale[j];
    for (int axis = 0; axis < 3; axis++) {
        auto r = identity();
        float sn = float(std::sin(double(input.direction[axis]))),
              cs = float(std::cos(double(input.direction[axis])));
        if (axis == 0) {
            r[5] = r[10] = cs;
            r[6] = sn;
            r[9] = -sn;
        }
        if (axis == 1) {
            r[0] = r[10] = cs;
            r[2] = -sn;
            r[8] = sn;
        }
        if (axis == 2) {
            r[0] = r[5] = cs;
            r[1] = sn;
            r[4] = -sn;
        }
        m = multiply(m, r);
    }
    for (int j = 0; j < 3; j++)
        m[12 + j] = input.position[j];
    return m;
}

static std::vector<motion::Pose> sample_local(const AnimationData &input) {
    motion::Sample sample;
    sample.mask = input.mask;
    for (const auto &node : input.nodes) {
        const auto &n = node.state;
        sample.nodes.push_back(
            {n.layer, n.time, n.weight, n.amount, n.next, node.clip ? &node.clip->bytes : nullptr});
    }
    return motion::evaluate(sample);
}

namespace look {
using V3 = std::array<float, 3>;
using Q = std::array<float, 4>;
static float dot(const V3 &a, const V3 &b) { return float(double(a[0]) * b[0] + double(a[1]) * b[1] + double(a[2]) * b[2]); }
static V3 sub(const V3 &a, const V3 &b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
static V3 cross(const V3 &a, const V3 &b) {
    return {float(double(b[2]) * a[1] - double(a[2]) * b[1]), float(double(a[2]) * b[0] - double(b[2]) * a[0]),
            float(double(a[0]) * b[1] - double(b[0]) * a[1])};
}
// 0x100274C0: a zero vector is multiplied by 9999999 (stays zero).
static void normalize(V3 &v) {
    const double length = std::sqrt(double(v[0]) * v[0] + double(v[1]) * v[1] + double(v[2]) * v[2]);
    const double f = length == 0 ? 9999999.0 : 1.0 / length;
    for (auto &x : v) x = float(f * x);
}
// An attach point: its offset through the bone matrix as the palette holds it at that moment (0x1002A790).
static V3 point(const float *offset, const Mat &bone) {
    V3 out;
    for (int c = 0; c < 3; ++c)
        out[c] = float(double(offset[0]) * bone[c] + double(offset[1]) * bone[4 + c] + double(offset[2]) * bone[8 + c] + bone[12 + c]);
    return out;
}
static V3 normal(const V3 &v, const Mat &m) { // row vector times the 3x3 part (0x100282D0)
    V3 out;
    for (int c = 0; c < 3; ++c) out[c] = float(double(v[0]) * m[c] + double(v[1]) * m[4 + c] + double(v[2]) * m[8 + c]);
    return out;
}
static Q multiply(const Q &a, const Q &b) { // 0x10032B60 with this = a
    return {float(double(b[0]) * a[3] + double(b[3]) * a[0] + (double(a[1]) * b[2] - double(b[1]) * a[2])),
            float(double(b[3]) * a[1] + double(b[1]) * a[3] + (double(b[0]) * a[2] - double(a[0]) * b[2])),
            float(double(b[2]) * a[3] + double(b[3]) * a[2] + (double(b[1]) * a[0] - double(a[1]) * b[0])),
            float(double(b[3]) * a[3] - (double(b[2]) * a[2] + double(b[1]) * a[1] + double(b[0]) * a[0]))};
}
static Q conjugate(Q q) { q[0] = -q[0]; q[1] = -q[1]; q[2] = -q[2]; return q; }
static Mat matrix(const Q &q) { // 0x10032FF0, the same arithmetic as the compose step
    Row r{};
    std::copy(q.begin(), q.end(), r.begin());
    return rotation(r);
}
static Q quaternion(const Mat &m) { // 0x10032E80, on the palette matrix as given (unnormalised when scaled)
    const double trace = double(m[0]) + m[5] + m[10];
    Q q{};
    if (trace > 0) {
        double s = std::sqrt(trace + m[15]);
        q[3] = float(s * .5);
        s = .5 / s;
        q[0] = float((double(m[6]) - m[9]) * s);
        q[1] = float((double(m[8]) - m[2]) * s);
        q[2] = float((double(m[1]) - m[4]) * s);
        return q;
    }
    static constexpr int next[3]{1, 2, 0};
    int i = m[0] < m[5] ? 1 : 0;
    if (m[i * 5] < m[10]) i = 2;
    const int j = next[i], k = next[j];
    double s = std::sqrt(double(m[i * 5]) - (double(m[k * 5]) + m[j * 5]) + 1.0);
    q[i] = float(s * .5);
    s = .5 / s;
    q[3] = float((double(m[j * 4 + k]) - m[k * 4 + j]) * s);
    q[j] = float((double(m[j * 4 + i]) + m[i * 4 + j]) * s);
    q[k] = float((double(m[k * 4 + i]) + m[i * 4 + k]) * s);
    return q;
}
// 0x10033370: the arc from a to b, scaled by the weight.
static Q arc(const V3 &a, const V3 &b, float weight) {
    const double angle = std::acos((std::max)(-1.0, (std::min)(1.0, double(dot(a, b)))));
    const double half = angle * weight * .5;
    const float s = float(std::sin(half));
    auto axis = cross(a, b);
    normalize(axis);
    return {axis[0] * s, axis[1] * s, axis[2] * s, float(std::cos(double(float(half))))};
}
// 0x1002B150: keep the look direction inside the skeleton's ellipse, in a look-at frame along `forward`
// (D3DXMatrixLookAtLH from the origin with up (0, 1, 0); its inverse is the transpose).
static V3 clamp(const V3 &forward, const V3 &direction, const float *limits) {
    V3 z = forward;
    normalize(z);
    V3 x{z[2], 0, -z[0]}; // cross((0, 1, 0), z)
    normalize(x);
    const V3 y = cross(z, x);
    V3 v{dot(direction, x), dot(direction, y), dot(direction, z)};
    for (auto &c : v) c = float(double(c) * 2.0);
    const float a = limits[0] == 0 ? 0.001f : limits[0], b = limits[1] == 0 ? 0.001f : limits[1];
    const bool wide = a <= b;
    const double r = wide ? b : a;
    const float ratio = wide ? float(double(b) / a) : float(double(a) / b);
    if (wide) v[0] = float(double(v[0]) * ratio);
    else v[1] = float(double(v[1]) * ratio);
    double px, py;
    if (v[2] > 0 || std::isnan(v[2])) {
        const double inv = 1.0 / v[2];
        px = inv * limits[2] * v[0];
        py = double(float(inv)) * limits[2] * v[1];
    } else {
        px = double(v[0]) * limits[2] * 100.0;
        py = double(v[1]) * limits[2] * 100.0;
    }
    if (!(r < std::sqrt(px * px + py * py))) return direction;
    const double theta = std::atan2(py, px);
    V3 o{float(std::cos(theta) * r), float(std::sin(theta) * r), limits[2]};
    if (wide) o[0] = float(double(o[0]) / ratio);
    else o[1] = float(double(o[1]) / ratio);
    V3 out;
    for (int c = 0; c < 3; ++c) out[c] = float(double(o[0]) * x[c] + double(o[1]) * y[c] + double(o[2]) * z[c]);
    normalize(out);
    return out;
}
static bool one_bone(uint32_t status) {
    return status == 5 || status == 0x55 || status == 0x2f || status == 0x30 || (status >= 0x3f && status <= 0x53);
}
// 0x1002AC70, between the partial compose (bones up to the later turned bone) and the recompose from the earlier one.
static void turn(const LookInput &in, const RigData &rig, const std::vector<Mat> &matrices, std::vector<Row> &rows, float *eased_out) {
    const V3 p3 = point(in.offset[0], matrices[in.bone[0]]);
    V3 p4 = point(in.offset[1], matrices[in.bone[1]]);
    if (in.status == 5 || in.status == 0x55) p4[1] = float(double(p4[1]) - 1.0);
    V3 forward = sub(p4, p3);
    normalize(forward);
    V3 eased = sub(V3{in.eased[0], in.eased[1], in.eased[2]}, p3);
    const float distance = float(std::sqrt(double(dot(eased, eased))));
    normalize(eased);
    V3 target = sub(V3{in.target[0], in.target[1], in.target[2]}, p3);
    normalize(target);
    // 1/32 of the way to the target per frame step, keeping the distance (0x10014CF0: at least one step). With XIris's
    // timing the steps are 60ths with fractions, eased as its smooth motion eases the game's own head turn: ceil(s / 1.05)
    // passes of 1 - (31/32)^(s / passes) each (game_smooth.cpp); whole steps up to 20 are the game's own passes of 1/32.
    const double s = in.steps > 0 ? double(in.steps) : 0.0;
    const unsigned passes = unsigned(std::ceil(s / 1.05));
    const double t = passes ? 1.0 - std::pow(.96875, s / passes) : 0.0;
    for (unsigned n = 0; n < passes; ++n) {
        for (int c = 0; c < 3; ++c) eased[c] = float((1.0 - t) * eased[c] + t * target[c]);
        normalize(eased);
    }
    V3 direction = eased;
    if (eased_out)
        for (int c = 0; c < 3; ++c) eased_out[c] = float(double(eased[c]) * distance + p3[c]);
    const unsigned bones = one_bone(in.status) ? 1 : 2;
    Q turns[2]{{0, 0, 0, 1}, {0, 0, 0, 1}};
    for (unsigned i = 0; i < bones; ++i) {
        const float *limit = in.limits[i];
        if (limit[0] == 0 && limit[1] == 0) continue;
        turns[i] = arc(forward, clamp(forward, direction, limit), in.weight);
        direction = normal(direction, matrix(conjugate(turns[i]))); // what is left goes on to the next bone
    }
    for (unsigned i = 0; i < bones; ++i) {
        const float *limit = in.limits[i];
        if (limit[0] == 0 && limit[1] == 0) continue;
        const unsigned bone = in.bone[i ? 2 : 0], parent = rig.bind[bone * 30];
        const Q up = quaternion(matrices[parent]);
        const Q local = multiply(multiply(conjugate(up), turns[i]), up);
        const Q q = multiply(local, Q{rows[bone][0], rows[bone][1], rows[bone][2], rows[bone][3]});
        std::copy(q.begin(), q.end(), rows[bone].begin());
    }
}
} // namespace look

std::array<float, 16> animation_ground_root(const Animation &input, const float smoothed[3]) {
    using look::V3;
    // 0x100272C0 by -1: the stored direction points into the ground.
    const V3 up{-smoothed[0], -smoothed[1], -smoothed[2]};
    // (0, 0, 1) through the body rotation alone (identity, then the x, y and z turns; 0x10028210 on it).
    Animation turn = input;
    for (auto &s : turn.scale) s = 1;
    for (auto &p : turn.position) p = 0;
    const auto rotation = animation_body_root(turn);
    V3 forward{rotation[8], rotation[9], rotation[10]};
    look::normalize(forward);
    V3 right = look::cross(up, forward);
    look::normalize(right);
    V3 ahead = look::cross(right, up);
    look::normalize(ahead);
    const Mat basis{right[0], right[1], right[2], 0, up[0], up[1], up[2], 0, ahead[0], ahead[1], ahead[2], 0, 0, 0, 0, 1};
    auto m = identity();
    for (int j = 0; j < 3; j++)
        m[j * 5] = input.scale[j];
    m = multiply(m, basis);
    for (int j = 0; j < 3; j++)
        m[12 + j] = input.position[j];
    return m;
}

static std::shared_ptr<PoseData> compose(uint64_t model, const RigData &rig, const AnimationData &input,
    const std::vector<motion::Pose> &local, float *eased_out) {
    const unsigned bones = rig.bones;
    std::vector<Row> rows(bones);
    for (unsigned i = 0; i < bones; i++)
        std::copy(local[i].begin(), local[i].end(), rows[i].begin());
    bind(rows, rig);
    auto result = std::make_shared<PoseData>();
    result->model = model;
    result->header = {input.state.frame, input.state.frame, bones};
    std::copy_n(input.state.position, 3, result->position.begin());
    std::vector<Mat> matrices(bones);
    auto root = input.root ? *input.root : animation_body_root(input.state);
    const auto parent = [&](unsigned i) { return unsigned(rig.bind[i * 30]); };
    const auto compose_bone = [&](unsigned i) {
        const unsigned p = i ? parent(i) : 0;
        for (int j = 0; j < 3; j++)
            rows[i][10 + j] = i ? float(double(rows[p][10 + j]) * rows[i][7 + j]) : rows[i][7 + j];
        auto m = rotation(rows[i]);
        for (int j = 0; j < 3; j++)
            m[12 + j] = i ? float(double(rows[i][4 + j]) * rows[p][10 + j]) : rows[i][4 + j];
        matrices[i] = multiply(m, i ? matrices[p] : root);
    };
    // The game's "composed" flag per bone; every pose starts with all set and ends with all set again.
    std::vector<uint8_t> composed(bones, 1);
    // Held weapons (Skel_ComposeMode 0 with its pair list): the grip's scale takes the carry bone's, and the carry
    // bone's children are left out of the first pass.
    const bool carrying = input.carry[0].active || input.carry[1].active;
    for (const auto &c : input.carry)
        if (c.active) {
            composed[c.carry] = 0;
            for (int j = 0; j < 3; j++)
                rows[c.grip][7 + j] = float(double(rows[c.grip][7 + j]) * rows[c.carry][7 + j]);
        }
    // Skel_ComposeMode 0 runs up to the later of the two look bones, the turn edits their local rotations, and
    // Skel_ComposeFromBone recomposes from the earlier one. Without a look the first pass runs through.
    const auto &look = input.look;
    const unsigned partial = look.active ? (std::max)(look.bone[0], look.bone[2]) + 1u : bones;
    for (unsigned i = 0; i < partial; i++) {
        if (i && !composed[parent(i)]) composed[i] = 0;
        else compose_bone(i);
    }
    for (unsigned i = partial; i < bones; i++)
        composed[i] = 0;
    if (look.active) {
        look::turn(look, rig, matrices, rows, eased_out);
        for (unsigned i = (std::min)(look.bone[0], look.bone[2]); i < bones; i++) {
            compose_bone(i);
            composed[i] = 1;
        }
    }
    // Skel_ComposeMode 1: the carry bone takes the grip's matrix; bones not composed yet follow from their parents.
    if (carrying) {
        for (const auto &c : input.carry)
            if (c.active) { composed[c.carry] = 1; matrices[c.carry] = matrices[c.grip]; }
        for (unsigned i = 1; i < bones; i++)
            if (!composed[i]) { compose_bone(i); composed[i] = 1; }
    }
    result->matrices.reserve(size_t(bones) * 16);
    for (unsigned i = 0; i < bones; i++) {
        // Native mode2 recomputes accumulated scales before the final scale pass.
        unsigned p = parent(i);
        for (int j = 0; j < 3; j++)
            rows[i][10 + j] = i ? float(double(rows[p][10 + j]) * rows[i][7 + j]) : rows[i][7 + j];
        auto scale = identity();
        for (int j = 0; j < 3; j++)
            scale[j * 5] = rows[i][10 + j];
        auto matrix = multiply(scale, matrices[i]);
        result->matrices.insert(result->matrices.end(), matrix.begin(), matrix.end());
    }
    return result;
}

std::shared_ptr<PoseData> animate(uint64_t model, const RigData &rig, const AnimationData &input, float *eased) {
    return compose(model, rig, input, sample_local(input), eased);
}
} // namespace xi12::scene
