#include "actor_handoff.hpp"
#include "native_owned_memory.hpp"
#include "scene_registry.hpp"
#include "body_fade_math.hpp"
#include "lamps.hpp"
#include "client_discovery.hpp"
#include "owned_actor_animation.hpp"
#include "game_time.hpp"
#include "../scene/animation.hpp"
#include "../scene/animation_input.hpp"
#include "../scene/actor_appearance.hpp"
#include "../scene/recipes.hpp"
#include "../scene/skin_work.hpp"
#include "xi.hpp"
#include "game.hpp"
#include <wrl/client.h>

namespace xi12::native {
using Microsoft::WRL::ComPtr;
using namespace xi12::scene;
namespace {
ActorRender actor_render;
ActorPose actor_pose;
struct ActorMaterialLayout {
    bool enabled=false,checked=false,ready=false;
    uint32_t bits=0,u=0,v=0,level=0,color=0,texture=0,model_color=0;
    uint8_t link=0,primary=0,secondary=0;
    uintptr_t wrap_settings=0,wrap_alternate=0;uint8_t wrap_offset=0;
    bool discover(uint32_t actor) {
        if(checked)return ready;
        checked=true;const auto t=ClientText::loaded(uintptr_t(GetModuleHandleW(L"FFXiMain.dll")));
        const auto table=*reinterpret_cast<const uint32_t *>(actor);
        const auto method=[&](unsigned slot){return *reinterpret_cast<const uint32_t *>(table+slot);};
        const auto shine=method(0x6c),refract=method(0x70),tex=method(0x408),colour=method(0x40c),us=method(0x414),vs=method(0x41c),mc=method(0x2c);
        const auto lev=t.find("8B 16 8B CE FF 52 70 84 C0 74 3E D9 86 ?? ?? ?? ?? D9 1D");
        const auto holder=t.find("8B 01 85 C0 74 0A 6A 00 8D 48 ?? E8");
        const auto bind=t.find("8B 01 85 C0 74 2C 8B 48 ?? 85 C9 74 04 8B C1 EB 03 8B 40 ??");
        const auto wrap=t.find("8B 15 ?? ?? ?? ?? 8B 42 ?? 85 C0 75 21 A1 ?? ?? ?? ?? 85 C0 75 18");
        if(!t.matches(shine,"8B 81 ?? ?? ?? ?? 83 E0 01 C3") || !t.matches(refract,"8B 81 ?? ?? ?? ?? D1 E8 83 E0 01 C3") ||
           !t.matches(tex,"8B 44 24 04 8B 89 ?? ?? ?? ?? 89 08 C2 04 00") || !t.matches(colour,"8B 81 ?? ?? ?? ?? C3") ||
           !t.matches(us,"D9 81 ?? ?? ?? ?? C3") || !t.matches(vs,"D9 81 ?? ?? ?? ?? C3") ||
           !t.matches(mc,"8B 81 ?? ?? ?? ?? C3") || !lev || !holder || !bind || !wrap || t.branch(holder+11)!=bind) {
            log("native: actor shine/refraction layout unavailable; native body path retained");return false;
        }
        const auto u32=[](uintptr_t p){return *reinterpret_cast<const uint32_t *>(p);};
        bits=u32(shine+2);u=u32(us+2);v=u32(vs+2);color=u32(colour+2);texture=u32(tex+6);model_color=u32(mc+2);level=u32(lev+13);
        if(bits!=u32(refract+2) || bits>0x1000 || u>0x1000 || v>0x1000 || color>0x1000 || texture>0x1000 || level>0x1000 || model_color>0x1000)return false;
        link=*reinterpret_cast<const uint8_t *>(holder+10);primary=*reinterpret_cast<const uint8_t *>(bind+8);secondary=*reinterpret_cast<const uint8_t *>(bind+19);
        wrap_settings=t.data_operand(wrap+2);wrap_alternate=t.data_operand(wrap+14);wrap_offset=*reinterpret_cast<const uint8_t *>(wrap+8);
        if(!wrap_settings || !wrap_alternate)return false;
        ready=true;log("native: actor shine/refraction fields verified from loaded getters and texture consumer");return true;
    }
    ActorMaterialEffects read(uint32_t actor) const {
        ActorMaterialEffects out;const auto u32=[](uintptr_t p){return *reinterpret_cast<const uint32_t *>(p);};
        const auto flags=u32(actor+bits);
        if(flags&1) {
            const auto ti=u32(actor+texture),resource=ti?u32(ti):0,node=resource?u32(resource+link):0;
            if(node)out.shine=reinterpret_cast<IDirect3DBaseTexture8 *>(u32(node+primary)?u32(node+primary):u32(node+secondary));
            out.color=u32(actor+color);out.u=*reinterpret_cast<const float *>(actor+u);out.v=*reinterpret_cast<const float *>(actor+v);
            const auto settings=u32(wrap_settings);out.wrap_shine=settings && !u32(settings+wrap_offset) && !u32(wrap_alternate);
        }
        if(flags&2) {
            out.refract=true;out.level=*reinterpret_cast<const float *>(actor+level);
            out.refraction_factor=(0x80000000u-(u32(actor+model_color)&0xff000000u))|0x808080u;
        }
        return out;
    }
} actor_material_layout;

bool resolve_pose(uintptr_t base) {
    if (actor_pose.compose)
        return true;
    if (const auto *reason = discover_actor_pose(ClientText::loaded(base), actor_pose)) {
        log("actor pose discovery: %s unresolved", reason);
        return false;
    }
    return true;
}

struct StockPoseStats {
    uint32_t prepared, audited, published, fallback;
    uint32_t masks_differ, weights_differ, matrices_differ, input_differ;
};
StockPoseStats stock_pose_stats{};
constexpr unsigned motion_slots = 7;
constexpr unsigned motion_stride = 20;
constexpr unsigned pose_max_bones = 128;
constexpr unsigned motion_offset = 0x24;
constexpr unsigned weight_offset = 0x30;
using StockAnimate = uint32_t(__thiscall *)(uint32_t, uint32_t, const float *, uint32_t, uint32_t, uint32_t);
using BindShared = uint32_t(__thiscall *)(uint32_t);

struct StockMotion {
    uint32_t node, handle, raw, weight, amount, time;
    bool operator!=(const StockMotion &other) const {
        return node != other.node || handle != other.handle || raw != other.raw ||
            weight != other.weight || amount != other.amount || time != other.time;
    }
};

struct StockPreparedPose {
    bool ready = false;
    uint32_t rig, palette, live_mask, scale;
    alignas(16) std::array<float, 16> root;
    alignas(16) std::array<uint8_t, pose_max_bones> mask;
    std::array<uint32_t, motion_slots * motion_stride / 4> queues;
    std::array<uint32_t, motion_slots> weights;
    std::vector<StockMotion> motions;
    NativeFloatVector matrices; // native composition writes 64-byte rows through shadow+0x14
    unsigned bones() const { return unsigned(matrices.size() / 16); }
};

bool ordinary_stock_constraints(uint32_t actor) {
    const auto table = appearance_word(actor);
    return appearance_word(table + 0x320) == actor_pose.constrain &&
        appearance_word(table + 0x328) == actor_pose.constraint_value &&
        appearance_word(actor + 0x83c) == 0;
}

// The constraint state our scene copy reproduces. With the weapon carry verified in this client, a drawn or held
// weapon is part of our pose (its getters are the verified stock ones); otherwise only the plain standing body.
bool scene_constraints(uint32_t actor) {
    const auto table = appearance_word(actor);
    return owned_carry.ready ? appearance_word(table + 0x320) == actor_pose.constrain &&
                               appearance_word(table + 0x328) == actor_pose.constraint_value
                             : ordinary_stock_constraints(actor);
}

// What the game draws of this model: the model itself, each part node, its mesh resource and its four hide bytes
// (+0xC; the weapon scripts and status motions hide and show weapon meshes there). A change means a new part list
// for our copy.
uint64_t model_parts_signature(uint32_t model) {
    uint64_t h = 1469598103934665603ull;
    const auto mix = [&](uint32_t v) { h = (h ^ v) * 1099511628211ull; };
    mix(model);
    unsigned n = 0;
    for (auto node = appearance_word(model + 0x20); node && n < 64; node = appearance_word(node + 4), ++n) {
        mix(node); mix(appearance_word(node + 8)); mix(appearance_word(node + 0xc));
    }
    return h | 1;
}

bool capture_stock_motion(uint32_t model, std::vector<StockMotion> &out) {
    using namespace animation_input;
    out.clear();
    const auto manager = rd(actor_render.resources);
    for (unsigned slot = 0; slot < motion_slots; ++slot) {
        for (auto node = rd(model + 0x28 + slot * motion_stride); node; node = rd(node + 4)) {
            const auto method = rd(rd(node) + 0x38);
            const bool sampled = method == actor_pose.motion_start;
            if ((!sampled && !empty_sample(method)) || out.size() == 128)
                return false;
            const auto handle = sampled ? rd(node + 0x34) : 0;
            const auto raw = resident(handle, manager);
            out.push_back({node, handle, raw, rd(node + 0x10), rd(node + 0x1c), rd(node + 0x24)});
        }
    }
    return true;
}

bool same_stock_motion(uint32_t model, const std::vector<StockMotion> &expected) {
    using namespace animation_input;
    const auto manager = rd(actor_render.resources);
    size_t i = 0;
    for (unsigned slot = 0; slot < motion_slots; ++slot) {
        for (auto node = rd(model + 0x28 + slot * motion_stride); node; node = rd(node + 4)) {
            if (i == expected.size() || expected[i].node != node)
                return false;
            const auto method = rd(rd(node) + 0x38);
            const bool sampled = method == actor_pose.motion_start;
            if (!sampled && !empty_sample(method)) return false;
            const auto handle = sampled ? rd(node + 0x34) : 0;
            const auto raw = resident(handle, manager);
            if (expected[i++] != StockMotion{node, handle, raw, rd(node + 0x10), rd(node + 0x1c), rd(node + 0x24)})
                return false;
        }
    }
    return i == expected.size();
}

bool prepare_stock_pose(uint32_t actor, uint32_t model, StockPreparedPose &out, const float *root, uint32_t look,
                        std::array<float, 3> &eased) {
    using namespace animation_input;
    if (rd(model + 4) || !scene_constraints(actor))
        return false;
    const auto manager = rd(actor_render.resources);
    out.rig = resident(rd(model + 0xc), manager);
    out.palette = rd(model + 0x14);
    out.live_mask = rd(model + 0x1c);
    out.scale = rd(actor + 0xbc);
    if (!out.rig || !out.palette || !out.live_mask)
        return false;
    const auto bones = read<uint16_t>(out.rig + 0x32);
    if (bones > pose_max_bones || !capture_stock_motion(model, out.motions))
        return false;

    const auto body = animation_input::body(actor, bones, 0);
    const auto placed = animation_input::body_placement(actor, body, owned_placement_verified);
    out.root = placed ? *placed : animation_body_root(body);
    if (root) std::copy_n(root, 16, out.root.begin());
    out.matrices.resize(size_t(bones) * 16);
    std::memcpy(out.mask.data(), reinterpret_cast<const void *>(out.live_mask), bones);
    std::memcpy(out.queues.data(), reinterpret_cast<const void *>(model + motion_offset), sizeof out.queues);

    // Keep the inline queues private. Their nodes and resident resources are read-only in sampling.
    alignas(16) std::array<uint32_t, 0xc0 / 4> shadow;
    std::memcpy(shadow.data(), reinterpret_cast<const void *>(model), sizeof shadow);
    shadow[0x14 / 4] = uint32_t(reinterpret_cast<uintptr_t>(out.matrices.data()));
    shadow[0x1c / 4] = uint32_t(reinterpret_cast<uintptr_t>(out.mask.data()));

    // The pose scratch rows are private to sampling and composition. Restore the
    // shared binding and flags that other code can see before the original visit.
    auto *binding = reinterpret_cast<uint32_t *>(actor_pose.binding);
    auto &global_mask = *reinterpret_cast<uint32_t *>(actor_pose.mask);
    auto &global_count = *reinterpret_cast<uint32_t *>(actor_pose.count);
    const auto previous_mask = global_mask;
    const auto previous_count = global_count;
    std::array<uint32_t, pose_max_bones + 2> previous_binding;
    std::copy_n(binding, bones + 2, previous_binding.begin());
    // Carry-point lookup precedes the inner driver's bind. The ordinary renderer has already selected this rig;
    // private preparation must select its private model explicitly before those lookups.
    reinterpret_cast<BindShared>(actor_pose.bind)(uint32_t(reinterpret_cast<uintptr_t>(shadow.data())) + 8);
    const auto stock = reinterpret_cast<StockAnimate>(actor_pose.animate);
    const auto ok = stock(uint32_t(reinterpret_cast<uintptr_t>(shadow.data())), actor, out.root.data(),
                          out.scale, look, rd(actor + 0x6a4) | 1);
    std::copy_n(previous_binding.begin(), bones + 2, binding);
    global_mask = previous_mask;
    global_count = previous_count;
    if (!(ok & 255))
        return false;

    for (unsigned slot = 0; slot < motion_slots; ++slot)
        out.weights[slot] = shadow[(weight_offset + slot * motion_stride) / 4];
    std::memcpy(eased.data(), reinterpret_cast<const uint8_t *>(shadow.data()) + 0xb0, sizeof eased);
    out.ready = true;
    return true;
}

bool same_stock_pose_inputs(uint32_t actor, uint32_t model, uint32_t body, const StockPreparedPose &pose) {
    using namespace animation_input;
    if (!scene_constraints(actor) ||
        rd(model + 4) || rd(model + 0x14) != pose.palette || rd(model + 0x1c) != pose.live_mask ||
        rd(actor + 0xbc) != pose.scale ||
        resident(rd(model + 0xc), rd(actor_render.resources)) != pose.rig)
        return false;
    if (std::memcmp(reinterpret_cast<const void *>(body), pose.root.data(), sizeof pose.root) ||
        std::memcmp(reinterpret_cast<const void *>(model + motion_offset), pose.queues.data(), sizeof pose.queues))
        return false;
    const auto *mask = reinterpret_cast<const uint8_t *>(pose.live_mask);
    for (unsigned i = 0; i < pose.bones(); ++i)
        if ((mask[i] ^ pose.mask[i]) & 0x80)
            return false;
    return same_stock_motion(model, pose.motions);
}

void publish_stock_pose(uint32_t model, const StockPreparedPose &pose) {
    const auto bind = reinterpret_cast<BindShared>(actor_pose.bind);
    bind(model + 8);
    std::memcpy(reinterpret_cast<void *>(pose.palette), pose.matrices.data(), pose.matrices.size() * sizeof(float));
    std::memcpy(reinterpret_cast<void *>(pose.live_mask), pose.mask.data(), pose.bones());
    for (unsigned slot = 0; slot < motion_slots; ++slot)
        *reinterpret_cast<uint32_t *>(model + weight_offset + slot * motion_stride) = pose.weights[slot];
}

bool audit_stock_pose(uint32_t model, const StockPreparedPose &pose) {
    ++stock_pose_stats.audited;
    const bool matrices_differ = std::memcmp(reinterpret_cast<const void *>(pose.palette),
        pose.matrices.data(), pose.matrices.size() * sizeof(float)) != 0;
    const bool masks_differ = std::memcmp(reinterpret_cast<const void *>(pose.live_mask),
        pose.mask.data(), pose.bones()) != 0;
    stock_pose_stats.matrices_differ += matrices_differ;
    stock_pose_stats.masks_differ += masks_differ;
    for (unsigned slot = 0; slot < motion_slots; ++slot) {
        if (appearance_word(model + weight_offset + slot * motion_stride) != pose.weights[slot]) {
            ++stock_pose_stats.weights_differ;
            return false;
        }
    }
    return !matrices_differ && !masks_differ;
}
} // namespace

struct SharedActorPose {
    StockPreparedPose prepared;
    std::shared_ptr<PoseData> pose;
    uint32_t model = 0;
    uint64_t tick = UINT64_MAX;
    std::array<uint32_t, 4> actor_inputs{}, head_before{}, look_input{};
    std::array<float, 3> eased{};
    bool looking = false;
};

static std::array<uint32_t, 4> shared_actor_inputs(uint32_t actor) {
    using namespace animation_input;
    const auto control = owned_carry.ready ? uint32_t(read<uint16_t>(actor + owned_carry.engaged)) |
        uint32_t(read<uint8_t>(actor + owned_carry.hands)) << 16 |
        uint32_t(read<uint8_t>(actor + owned_carry.hands + 1)) << 24 : rd(actor + 0x83c);
    uint32_t carry = 0;
    if (control && owned_carry.ready) {
        const auto getter = rd(rd(actor) + 0x3d8);
        const auto info = actor + rd(getter + 2); // same verified LEA getter used by OwnedActorAnimation::capture
        carry = read<uint8_t>(info + owned_carry.info[0]) | uint32_t(read<uint8_t>(info + owned_carry.info[1])) << 8;
    }
    const auto entity = rd(actor + 0x70);
    return {rd(actor + 0x6a4), control, entity ? rd(entity + 0x170) : 0u, carry};
}

static bool same_shared_pose(uint32_t actor, uint32_t model, uint32_t body, uint32_t look,
                             const SharedActorPose &shared) {
    if (!shared.prepared.ready || shared.model != model || shared.looking != bool(look) ||
        shared.actor_inputs != shared_actor_inputs(actor) ||
        std::memcmp(shared.head_before.data(), reinterpret_cast<const void *>(model + 0xb0), sizeof shared.head_before) ||
        (look && std::memcmp(shared.look_input.data(), reinterpret_cast<const void *>(look), sizeof shared.look_input))) return false;
    // (A resource the game let go since the pose was prepared makes the check throw; at the game's draw, where this is
    // asked too, nothing would catch it: then it is not the same pose.)
    try { return same_stock_pose_inputs(actor, model, body, shared.prepared); }
    catch (const std::runtime_error &) { return false; }
}

std::shared_ptr<PoseData> ActorHandoff::scene_shared_pose(SceneObject &o, uint32_t model, uint64_t tick,
                                                       const float *body, uint32_t look, bool reuse) {
    using namespace animation_input;
    // The early eye pose must not apply the next draw step's head easing. Active looks take their existing
    // independent early pose; the main body and game readers can share the later native pose at their own deadline.
    const auto weight = read<float>(model + 0xbc);
    if (!body && weight != 0.f && weight != -1.f) {
        if (o.shared_pose) o.shared_pose->tick = UINT64_MAX;
        return nullptr;
    }
    const auto actor = uint32_t(o.actor);
    if (reuse && o.shared_pose && o.shared_pose->tick == tick &&
        same_shared_pose(actor, model, uint32_t(reinterpret_cast<uintptr_t>(body)), look, *o.shared_pose)) return o.shared_pose->pose;
    if (!o.shared_pose) o.shared_pose = std::make_shared<SharedActorPose>();
    auto &shared = *o.shared_pose;
    shared.tick = UINT64_MAX; shared.prepared.ready = false;
    shared.model = model; shared.looking = look != 0; shared.actor_inputs = shared_actor_inputs(actor);
    std::memcpy(shared.head_before.data(), reinterpret_cast<const void *>(model + 0xb0), sizeof shared.head_before);
    if (look) std::memcpy(shared.look_input.data(), reinterpret_cast<const void *>(look), sizeof shared.look_input);
#ifdef XI12_SCENE_DEBUG
    std::array<uint8_t, 0xc0> header_before;
    std::memcpy(header_before.data(), reinterpret_cast<const void *>(model), header_before.size());
    const auto rig = resident(rd(model + 0xc), rd(actor_render.resources));
    const auto bones = read<uint16_t>(rig + 0x32);
    const auto palette = rd(model + 0x14), mask = rd(model + 0x1c);
    std::vector<float> palette_before(size_t(bones) * 16);
    std::vector<uint8_t> mask_before(bones);
    std::memcpy(palette_before.data(), reinterpret_cast<const void *>(palette), palette_before.size() * sizeof(float));
    std::memcpy(mask_before.data(), reinterpret_cast<const void *>(mask), mask_before.size());
#endif
    const bool ready = prepare_stock_pose(actor, model, shared.prepared, body, look, shared.eased);
#ifdef XI12_SCENE_DEBUG
    o.shared_private_writes +=
        std::memcmp(header_before.data(), reinterpret_cast<const void *>(model), header_before.size()) != 0 ||
        std::memcmp(palette_before.data(), reinterpret_cast<const void *>(palette), palette_before.size() * sizeof(float)) != 0 ||
        std::memcmp(mask_before.data(), reinterpret_cast<const void *>(mask), mask_before.size()) != 0;
#endif
    if (!ready) return nullptr;
    auto pose = std::make_shared<PoseData>();
    pose->model = model; pose->header = {tick, uint32_t(tick), shared.prepared.bones()};
    pose->matrices.assign(shared.prepared.matrices.begin(),shared.prepared.matrices.end());
    std::copy_n(shared.prepared.root.data() + 12, 3, pose->position.begin());
    shared.tick = tick; shared.pose = pose;
#ifdef XI12_SCENE_DEBUG
    ++o.shared_prepared; o.shared_late += body != nullptr;
#endif
    return pose;
}

bool ActorHandoff::scene_shared_draw_pose(SceneRegistry &scene, uint32_t actor, uint32_t body, uint32_t look,
                                        const float *position, const float *direction) {
    if ((!scene.share_actor_pose && !scene.actor_consumers) || !scene.schedule_actor_pose || !scene.actor_frame_steps || !body || !look ||
        !position || !direction || !owned_placement_verified) return false;
    auto *o = scene.actor_record(actor);
    const auto model = animation_input::rd(actor + 0x6b8);
    if (!o || scene.actor_visual_hidden(*o) || !o->native_ready) return false;
    const bool first_use = scene.actor_consumers && !scene.actor_background_consumer(*o);
    if (!first_use && (!scene.share_actor_pose || !o->owned_animation || !o->owned_pose ||
        o->owned_pose_model != model || o->owned_pose_tick != o->actor_ticks)) return false;
    try {
        if (!o->owned_animation || o->owned_pose_model != model) o->owned_animation = std::make_unique<OwnedActorAnimation>();
        float place[3], turn[3];
        for (unsigned i = 0; i < 3; ++i) {
            place[i] = position[i] + appearance_read<float>(actor + 0x60c + 4*i);
            turn[i] = direction[i] + appearance_read<float>(actor + 0x62c + 4*i);
        }
        const char *cause = nullptr;
        const auto steps = scene.actor_frame_steps();
        // This capture verifies carry getters and current resident inputs, including changes at the draw step.
        if (!o->owned_animation->capture(actor, model, animation_input::rd(actor_render.resources),
            uint32_t(actor_pose.motion_start), &cause, steps, place, turn)) return false;   // (the game's own: at least 1; XIris's timing: 60ths with fractions)
        const auto weight = appearance_read<float>(look + 12);
        auto pose = scene.share_actor_pose ? scene_shared_pose(*o, model, o->actor_ticks, reinterpret_cast<const float *>(body),
                                     weight == 0.f || weight == -1.f ? 0 : look, true) : nullptr;
        if (pose) o->owned_animation->retain_shared_look(o->shared_pose->eased);
        else pose = o->owned_animation->evaluate(model);
        // Capture already committed the draw-step inputs. Use them here even if private native preparation refused;
        // re-entering actor_look_step would compare those new inputs to themselves and miss a moved body.
        if (!pose) { o->owned_pose.reset(); o->owned_deformation.reset(); o->pose_cause = "pose evaluation failed"; return false; }
        if (pose != o->owned_pose) {
            if (first_use && o->owned_pose_tick != o->actor_ticks) ++scene.actor_pose_evaluations;
            o->owned_pose = std::move(pose); o->owned_pose_frame = scene.frame; o->owned_pose_tick = o->actor_ticks;
            o->owned_pose_model = model; o->actorless_continuity = false; o->pose_cause = nullptr;
            o->pose_producer = first_use ? "first native draw consumer; original motion clock retained" : o->pose_producer;
            o->owned_deformation.reset();
            ++scene.actor_look_steps;
            scene.deform_actor_snapshot(*o); // cloth retains its once-per-pose-tick deadline
        }
        if (first_use) scene_material_object(scene, *o);
        return true;
    } catch (const std::runtime_error &error) {
        o->owned_pose.reset(); o->owned_deformation.reset(); o->pose_cause = scene_cause(error.what());
        return false;
    }
}

#ifdef XI12_SCENE_DEBUG
void ActorHandoff::scene_shared_dump(FILE *file, const SceneObject &o) {
    fprintf(file, ",\"shared_pose\":{\"prepared\":%llu,\"late\":%llu,\"published\":%llu,\"audits\":%llu,\"mismatches\":%llu,\"private_writes\":%llu}",
        o.shared_prepared, o.shared_late, o.shared_published, o.shared_audits, o.shared_mismatches, o.shared_private_writes);
}
#endif

// The offsets below come from discover_reflection_layout (the body draw and its draw-step helper; in the local client
// flags +0x840, environment map +0x858 with bit 3, its texture at +0x30, sky map +0x868 with bit 19, switch +0x921).
// The device's reflection switch: both of the body draw's reflection modes require it to be 1.
static bool reflection_switch_on() {
    const auto &r = actor_render.reflection;
    return actor_render.reflection_found && appearance_read<uint8_t>(appearance_word(actor_render.device) + r.device_switch) == 1;
}
// The game's texture object: the draw binds its +0x40, else its +0x44 (both literal in the discovered patterns).
static IDirect3DBaseTexture8 *bound_texture(uint32_t texture) {
    if (!texture) return nullptr;
    auto *native = appearance_read<IDirect3DBaseTexture8 *>(texture + 0x40);
    return native ? native : appearance_read<IDirect3DBaseTexture8 *>(texture + 0x44);
}
// The environment map the game draws this actor's reflective passes with: only while the actor's map is loaded and
// the device's reflection switch is on, as the game's own draw tests.
static IDirect3DBaseTexture8 *actor_environment(uint32_t actor) {
    const auto &r = actor_render.reflection;
    if (!reflection_switch_on() || !(appearance_word(actor + r.flags) & r.env_loaded)) return nullptr;
    const auto handle = appearance_word(actor + r.env);
    const auto raw = handle ? appearance_word(handle) : 0;
    return bound_texture(raw ? appearance_word(raw + r.env_texture) : 0);
}
// The sky map the body draw's reflection pass uses, which the draw-step helper (0x100D6D40 in the local client)
// loads once (setting its loaded bit) and hands to the draw through a global; only while the switch is on.
static IDirect3DBaseTexture8 *actor_sky(uint32_t actor) {
    const auto &r = actor_render.reflection;
    if (!reflection_switch_on() || !(appearance_word(actor + r.flags) & r.sky_loaded)) return nullptr;
    return bound_texture(appearance_word(actor + r.sky));
}

bool ActorHandoff::scene_pose_ready(ClientText text) {
    actor_material_layout={};actor_material_layout.enabled=cfg_int("native.actor_material_effects",1)!=0;
    if (!IsProcessorFeaturePresent(PF_AVX_INSTRUCTIONS_AVAILABLE)) {
        log("native: scene actor deformation unavailable (AVX); ordinary path retained"); return false;
    }
    if (const auto *reason = discover_actor_render(text, actor_render)) {
        log("native: scene actor input discovery unavailable: %s", reason); return false;
    }
    // Optional: without them, bodies that could carry a reflection stay on the game's drawing.
    log("native: body reflection layout %s, sky matrix inputs %s", actor_render.reflection_found ? "found" : "unresolved (reflective bodies stay on the game's drawing)",
        actor_render.sky_camera && actor_render.sky_light_view ? "found" : "unresolved (sky-reflecting bodies stay on the game's drawing)");
    if (!resolve_pose(uintptr_t(GetModuleHandleW(L"FFXiMain.dll")))) return false;
    // Optional: without it, an actor turning its head stays on the game's pose and draw until the turn ends.
    ActorLook look{};
    const auto *look_reason = discover_actor_look(text, actor_pose.animate, look);
    owned_look_verified = !look_reason;
    log("native: scene actor head-look %s%s", look_reason ? "unavailable: " : "ready", look_reason ? look_reason : "");
    // Optional: without it, an actor holding a weapon stays on the game's pose and draw.
    ActorCarry carry{};
    const auto *carry_reason = discover_actor_carry(text, actor_pose, carry);
    owned_carry = {!carry_reason, carry.engaged_getter, carry.hand_getter, carry.engaged, carry.hands,
                   {carry.info[0], carry.info[1]}, {carry.points[0], carry.points[1]}};
    log("native: scene actor weapon carry %s%s", carry_reason ? "unavailable: " : "ready", carry_reason ? carry_reason : "");
    // Optional: without it, a held, dead or seated body stays on the game's pose and draw.
    const auto *placement_reason = discover_actor_placement(text);
    owned_placement_verified = !placement_reason;
    log("native: scene actor placement %s%s", placement_reason ? "unavailable: " : "ready", placement_reason ? placement_reason : "");
    if (discover_scene_actor_material(text) != actor_pose.prepare_lights) {
        log("native: independent late actor materials unavailable (stage contract)"); return false;
    }
    // Optional: without it, actors with cloth meshes stay on the ordinary path.
    ActorHooks model_hooks{};
    const auto *hooks_reason = discover_actor_hooks(text, model_hooks);
    // Optional: without it, a body carrying an aura (actor +0x714) stays on the game's drawing.
    const auto *aura_reason = hooks_reason ? hooks_reason : discover_actor_aura(text, model_hooks.model, actor_render);
    if (aura_reason) actor_render.aura_setting = actor_render.aura_frame_step = actor_render.aura_frame_call = 0;
    log("native: scene actor aura outline %s%s (radius scale %.4f, degree %.7f)", aura_reason ? "unavailable: " : "ready",
        aura_reason ? aura_reason : "", double(actor_render.aura_radius_scale), double(actor_render.aura_degree));
    const auto *cloth_reason = hooks_reason;
    if (!cloth_reason) cloth_reason = discover_cloth_client(text, actor_render.zone, model_hooks.draw[0], owned_cloth_client);
    owned_actor_buffer_factory = &scene_actor_buffers;
    log("native: scene actor cloth simulation %s%s", cloth_reason ? "unavailable: " : "ready", cloth_reason ? cloth_reason : "");
    return true;
}
uint64_t ActorHandoff::actor_parts_signature(uint32_t actor) {
    const auto model = actor ? appearance_word(actor + 0x6b8) : 0;
    return model ? model_parts_signature(model) : 0;
}

void ActorHandoff::scene_look_step(SceneRegistry &scene, uint32_t actor, const float *position, const float *direction) {
    if (!actor_pose.motion_start) return;
    scene.actor_look_step(actor, appearance_word(actor + 0x6b8), animation_input::rd(actor_render.resources), uint32_t(actor_pose.motion_start),
                          position, direction);
}
// Actor +0x840 bits 0 and 1 are head-look controls, not a tint: bit 0 is set with a fixed look point and weight
// (+0x848, +0x854; 0x10088100 in build 0x6A7297F5), bit 1 by scheduler op 0x89 for its ticks ("no look target",
// 0x1005F4B2, cleared at 0x1005F695). The only reader is the draw step's look (0x100D5B59, 0x100D5BA0), which sets
// the target weight +0x854 from them; the game then eases target and weight into model +0xB0 / +0xBC, which our
// capture and look step read. So they change nothing our capture does not already take. Excluding them froze our
// copy for the whole op: a geomancer's Geo- and Indi- casts run op 0x89, and the eyes and shadows held the pose from
// before the cast for about 2 s, up to 105 cm off at the fingers.
void ActorHandoff::scene_pose_tick(SceneRegistry &scene, uint32_t actor) {
    if (const char *excluded = !npc_shadow_candidate(actor) ? "not the ordinary NPC class (player, mount, effect or special actor)" :
            !scene_constraints(actor) ? "body constraint active (not the plain standing body path)" : nullptr) {
        scene.actor_excluded(actor, excluded); return;
    }
    const auto model = appearance_word(actor + 0x6b8), manager = animation_input::rd(actor_render.resources);
    scene.actor_tick(actor, model, manager, uint32_t(actor_pose.motion_start));
    if (!scene.actor_inputs_ready(actor, model)) return;
    const auto parts = model_parts_signature(model);
    if (!scene.actor_assets_needed(actor, model, 0, parts)) return;
    const char *cause = "asset capture refused";
    bool lasting = false;
    try {
        if (auto assets = capture_owned_actor_assets(model, manager, appearance_word(actor_render.textures), actor_render.v2_default_factor, &cause, &lasting))
            scene.actor_assets_snapshot(actor, model, 0, parts, std::move(assets));
        else scene.actor_assets_refused(actor, cause, lasting ? model : 0, 0, parts);
    } catch (const std::runtime_error &error) {
        // Incomplete or unsupported assets retain the ordinary body path.
        scene.actor_assets_refused(actor, scene_cause(error.what()));
    }
}

void ActorHandoff::scene_material_tick(SceneRegistry &scene) {
    if (!scene.schedule_actor_pose || !actor_pose.prepare_lights) return;
    for (const auto &[key, object] : scene.actor_objects) {
        auto &o = *object;
        // Eyes can become active after an interval of flat-only frames. Prepare their first frame now,
        // without advancing a native motion clock or waiting for the next actor update.
        if (scene.actor_consumers && o.actor && o.owned_pose_tick != o.actor_ticks && scene.actor_background_consumer(o))
            scene.actor_pose_snapshot(o.actor, appearance_word(o.actor + 0x6b8), animation_input::rd(actor_render.resources),
                                      uint32_t(actor_pose.motion_start), o.actor_ticks);
        scene_material_object(scene, o);
    }
}
void ActorHandoff::scene_material_object(SceneRegistry &scene, SceneObject &o) {
    if (!scene.schedule_actor_pose || !actor_pose.prepare_lights) return;
    auto *dev = appearance_read<IDirect3DDevice8 *>(appearance_word(actor_render.device) + 12);
    constexpr D3DRENDERSTATETYPE fog_states[]{D3DRS_FOGCOLOR, D3DRS_FOGSTART, D3DRS_FOGEND};
    const auto actor = uint32_t(o.actor), model = uint32_t(o.owned_assets_model);
    if (!actor || scene.actor_visual_hidden(o) || !o.owned_assets || !o.owned_pose ||
        o.owned_pose_tick != o.actor_ticks || !scene.actor_inputs_ready(actor, model) ||
        !npc_shadow_candidate(actor) || !scene_constraints(actor)) return; // +0x840 bits 0-1: see scene_pose_tick
    auto &out = *o.owned_materials;
    if (!out.begin(actor, model, scene.actor_scene_ticks)) return;
    const char *cause = "appearance refused";
    auto appearance = early_appearance(actor_render, actor, true, &cause);
    if (!appearance) { o.material_cause = cause; return; }
    // Reflective gear is drawn the game's way: the environment map on stage 1 from the camera-space normal, through
    // the game's transform (draw_actor). Each view uses its own camera, so the eyes get their own reflection.
    auto *environment = appearance->reflection_bound ? actor_environment(actor) : nullptr;
    if (appearance->reflection_bound && !environment) { o.material_cause = "reflective (environment-mapped) body without a loaded environment map"; return; }
    // A body whose recipes ask for the sky reflection (word 10) while the switch is on, but whose map or matrix inputs
    // we do not have, stays on the game's drawing rather than drawing without it.
    auto *sky = actor_render.sky_camera && actor_render.sky_light_view ? actor_sky(actor) : nullptr;
    if (!sky && reflection_switch_on())
        for (const auto &part : o.owned_assets->parts)
            for (const auto &recipe : part.recipes)
                if (recipe.authored[10] & 0x7fffffff) { o.material_cause = "sky reflection without its map or matrix inputs"; return; }
    // native.actor_material_effects = 0 (kept for comparing): "off" hands a body showing shine or
    // refraction back to the game's drawing, rather than ours without them. Without the verified layout, every body.
    if (!actor_material_layout.enabled &&
        (!actor_material_layout.discover(actor) || (appearance_word(actor + actor_material_layout.bits) & 3))) {
        o.material_cause = "shine or refraction while native.actor_material_effects = 0"; return;
    }
    DWORD fog[3];
    bool fog_ready = true;
    for (unsigned i = 0; i < 3; ++i) fog_ready &= SUCCEEDED(dev->GetRenderState(fog_states[i], &fog[i]));
    if (!fog_ready) { o.material_cause = "fog state unreadable"; return; }
#ifdef XI12_SCENE_DEBUG
    std::array<uint8_t, 0xa00> saved_actor;
    memcpy(saved_actor.data(), reinterpret_cast<const void *>(actor), saved_actor.size());
#endif
    auto *filtered = reinterpret_cast<void *>(actor + 0x180);
    auto *lights = reinterpret_cast<void *>(actor_render.scene_lights);
    std::array<Light, 5> saved_filtered;
    std::array<Light, 4> saved_lights;
    memcpy(saved_filtered.data(), filtered, sizeof saved_filtered);
    memcpy(saved_lights.data(), lights, sizeof saved_lights);
    auto &flags = *reinterpret_cast<uint32_t *>(actor + 0x88);
    auto &selection = *reinterpret_cast<uint32_t *>(actor + 0x840);
    auto &pulse = *reinterpret_cast<uint32_t *>(actor + 0x844);
    auto &ambient = *reinterpret_cast<uint32_t *>(actor_render.ambient);
    auto &primary = *reinterpret_cast<uint32_t *>(actor_pose.primary_light);
    const auto saved_flags = flags, saved_selection = selection, saved_pulse = pulse;
    const auto saved_ambient = ambient, saved_primary = primary;
    if (out.publications) {
        memcpy(filtered, out.filtered.data(), sizeof out.filtered);
        // The forced flash (bit 9): set every frame by the sub-target cursor, so the live request counts beside our own
        // run's (which the flash clears at a pulse's end); the pulse state itself is ours.
        flags |= out.flags & 0x200u;
        selection = (selection & ~0x06000004u) | (out.selection & 0x06000004u);
        pulse = out.pulse;
    }
    const auto pulse_before = pulse, selection_before = selection;
    reinterpret_cast<void(__thiscall *)(uint32_t)>(actor_pose.prepare_lights)(actor);
    out.flash = target_flash(pulse_before, pulse, selection_before);
    memcpy(out.filtered.data(), filtered, sizeof out.filtered);
    out.flags = flags; out.selection = selection; out.pulse = pulse;
    out.ambient = ambient;
    out.material = appearance->material;
    out.material.state[Ambient] = ambient;
    constexpr scene::RenderField fog_outputs[]{FogColor, FogStart, FogEnd};
    for (unsigned i = 0; i < 3; ++i) {
        DWORD value = 0; dev->GetRenderState(fog_states[i], &value);
        out.material.state[fog_outputs[i]] = value;
    }
    for (unsigned i = 0; i < 4; ++i) {
        const auto light = appearance_read<Light>(actor_render.scene_lights + i * sizeof(Light));
        if (light.type) out.material.lights[out.material.light_count++] = light;
    }
    out.light_keys = {};
    if (scene.lamps && scene.lamps->observing_bodies())
        if (const auto *keys = scene.lamps->body_keys(actor)) {
            // The selector copies its chosen slot verbatim (a point turned toward the body keeps position and range);
            // the slot is the copier's verbatim copy of the lamp. So a light whose position and range equal exactly one
            // point slot came from that slot's lamp. Ambiguous or unmatched lights keep no key.
            for (unsigned i = 0; i < out.material.light_count; ++i) {
                const auto *light = reinterpret_cast<const uint8_t *>(&out.material.lights[i]);
                uint32_t found = 0; unsigned matches = 0;
                for (unsigned k = 0; k < 4; ++k) {
                    const auto slot = actor + scene.lamps->body_slots() + 0x68 * k;
                    if (appearance_read<uint32_t>(slot) != D3DLIGHT_POINT) continue;
                    if (!memcmp(light + 0x34, reinterpret_cast<const void *>(slot + 0x34), 12) &&
                        !memcmp(light + 0x4c, reinterpret_cast<const void *>(slot + 0x4c), 4)) { found = (*keys)[k]; ++matches; }
                }
                if (matches == 1) out.light_keys[i] = found;
            }
        }
    memcpy(out.groups.data(), reinterpret_cast<const void *>(actor + 0x71c), out.groups.size());
    out.environment = environment;
    if (environment) memcpy(&out.environment_transform, reinterpret_cast<const void *>(actor_render.environment_matrix), sizeof out.environment_transform);
    out.sky = sky;
    for (unsigned i = 0; i < 3; ++i) dev->SetRenderState(fog_states[i], fog[i]);
    memcpy(filtered, saved_filtered.data(), sizeof saved_filtered);
    memcpy(lights, saved_lights.data(), sizeof saved_lights);
    flags = saved_flags; selection = saved_selection; pulse = saved_pulse;
    ambient = saved_ambient; primary = saved_primary;
#ifdef XI12_SCENE_DEBUG
    bool preserved = !memcmp(saved_actor.data(), reinterpret_cast<const void *>(actor), saved_actor.size());
    preserved &= !memcmp(saved_lights.data(), lights, sizeof saved_lights);
    for (unsigned i = 0; i < 3; ++i) {
        DWORD value = 0; preserved &= SUCCEEDED(dev->GetRenderState(fog_states[i], &value)) && value == fog[i];
    }
    ++out.native_checks; out.native_failures += !preserved;
    if (!preserved) { log("native: late actor material restoration mismatch id=%u", o.entity_id); o.material_cause = "late material state could not be restored"; return; }
#endif
    out.tick = scene.actor_scene_ticks; ++out.publications; o.material_cause = nullptr;
    o.material_producer = "once-per-native-tick late stage with owned visual state; native state restored";
}

void ActorHandoff::scene_sky_transform(SceneObject &o) {
    if (sky_transform(o.owned_materials->sky_transform)) o.owned_materials->sky_transform_ready = true;
}
bool ActorHandoff::sky_transform(D3DMATRIX &out) {
    // The body draw (0x1002B7F3 in the local client) builds it as each body is drawn: identity with m22 = m33 = -1,
    // times the scene rotation (a rotation built from one angle, 0x10012401), times the body's light view (the look-at the
    // draw step builds for this body, 0x100CC395). Its product (0x10027F70) multiplies the upper 3x3 only and
    // keeps the rest, so the matrix has no translation and its fourth row and column stay 0, 0, 0, 1.
    if (!actor_render.sky_camera || !actor_render.sky_light_view) return false;
    const auto camera = appearance_word(actor_render.sky_camera);
    if (!camera) return false;
    float c[4][4], s[4][4], d[4][4] = {{1, 0, 0, 0}, {0, -1, 0, 0}, {0, 0, -1, 0}, {0, 0, 0, 1}};
    memcpy(c, reinterpret_cast<const void *>(camera + actor_render.sky_camera_offset), sizeof c);
    memcpy(s, reinterpret_cast<const void *>(actor_render.sky_light_view), sizeof s);
    const auto multiply = [](float (&a)[4][4], const float (&b)[4][4]) {
        float r[3][3];
        for (unsigned i = 0; i < 3; ++i)
            for (unsigned j = 0; j < 3; ++j)
                r[i][j] = a[i][0] * b[0][j] + a[i][1] * b[1][j] + a[i][2] * b[2][j];
        for (unsigned i = 0; i < 3; ++i)
            for (unsigned j = 0; j < 3; ++j) a[i][j] = r[i][j];
    };
    multiply(d, c);
    multiply(d, s);
    memcpy(&out, d, sizeof d);
    return true;
}

unsigned ActorHandoff::scene_body_pose(uint32_t self,uint32_t actor,uint32_t body,uint32_t look,uint32_t model,uint32_t triangles) {
    if(!actor_render.animate || !self || !actor || !body || !look ||
        !npc_shadow_candidate(actor) || !scene_constraints(actor) ||
        appearance_word(actor+0x6b8)!=model || !appearance_read<uint8_t>(actor_render.enable_model) ||
        appearance_word(actor_render.deformation_override))return 0;
    auto *o = scene_registry && scene_registry->share_actor_pose ? scene_registry->actor_record(actor) : nullptr;
    const auto weight=appearance_read<float>(look+12);
    const auto active_look = weight==0.f || weight==-1.f ? 0u : look;
    auto *shared = o && o->shared_pose && o->shared_pose->tick == o->actor_ticks &&
        same_shared_pose(actor, model, body, active_look, *o->shared_pose) ? o->shared_pose.get() : nullptr;
    if (!shared && (appearance_word(actor+0x840)&3)) return 0;
    using Animate = uint32_t(__thiscall *)(uint32_t,uint32_t,uint32_t,uint32_t,uint32_t);
    *reinterpret_cast<uint32_t *>(self+0x30)|=1;
    *reinterpret_cast<uint32_t *>(self+0xb4)=0;
    uint32_t ok = 1;
    if (shared && scene_registry->share_actor_pose == 1) {
        publish_stock_pose(model, shared->prepared);
        if (shared->looking) std::memcpy(reinterpret_cast<void *>(model + 0xb0), shared->eased.data(), sizeof shared->eased);
        *reinterpret_cast<uint32_t *>(self+0x30) |= 0x12; // successful native wrapper's validity flags
#ifdef XI12_SCENE_DEBUG
        ++o->shared_published;
#endif
    } else {
        ok = reinterpret_cast<Animate>(actor_render.animate)(self,actor,body,appearance_word(actor+0xbc),active_look);
#ifdef XI12_SCENE_DEBUG
        if (shared && scene_registry->share_actor_pose == 2) {
            ++o->shared_audits;
            const bool same = (ok & 255) && audit_stock_pose(model, shared->prepared) &&
                (!shared->looking || !std::memcmp(reinterpret_cast<const void *>(model + 0xb0), shared->eased.data(), sizeof shared->eased));
            o->shared_mismatches += !same;
        }
#endif
    }
    // Native pose/validity remains at its stock call phase. Only the body
    // recipe/deformation/draw shell is replaced; preserve its count metadata.
    *reinterpret_cast<uint32_t *>(self+0xb4)=(ok&255)?triangles:0;
    *reinterpret_cast<uint8_t *>(self+0xb8)=0; // Stock streams are stale; force a fresh deformation on fallback.
    return ok&255?1u:2u;
}
#ifdef XI12_SCENE_DEBUG
uint32_t scene_draw_actor_debug=0;
#endif
bool ActorHandoff::scene_draw(Device *device, const scene::Material &material,
    const std::vector<ActorPartDraw> &parts, const ActorView &view, uint8_t alpha, const ActorEnvironment *environment_transform,
    uint32_t actor, bool over_light) {
    // The game's body draw (CXiSkeletonActor_DrawModel) takes the offscreen path for a fading body and for any body
    // with an aura (its flag at 0x1002B943 in the local client), whatever its alpha.
    const auto aura = scene_aura(actor);
    const auto holder = actor ? appearance_word(actor + 0x714) : 0;
    const ActorView lit{view.target, view.view, view.projection, view.lamp_lights, holder && appearance_word(holder)};
    ActorMaterialEffects effects;const ActorMaterialEffects *special=nullptr;
    if(actor_material_layout.enabled && actor) {
        if(!actor_material_layout.discover(actor))return false;
        effects=actor_material_layout.read(actor);
        if(effects.shine || effects.refract)special=&effects;
    }
#ifdef XI12_SCENE_DEBUG
    scene_draw_actor_debug=actor;
    struct Clear{~Clear(){scene_draw_actor_debug=0;}} clear_debug_actor;
#endif
    if (alpha < 128 || aura.definition)
        return draw_actor_faded(device, material, parts, reinterpret_cast<ActorLightTint>(actor_render.light_tint),
            appearance_word(actor_render.device), lit, alpha, environment_transform, aura.definition ? &aura : nullptr,special,over_light);
    return draw_actor(device, material, parts, reinterpret_cast<ActorLightTint>(actor_render.light_tint),
        appearance_word(actor_render.device), true, environment_transform, &lit,special);
}

// The aura's definition and angle behind an actor (0: none), every read guarded: the eyes' ordering under path tracing
// (device.cpp) asks it of each character in the frame's snapshot, and one gone since left its old place to be read (an
// access violation in the headset with path tracing; a character there has no aura, as one with nothing there).
static void aura_words(uint32_t actor, uint32_t &definition, int32_t &angle) {
    definition = 0, angle = 0;
    __try {
        const auto holder = appearance_word(actor + 0x714);
        definition = holder ? appearance_word(holder) : 0;
        angle = int32_t(appearance_word(actor + 0x718));
    } __except (EXCEPTION_EXECUTE_HANDLER) { definition = 0, angle = 0; }
}

ActorAura ActorHandoff::scene_aura(uint32_t actor) {
    // The game's test (0x10039420 and the outline pass): setting 200 on, the definition pointer through the draw
    // wrapper (actor +0x714) and the definition it points to.
    if (!actor || !actor_render.aura_setting) return {};
    uint32_t definition;
    int32_t angle;
    aura_words(actor, definition, angle);
    if (!definition || !reinterpret_cast<int(__cdecl *)(int)>(actor_render.aura_setting)(200)) return {};
    return {definition, angle, actor_render.aura_radius_scale, actor_render.aura_degree};
}

void ActorHandoff::scene_aura_step(uint32_t actor) {
    // The outline pass turns the aura after drawing it: angle += the whole part of the game's frame step (at least 1; with
    // XIris's timing the whole 60ths its own call there gets, so it turns at the game's speed at any frame rate).
    const auto aura = scene_aura(actor);
    if (!aura.definition) return;
    const auto step = GameTime::tick_at(actor_render.aura_frame_call, actor_render.aura_frame_step);
    *reinterpret_cast<int32_t *>(actor + 0x718) += int32_t(step);
#ifdef XI12_SCENE_DEBUG
    // Each definition once: what the game holds for the outline (count, then radius and stored colour per entry).
    static uint32_t logged[64], logged_count;
    if (logged_count < 64 && std::find(logged, logged + logged_count, aura.definition) == logged + logged_count) {
        logged[logged_count++] = aura.definition;
        const unsigned count = appearance_read<uint8_t>(aura.definition + 0x31);
        char text[512]; int at = 0;
        for (unsigned i = 0; i < count && i < 12 && at < 440; ++i)
            at += snprintf(text + at, sizeof text - at, " %.2f:%08X", double(appearance_read<float>(aura.definition + 0x3c + 8 * i)),
                appearance_word(aura.definition + 0x40 + 8 * i));
        text[at] = 0;
        log("native: scene actor aura actor=%08X holder=%08X definition=%08X count=%u angle=%d step=%.3f entries:%s",
            actor, appearance_word(actor + 0x714), aura.definition, count, aura.angle, double(step), text);
    }
#endif
}

bool ActorHandoff::npc_shadow_candidate(uint32_t actor) {
    const auto table = appearance_word(actor);
    return appearance_word(table + 0x188) == actor_render.area_getter &&
        appearance_word(table + 0x230) == actor_render.mode_getter &&
        appearance_word(table + 0x110) == actor_pose.blend &&
        appearance_word(table + 0x1bc) == actor_pose.position &&
        appearance_word(table + 0x1c0) == actor_pose.direction;
}

} // namespace xi12::native
