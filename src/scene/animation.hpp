#pragma once
#include "mesh.hpp"
#include <array>
#include <optional>
namespace xi12::scene {
using Bytes = std::vector<uint8_t>;
struct RigData {
    uint32_t bones;
    Bytes bind;
};
struct ClipData {
    uint64_t id;
    Bytes bytes;
};
struct MotionInput {
    Motion state;
    std::shared_ptr<const ClipData> clip;
};
// Head-look, as the game's pose step turns the head (Model_AnimateAndPose with a look point, its turn routine
// 0x1002AC70 in build 0x6A7297F5). Read where the game reads them.
struct LookInput {
    bool active = false;
    float target[3]{};    // actor +0x848, the point the head turns towards (world)
    float eased[3]{};     // model +0xB0, the eased look point (world); the game writes it back on every pose
    float weight = 0;     // model +0xBC
    uint32_t status = 0;  // entity +0x170: one bone for riding/sitting statuses, two otherwise
    // Easing steps still to apply. The game steps target and weight and then poses (easing the stored point by
    // this frame's steps, camera +0x28, at least one) in one per-actor draw step, which comes before the actor
    // update in each frame. At the actor update the stored point is therefore the latest pose's: 0 steps replays
    // that pose. At the next draw step, after the game has stepped target and weight but before it poses, the
    // capture is repeated with that frame's steps, which gives the pose the game is about to compute (without it
    // our head was one draw step late while turning). Our retained copy advancing alone uses the tick
    // delta, at least one step, as the game's rule does.
    float steps = 0;
    uint16_t bone[3]{};   // bones of attach points 3, 4 and 7
    float offset[2][3]{}; // attach points 3 and 4 in their bones
    float limits[2][3]{}; // skeleton look limits for the bones of points 3 and 7 (x, y, depth)
};
// A held weapon, as the game's pose step carries it (Model_AnimateAndPose 0x1002A150 in build 0x6A7297F5, its
// Skel_ComposeMode passes 0 and 1): the weapon's carry bone takes the grip bone's matrix, the grip's scale is
// multiplied by the carry bone's, and the carry bone's children are chained from it again.
struct CarryInput {
    bool active = false;
    uint8_t grip = 0, carry = 0; // bones of the grip point (126 or 127) and of the weapon's carry point
};
struct AnimationData {
    Animation state;
    // The body's placement when the game does not build it from the body state (animation_input::body_placement).
    std::optional<std::array<float, 16>> root;
    std::vector<uint8_t> mask;
    std::vector<MotionInput> nodes;
    LookInput look;
    std::array<CarryInput, 2> carry{};
};
std::array<float, 16> animation_body_root(const Animation &);
// A body laid on the ground (0x100D54D0 in build 0x6A7297F5, the tail after its smoothing): its up row is the
// actor's smoothed ground direction (+0x82C) turned over, its right and forward rows are squared to it from the
// body rotation's forward, then scale first and position last, as for the standing body.
std::array<float, 16> animation_ground_root(const Animation &, const float smoothed[3]);
// `eased`, when given, receives the look point the game would store back (model +0xB0) for this pose.
std::shared_ptr<PoseData> animate(uint64_t model, const RigData &, const AnimationData &, float *eased = nullptr);
} // namespace xi12::scene
