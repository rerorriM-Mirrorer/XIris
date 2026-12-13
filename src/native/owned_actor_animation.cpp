#include "owned_actor_animation.hpp"
#include "../scene/animation_input.hpp"
#include <cmath>

namespace xi12::native {
using namespace scene;
bool owned_look_verified;
bool owned_placement_verified;
OwnedCarryClient owned_carry;

bool OwnedActorAnimation::capture(uint32_t actor, uint32_t model, uint32_t manager, uint32_t motion_start, const char **cause,
                                  float look_steps, const float *place_position, const float *place_direction) {
    using namespace animation_input;
    const auto refuse = [&](const char *why) { if (cause) *cause = why; return false; };
    // A refused capture must not poison the last owned snapshot used on eviction.
    // -1 is the native inactive look-at sentinel, not a readiness failure.
    // Active look-at and linked models need their own qualified pose path.
    const auto look = read<float>(model + 0xbc);
    if (rd(model + 4)) return refuse("linked model (mount/attachment chain)");
    if (!rd(model + 0x14)) return refuse("no bone palette allocated");
    const auto raw_rig = resident(rd(model + 0xc), manager);
    const auto mask = rd(model + 0x1c);
    if (!raw_rig) return refuse("skeleton resource not resident");
    if (!mask) return refuse("no bone mask");
    // The draw function passes a look point only while the weight is neither 0 nor the -1 sentinel.
    LookInput head{};
    if (look != 0.f && look != -1.f) {
        if (!owned_look_verified) return refuse("head-look active (turn routine not verified in this client)");
        const auto bones = read<uint16_t>(raw_rig + 0x32);
        const auto table = raw_rig + 0x34 + bones * 30u; // u16 point count, then 26-byte points from +4
        const auto point = [&](unsigned p) { return table + 4 + p * 26; };
        const int b3 = read<int16_t>(point(3)), b4 = read<int16_t>(point(4)), b7 = read<int16_t>(point(7));
        if (b3 && b7) { // the game turns nothing when either bone is 0
            if (b3 < 0 || b4 < 0 || b7 < 0 || b3 >= bones || b4 >= bones || b7 >= bones)
                return refuse("head-look attach point outside the skeleton");
            if (b4 > (std::max)(b3, b7)) return refuse("head-look attach point 4 past the turned bones");
            const auto entity = rd(actor + 0x70);
            if (!entity) return refuse("head-look on an actor without an entity");
            head.active = true;
            std::memcpy(head.target, reinterpret_cast<const void *>(actor + 0x848), 12);
            std::memcpy(head.eased, reinterpret_cast<const void *>(model + 0xb0), 12);
            head.weight = look;
            head.status = rd(entity + 0x170);
            head.steps = look_steps; // see LookInput::steps
            head.bone[0] = uint16_t(b3); head.bone[1] = uint16_t(b4); head.bone[2] = uint16_t(b7);
            std::memcpy(head.offset[0], reinterpret_cast<const void *>(point(3) + 14), 12);
            std::memcpy(head.offset[1], reinterpret_cast<const void *>(point(4) + 14), 12);
            const auto limits = table + 4 + read<uint16_t>(table) * 26u + 0x48;
            std::memcpy(head.limits, reinterpret_cast<const void *>(limits), sizeof head.limits);
        }
    }
    // Held weapons, as the pose driver picks them: either per-hand byte replaces the engaged word for both pairs.
    // Without the verified carry pass, actors holding a weapon are excluded before the capture (Step 3 rule).
    std::array<CarryInput, 2> carry{};
    if (owned_carry.ready) {
        const auto engaged = read<int16_t>(actor + owned_carry.engaged);
        const auto main = read<int8_t>(actor + owned_carry.hands), sub = read<int8_t>(actor + owned_carry.hands + 1);
        bool hold[2]{engaged != 0, engaged != 0};
        if (main | sub) { hold[0] = sub != 0; hold[1] = main != 0; } // vtable +0x328 with 1 and with 0
        if (hold[0] || hold[1]) {
            const auto table = rd(actor);
            if (rd(table + 0x320) != owned_carry.engaged_getter || rd(table + 0x328) != owned_carry.hand_getter)
                return refuse("weapon state read through an unverified actor class");
            const auto getter = rd(table + 0x3d8);
            if (read<uint16_t>(getter) != 0x818d || read<uint8_t>(getter + 6) != 0xc3)
                return refuse("weapon info block read through an unverified actor class");
            const auto info = actor + rd(getter + 2);
            const auto bones = read<uint16_t>(raw_rig + 0x32);
            const auto points = raw_rig + 0x34 + bones * 30u;
            const auto count = read<uint16_t>(points);
            // The game's point-to-bone lookup: points below 0x80 give their bone, others 0.
            const auto bone_of = [&](uint32_t p) -> int { return p < 0x80 && p < count ? read<int16_t>(points + 4 + p * 26) : p < 0x80 ? -1 : 0; };
            for (int k = 0; k < 2; ++k) {
                const auto id = read<int8_t>(info + owned_carry.info[k]);
                if (id == -1 || !hold[k]) continue;
                const int grip = bone_of(owned_carry.points[k]);
                if (grip < 0) return refuse("weapon grip point outside the skeleton's table");
                if (!uint8_t(grip)) continue;
                const int bone = bone_of(uint32_t(int32_t(id)));
                if (bone < 0 || grip >= bones || bone >= bones) return refuse("weapon carry point outside the skeleton");
                carry[k] = {true, uint8_t(grip), uint8_t(bone)};
            }
        }
    }
    RigData replacement{};
    const RigData *rig = &rig_;
    if (source_rig_ != raw_rig) {
        const auto bones = read<uint16_t>(raw_rig + 0x32);
        if (!bones || bones > 128)
            return refuse("skeleton bone count outside 1..128");
        const auto *bind = reinterpret_cast<const uint8_t *>(raw_rig + 0x34);
        for (unsigned i = 1; i < bones; ++i)   // (a bone's first byte: its parent, whose row the pose reads)
            if (bind[i * 30] >= bones)
                return refuse("skeleton bone with a parent outside its bones");
        replacement = {bones, {bind, bind + bones * 30}};
        rig = &replacement;
    }
    // Filled in storage kept from the capture before, and swapped in at the end: a capture in a steady state
    // takes nothing from the heap, and a refused one leaves the last inputs as they were.
    AnimationData &input = scratch_;
    input.nodes.clear();
    input.state = body(actor, rig->bones, 0);
    if (place_position) std::copy_n(place_position, 3, input.state.position);
    if (place_direction) std::copy_n(place_direction, 3, input.state.direction);
    input.root = body_placement(actor, input.state, owned_placement_verified);
    const auto *flags = reinterpret_cast<const uint8_t *>(mask);
    input.mask.resize(rig->bones);
    std::transform(flags, flags + rig->bones, input.mask.begin(), [](uint8_t value) { return value & 128; });
    bool resident_motions = true;
    std::vector<Clock> &clocks = scratch_clocks_;
    clocks.clear();
    motions(motion_start, model, [&](uint32_t node, uint32_t handle, Motion motion) {
        // Handle 0: the game samples nothing for this node (no motion bound, or a node class without a sample).
        const auto raw = handle ? resident(handle, manager) : 0;
        if (handle && !raw) resident_motions = false;
        std::shared_ptr<const ClipData> clip;
        if (raw) {
            // Kept while its own bytes are still at its address (a clip the game frees can be followed there by another):
            // from its data at +0x30 on, as the game's bookkeeping before it changes (+0x18) while the clip stays.
            auto &cached = clips_[raw];
            const auto *bytes = reinterpret_cast<const uint8_t *>(raw);
            const uint32_t size = clip_size(raw);
            if (!cached || cached->bytes.size() != size || std::memcmp(bytes + 0x30, cached->bytes.data() + 0x30, size - 0x30)) {
                auto decoded = std::make_shared<ClipData>();
                decoded->id = raw;
                decoded->bytes.assign(bytes, bytes + size);
                cached = std::move(decoded);
            }
            clip = cached;
        }
        Clock clock;
        clock.blend = read<uint8_t>(node + 8);
        clock.remaining = read<float>(node + 0xc);
        clock.blend_time = read<float>(node + 0x14);
        clock.blend_rate = read<float>(node + 0x18);
        clock.speed = read<float>(node + 0x28);
        clock.loops = read<int32_t>(node + 0x2c);
        clock.duration = read<float>(node + 0x38);
        if (raw) {
            if (!(clock.duration > 0)) clock.duration = float(read<int16_t>(raw + 0x34));
            clock.frequency = read<float>(raw + 0x36);
        }
        clocks.push_back(clock);
        input.nodes.push_back({motion, std::move(clip)});
    });
    if (!resident_motions)
        return refuse("motion clip not resident");
    input.state.nodes = uint32_t(input.nodes.size());
    input.look = head;
    input.carry = carry;
    if (rig == &replacement) { rig_ = std::move(replacement); source_rig_ = raw_rig; }
    std::swap(input_, input);
    clocks_.swap(clocks);
    ready_ = true;
    return true;
}

std::shared_ptr<PoseData> OwnedActorAnimation::evaluate(uint64_t model) const {
    if (!ready_) return nullptr;
    auto pose = animate(model, rig_, input_, input_.look.active ? eased_.data() : nullptr);
    eased_ready_ = input_.look.active;
    return pose;
}

void OwnedActorAnimation::retain_shared_look(const std::array<float, 3> &eased) {
    eased_ready_ = input_.look.active;
    if (eased_ready_) eased_ = eased;
}

bool OwnedActorAnimation::placement_current(uint32_t actor, const float *place_position, const float *place_direction) const {
    if (!ready_) return false;
    auto state = input_.state;
    std::copy_n(place_position, 3, state.position);
    std::copy_n(place_direction, 3, state.direction);
    try {
        return animation_input::body_placement(actor, state, owned_placement_verified) == input_.root;
    } catch (const std::runtime_error &) {
        return false; // the capture repeated now refuses with its cause
    }
}

const char *OwnedActorAnimation::clock_issue() const {
    if (!ready_) return "last capture not ready";
    if (clocks_.size() != input_.nodes.size()) return "clock/node count";
    for (size_t i = 0; i < clocks_.size(); ++i) {
        const auto &c = clocks_[i]; const auto &n = input_.nodes[i];
        if ((c.blend == 2 || c.blend == 3) && !std::isfinite(c.remaining)) return "remaining";
        if ((c.blend == 1 || c.blend == 3) && (!std::isfinite(c.blend_time) || !std::isfinite(c.blend_rate))) return "blend clock";
        if (!std::isfinite(n.state.weight)) return "weight";
        if (n.clip && (!std::isfinite(c.speed) || !std::isfinite(c.frequency) || !std::isfinite(n.state.time) ||
            !(c.duration > 0) || c.duration > 32767 || std::abs(c.speed * c.frequency) > 32767)) return "clip clock";
    }
    return nullptr;
}

bool OwnedActorAnimation::advance(float delta) {
    if (!std::isfinite(delta) || delta < 0 || delta > 20 || clock_issue()) return false;
    // Retained copy: the head keeps easing towards the last target from the point our last pose left it.
    if (input_.look.active && eased_ready_) {
        std::copy(eased_.begin(), eased_.end(), input_.look.eased);
        input_.look.steps = delta;   // (the game's tick: at least 1; XIris's timing: the game's motion, 60ths with fractions)
    }
    // Native walk: blend/expiry pass, then frame advance. Layer order does not
    // change arithmetic; next weights must be rebuilt after removing a node.
    for (size_t i = 0; i < clocks_.size();) {
        auto &c = clocks_[i]; auto &n = input_.nodes[i];
        bool expired = false;
        if (c.blend == 1 || c.blend == 3) {
            const double weight = double(delta) * c.blend_rate + n.state.weight;
            n.state.weight = float(weight);
            const double left = double(c.blend_time) - delta; c.blend_time = float(left);
            if (c.blend == 3) {
                const double remaining = double(c.remaining) - delta; c.remaining = float(remaining);
                if (remaining <= 0) { c.blend = 2; expired = true; }
                else if (left <= 0) c.blend = 2;
            } else if (left <= 0) c.blend = 0;
            if (left <= 0 && weight > 1) n.state.weight = 1;
        } else if (c.blend == 2) {
            const double left = double(c.remaining) - delta; c.remaining = float(left);
            expired = left <= 0;
        }
        if (expired) {
            const bool next = i + 1 < input_.nodes.size() && input_.nodes[i+1].state.layer == n.state.layer;
            if (next || n.state.layer >= 3) {
                clocks_.erase(clocks_.begin() + i); input_.nodes.erase(input_.nodes.begin() + i); continue;
            }
            // Last base-layer completion is gameplay-owned; retain it without firing callbacks.
        } else n.state.weight = (std::max)(0.f, (std::min)(1.f, n.state.weight));
        ++i;
    }
    for (size_t i = 0; i < clocks_.size(); ++i) {
        auto &c = clocks_[i]; auto &n = input_.nodes[i];
        const auto previous = n.state.time;
        if (n.clip && c.loops >= 0) {
            const float rate = float(double(c.frequency) * .5 * c.speed);
            n.state.time = float(double(previous) + ((c.duration == 2 && double(c.frequency) * .5 == .5) ? 1.0 : double(delta) * rate));
            if (n.state.time >= c.duration || n.state.time < 0) {
                if (c.loops > 0 && --c.loops == 0) {
                    c.loops = -1; c.speed = 0; n.state.time = previous;
                } else {
                    while (n.state.time >= c.duration) n.state.time = float(double(n.state.time) - c.duration);
                    while (n.state.time < 0) n.state.time = float(double(n.state.time) + c.duration);
                }
            }
        }
        n.state.next = i + 1 < input_.nodes.size() && input_.nodes[i+1].state.layer == n.state.layer ? input_.nodes[i+1].state.weight : 0;
    }
    input_.state.nodes = uint32_t(input_.nodes.size());
    return true;
}

void OwnedActorAnimation::clear() {
    ready_ = false;
    source_rig_ = 0;
    rig_ = {};
    input_ = {};
    clocks_.clear();
    scratch_ = {};   // (it holds the capture before's clips)
    scratch_clocks_.clear();
    clips_.clear();
}
}
