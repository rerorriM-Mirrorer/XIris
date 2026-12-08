#pragma once
#include "../scene/animation.hpp"
#include <unordered_map>

namespace xi12::native {
// The game's head turn was verified in this client; false keeps head-look actors on the game's own pose and draw.
extern bool owned_look_verified;
// Where the game's draw step puts a held, dead or seated body was verified in this client
// (discover_actor_placement); false keeps such bodies on the game's own pose and draw.
extern bool owned_placement_verified;
// Held weapons: the readers and offsets the game's pose driver uses (discover_actor_carry). Not ready keeps an
// actor holding a weapon on the game's own pose and draw.
struct OwnedCarryClient {
    bool ready = false;
    uintptr_t engaged_getter = 0, hand_getter = 0;
    uint32_t engaged = 0, hands = 0;
    uint8_t info[2]{}, points[2]{};
};
extern OwnedCarryClient owned_carry;
// Snapshot the original motion inputs and resident resources. Evaluating the
// snapshot does not read the actor, model, rig or clip storage again.
class OwnedActorAnimation {
public:
    // False preserves the last copied inputs; it never denotes a fresh native pose.
    // On refusal `cause` names the first failing input (static text).
    // look_steps: easing steps of the head-look point still to apply (scene::LookInput::steps): 0 at the actor
    // update (the stored point is the game's latest pose's), this frame's steps at the game's draw step.
    // place: the position and direction the game's draw step places the body at (the actor's GetPos and GetDir plus
    // its place and turn offsets, SceneRegistry::actor_look_step), used for the body in place of the skeleton
    // element's copy (+0x678, +0x688), which the actor update writes and which a server move after that update leaves
    // one frame old.
    bool capture(uint32_t actor, uint32_t model, uint32_t manager, uint32_t motion_start, const char **cause = nullptr,
                 float look_steps = 0, const float *place_position = nullptr, const float *place_direction = nullptr);
    std::shared_ptr<scene::PoseData> evaluate(uint64_t model) const;
    // Continue a retained look from the late shared pose if native input becomes unavailable.
    void retain_shared_look(const std::array<float, 3> &eased);
    // Whether the captured placement matrix (scene::AnimationData::root: a body the game lays on the ground, or holds
    // by a published matrix, or neither) is the one the game's draw step builds now from this place and turn. The
    // draw step eases a laid body's ground direction (+0x82C) just before it poses, after our update capture.
    bool placement_current(uint32_t actor, const float *place_position, const float *place_direction) const;
    // Visual-only clocks: never invoke native queue completion/gameplay callbacks.
    bool advance(float delta);
    void clear();
    const scene::AnimationData &inputs() const { return input_; }
    const char *clock_issue() const;

private:
    bool ready_ = false;
    uint32_t source_rig_ = 0;
    scene::RigData rig_{};
    scene::AnimationData input_{};
    struct Clock {
        uint8_t blend = 0;
        float remaining = 0, blend_time = 0, blend_rate = 0;
        float speed = 0, duration = 0, frequency = 0;
        int32_t loops = 0;
    };
    std::vector<Clock> clocks_;
    scene::AnimationData scratch_{};      // the next capture's inputs and clocks are filled here, then swapped in
    std::vector<Clock> scratch_clocks_;
    mutable std::array<float, 3> eased_{}; // the look point our last pose stored (the game's model +0xB0 equivalent)
    mutable bool eased_ready_ = false;
    std::unordered_map<uint32_t, std::shared_ptr<const scene::ClipData>> clips_;
};
}
