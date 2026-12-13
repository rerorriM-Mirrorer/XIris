// The look's live choices (src/native/look_settings.cpp): commands, the master switch, the file channel.
#include "look_settings.hpp"
#include "vr/vr_settings.hpp"
#include "panel/panel_rows.hpp"
#include "helper_start_note.hpp"
#include <windows.h>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>
using namespace xi12::native;
namespace xi12 { void log(const char *, ...) {} }   // the renderer's log, not needed here
int main() {
    unsigned checks = 0;
#define CHECK(x) do { ++checks; if (!(x)) { std::printf("FAIL %d: %s\n", __LINE__, #x); return 1; } } while (0)
    CHECK(!xi12_look_command("look on"));   // no device yet

    uint32_t w = 7;
    CHECK(look_parse_world("game", w) && w == 0);
    CHECK(look_parse_world("screen", w) && w == 100);
    CHECK(look_parse_world("25", w) && w == 25 && look_parse_world("200", w) && w == 200);
    for (auto bad : {"24", "201", "", "50%", "5x", "-50", "screen2"}) CHECK(!look_parse_world(bad, w));

    LookOptions o;
    CHECK(o.look == 0 && o.world == 100 && o.resize == 1 && o.names_after == 1 && o.motion == 1 && o.view == 0);   // off, the recommended look behind the key
    CHECK(o.jitter == JitterOff && o.mip_bias == 0);   // off even with the look on, until DLSS uses them
    CHECK(look_effective(o).world == 0 && look_effective(o).names_after == 0);
    o = LookOptions{1, 0, 0, 0, 0};
    for (auto bad : {"", "look", "look maybe", "world", "world 10", "resize blur", "names under", "status now", "unknown",
                     "look on extra", "world screen junk", "jitter", "jitter maybe", "jitter 8", "jitter on extra",
                     "jitter big", "jitter big 0", "jitter big 601", "jitter big 5x", "jitter big 60 now", "jitter on 60",
                     "mipbias", "mipbias -1", "mipbias big", "shift on"}) {
        LookOptions before = o;
        CHECK(!look_apply_command(o, bad) && o == before);
    }
    CHECK(look_apply_command(o, "world screen") && o.world == 100);
    CHECK(look_apply_command(o, "world next") && o.world == 75);
    CHECK(look_apply_command(o, "world next") && o.world == 50);
    CHECK(look_apply_command(o, "world next") && o.world == 0);
    CHECK(look_apply_command(o, "world next") && o.world == 100);
    CHECK(look_apply_command(o, "world 67") && o.world == 67);
    CHECK(look_apply_command(o, "resize sharp") && o.resize == 1 && look_apply_command(o, "resize toggle") && o.resize == 0);
    CHECK(look_apply_command(o, "names after") && o.names_after == 1);
    CHECK(look_apply_command(o, "motion on") && o.motion == 1 && look_apply_command(o, "motion toggle") && o.motion == 0);
    CHECK(look_apply_command(o, "jitter on") && o.jitter == JitterOn && look_apply_command(o, "jitter big 90") && o.jitter == JitterBig);
    CHECK(o.jitter_frames == 90 && look_same_picture(o, o));
    { LookOptions again = o; CHECK(look_apply_command(again, "jitter big 120") && look_same_picture(again, o) && !(again == o)); }
    CHECK(look_apply_command(o, "jitter toggle") && o.jitter == JitterOff && o.jitter_frames == 0);
    CHECK(look_apply_command(o, "jitter toggle") && o.jitter == JitterOn);
    CHECK(look_apply_command(o, "jitter off") && o.jitter == JitterOff);
    CHECK(look_apply_command(o, "mipbias on") && o.mip_bias == 1 && look_apply_command(o, "mipbias toggle") && o.mip_bias == 0);
    CHECK(look_apply_command(o, "view error") && o.view == ViewError && look_apply_command(o, "view next") && o.view == ViewDepth);
    CHECK(look_apply_command(o, "view next") && o.view == ViewKind && look_apply_command(o, "view next") && o.view == ViewSun);
    CHECK(look_apply_command(o, "view next") && o.view == ViewSunOnly && look_apply_command(o, "view next") && o.view == ViewNoSun);
    CHECK(look_apply_command(o, "view next") && o.view == ViewBounce && look_apply_command(o, "view next") && o.view == ViewBounceMeters);
    CHECK(look_apply_command(o, "view next") && o.view == ViewBounceRays && look_apply_command(o, "view next") && o.view == ViewClosed);
    CHECK(look_apply_command(o, "view next") && o.view == ViewTruth && look_apply_command(o, "view next") && o.view == ViewBetween);
    CHECK(look_apply_command(o, "view next") && o.view == ViewPicture);
    {   // frame generation's check: the helper and the motion picture with it, DLSS or not
        LookOptions fg = o;
        fg.look = 1;
        CHECK(look_apply_command(fg, "view between") && fg.view == ViewBetween && look_helper_view(ViewBetween));
        fg.dlss = DlssOff, fg.sun = 0, fg.helper = HelperOff, fg.motion = 0;
        CHECK(look_effective(fg).helper == HelperOn && look_effective(fg).motion == 1 && look_effective(fg).view == ViewBetween);
        CHECK(look_describe(fg).find("made frames only") != std::string::npos);
    }
    CHECK(look_apply_command(o, "view sun") && o.view == ViewSun);
    CHECK(look_apply_command(o, "view off") && o.view == ViewPicture);
    { // the sun check view shows what the sun pass did: with the sun off it holds the sun on (the helper with it) while
      // it shows, the choice kept; with the master off, the picture. It is a view, not a different picture.
        LookOptions s{};
        s.look = 1;
        CHECK(look_apply_command(s, "view sun") && s.view == ViewSun && s.sun == 0 && look_effective(s).view == ViewSun &&
              look_effective(s).sun == 1 && look_effective(s).helper == HelperOn);
        CHECK(look_describe(s).find("showing the sun check view (held on for it: Sun & Moon Shadows)") != std::string::npos);
        CHECK(look_apply_command(s, "sun on") && look_effective(s).view == ViewSun && look_effective(s).helper == HelperOn);
        CHECK(look_describe(s).find("showing the sun check view") != std::string::npos && look_describe(s).find("held on") == std::string::npos);
        LookOptions v = s;
        CHECK(look_apply_command(v, "view off") && look_same_picture(v, s) && !(v == s) && look_effective(v).view == ViewPicture);
        CHECK(look_apply_command(s, "look off") && look_effective(s).view == ViewPicture && look_effective(s).helper == HelperOff &&
              s.view == ViewSun);
    }
    CHECK(!look_apply_command(o, "view sideways") && !look_apply_command(o, "stats 0") && !look_apply_command(o, "stats 99999"));
    { const uint32_t serial = o.stats_serial; CHECK(look_apply_command(o, "stats 120") && o.stats_frames == 120 && o.stats_serial == serial + 1); }
    CHECK(look_apply_command(o, "off") && o.look == 0 && look_apply_command(o, "toggle") && o.look == 1);
    { // A check view is not a different picture; motion is.
        LookOptions v = o; CHECK(look_apply_command(v, "view kind") && look_same_picture(v, o) && !(v == o));
        LookOptions m = o; CHECK(look_apply_command(m, "motion toggle") && !look_same_picture(m, o));
        LookOptions j = o; CHECK(look_apply_command(j, "jitter on") && !look_same_picture(j, o));   // a change starts the motion fresh
        LookOptions b = o; CHECK(look_apply_command(b, "mipbias on") && !look_same_picture(b, o));
    }
    // the helper's round trip; every "on" or "mark" is a new try (a new serial), "off" is not.
    CHECK(LookOptions{}.helper == HelperOff);
    for (auto bad : {"helper", "helper maybe", "helper on now", "helper 1"}) { LookOptions before = o; CHECK(!look_apply_command(o, bad) && o == before); }
    {
        const uint32_t serial = o.helper_serial;
        CHECK(look_apply_command(o, "helper on") && o.helper == HelperOn && o.helper_serial == serial + 1);
        LookOptions again = o;
        CHECK(look_apply_command(again, "helper on") && again == o && again.helper_serial == serial + 2);   // same picture, a new try
        CHECK(look_apply_command(o, "helper mark") && o.helper == HelperMark && o.helper_serial == serial + 2);
        LookOptions h = o; CHECK(look_apply_command(h, "helper on") && !look_same_picture(h, o));   // a change starts the motion fresh
        CHECK(look_apply_command(o, "helper toggle") && o.helper == HelperOff && o.helper_serial == serial + 2);
        CHECK(look_apply_command(o, "helper toggle") && o.helper == HelperOn && o.helper_serial == serial + 3);
        CHECK(look_describe(o).find("helper's round trip") != std::string::npos);
        CHECK(look_apply_command(o, "helper off") && o.helper == HelperOff && look_describe(o).find("no helper") != std::string::npos);
        CHECK(look_apply_command(o, "helper mark") && look_effective(o).helper == HelperMark);
    }
    // The start values: the world at the screen's size, the lamp balls off, and the game's own lighting (the sun's switch
    // off, so none of XIris's light is in effect). The other lighting values are Medium's, and said so (the preset the
    // lighting comes back with): with the lighting on, the whole lighting chain is in effect.
    {
        const LookOptions start = look_start(), off = look_effective(start);
        CHECK(start.sun == 0 && look_preset_of(start) == 2 && start.sharpen == 0.1f &&
              look_values(start).find("\npreset=2\npreset_keys=sun,detail,") != std::string::npos);
        CHECK(off.sun == 0 && off.sun_own == 0 && off.sun_bounce == 0 && off.lamps_own == 0 && off.ao == 0 && off.sun_soft == 0);
        LookOptions lit = start;
        CHECK(look_apply_command(lit, "preset medium") && lit.sun == 1 && look_preset_of(lit) == 2);
        const LookOptions s = lit, e = look_effective(s);
        CHECK(s.look == 1 && s.world == 100 && s.dlss == DlssOff && s.dlss_last == DlssDlaa && s.vr_dlss == DlssBalanced && s.detail == 1);
        CHECK(s.sun == 1 && s.sun_own == 1 && s.sun_rock == RockRound && s.rock_soft == 0.1f);
        CHECK(s.sun_soft == 1 && s.sun_size == 0.65f && s.sun_horizon == 1 && s.sun_horizon_height == 20.f &&
              s.sun_darkness == 0.3f && s.sun_characters_shade == 0.2f);
        CHECK(s.sun_bounce == 1 && s.bounce_strength == 0.75f && s.bounce_sky == 1.f && s.bounce_colour == 0.75f && s.bounce_floor == 0.35f &&
              s.bounce_lamp_strength == 1.5f && s.bounce_caves == 1 && s.bounce_ours == 1 && s.cave_light == 1.f && s.min_light == 0.75f && s.glow_light == 0.5f);
        CHECK(s.lamps_own == 1 && s.lamp_strength == 1.75f && s.lamp_reach == 3.f && s.lamp_size == 0.f &&
              s.lamps_body == 1 && s.lamps_all == 0 && s.lamps_balls == 0 && s.lamps_plants == 0);
        CHECK(s.ao == 1 && s.ao_strength == 1.f && s.ao_radius == 2.5f && s.shafts == 0 && s.glows == 0 && s.glows_still == 1);
        // The quality presets: each sets only its own keys (never DLSS, path tracing's switch, the frame limit or a look
        // dial); a change to one of them is "custom" (0); Off switches the sun off and back on with the next; an unknown
        // name changes nothing.
        CHECK(look_preset_of(s) == 2 && look_values(s).find("\npreset=2\npreset_keys=sun,detail,") != std::string::npos);
        LookOptions p = s;
        p.dlss = DlssQuality, p.traced = 1, p.fps_limit = 90, p.bounce_strength = 1.25f;
        for (const char *name : {"low", "medium", "high", "ultra"}) {
            CHECK(look_apply_command(p, (std::string("preset ") + name).c_str()));
            CHECK(p.dlss == DlssQuality && p.traced == 1 && p.fps_limit == 90 && p.bounce_strength == 1.25f);
        }
        CHECK(look_preset_of(p) == 4 && p.traced_bounces == 3 && p.traced_lamps == 2 && p.lamps_far == 5.f && p.vr_edge == 0.f && p.shafts == 1);
        CHECK(look_apply_command(p, "preset low") && look_preset_of(p) == 1 && !p.sun_soft && p.lamps_own == 0 && p.ao == 0 && p.detail == 0 && p.sun == 1);
        CHECK(look_apply_command(p, "preset high") && look_preset_of(p) == 3 && look_apply_command(p, "lamps far 4") && look_preset_of(p) == 0);
        CHECK(look_apply_command(p, "preset off") && p.sun == 0 && look_preset_of(p) == 0 && p.lamps_far == 4.f &&
              look_effective(p).lamps_own == 0);
        CHECK(look_apply_command(p, "preset ultra") && p.sun == 1 && look_preset_of(p) == 4);
        const LookOptions before_bad = p;
        CHECK(!look_apply_command(p, "preset extreme") && !look_apply_command(p, "preset") && p == before_bad);
        CHECK(e.helper == HelperOn && e.motion == 1 && e.sun == 1 && e.sun_own == 1 && e.sun_bounce == 1 && e.lamps_own == 1 && e.ao == 1 &&
              e.sun_soft == 1 && e.sun_horizon == 1 && e.bounce_ours == 1 && e.game_light == 0);
        // What xi12look's window no longer offers does nothing in the start look: one that is live again
        // belongs back in the window. (Four more do nothing by how the renderer draws: glows_still while the far glows
        // are hidden and the turned faces' rule; the names after our sharp copy matter while DLSS is off, as at start.)
        const auto still = [&](auto flip) { LookOptions f = s; flip(f); return look_effective(f) == e; };
        CHECK(s.names_after == 1 && !still([](LookOptions &f) { f.names_after = 0; }));   // (with DLSS off at start the names after our sharp copy matter: kept on)
        CHECK(still([](LookOptions &f) { f.sun_strength = 0.3f; }));
        CHECK(still([](LookOptions &f) { f.bounce_floor = 1.f; }));
        CHECK(still([](LookOptions &f) { f.bounce_caves = 0; }));
        CHECK(still([](LookOptions &f) { f.lamps_enclosed = 0; }));
        CHECK(still([](LookOptions &f) { f.game_light = 0; }));
        CHECK(!still([](LookOptions &f) { f.ao = 0; }));
        // A diagnostics check holds what it needs while it is chosen (look_hold_for_check), the choices kept; off, or another
        // chosen, the frame is as before. One view at a time: the views, path tracing's parts and AO alone.
        {
            const LookOptions d = start, plain = look_effective(d);   // preset Off: the sun's switch off, Medium's values
            std::string on, gone;
            look_check_holds(d, on, gone);
            CHECK(on.empty() && gone.empty() && look_values(d).find("\ncheck_on=\ncheck_off=\n") != std::string::npos);
            for (const char *name : {"motion", "error", "depth", "kind", "sun", "sunonly", "nosun", "bounce", "meters", "rays",
                                     "closed", "truth", "between"}) {
                LookOptions v = d;
                CHECK(look_apply_command(v, (std::string("view ") + name).c_str()) && v.sun == 0 && look_effective(v).view == v.view);
                CHECK(look_apply_command(v, "view off") && v == d && look_effective(v) == plain);
            }
            LookOptions c = d;
            CHECK(look_apply_command(c, "view closed"));
            look_check_holds(c, on, gone);
            CHECK(on == "Sun & Moon Shadows" && gone.empty() &&
                  look_values(c).find("\ncheck_on=Sun & Moon Shadows\ncheck_off=\n") != std::string::npos);
            LookOptions g = s;   // Medium with GI off: where no sky is seen holds it on
            g.sun_bounce = 0;
            CHECK(look_apply_command(g, "view closed") && look_effective(g).sun_bounce == 1 && look_effective(g).view == ViewClosed);
            look_check_holds(g, on, gone);
            CHECK(on == "Global Illumination (GI)" && gone.empty());
            LookOptions p = d;   // path tracing's parts: path tracing and all it starts from, DLAA without a mode
            CHECK(look_apply_command(p, "traced view direct") && p.traced == 0 && p.dlss == DlssOff);
            const LookOptions pe = look_effective(p);
            CHECK(pe.traced == 1 && pe.traced_view == 1 && pe.dlss == DlssDlaa && pe.sun_bounce == 1 && pe.bounce_ours == 1);
            look_check_holds(p, on, gone);
            CHECK(on == "Sun & Moon Shadows, Upscaling (DLAA / Native AA), Path Tracing" && gone.empty());
            CHECK(look_traced_dlss(p) == DlssDlaa);   // (the check's DLAA, without a mode)
            CHECK(look_apply_command(p, "view sunonly") && p.traced_view == 0 && p.view == ViewSunOnly);
            CHECK(look_apply_command(p, "ao view on") && p.view == ViewPicture && p.ao_view == 1);
            CHECK(look_apply_command(p, "traced view albedo") && p.ao_view == 0 && p.traced_view == 5);
            CHECK(look_apply_command(p, "view off") && p.traced_view == 0 && p.ao_view == 0);
            LookOptions a = s;   // Medium with path tracing running: AO alone holds it off; the helper's views pause it
            a.traced = 1, a.dlss = DlssDlaa;
            CHECK(look_effective(a).traced == 1);
            CHECK(look_apply_command(a, "ao view on") && look_effective(a).traced == 0 && look_effective(a).ao_view == 1 && a.traced == 1);
            look_check_holds(a, on, gone);
            CHECK(on.empty() && gone == "Path Tracing");
            CHECK(look_apply_command(a, "view meters") && a.ao_view == 0);
            look_check_holds(a, on, gone);
            CHECK(on.empty() && gone == "Path Tracing");
            CHECK(look_apply_command(a, "view bounce"));   // GI Only is our scenery's own: path tracing goes on
            look_check_holds(a, on, gone);
            CHECK(on.empty() && gone.empty());
            LookOptions l = s;   // the overlays and the comparison switches hold theirs too
            l.lamps_own = 0;
            CHECK(look_apply_command(l, "lamps balls on") && look_effective(l).lamps_balls == 1 && l.lamps_own == 0);
            LookOptions t = d;
            CHECK(look_apply_command(t, "sun tuning off") && look_effective(t).sun == 1 && look_effective(t).sun_own == 1);
            LookOptions m = d;   // the master off: the game's picture, nothing held
            m.look = 0;
            CHECK(look_apply_command(m, "view sunonly") && look_effective(m).view == ViewPicture && look_effective(m).sun == 0);
            look_check_holds(m, on, gone);
            CHECK(on.empty() && gone.empty());
        }
        // xiris.ini over the start: nothing in the file is the start itself; each key read alone; a text not understood
        // keeps the start value and is told once.
        std::map<std::string, std::string> ini;
        std::vector<std::string> told;
        const auto get = [&](const char *key) { const auto it = ini.find(key); return it == ini.end() ? std::string() : it->second; };
        const auto complain = [&](const std::string &line) { told.push_back(line); };
        LookOptions r = look_start();
        look_read_ini(r, get, complain);
        CHECK(r == look_start() && told.empty());
        ini = {{"native.look", "off"}, {"native.rt_sun", "off"}, {"native.rt_lamps_strength", "2"}, {"native.dlss", "quality"},
               {"native.vr_dlss", "dlaa"}, {"native.world_size", "game"}, {"native.vsync", "1"}, {"native.legacy_shadows", "1"},
               {"native.look_helper", "mark"}, {"native.rt_sun_rock", "flat"}, {"native.rt_sun_darkness", "-0.5"}, {"native.upscaler", "fsr"},
               {"native.rt_traced_regen", "on"}};
        r = look_start();
        look_read_ini(r, get, complain);
        CHECK(r.look == 0 && r.sun == 0 && r.lamp_strength == 2.f && r.dlss == DlssQuality && r.dlss_last == DlssQuality &&
              r.vr_dlss == DlssDlaa && r.world == 0 && r.vsync == 1 && r.game_shadows == 1 && r.helper == HelperMark &&
              r.sun_rock == RockFlat && r.sun_darkness == -0.5f && r.upscaler == UpscalerFsr && r.traced_regen == 1 && told.empty());
        CHECK(r.sun_own == 1 && r.ao == 1 && r.lamp_reach == 3.f);   // what the file leaves out stays the start's
        // Path tracing's Character Brightness by its older name: that 1.3 is today's 1 (the newer name wins over it).
        ini = {{"native.rt_traced_characters", "1.3"}};
        r = look_start();
        look_read_ini(r, get, complain);
        CHECK(r.traced_characters > 0.999f && r.traced_characters < 1.001f && told.empty());
        ini = {{"native.rt_traced_characters", "1.3"}, {"native.rt_traced_bodies", "2"}};
        r = look_start();
        look_read_ini(r, get, complain);
        CHECK(r.traced_characters == 2.f && told.empty());
        // Minimum brightness: 0 with the look off (the picture as it was), a live control, in the values and the ini; only with
        // the game's light made ours (the old path keeps bounce_floor).
        CHECK(LookOptions{}.min_light == 0.f);
        const auto lit_start = [] { LookOptions o = look_start(); look_preset(o, 2); return o; };   // (the lighting on: Medium)
        LookOptions ml = lit_start();
        CHECK(look_apply_command(ml, "bounce minimum 0.4") && ml.min_light == 0.4f && look_same_picture(ml, lit_start()) && !(ml == lit_start()));
        CHECK(look_effective(ml).min_light == 0.4f && look_values(ml).find("\nmin_light=0.400\n") != std::string::npos);
        CHECK(look_describe(ml).find("nowhere below 40 % of the zone's ambient") != std::string::npos);
        CHECK(!look_apply_command(ml, "bounce minimum 3.5") && !look_apply_command(ml, "bounce minimum x") && ml.min_light == 0.4f);
        CHECK(look_apply_command(ml, "bounce minimum 2.5") && ml.min_light == 2.5f && look_apply_command(ml, "bounce minimum 0.4"));
        LookOptions mo = ml; mo.bounce_ours = 0; CHECK(look_effective(mo).min_light == 0.f);
        ini = {{"native.rt_min_light", "0.25"}};
        r = look_start();
        look_read_ini(r, get, complain);
        CHECK(r.min_light == 0.25f && told.empty());
        ini = {{"native.cel", "on"}, {"native.cel_outline", "0.5"}, {"native.cel_tones", "4"}};
        r = look_start();
        look_read_ini(r, get, complain);
        CHECK(r.cel == 1 && r.cel_outline == 0.5f && r.cel_tones == 4.f && r.cel_width == 2.5f && told.empty());
        // Glowing bodies' own light: 0 with the look off, a live control, in the values and the ini.
        CHECK(LookOptions{}.glow_light == 0.f);
        LookOptions gb = lit_start();
        CHECK(look_apply_command(gb, "bounce glowing 0.25") && gb.glow_light == 0.25f && look_same_picture(gb, lit_start()) && !(gb == lit_start()));
        CHECK(look_effective(gb).glow_light == 0.25f && look_values(gb).find("\nglow_light=0.250\n") != std::string::npos);
        CHECK(look_describe(gb).find("glowing bodies keep 25 % of their own light") != std::string::npos);
        CHECK(!look_apply_command(gb, "glow sharp"));   // (the try-out's choice, gone)
        CHECK(!look_apply_command(gb, "bounce glowing 1.5") && !look_apply_command(gb, "bounce glowing") && gb.glow_light == 0.25f);
        ini = {{"native.rt_glow_light", "1"}};
        r = look_start();
        look_read_ini(r, get, complain);
        CHECK(r.glow_light == 1.f && told.empty());
        // DLSS 5's dials in the ini: 800 % stored comes in at each top, untold; below 0 or not a number is told.
        ini = {{"native.dlss5_amount", "8"}, {"native.dlss5_tone", "8.000"}, {"native.dlss5_detail", "8"}, {"native.dlss5_skin", "8"}};
        r = look_start();
        look_read_ini(r, get, complain);
        CHECK(r.dlss5_amount == 8.f && r.dlss5_tone == 3.f && r.dlss5_detail == 1.5f && r.dlss5_skin == 4.f && told.empty());
        ini = {{"native.dlss5_tone", "2.5"}, {"native.dlss5_detail", "-1"}, {"native.dlss5_skin", "lots"}};
        r = look_start();
        look_read_ini(r, get, complain);
        CHECK(r.dlss5_tone == 2.5f && r.dlss5_detail == look_start().dlss5_detail && r.dlss5_skin == look_start().dlss5_skin && told.size() == 2);
        told.clear();
        // Material Maps' top, 1.25 since December 2026 (3 before): a look saved above it comes in at the top, untold.
        ini = {{"native.material_maps", "3"}};
        r = look_start();
        look_read_ini(r, get, complain);
        CHECK(r.material_maps == 1.25f && told.empty());
        // The frame limit: the screen at start, live, in the values and the ini; the old test aid read where it is alone.
        LookOptions fl = look_start();
        CHECK(fl.fps_limit == 1 && fl.fps_background == 0 && look_values(fl).find("\nfps_limit=1\nfps_background=0\n") != std::string::npos);
        CHECK(look_apply_command(fl, "fps 60") && fl.fps_limit == 60 && look_same_picture(fl, look_start()) && !(fl == look_start()));
        CHECK(look_describe(fl).find("the frame rate held at 60") != std::string::npos);
        CHECK(look_apply_command(fl, "fps off") && fl.fps_limit == 0 && look_apply_command(fl, "fps screen") && fl.fps_limit == 1);
        CHECK(!look_apply_command(fl, "fps 19") && !look_apply_command(fl, "fps 1001") && !look_apply_command(fl, "fps fast") && fl.fps_limit == 1);
        CHECK(look_apply_command(fl, "fps background 30") && fl.fps_background == 30 && !look_apply_command(fl, "fps background screen"));
        CHECK(look_describe(fl).find("(30 behind other windows)") != std::string::npos);
        ini = {{"native.fps_limit", "144"}, {"native.fps_background", "20"}};
        r = look_start();
        look_read_ini(r, get, complain);
        CHECK(r.fps_limit == 144 && r.fps_background == 20 && told.empty());
        ini = {{"native.max_fps", "400"}};
        r = look_start();
        look_read_ini(r, get, complain);
        CHECK(r.fps_limit == 400 && told.empty());
        ini = {{"native.max_fps", "0"}};
        r = look_start();
        look_read_ini(r, get, complain);
        CHECK(r.fps_limit == 0 && told.empty());
        // Smooth motion is always on: no setting, no command, not in the values.
        LookOptions sm = look_start();
        CHECK(!look_apply_command(sm, "smooth off") && !look_apply_command(sm, "smooth on") && sm == look_start());
        CHECK(look_values(sm).find("\nsmooth=") == std::string::npos);
        // Cutscenes faster: normal at start, 2 to 6 live, in the values and the ini.
        LookOptions cs = look_start();
        CHECK(cs.cutscene_speed == 1 && look_values(cs).find("\ncutscene_speed=1\n") != std::string::npos);
        CHECK(look_apply_command(cs, "cutscene 3") && cs.cutscene_speed == 3 && look_describe(cs).find("cutscenes 3 times as fast") != std::string::npos);
        CHECK(!look_apply_command(cs, "cutscene 7") && !look_apply_command(cs, "cutscene 0") && !look_apply_command(cs, "cutscene fast") && cs.cutscene_speed == 3);
        CHECK(look_apply_command(cs, "cutscene off") && cs.cutscene_speed == 1);
        ini = {{"native.cutscene_speed", "4"}};
        r = look_start();
        look_read_ini(r, get, complain);
        CHECK(r.cutscene_speed == 4 && told.empty());
        // Frame generation: off at start, 2x live (the helper and the motion picture with it, DLSS or not), in the values,
        // the description and the ini; off with the master switch.
        LookOptions fg = look_start();
        CHECK(fg.framegen == 0 && look_values(fg).find("\nframegen=0\n") != std::string::npos);
        const uint32_t serial = fg.helper_serial;
        CHECK(look_apply_command(fg, "framegen 2x") && fg.framegen == 1 && fg.helper_serial == serial + 1);
        CHECK(look_describe(fg).find("frame generation 2x") != std::string::npos && look_values(fg).find("\nframegen=1\n") != std::string::npos);
        fg.look = 1, fg.dlss = DlssOff, fg.sun = 0, fg.helper = HelperOff, fg.motion = 0;
        CHECK(look_effective(fg).framegen == 1 && look_effective(fg).helper == HelperOn && look_effective(fg).motion == 1);
        fg.look = 0;
        CHECK(look_effective(fg).framegen == 0);
        // 3x and 4x: two and three frames between each two (the card may allow fewer: the renderer shows what it allows).
        CHECK(look_apply_command(fg, "framegen 3x") && fg.framegen == 2 && look_describe(fg).find("frame generation 3x") != std::string::npos);
        CHECK(look_apply_command(fg, "framegen 4x") && fg.framegen == 3 && look_values(fg).find("\nframegen=3\n") != std::string::npos);
        CHECK(!look_apply_command(fg, "framegen 5x") && fg.framegen == 3);
        CHECK(look_apply_command(fg, "framegen toggle") && fg.framegen == 0 && look_apply_command(fg, "framegen on") && fg.framegen == 1);
        CHECK(look_apply_command(fg, "framegen off") && fg.framegen == 0);
        ini = {{"native.framegen", "2x"}};
        r = look_start();
        look_read_ini(r, get, complain);
        CHECK(r.framegen == 1 && told.empty());
        ini = {{"native.framegen", "4x"}};
        r = look_start();
        look_read_ini(r, get, complain);
        CHECK(r.framegen == 3 && told.empty());
        ini = {{"native.framegen", "5x"}};
        r = look_start();
        look_read_ini(r, get, complain);
        CHECK(r.framegen == 0 && told.size() == 1);
        told.clear();
        // Who makes them: automatic at start; NVIDIA's or AMD's by the file too.
        ini = {{"native.framegen_by", "fsr"}};
        r = look_start();
        look_read_ini(r, get, complain);
        CHECK(look_start().framegen_by == UpscalerAuto && r.framegen_by == UpscalerFsr && told.empty());
        ini = {{"native.framegen_by", "xess"}};
        r = look_start();
        look_read_ini(r, get, complain);
        CHECK(r.framegen_by == UpscalerAuto && told.size() == 1);
        told.clear();
        // Spacewarp in the headset: on at start, live, in the values, the description and the ini.
        LookOptions sw = look_start();
        CHECK(sw.vr_spacewarp == 1 && look_values(sw).find("\nvr_spacewarp=1\n") != std::string::npos);
        CHECK(look_apply_command(sw, "spacewarp off") && sw.vr_spacewarp == 0 && !(sw == look_start()));
        CHECK(look_describe(sw).find("no spacewarp in the headset") != std::string::npos && look_values(sw).find("\nvr_spacewarp=0\n") != std::string::npos);
        CHECK(look_apply_command(sw, "spacewarp toggle") && sw.vr_spacewarp == 1 && !look_apply_command(sw, "spacewarp 2x"));
        ini = {{"native.vr_spacewarp", "0"}};
        r = look_start();
        look_read_ini(r, get, complain);
        CHECK(r.vr_spacewarp == 0 && told.empty());
        // One frame ahead in the headset: on at start, live, in the values, the description and the ini.
        LookOptions ahead = look_start();
        CHECK(ahead.vr_ahead == 1 && look_values(ahead).find("\nvr_ahead=1\n") != std::string::npos);
        CHECK(look_apply_command(ahead, "vr ahead off") && ahead.vr_ahead == 0 && !(ahead == look_start()));
        CHECK(look_describe(ahead).find("the headset not ahead") != std::string::npos && look_values(ahead).find("\nvr_ahead=0\n") != std::string::npos);
        CHECK(look_apply_command(ahead, "vr ahead toggle") && ahead.vr_ahead == 1);
        ini = {{"native.vr_ahead", "0"}};
        r = look_start();
        look_read_ini(r, get, complain);
        CHECK(r.vr_ahead == 0 && told.empty());
        ini = {{"native.fps_limit", "off"}, {"native.max_fps", "400"}};   // the new key wins
        r = look_start();
        look_read_ini(r, get, complain);
        CHECK(r.fps_limit == 0 && told.empty());
        // The values fit their buffer with room to spare (look_values' own; the add-on reads them with the state after).
        CHECK(look_values(look_start()).size() < 3000);
        ini = {{"native.rt_sun", "maybe"}, {"native.rt_lamps_strength", "9"}, {"native.dlss", "sideways"}, {"native.world_size", "500"},
               {"native.vsync", "yes"}, {"native.look_helper", "toggle"}, {"native.rt_sun_rock", "on"}, {"native.upscaler", "xess"}};
        r = look_start();
        look_read_ini(r, get, complain);
        CHECK(r == look_start() && told.size() == 8);
        CHECK(told[0].find("native.rt_sun = maybe not understood (off or on)") == 0);
    }
    {   // DLSS (DLAA) brings the helper, the motion, the shift and the texture sharpness; toggle remembers DLAA.
        LookOptions d = o;
        d.helper = HelperOff, d.motion = 0, d.jitter = JitterOff, d.mip_bias = 0;
        const uint32_t serial = d.helper_serial;
        CHECK(look_apply_command(d, "dlss dlaa") && d.dlss == DlssDlaa && d.helper_serial == serial + 1);
        const LookOptions e = look_effective(d);
        CHECK(e.helper == HelperOn && e.motion == 1 && e.jitter == JitterOn && e.mip_bias == 1 && e.dlss == DlssDlaa);
        CHECK(look_describe(d).find("upscaling DLAA") != std::string::npos && look_describe(d).find("no helper") == std::string::npos);
        LookOptions t = d;
        CHECK(look_apply_command(t, "dlss toggle") && t.dlss == DlssOff && !look_same_picture(t, d));
        CHECK(look_apply_command(t, "dlss toggle") && t.dlss == DlssDlaa);
        CHECK(look_apply_command(t, "dlss off") && t.dlss == DlssOff && look_describe(t).find("upscaling off") != std::string::npos);
        for (auto bad : {"dlss", "dlss quality2", "dlss flip 3", "dlss flip 1.5", "dlss flip", "dlss on"}) {   // (the shift's test flip: gone)
            LookOptions before = d; CHECK(!look_apply_command(d, bad) && d == before);
        }
        LookOptions off = d; off.look = 0; CHECK(look_effective(off).dlss == 0 && look_effective(off).jitter == 0);
        LookOptions big = d; big.jitter = JitterBig;   // the big test shift pauses DLSS, keeping the helper and motion
        CHECK(look_effective(big).jitter == JitterBig && look_effective(big).dlss == DlssOff && look_effective(big).helper == HelperOn);
        LookOptions names = d; names.names_after = 0; CHECK(look_effective(names).names_after == 1);   // names after DLSS
    }
    {   // The upscaler for those modes: automatic at start; a choice (a new try too), in the values and the description.
        LookOptions u = look_start();
        const uint32_t serial = u.helper_serial;
        CHECK(u.upscaler == UpscalerAuto && look_apply_command(u, "upscaler fsr") && u.upscaler == UpscalerFsr && u.helper_serial == serial + 1);
        CHECK(!look_same_picture(u, look_start()) && look_values(u).find("\nupscaler=2\n") != std::string::npos &&
              look_describe(u).find("by FSR") != std::string::npos);
        // Mode 1 by the upscaler's own name: Native AA with FSR, DLAA with DLSS, both while automatic.
        u.dlss = DlssDlaa, u.vr_dlss = DlssQuality;
        CHECK(look_describe(u).find("upscaling Native AA (in the headset Quality) by FSR") != std::string::npos &&
              look_describe(u).find("DLAA") == std::string::npos);
        CHECK(look_apply_command(u, "upscaler dlss") && u.upscaler == UpscalerDlss &&
              look_describe(u).find("upscaling DLAA (in the headset Quality) by DLSS") != std::string::npos);
        CHECK(look_apply_command(u, "upscaler auto") && u.upscaler == UpscalerAuto &&
              look_describe(u).find("upscaling DLAA or Native AA (in the headset Quality) by DLSS or FSR (automatic)") != std::string::npos);
        // AMD's Ray Regeneration for path tracing with FSR: off at start; a switch, in the values.
        LookOptions a = look_start();
        CHECK(a.traced_regen == 0 && look_apply_command(a, "traced regen on") && a.traced_regen == 1 &&
              look_values(a).find("traced_regen=1") != std::string::npos && !(a == look_start()));
        CHECK(look_apply_command(a, "traced regen off") && a == look_start() && !look_apply_command(a, "traced regen maybe"));
        for (auto bad : {"upscaler", "upscaler xess"}) {
            LookOptions before = u; CHECK(!look_apply_command(u, bad) && u == before);
        }
    }
    {   // Frame generation's maker, the same way: a choice (a new try too), in the values and the description.
        LookOptions g = look_start();
        const uint32_t serial = g.helper_serial;
        CHECK(look_apply_command(g, "framegen by fsr") && g.framegen_by == UpscalerFsr && g.helper_serial == serial + 1 &&
              !(g == look_start()) && look_values(g).find("\nframegen_by=2\n") != std::string::npos);
        CHECK(look_apply_command(g, "framegen 2x") && look_describe(g).find("frame generation 2x by FSR") != std::string::npos);
        CHECK(look_apply_command(g, "framegen by dlss") && g.framegen_by == UpscalerDlss && look_apply_command(g, "framegen by auto") &&
              g.framegen_by == UpscalerAuto && look_describe(g).find("frame generation 2x,") != std::string::npos);
        for (auto bad : {"framegen by", "framegen by xess"}) {
            LookOptions before = g; CHECK(!look_apply_command(g, bad) && g == before);
        }
    }
    {   // the modes, next, the toggle remembering the last mode, and the render sizes.
        LookOptions m = o;
        CHECK(look_apply_command(m, "dlss quality") && m.dlss == DlssQuality && m.dlss_last == DlssQuality && look_dlss_upscales(m.dlss));
        CHECK(look_describe(m).find("upscaling Quality") != std::string::npos);
        CHECK(look_apply_command(m, "dlss next") && m.dlss == DlssBalanced && look_apply_command(m, "dlss next") && m.dlss == DlssPerformance);
        CHECK(look_apply_command(m, "dlss next") && m.dlss == DlssDlaa && !look_dlss_upscales(m.dlss));
        CHECK(look_apply_command(m, "dlss performance") && look_apply_command(m, "dlss toggle") && m.dlss == DlssOff);
        CHECK(look_apply_command(m, "dlss toggle") && m.dlss == DlssPerformance);
        CHECK(look_apply_command(m, "dlss off") && look_apply_command(m, "dlss next") && m.dlss == DlssPerformance);   // off: the last mode
        uint32_t w = 0, h = 0;
        look_dlss_render_size(DlssQuality, 5120, 2160, w, h); CHECK(w == 3413 && h == 1440);
        look_dlss_render_size(DlssBalanced, 5120, 2160, w, h); CHECK(w == 2970 && h == 1253);
        look_dlss_render_size(DlssPerformance, 5120, 2160, w, h); CHECK(w == 2560 && h == 1080);
        look_dlss_render_size(DlssQuality, 1920, 1080, w, h); CHECK(w == 1280 && h == 720);
        look_dlss_render_size(DlssPerformance, 100, 100, w, h); CHECK(w == 64 && h == 64);
        for (auto bad : {"dlss ultra", "dlss quality 2"}) { LookOptions before = m; CHECK(!look_apply_command(m, bad) && m == before); }
    }
    {   // the ray-traced sun: on brings the helper and the motion (its camera); not a new helper try.
        LookOptions s = o;
        s.look = 1;
        const uint32_t serial = s.helper_serial;
        LookOptions before = s;
        CHECK(look_apply_command(s, "sun on") && s.sun == 1 && s.helper_serial == serial && !(s == before));
        LookOptions e = look_effective(s);
        CHECK(e.sun == 1 && e.helper != HelperOff && e.motion == 1);
        // With DLSS on (the usual build), the toggle is the same picture for the motion: no fresh start, no DLSS reset.
        LookOptions with = s; with.dlss = DlssDlaa; LookOptions without = with; without.sun = 0;
        CHECK(look_same_picture(look_effective(with), look_effective(without)) && !(look_effective(with) == look_effective(without)));
        LookOptions plain = s; plain.helper = HelperOff; CHECK(look_effective(plain).helper == HelperOn);
        CHECK(look_describe(e).find("sun shadows on") != std::string::npos);
        LookOptions off = s; off.look = 0; CHECK(look_effective(off).sun == 0);
        CHECK(look_apply_command(s, "sun toggle") && s.sun == 0 && look_apply_command(s, "sun toggle") && s.sun == 1);
        for (auto bad : {"sun bright", "sun on 2"}) { LookOptions before = s; CHECK(!look_apply_command(s, bad) && s == before); }
        // Its strength (0 to 1), live: no new picture for the motion.
        LookOptions st = s;
        CHECK(look_apply_command(st, "sun strength 0.6") && std::fabs(st.sun_strength - 0.6f) < 1e-6f && look_same_picture(st, s) && !(st == s));
        CHECK(look_describe(look_effective(st)).find("strength 0.60") != std::string::npos);
        for (auto bad : {"sun strength 1.5", "sun strength -0.1", "sun strength x"}) { LookOptions before = st; CHECK(!look_apply_command(st, bad) && st == before); }
        // Trees and fences casting and characters in the shadows: no settings, the sun always has them (look_always_on).
        // The headset's eyes still read sun_cutouts: on with the sun, off without it or under the master. Their old
        // commands: the check of old settings below.
        CHECK(look_effective(s).sun_cutouts == 1);
        { LookOptions dark = s; dark.sun = 0; CHECK(look_effective(dark).sun_cutouts == 0); }
        { LookOptions master = s; master.look = 0; CHECK(look_effective(master).sun_cutouts == 0); }
        for (auto bad : {"sun bodies on", "sun cutout on", "sun character on"}) { LookOptions before = s, c = s; CHECK(!look_apply_command(c, bad) && c == before); }
        // the smooth sun and moon (on by default), live: not a new picture for the motion or DLSS (a switch must
        // not reset their history), off under the master (Ctrl+Alt+F1 gives the game's steps), and independent of the
        // sun's shadows (it moves the game's own light).
        CHECK(LookOptions{}.sun_smooth == 1);
        LookOptions sm = s;
        CHECK(look_apply_command(sm, "sun smooth off") && sm.sun_smooth == 0 && look_same_picture(sm, s) && !(sm == s));
        CHECK(look_same_picture(look_effective(sm), look_effective(s)) && !(look_effective(sm) == look_effective(s)));
        CHECK(look_effective(s).sun_smooth == 1 && look_effective(sm).sun_smooth == 0);
        CHECK(look_describe(sm).find("the sun and moon in the game's 2.4-second steps") != std::string::npos);
        CHECK(look_describe(s).find("the sun and moon moving smoothly") != std::string::npos);
        CHECK(look_apply_command(sm, "sun smooth toggle") && sm.sun_smooth == 1 && sm == s);
        CHECK(look_apply_command(sm, "sun smooth on") && sm.sun_smooth == 1 && look_apply_command(sm, "sun smooth toggle") && sm.sun_smooth == 0);
        LookOptions noon = s; noon.sun = 0;   // no sun shadows: still smooth, and its switch still works
        CHECK(look_effective(noon).sun_smooth == 1 && look_effective(noon).sun == 0);
        CHECK(look_apply_command(noon, "sun smooth off") && noon.sun_smooth == 0 && noon.sun == 0 && look_apply_command(noon, "sun smooth on"));
        CHECK(look_describe(noon).find("moving smoothly") != std::string::npos);
        LookOptions stepped = s; stepped.look = 0;
        CHECK(look_effective(stepped).sun_smooth == 0 && stepped.sun_smooth == 1);   // kept for when the master is on
        CHECK(look_same_picture(look_effective(s), look_effective(sm)) && look_effective(sm).sun_cutouts == look_effective(s).sun_cutouts);
        for (auto bad : {"sun smooth", "sun smooth maybe", "sun smooth on now", "sun smoothed on", "sun smooth 1", "smooth maybe", "smooth on"}) {
            LookOptions before = sm; CHECK(!look_apply_command(sm, bad) && sm == before);
        }
        CHECK(look_values(s).find("sun_smooth=1\n") != std::string::npos && look_values(sm).find("sun_smooth=0\n") != std::string::npos);
        // a held time of day (off, noon by default): a check, kept with the look off, the hour as 18.5 or 18:30
        CHECK(LookOptions{}.sun_stage == 0 && LookOptions{}.sun_hour == 12.f);
        LookOptions held = s;
        CHECK(look_apply_command(held, "sun stage on") && held.sun_stage == 1 && look_same_picture(held, s) && !(held == s));
        CHECK(look_apply_command(held, "sun hour 18:30") && held.sun_hour == 18.5f && look_describe(held).find("held at 18:30") != std::string::npos);
        CHECK(look_apply_command(held, "sun hour 6.25") && held.sun_hour == 6.25f && look_describe(held).find("held at 06:15") != std::string::npos);
        CHECK(look_apply_command(held, "sun hour 24:00") && held.sun_hour == 24.f && look_describe(held).find("held at 00:00") != std::string::npos);
        CHECK(look_values(held).find("sun_stage=1\nsun_hour=24.000\n") != std::string::npos);
        LookOptions held_off = held; held_off.look = 0;
        CHECK(look_effective(held_off).sun_stage == 1 && look_effective(held_off).sun_hour == 24.f);
        for (auto bad : {"sun hour 25", "sun hour -1", "sun hour 24:01", "sun hour 12:60", "sun hour 12:30x", "sun hour :30", "sun hour",
                         "sun hour 71582789:00",   // (an hour whose minutes no longer fit a whole number)
                         "sun stage", "sun stage 1"}) {
            LookOptions before = held; CHECK(!look_apply_command(held, bad) && held == before);
        }
        CHECK(look_apply_command(held, "sun stage off") && held.sun_stage == 0 && look_describe(held).find("held at") == std::string::npos);
        // ... or the day sped up from the hour, a whole day in 1 minute by default (0.25 to 10): a check the same way,
        // holding the time of day by itself
        CHECK(LookOptions{}.sun_run == 0 && LookOptions{}.sun_day_minutes == 1.f);
        LookOptions run = s;
        CHECK(look_apply_command(run, "sun run on") && run.sun_run == 1 && look_same_picture(run, s) && !(run == s));
        CHECK(look_describe(run).find("a whole day in 1.00 minutes from 12:00") != std::string::npos);
        CHECK(look_apply_command(run, "sun daylength 2.5") && run.sun_day_minutes == 2.5f && look_same_picture(run, s) &&
              look_describe(run).find("a whole day in 2.50 minutes") != std::string::npos);
        CHECK(look_values(run).find("sun_run=1\nsun_day_minutes=2.500\n") != std::string::npos);
        LookOptions run_off = run; run_off.look = 0;
        CHECK(look_effective(run_off).sun_run == 1 && look_effective(run_off).sun_day_minutes == 2.5f);
        for (auto bad : {"sun daylength 0.2", "sun daylength 11", "sun daylength", "sun run"}) {
            LookOptions before = run; CHECK(!look_apply_command(run, bad) && run == before);
        }
        CHECK(look_apply_command(run, "sun run off") && run.sun_run == 0 && look_describe(run).find("a whole day") == std::string::npos);
        // Faces turned from the sun take other objects' shadows with the sun on (the turned faces' rule, its gate 2 units:
        // no setting, look_helper.inl), said in the description; nothing without the sun. Its old commands are refused.
        CHECK(look_describe(s).find(", faces turned from the sun take shadows") != std::string::npos);
        { LookOptions dusk = s; dusk.sun = 0; CHECK(look_describe(dusk).find("faces turned") == std::string::npos); }
        for (auto bad : {"sun turned off", "sun turned on", "sun turned gate 3"}) { LookOptions c = s; CHECK(!look_apply_command(c, bad) && c == s); }
        // Our own sun and moon light: off by default, with the sun only, its
        // own switch, not a new picture for the motion or DLSS; the turned faces' rule kept as it is (a frame whose own
        // light cannot run is today's sun, rule included; the helper skips the rule where our own light draws); the
        // rounded-rock mode round or flat, round without our own light; the sun-only and no-sun views only with it.
        const auto npos = std::string::npos;
        CHECK(LookOptions{}.sun_own == 0 && LookOptions{}.sun_rock == RockRound);
        LookOptions ow = s;
        CHECK(look_apply_command(ow, "sun own on") && ow.sun_own == 1 && look_same_picture(ow, s) && !(ow == s));
        CHECK(look_effective(ow).sun_own == 1 &&
              look_effective(ow).sun_cutouts == 1);
        CHECK(look_describe(ow).find(", our own sun and moon light (the game's rounded light, gone where "
                                     "a face turns from it)") != npos && look_describe(ow).find("faces turned") == npos);
        CHECK(look_apply_command(ow, "sun rock flat") && ow.sun_rock == RockFlat && look_same_picture(ow, s) &&
              look_describe(ow).find("our own sun and moon light (each face by its own facing)") != npos);
        CHECK(look_values(ow).find("\nsun_own=1\nsun_rock=1\n") != npos &&
              look_values(s).find("sun_own=0\nsun_rock=0\n") != npos);
        CHECK(look_apply_command(ow, "sun rock toggle") && ow.sun_rock == RockRound && look_apply_command(ow, "sun rock toggle") &&
              ow.sun_rock == RockFlat && look_apply_command(ow, "sun rock round") && ow.sun_rock == RockRound);
        CHECK(look_apply_command(ow, "sun own toggle") && ow.sun_own == 0 && ow == s);
        { LookOptions r = s; r.sun_rock = RockFlat; CHECK(look_effective(r).sun_rock == RockRound && r.sun_rock == RockFlat); }
        // The game's sun-lit layers taking our own light, those layers drawn only under shadow maps, our light on everything:
        // no settings (look_always_on), none in the values. Their old commands: the check of old settings below.
        CHECK(look_values(s).find("\nsun_rock=0\nsun_soft=") != npos);
        // Shadow maps in place of rays: off at start, a switch, sent in the values and named in the description.
        {
            LookOptions m = s; m.sun = 1;
            CHECK(LookOptions{}.sun_maps == 0 && look_values(m).find("\nsun_maps=0\n") != npos);
            const unsigned previous_serial = m.helper_serial;
            CHECK(look_apply_command(m, "sun maps on") && m.sun_maps == 1 && m.helper_serial == previous_serial + 1 && look_values(m).find("\nsun_maps=1\n") != npos &&
                  look_describe(m).find("shadow maps") != npos && look_apply_command(m, "sun maps off") && m.sun_maps == 0);
            // On: as a card without ray tracing, what needs rays is off in what the frame uses, also under a check that would
            // hold it on (GI's views, a path tracing view, AO Only, the light sources); the shadows and our own light stay.
            LookOptions r = m; r.sun_own = r.sun_bounce = r.bounce_ours = r.lamps_own = r.ao = r.traced = 1; r.dlss = DlssDlaa;
            CHECK(look_effective(r).sun_bounce && look_effective(r).lamps_own && look_effective(r).traced);
            r.sun_maps = 1;
            const LookOptions e = look_effective(r);
            CHECK(!e.sun_bounce && !e.lamps_own && !e.ao && !e.traced && !e.bounce_ours && e.sun && e.sun_own && e.sun_maps);
            for (const char *check : { "view bounce", "view truth", "view closed", "traced view albedo", "ao view on", "lamps balls on" }) {
                LookOptions h = r;
                CHECK(look_apply_command(h, check));
                const LookOptions he = look_effective(h);
                CHECK(!he.sun_bounce && !he.lamps_own && !he.ao && !he.traced && he.view == ViewPicture && !he.traced_view && !he.ao_view && !he.lamps_balls);
            }
            CHECK(look_traced_needs(r, false).find("ray tracing") != npos);
        }
        // Soft shadow edges: off at start, a switch and the light's size, nothing without our own light.
        CHECK(LookOptions{}.sun_soft == 0 && LookOptions{}.sun_size == 0.53f);
        {
            LookOptions so = s; so.sun_own = 1;
            CHECK(look_values(so).find("\nsun_soft=0\nsun_size=0.530\nsun_bounce=") != npos && look_describe(so).find("soft shadow edges") == npos);
            CHECK(look_apply_command(so, "sun soft on") && so.sun_soft == 1 && look_effective(so).sun_soft == 1 &&
                  look_describe(so).find("soft shadow edges (the light 0.53 degrees wide)") != npos);
            CHECK(look_apply_command(so, "sun size 1.25") && so.sun_size == 1.25f && look_values(so).find("sun_soft=1\nsun_size=1.250\n") != npos);
            for (auto bad : {"sun soft", "sun soft maybe", "sun softer on", "sun size", "sun size 0", "sun size 2.5", "sun size big", "sun soft on now"}) {
                LookOptions before = so; CHECK(!look_apply_command(so, bad) && so == before);
            }
            LookOptions without = so; without.sun_own = 0;   // kept for when our own light is on
            CHECK(look_effective(without).sun_soft == 0 && without.sun_soft == 1);
            CHECK(look_apply_command(so, "sun soft toggle") && so.sun_soft == 0);
        }
        // Dawn and dusk's fade: off (the game's light) at start, nothing without our own light. (The path's shape, 90 % of
        // the game's swing and never under 20 degrees, is no setting: look_helper.inl. Its old commands are refused.)
        CHECK(LookOptions{}.sun_horizon == 0 && LookOptions{}.sun_horizon_height == 8.f);
        {
            LookOptions du = s; du.sun_own = 1;
            CHECK(look_values(du).find("\nsun_horizon=0\nsun_horizon_height=8.000\nsun_tilt=") != npos &&
                  look_describe(du).find("horizon") == npos && look_describe(du).find("try-outs") == npos);
            CHECK(look_apply_command(du, "sun horizon on") && du.sun_horizon == 1 && look_effective(du).sun_horizon == 1 &&
                  look_describe(du).find("the sun and moon fading at the horizon (below 8 degrees)") != npos);
            CHECK(look_apply_command(du, "sun fadeheight 12") && du.sun_horizon_height == 12.f && look_values(du).find("sun_horizon=1\nsun_horizon_height=12.000\n") != npos);
            for (auto bad : {"sun horizon", "sun horizon maybe", "sun fadeheight", "sun fadeheight 1", "sun fadeheight 31", "sun path 0.6",
                             "sun path 1", "sun lowest 15", "sun lowest 0", "sun hold on", "sun hold off"}) {
                LookOptions before = du; CHECK(!look_apply_command(du, bad) && du == before);
            }
            LookOptions without = du; without.sun_own = 0;   // kept for when our own light is on
            const LookOptions ew = look_effective(without);
            CHECK(ew.sun_horizon == 0 && without.sun_horizon == 1);
            CHECK(look_apply_command(du, "sun horizon toggle") && du.sun_horizon == 0);
        }
        // Contact shading (ambient occlusion): off at start, a switch, two dials and a check view; nothing without our own
        // sun light.
        CHECK(LookOptions{}.ao == 0 && LookOptions{}.ao_strength == 0.6f && LookOptions{}.ao_radius == 1.5f && LookOptions{}.ao_view == 0);
        {
            LookOptions ao = s; ao.sun_own = 1;
            CHECK(look_values(ao).find("\nao=0\nao_strength=0.600\nao_radius=1.500\nao_view=0\n") != npos && look_describe(ao).find("contact shading") == npos);
            CHECK(look_apply_command(ao, "ao on") && ao.ao == 1 && look_effective(ao).ao == 1 &&
                  look_describe(ao).find("contact shading (60 %, within 1.50 units, characters too)") != npos);
            CHECK(look_apply_command(ao, "ao strength 0.8") && ao.ao_strength == 0.8f && look_apply_command(ao, "ao radius 2.5") && ao.ao_radius == 2.5f &&
                  look_values(ao).find("\nao=1\nao_strength=0.800\nao_radius=2.500\nao_view=0\n") != npos);
            CHECK(look_apply_command(ao, "ao view on") && ao.ao_view == 1 && look_describe(ao).find("shown alone") != npos &&
                  look_apply_command(ao, "ao view toggle") && ao.ao_view == 0);
            for (auto bad : {"ao", "ao maybe", "ao strength", "ao strength 1.5", "ao strength -1", "ao radius 0.1", "ao radius 5", "ao view", "ao on now"}) {
                LookOptions before = ao; CHECK(!look_apply_command(ao, bad) && ao == before);
            }
            LookOptions without = ao; without.sun_own = 0;   // kept for when our own light is on
            CHECK(look_effective(without).ao == 0 && without.ao == 1);
            CHECK(look_apply_command(ao, "ao toggle") && ao.ao == 0);
        }
        // Light shafts: off at start, a switch and a dial.
        CHECK(LookOptions{}.shafts == 0 && LookOptions{}.shaft_strength == 0.5f);
        {
            LookOptions sh = s;
            CHECK(look_values(sh).find("\nshafts=0\nshaft_strength=0.500\n") != npos && look_describe(sh).find("light shafts") == npos);
            CHECK(look_apply_command(sh, "shafts on") && sh.shafts == 1 && look_apply_command(sh, "shafts strength 1.2") && sh.shaft_strength == 1.2f &&
                  look_values(sh).find("\nshafts=1\nshaft_strength=1.200\n") != npos);
            for (auto bad : {"shafts", "shafts maybe", "shafts strength", "shafts strength 2.5", "shafts strength -1", "shafts on now"}) {
                LookOptions before = sh; CHECK(!look_apply_command(sh, bad) && sh == before);
            }
            CHECK(look_apply_command(sh, "shafts toggle") && sh.shafts == 0);
        }
        // The ball check: off at the start, a switch of lamps as our own lights, nothing without them.
        CHECK(LookOptions{}.lamps_balls == 0);
        {
            LookOptions lp = s;
            CHECK(look_apply_command(lp, "sun on") && look_apply_command(lp, "sun own on") && look_apply_command(lp, "lamps on"));
            CHECK(look_values(lp).find("\nlamps_balls=0\n") != npos);
            CHECK(look_apply_command(lp, "lamps balls toggle") && lp.lamps_balls == 1 && look_describe(lp).find("shown as balls") != npos &&
                  look_values(lp).find("\nlamps_balls=1\n") != npos);
            for (auto bad : {"lamps balls on now"}) {
                LookOptions before = lp; CHECK(!look_apply_command(lp, bad) && lp == before);
            }
            LookOptions without = lp;   // lamps off while the balls (a check) show: held on for them; the check off, off
            CHECK(look_apply_command(without, "lamps off") && look_effective(without).lamps_own == 1 && look_effective(without).lamps_balls == 1);
            CHECK(look_apply_command(without, "lamps balls off") && look_effective(without).lamps_own == 0 && look_effective(without).lamps_balls == 0);
        }
        // Cave Brightness: 100 % at the start, 0 to 2. With GI the meters carry it; without GI, with our own light, a cave's
        // fixed light is kept as the game draws it at that share. The old indoor switch and sliders are gone.
        CHECK(LookOptions{}.cave_light == 1.f && look_values(LookOptions{}).find("\ncave_light=1.000\n") != npos);
        {
            LookOptions cl = s;
            CHECK(look_apply_command(cl, "cave light 1.5") && cl.cave_light == 1.5f && look_values(cl).find("\ncave_light=1.500\n") != npos &&
                  look_effective(cl).cave_light == 1.5f);
            CHECK(look_apply_command(cl, "cave light 0") && cl.cave_light == 0.f && look_apply_command(cl, "cave light 2") && cl.cave_light == 2.f);
            for (auto bad : {"cave light", "cave light 2.5", "cave light -1", "cave light bright", "lamps indoors on", "lamps indoorlight 0.5",
                             "lamps indoorchars 0.5", "bounce fill 1"}) {
                LookOptions before = cl; CHECK(!look_apply_command(cl, bad) && cl == before);
            }
            CHECK(look_apply_command(cl, "sun on") && look_apply_command(cl, "sun own on") && look_apply_command(cl, "sun bounce on") &&
                  look_effective(cl).bounce_ours == 1 &&
                  look_describe(cl).find("in caves the game's own light") == npos);   // (with GI)
            LookOptions no_gi = cl;
            CHECK(look_apply_command(no_gi, "sun bounce off") && look_effective(no_gi).bounce_ours == 0 &&
                  look_describe(no_gi).find("in caves the game's own light (our lamps) at 200 %") != npos);
            CHECK(look_apply_command(no_gi, "cave light 1") && look_describe(no_gi).find("in caves the game's own light (our lamps)") != npos &&
                  look_describe(no_gi).find("(our lamps) at") == npos);
            LookOptions no_own = no_gi;
            CHECK(look_apply_command(no_own, "sun own off") && look_describe(no_own).find("in caves the game's own light") == npos);
        }
        // A lamp's own body lit: off at the start; with our own lamps only.
        CHECK(LookOptions{}.lamps_body == 0 && look_values(LookOptions{}).find("\nlamps_body=0\n") != npos);
        {
            LookOptions lb = s;
            CHECK(look_apply_command(lb, "lamps body on") && lb.lamps_body == 1 && look_effective(lb).lamps_body == 0);
            CHECK(look_apply_command(lb, "sun on") && look_apply_command(lb, "sun own on") && look_apply_command(lb, "lamps on") &&
                  look_effective(lb).lamps_body == 1 && look_describe(lb).find("lamps lighting their own lantern") != npos);
            for (auto bad : {"lamps body", "lamps body maybe"}) {
                LookOptions before = lb; CHECK(!look_apply_command(lb, bad) && lb == before);
            }
        }
        // Which glowing things are lamps: plants and mushrooms not at the start, crystals and windows yes; each a switch,
        // said with lamps as our own lights where it differs from the start.
        CHECK(LookOptions{}.lamps_plants == 0 && LookOptions{}.lamps_crystals == 1 && LookOptions{}.lamps_windows == 1);
        CHECK(look_values(LookOptions{}).find("\nlamps_plants=0\nlamps_crystals=1\nlamps_windows=1\n") != npos);
        // DLSS 5, a trial: off at first and from XIris's start, tone and detail at the model's whole change (where the
        // community's tools start them), skin detail at 0 (on the game's painted faces it roughens the skin), its own skin
        // mask on, its model NVIDIA's default, one pass; it brings the helper and the motion picture, and goes with the master.
        CHECK(LookOptions{}.dlss5 == 0 && look_start().dlss5 == 0 && LookOptions{}.dlss5_amount == 1.f && LookOptions{}.dlss5_tone == 1.f &&
              LookOptions{}.dlss5_detail == 1.f && LookOptions{}.dlss5_skin == 0.f && LookOptions{}.dlss5_look == 0 &&
              LookOptions{}.dlss5_automask == 1 && LookOptions{}.dlss5_model == 0 && LookOptions{}.dlss5_passes == 1 &&
              look_values(LookOptions{}).find("\ndlss5=0\ndlss5_amount=1.000\ndlss5_tone=1.000\ndlss5_detail=1.000\ndlss5_skin=0.000\ndlss5_look=0\n") != npos);
        {
            LookOptions n = s;
            n.helper = 0, n.dlss = 0, n.sun = 0, n.framegen = 0, n.view = 0;
            const uint32_t serial = n.helper_serial;
            CHECK(look_apply_command(n, "dlss5 on") && n.dlss5 == 1 && n.helper_serial == serial + 1 && look_effective(n).helper && look_effective(n).motion &&
                  look_describe(n).find("DLSS 5 (a trial; 100 %)") != npos && look_values(n).find("\ndlss5=1\n") != npos);
            CHECK(look_apply_command(n, "dlss5 amount 0.5") && n.dlss5_amount == 0.5f && look_apply_command(n, "dlss5 tone 1") && n.dlss5_tone == 1.f &&
                  look_apply_command(n, "dlss5 detail 0") && n.dlss5_detail == 0.f && look_apply_command(n, "dlss5 skin 0.25") && n.dlss5_skin == 0.25f &&
                  look_apply_command(n, "dlss5 look cinematic") && n.dlss5_look == 2 && look_apply_command(n, "dlss5 look natural") && n.dlss5_look == 1 &&
                  look_values(n).find("\ndlss5=1\ndlss5_amount=0.500\ndlss5_tone=1.000\ndlss5_detail=0.000\ndlss5_skin=0.250\ndlss5_look=1\n") != npos);
            LookOptions other = n;
            CHECK(look_apply_command(other, "dlss5 skin 0") && !(other == n) && look_apply_command(other, "dlss5 toggle") && other.dlss5 == 0);
            for (auto bad : {"dlss5", "dlss5 maybe", "dlss5 amount", "dlss5 amount -0.5", "dlss5 tone x", "dlss5 detail -1", "dlss5 skin -0.1",
                             "dlss5 look", "dlss5 look 3", "dlss5 strength 1", "dlss5 model", "dlss5 model e", "dlss5 automask maybe", "dlss5 mix",
                             "dlss5 passes", "dlss5 passes 0", "dlss5 passes 5", "dlss5 passes 1.5"}) {
                LookOptions before = n; CHECK(!look_apply_command(n, bad) && n == before);
            }
            // Its passes, 1 to 4: each a change (they take new pictures); back to one.
            for (uint32_t i = 4; i >= 1; --i) {
                LookOptions before = n;
                char line[24];
                std::snprintf(line, sizeof line, "dlss5 passes %u", i);
                CHECK(look_apply_command(n, line) && n.dlss5_passes == i && !(n == before) == (i != before.dlss5_passes));
            }
            CHECK(look_apply_command(n, "dlss5 passes 2.000") && n.dlss5_passes == 2 && look_values(n).find("\ndlss5_passes=2\n") != npos &&
                  look_apply_command(n, "dlss5 passes 1"));
            // NVIDIA's own skin mask and its model: each a setting, each a change (the model takes new pictures).
            for (uint32_t i = 0; i < 5; ++i) {
                static const char *models[] = {"dlss5 model default", "dlss5 model a", "dlss5 model b", "dlss5 model c", "dlss5 model d"};
                LookOptions before = n;
                CHECK(look_apply_command(n, models[i]) && n.dlss5_model == i && (i == before.dlss5_model || !(n == before)));
            }
            LookOptions masked = n;
            CHECK(look_apply_command(n, "dlss5 automask off") && n.dlss5_automask == 0 && !(n == masked) &&
                  look_values(n).find("\ndlss5_mix=0\ndlss5_automask=0\ndlss5_model=4\ndlss5_passes=1\n") != npos && look_apply_command(n, "dlss5 automask on"));
            CHECK(look_apply_command(n, "off") && n.dlss5 == 1 && look_effective(n).dlss5 == 0);
        }
        // ... and our own mixing of its change onto our picture: off at first (the preset Full: its picture as NVIDIA made
        // it). Its tools wait at what they were before: half of our own broad light kept, its colours whole, no limits,
        // near-white lights ours, characters whole and effects and sky by half, at the full size.
        {
            const LookOptions z{};
            CHECK(z.dlss5_mix == 0 && z.dlss5_keep == 0.5f && z.dlss5_colors == 1.f && z.dlss5_brighten == 1.f && z.dlss5_darken == 1.f && z.dlss5_lights == 1 &&
                  z.dlss5_characters == 1.f && z.dlss5_effects == 0.5f && z.dlss5_sky == 0.5f && z.dlss5_size == 0 && z.dlss5_compare == 0 &&
                  look_dlss5_preset_of(z) == 5 &&
                  look_values(z).find("\ndlss5_preset=5\ndlss5_size=0\ndlss5_keep=0.500\ndlss5_colors=1.000\ndlss5_lights=1\ndlss5_brighten=1.000\n"
                                      "dlss5_darken=1.000\ndlss5_characters=1.000\ndlss5_effects=0.500\ndlss5_sky=0.500\ndlss5_compare=0\n"
                                      "dlss5_mix=0\ndlss5_automask=1\ndlss5_model=0\ndlss5_passes=1\n") != npos);
            LookOptions n = z;
            // The three presets of our own turn the mixing on; NVIDIA's Own turns it off again and leaves its tools as they were.
            CHECK(look_apply_command(n, "dlss5 preset faithful") && n.dlss5_mix == 1 && n.dlss5_tone == 0.f && n.dlss5_detail == 0.7f && n.dlss5_keep == 1.f &&
                  look_dlss5_preset_of(n) == 1 && look_apply_command(n, "dlss5 preset strong") && n.dlss5_tone == 0.7f && n.dlss5_keep == 0.f &&
                  look_dlss5_preset_of(n) == 3 && look_values(n).find("\ndlss5_preset=3\n") != npos);
            CHECK(look_apply_command(n, "dlss5 keep 0.25") && n.dlss5_keep == 0.25f && look_dlss5_preset_of(n) == 0 &&   // (custom)
                  look_values(n).find("\ndlss5_preset=0\n") != npos && look_apply_command(n, "dlss5 preset balanced") && look_dlss5_preset_of(n) == 2 &&
                  n.dlss5_mix == 1 && n.dlss5_keep == 0.5f);
            CHECK(look_apply_command(n, "dlss5 keep 0.25") && look_apply_command(n, "dlss5 preset nvidia") && n.dlss5_mix == 0 && n.dlss5_tone == 0.3f &&
                  n.dlss5_detail == 0.7f && n.dlss5_keep == 0.25f && look_dlss5_preset_of(n) == 4 && look_apply_command(n, "dlss5 tone 1") &&
                  look_dlss5_preset_of(n) == 0 && look_apply_command(n, "dlss5 tone 0.3") && look_apply_command(n, "dlss5 mix on") && n.dlss5_mix == 1 &&
                  look_dlss5_preset_of(n) == 0 && look_apply_command(n, "dlss5 mix off") && look_dlss5_preset_of(n) == 4);
            // Full: its picture as NVIDIA made it with both dials at 100 %, where the community's tools start them.
            CHECK(look_apply_command(n, "dlss5 preset full") && n.dlss5_mix == 0 && n.dlss5_tone == 1.f && n.dlss5_detail == 1.f &&
                  n.dlss5_keep == 0.25f && look_dlss5_preset_of(n) == 5 && look_values(n).find("\ndlss5_preset=5\n") != npos &&
                  look_apply_command(n, "dlss5 mix on") && look_dlss5_preset_of(n) == 0 && look_apply_command(n, "dlss5 preset balanced"));
            CHECK(look_apply_command(n, "dlss5 colors 0") && n.dlss5_colors == 0.f && look_apply_command(n, "dlss5 brighten 0.5") &&
                  n.dlss5_brighten == 0.5f && look_apply_command(n, "dlss5 darken 0") && n.dlss5_darken == 0.f &&
                  look_apply_command(n, "dlss5 characters 0") && n.dlss5_characters == 0.f && look_apply_command(n, "dlss5 effects 1") &&
                  n.dlss5_effects == 1.f && look_apply_command(n, "dlss5 sky 0.2") && n.dlss5_sky == 0.2f &&
                  look_apply_command(n, "dlss5 lights off") && n.dlss5_lights == 0 && look_apply_command(n, "dlss5 compare on") && n.dlss5_compare == 1);
            for (uint32_t i = 0; i < 4; ++i) {
                static const char *sizes[] = {"dlss5 size full", "dlss5 size high", "dlss5 size balanced", "dlss5 size performance"};
                LookOptions before = n;
                CHECK(look_apply_command(n, sizes[i]) && n.dlss5_size == i && (i == before.dlss5_size || !(n == before)));
            }
            // NVIDIA's own four dials: Amount to 800 % (its file refuses no number; the picture is noise by 1600 %), Light
            // and Color to 300 %, Detail to 150 %, Faces and Skin to 400 %. Above its top a value comes in at the top (a
            // saved look and a settings code arrive as these commands); below 0 is refused. Our own tools are shares and
            // stop at 100 %.
            CHECK(look_dlss5_top == 8.f && look_dlss5_tone_top == 3.f && look_dlss5_detail_top == 1.5f && look_dlss5_skin_top == 4.f);
            CHECK(look_apply_command(n, "dlss5 amount 8") && n.dlss5_amount == 8.f && look_apply_command(n, "dlss5 amount 9") && n.dlss5_amount == 8.f &&
                  look_apply_command(n, "dlss5 tone 3") && n.dlss5_tone == 3.f && look_apply_command(n, "dlss5 tone 8.000") && n.dlss5_tone == 3.f &&
                  look_apply_command(n, "dlss5 detail 1.5") && n.dlss5_detail == 1.5f && look_apply_command(n, "dlss5 detail 8.000") && n.dlss5_detail == 1.5f &&
                  look_apply_command(n, "dlss5 skin 4") && n.dlss5_skin == 4.f && look_apply_command(n, "dlss5 skin 8.000") && n.dlss5_skin == 4.f &&
                  look_apply_command(n, "dlss5 tone 2.5") && n.dlss5_tone == 2.5f && look_values(n).find("\ndlss5_amount=8.000\ndlss5_tone=2.500\ndlss5_detail=1.500\ndlss5_skin=4.000\n") != npos);
            CHECK(!look_apply_command(n, "dlss5 tone -0.1") && !look_apply_command(n, "dlss5 detail nan") && !look_apply_command(n, "dlss5 skin x") &&
                  n.dlss5_tone == 2.5f && !look_apply_command(n, "dlss5 keep 1.5") && !look_apply_command(n, "dlss5 characters 2") &&
                  look_apply_command(n, "dlss5 amount 1"));
            // The limits as the helper takes them: none at 100 %, not at all at 0 %, 1.75 times at 50 %.
            CHECK(look_dlss5_limit(0.f) == 1.f && look_dlss5_limit(1.f) > 1e5f && look_dlss5_limit(0.5f) == 1.75f);
            for (auto bad : {"dlss5 preset", "dlss5 preset custom", "dlss5 size", "dlss5 size ultra", "dlss5 keep 2", "dlss5 colors -1",
                             "dlss5 brighten", "dlss5 lights maybe", "dlss5 compare", "dlss5 sky 1.5"}) {
                LookOptions before = n; CHECK(!look_apply_command(n, bad) && n == before);
            }
        }
        // Flame-first lamps, a trial: off at first and from XIris's start; with lamps as our own lights only.
        CHECK(LookOptions{}.lamps_flames == 0 && look_start().lamps_flames == 0 && look_values(LookOptions{}).find("\nlamps_flames=0\n") != npos);
        {
            LookOptions lf = s;
            CHECK(look_apply_command(lf, "sun on") && look_apply_command(lf, "sun own on") && look_apply_command(lf, "lamps off") &&
                  look_apply_command(lf, "lamps flames on") && lf.lamps_flames == 1 && look_effective(lf).lamps_flames == 0);
            CHECK(look_apply_command(lf, "lamps on") && look_effective(lf).lamps_flames == 1 &&
                  look_describe(lf).find("every flame and lamp lit from its own picture (a trial)") != npos &&
                  look_values(lf).find("\nlamps_flames=1\n") != npos);
            LookOptions other = lf;
            CHECK(look_apply_command(other, "lamps flames off") && other.lamps_flames == 0 && !(other == lf));
            for (auto bad : {"lamps flames", "lamps flames maybe"}) {
                LookOptions before = lf; CHECK(!look_apply_command(lf, bad) && lf == before);
            }
        }
        // The game's water, a trial: off at first and from XIris's start; its command, saved value and description.
        CHECK(LookOptions{}.water == 0 && look_start().water == 0 && look_values(LookOptions{}).find("\nwater=0\n") != npos);
        {
            LookOptions w = s;
            CHECK(look_apply_command(w, "sun on") && look_apply_command(w, "sun own on") && look_apply_command(w, "water on") &&
                  w.water == 1 && look_values(w).find("\nwater=1\n") != npos &&
                  look_describe(w).find("the game's water kept under its level and mirrored wherever it lies (a trial)") != npos);
            LookOptions other = w;
            CHECK(look_apply_command(other, "water off") && other.water == 0 && !(other == w));
            for (auto bad : {"water", "water maybe", "water 50"}) {
                LookOptions before = w; CHECK(!look_apply_command(w, bad) && w == before);
            }
        }
        {
            LookOptions lg = s;
            CHECK(look_apply_command(lg, "sun on") && look_apply_command(lg, "sun own on") && look_apply_command(lg, "lamps on"));
            const auto d = look_describe(lg);
            CHECK(d.find("plants and mushrooms") == npos && d.find("crystals not") == npos && d.find("windows not") == npos);
            CHECK(look_apply_command(lg, "lamps plants on") && lg.lamps_plants == 1 && look_apply_command(lg, "lamps crystals off") &&
                  lg.lamps_crystals == 0 && look_apply_command(lg, "lamps windows off") && lg.lamps_windows == 0);
            const auto e = look_describe(lg);
            CHECK(e.find("glowing plants and mushrooms as lamps") != npos && e.find("crystals not as lamps") != npos &&
                  e.find("windows not as lamps") != npos);
            CHECK(look_apply_command(lg, "lamps crystals toggle") && lg.lamps_crystals == 1);
            for (auto bad : {"lamps plants", "lamps crystals maybe", "lamps windows 1"}) {
                LookOptions before = lg; CHECK(!look_apply_command(lg, bad) && lg == before);
            }
        }
        // Every lamp in view: off at the start (the nearest 32), a switch; said only where lamps are lit at all.
        CHECK(LookOptions{}.lamps_all == 0 && look_values(LookOptions{}).find("\nlamps_all=0\n") != npos);
        {
            LookOptions la = s;
            CHECK(look_apply_command(la, "lamps all on") && la.lamps_all == 1 && look_values(la).find("\nlamps_all=1\n") != npos);
            CHECK(look_apply_command(la, "sun on") && look_apply_command(la, "sun own on") && look_apply_command(la, "lamps on") &&
                  look_describe(la).find("every lamp in view lit") != npos);
            CHECK(look_apply_command(la, "lamps all toggle") && la.lamps_all == 0 && look_describe(la).find("every lamp in view") == npos);
            for (auto bad : {"lamps all", "lamps all maybe", "lamps all on now"}) {
                LookOptions before = la; CHECK(!look_apply_command(la, bad) && la == before);
            }
        }
        // Lens-edge lighting (VR): from 35 degrees at the start, a dial from 0 (off) to 60; a change of what is on screen.
        CHECK(LookOptions{}.vr_edge == 35.f && look_values(LookOptions{}).find("\nvr_edge=35.000\n") != npos);
        {
            LookOptions ve = s;
            CHECK(look_apply_command(ve, "vr edge 0") && ve.vr_edge == 0.f && !(ve == s) && look_describe(ve).find("lens centre") == npos);
            CHECK(look_apply_command(ve, "vr edge 50") && ve.vr_edge == 50.f && look_effective(ve).vr_edge == 50.f &&
                  look_describe(ve).find("beyond 50 degrees from the lens centre") != npos);
            for (auto bad : {"vr edge", "vr edge 61", "vr edge -1", "vr edge wide", "vr edge 40 now"}) {
                LookOptions before = ve; CHECK(!look_apply_command(ve, bad) && ve == before);
            }
        }
        // Rounded rock's cut softened: 0 at start, a dial; nothing without our own light or in flat mode.
        CHECK(LookOptions{}.rock_soft == 0.f);
        {
            LookOptions rs = s;
            CHECK(look_apply_command(rs, "sun on") && look_apply_command(rs, "sun own on"));
            CHECK(look_values(rs).find("\nrock_soft=0.000\n") != npos && look_describe(rs).find("cut softened") == npos);
            CHECK(look_apply_command(rs, "sun rocksoft 0.75") && rs.rock_soft == 0.75f && look_effective(rs).rock_soft == 0.75f &&
                  look_values(rs).find("\nrock_soft=0.750\n") != npos && look_describe(rs).find("rounded rock's cut softened (75 %)") != npos);
            for (auto bad : {"sun rocksoft", "sun rocksoft 1.5", "sun rocksoft -0.1", "sun rocksoft half", "sun rocksoft 0.5 now"}) {
                LookOptions before = rs; CHECK(!look_apply_command(rs, bad) && rs == before);
            }
            LookOptions flat = rs;
            CHECK(look_apply_command(flat, "sun rock flat") && flat.rock_soft == 0.75f && look_effective(flat).rock_soft == 0.f);
            LookOptions without = rs;
            CHECK(look_apply_command(without, "sun own off") && without.rock_soft == 0.75f && look_effective(without).rock_soft == 0.f);
            CHECK(look_apply_command(rs, "sun rocksoft 0.001") && rs.rock_soft == 0.f);
        }
        // The game's glow cards at lamps: one switch; the game's own with the look off.
        CHECK(LookOptions{}.lamp_halos == 1);
        {
            LookOptions lh = s;
            CHECK(look_apply_command(lh, "glows lamps off") && lh.lamp_halos == 0 && look_values(lh).find("\nlamp_halos=0\n") != npos &&
                  look_describe(lh).find("glow cards at lamps not drawn") != npos && look_apply_command(lh, "glows lamps on") && lh.lamp_halos == 1);
            lh.lamp_halos = 0;
            CHECK(!look_apply_command(lh, "glows lamps maybe") && look_apply_command(lh, "off") && look_effective(lh).lamp_halos == 1);
        }
        // The game's big far glow cards: shown and held still at start; two switches; the game's own with the look off.
        CHECK(LookOptions{}.glows == 1 && LookOptions{}.glows_still == 1);
        {
            LookOptions gl = s;
            CHECK(look_values(gl).find("\nglows=1\nglows_still=1\n") != npos && look_describe(gl).find("far glows") == npos);
            CHECK(look_apply_command(gl, "glows still off") && gl.glows_still == 0 && gl.glows == 1 && look_values(gl).find("\nglows=1\nglows_still=0\n") != npos &&
                  look_describe(gl).find("far glows turning with the camera") != npos);
            CHECK(look_apply_command(gl, "glows off") && gl.glows == 0 && look_values(gl).find("\nglows=0\nglows_still=0\n") != npos &&
                  look_describe(gl).find("far glows not drawn") != npos);
            for (auto bad : {"glows", "glows maybe", "glows still", "glows still maybe", "glows on now", "glows still on now"}) {
                LookOptions before = gl; CHECK(!look_apply_command(gl, bad) && gl == before);
            }
            CHECK(look_apply_command(gl, "glows toggle") && gl.glows == 1 && look_apply_command(gl, "glows still toggle") && gl.glows_still == 1);
            LookOptions off = gl;   // the look off: the game's cards as the game turns them, whatever the switches say
            off.glows = 0;
            CHECK(look_apply_command(off, "off") && off.glows == 0 && off.glows_still == 1 && look_effective(off).glows == 1 &&
                  look_effective(off).glows_still == 0);
        }
        // Lamps and torches as our own lights: off at start, a switch and a dial, nothing without our own sun light.
        CHECK(LookOptions{}.lamps_own == 0 && LookOptions{}.lamp_strength == 1.f);
        {
            LookOptions lo = s; lo.sun_own = 1;
            CHECK(look_values(lo).find("\nlamps_own=0\nlamp_strength=1.000\n") != npos && look_describe(lo).find("our own lights") == npos);
            CHECK(look_apply_command(lo, "lamps on") && lo.lamps_own == 1 && look_effective(lo).lamps_own == 1 &&
                  look_describe(lo).find("lamps and torches as our own lights (1.00, reach x1.00)") != npos);
            CHECK(look_apply_command(lo, "lamps strength 2.5") && lo.lamp_strength == 2.5f && look_values(lo).find("\nlamps_own=1\nlamp_strength=2.500\nlamp_reach=1.000\n") != npos);
            CHECK(LookOptions{}.lamp_reach == 1.f && look_apply_command(lo, "lamps reach 2") && lo.lamp_reach == 2.f &&
                  look_describe(lo).find("lamps and torches as our own lights (2.50, reach x2.00)") != npos);
            // ... and a lamp's width, for soft lamp shadows.
            CHECK(LookOptions{}.lamp_size == 0.3f && look_values(lo).find("\nlamp_size=0.300\n") != npos &&
                  look_apply_command(lo, "lamps size 0.5") && lo.lamp_size == 0.5f && look_values(lo).find("\nlamp_size=0.500\n") != npos &&
                  look_describe(lo).find("0.50 units wide") != npos && !look_apply_command(lo, "lamps size 1.5") &&
                  !look_apply_command(lo, "lamps size -0.1") && !look_apply_command(lo, "lamps size") && lo.lamp_size == 0.5f &&
                  look_apply_command(lo, "lamps size 0") && lo.lamp_size == 0.f && look_apply_command(lo, "lamps size 0.3"));
            for (auto bad : {"lamps", "lamps maybe", "lamps strength", "lamps strength 3.5", "lamps strength -1", "lamps brightness 1", "lamps on now", "lamps reach", "lamps reach 0.5", "lamps reach 5"}) {
                LookOptions before = lo; CHECK(!look_apply_command(lo, bad) && lo == before);
            }
            LookOptions without = lo; without.sun_own = 0;   // kept for when our own light is on
            CHECK(look_effective(without).lamps_own == 0 && without.lamps_own == 1);
            CHECK(look_apply_command(lo, "lamps toggle") && lo.lamps_own == 0);
        }
        // Eyes that adapt to brightness (never on, and gone): their old commands are refused and the helper stays off.
        for (auto bad : {"eyes on", "eyes off", "eyes strength 1", "eyes speed 0.5"}) {
            LookOptions ey; ey.look = 1;
            const LookOptions before = ey;
            CHECK(!look_apply_command(ey, bad) && ey == before && look_effective(ey).helper == HelperOff);
        }
        // Bounce light: off at start, a switch of its own, its six dials, nothing without our own light; its three check
        // views need it.
        CHECK(LookOptions{}.sun_bounce == 0 && LookOptions{}.bounce_floor == 0.4f);
        {
            LookOptions bo = s; bo.sun_own = 1;
            CHECK(look_values(bo).find("sun_size=0.530\nsun_bounce=0\nbounce_strength=1.000\nbounce_sky=1.000\nbounce_back=1.000\n"
                                       "bounce_colour=1.000\nbounce_floor=0.400\nsun_darkness=") != npos);
            CHECK(look_describe(bo).find("bounce light") == npos);
            CHECK(look_apply_command(bo, "sun bounce on") && bo.sun_bounce == 1 && look_effective(bo).sun_bounce == 1 &&
                  look_describe(bo).find("bounce light (strength 1.00, sky 1.00, further bounces 1.00, colour 1.00, least light 0.40 of the game's ambient") != npos);
            CHECK(look_apply_command(bo, "bounce strength 2.5") && bo.bounce_strength == 2.5f && look_apply_command(bo, "bounce sky 0") && bo.bounce_sky == 0.f &&
                  look_apply_command(bo, "bounce back 0.5") && bo.bounce_back == 0.5f && look_apply_command(bo, "bounce colour 0.25") && bo.bounce_colour == 0.25f &&
                  look_apply_command(bo, "bounce floor 1") && bo.bounce_floor == 1.f);
            CHECK(look_values(bo).find("sun_bounce=1\nbounce_strength=2.500\nbounce_sky=0.000\nbounce_back=0.500\nbounce_colour=0.250\n"
                                       "bounce_floor=1.000\nsun_darkness=") != npos);
            // Lamps and torches in the meters: on with bounce light at start, a dial (0: none).
            CHECK(LookOptions{}.bounce_lamp_strength == 1.f &&
                  look_values(bo).find("\nbounce_lamp_strength=1.000\n") != npos && look_describe(bo).find("lamps and torches bouncing (1.00)") != npos);
            CHECK(look_apply_command(bo, "bounce lampstrength 0") && bo.bounce_lamp_strength == 0.f && look_describe(bo).find("lamps and torches") == npos &&
                  look_apply_command(bo, "bounce lampstrength 2.5") && bo.bounce_lamp_strength == 2.5f &&
                  look_values(bo).find("\nbounce_lamp_strength=2.500\n") != npos);
            CHECK(LookOptions{}.bounce_caves == 0 && look_values(bo).find("\nbounce_caves=0\n") != npos && look_describe(bo).find("bounce light in caves") == npos &&
                  look_apply_command(bo, "bounce caves on") && bo.bounce_caves == 1 && look_values(bo).find("\nbounce_caves=1\n") != npos &&
                  look_describe(bo).find("bounce light in caves and indoor zones too (a try-out)") != npos && look_apply_command(bo, "bounce caves toggle") && bo.bounce_caves == 0);
            for (auto bad : {"bounce lamps", "bounce lamps maybe", "bounce lampstrength", "bounce lampstrength 3.5", "bounce lampstrength -1", "bounce caves", "bounce caves maybe"}) {
                LookOptions before = bo; CHECK(!look_apply_command(bo, bad) && bo == before);
            }
            for (auto bad : {"sun bounce", "sun bounce maybe", "sun bounces on", "bounce", "bounce strength", "bounce strength 3.1",
                             "bounce strength -0.1", "bounce sky 4", "bounce back 1.5", "bounce colour 2", "bounce floor -1", "bounce speed",
                             "bounce depth 1", "bounce strength 1 now"}) {
                LookOptions before = bo; CHECK(!look_apply_command(bo, bad) && bo == before);
            }
            CHECK(look_apply_command(bo, "view bounce") && bo.view == ViewBounce && look_effective(bo).view == ViewBounce &&
                  look_describe(bo).find("showing the light meters' light alone") != npos);
            CHECK(look_apply_command(bo, "view meters") && look_effective(bo).view == ViewBounceMeters && look_helper_view(ViewBounceMeters));
            CHECK(look_apply_command(bo, "view rays") && look_effective(bo).view == ViewBounceRays);
            CHECK(look_apply_command(bo, "view truth") && look_effective(bo).view == ViewTruth && look_helper_view(ViewTruth) &&
                  look_describe(bo).find("showing the true picture") != npos);
            { LookOptions flat = bo; flat.sun_bounce = 0; CHECK(look_effective(flat).view == ViewTruth && look_effective(flat).sun_bounce == 1); }   // GI off: held on for it
            CHECK(look_apply_command(bo, "view rays") && bo.view == ViewBounceRays);   // (the checks below start from the rays view)
            // The game's own light made ours: on at the start, with bounce light; what it turns off of the game's light.
            CHECK(LookOptions{}.bounce_ours == 1 && LookOptions{}.cave_light == 1.f && look_values(LookOptions{}).find("\nbounce_ours=1\ncave_light=1.000\n") != npos);
            {
                const LookOptions ours = look_effective(bo);
                CHECK(ours.bounce_ours == 1 && ours.game_light == 0 && ours.characters_ambient == bo.characters_ambient && ours.bounce_floor == 0.f &&
                      ours.lamps_enclosed == 0 && ours.bounce_caves == 1 && look_describe(bo).find("the game's own light made ours (caves and covered places 100 %)") != npos);
                LookOptions back = bo;
                CHECK(look_apply_command(back, "bounce ours off") && look_effective(back).game_light == back.game_light &&
                      look_effective(back).bounce_caves == back.bounce_caves && look_apply_command(back, "cave light 1.75") && back.cave_light == 1.75f &&
                      !look_apply_command(back, "cave light 3") && back.cave_light == 1.75f && look_apply_command(back, "bounce ours toggle") && back.bounce_ours == 1);
                LookOptions dark = bo; dark.sun_bounce = 0; dark.view = ViewPicture;   // without the meters (no check holding them): nothing of it
                CHECK(look_effective(dark).bounce_ours == 0 && look_effective(dark).game_light == dark.game_light);
            }
            bo.bounce_ours = 0;   // (the closed-in rule's own checks: as before the game's light was made ours)
            // Closed-in places: on at the start, with bounce light (the meters tell where no sky is seen); its view.
            CHECK(LookOptions{}.lamps_enclosed == 1 && look_values(LookOptions{}).find("\nlamps_enclosed=1\n") != npos);
            CHECK(look_effective(bo).lamps_enclosed == 1 && look_describe(bo).find("where no sky is seen the game's own light (our lamps)") != npos);
            {
                LookOptions cl = bo;
                CHECK(look_apply_command(cl, "view closed") && look_effective(cl).view == ViewClosed &&
                      look_describe(cl).find("showing in violet where no sky is seen") != npos);
                LookOptions shut = cl;
                CHECK(look_apply_command(shut, "lamps enclosed off") && shut.lamps_enclosed == 0 && look_effective(shut).view == ViewClosed &&
                      look_effective(shut).bounce_ours == 1 && look_describe(shut).find("held on for it: Ambient Light Through GI") != npos &&
                      look_values(shut).find("\nlamps_enclosed=0\n") != npos);   // the rule off: the meters' fill held on to say where
                CHECK(look_apply_command(shut, "lamps enclosed toggle") && shut.lamps_enclosed == 1);
                LookOptions dark = cl; dark.sun_bounce = 0;   // GI off: held on for the view; the view off, nothing (kept for GI on)
                CHECK(look_effective(dark).view == ViewClosed && look_effective(dark).sun_bounce == 1 && look_effective(dark).lamps_enclosed == 1);
                dark.view = ViewPicture;
                CHECK(look_effective(dark).lamps_enclosed == 0 && dark.lamps_enclosed == 1);
                for (auto bad : {"lamps enclosed", "lamps enclosed maybe", "lamps enclosed on now"}) {
                    LookOptions before = cl; CHECK(!look_apply_command(cl, bad) && cl == before);
                }
            }
            LookOptions off = bo; off.sun_bounce = 0;   // GI off: the GI views hold it on while they show
            CHECK(look_effective(off).view == ViewBounceRays && look_describe(off).find("held on for it: Global Illumination (GI)") != npos);
            LookOptions without = bo; without.sun_own = 0;   // the same with our own light; the view off, GI kept for when it is on
            CHECK(look_effective(without).sun_own == 1 && look_effective(without).view == ViewBounceRays);
            without.view = ViewPicture;
            CHECK(look_effective(without).sun_bounce == 0 && without.sun_bounce == 1);
            CHECK(look_apply_command(bo, "sun bounce toggle") && bo.sun_bounce == 0);
        }
        for (auto bad : {"sun own", "sun own maybe", "sun own on now", "sun owned on", "sun own 1", "own on", "sun rock",
                         "sun rock smooth", "sun rock flat now", "sun rocks flat", "view sun only"}) {
            LookOptions before = ow; CHECK(!look_apply_command(ow, bad) && ow == before);
        }
        LookOptions moonless = ow; moonless.sun_own = 1; moonless.sun = 0;   // with the sun off, nothing (kept for when it is on)
        CHECK(look_effective(moonless).sun_own == 0 && moonless.sun_own == 1 && look_describe(moonless).find("own sun") == npos);
        LookOptions whole_off = ow; whole_off.sun_own = 1; whole_off.look = 0;
        CHECK(look_effective(whole_off).sun_own == 0 && whole_off.sun_own == 1);
        // The two views: they hold our own light (and the sun) on while they show.
        LookOptions vw = s;
        CHECK(look_apply_command(vw, "view sunonly") && vw.view == ViewSunOnly && look_effective(vw).view == ViewSunOnly &&
              look_effective(vw).sun_own == 1 && look_describe(vw).find("Enhanced Sun & Moon Lighting)") != npos);
        CHECK(look_apply_command(vw, "view nosun") && vw.view == ViewNoSun && look_effective(vw).view == ViewNoSun &&
              look_describe(vw).find("showing everything but the sun or moon") != npos);
        CHECK(look_apply_command(vw, "sun own on") && look_effective(vw).view == ViewNoSun &&
              look_describe(vw).find("showing everything but the sun or moon") != npos);
        CHECK(look_apply_command(vw, "view sunonly") && look_effective(vw).view == ViewSunOnly && look_effective(vw).helper != HelperOff &&
              look_describe(vw).find("showing our sun or moon light alone") != npos);
        { LookOptions v = vw; CHECK(look_apply_command(v, "view off") && look_same_picture(v, vw) && !(v == vw)); }
        { LookOptions dark = vw; dark.sun = 0; CHECK(look_effective(dark).view == ViewSunOnly && look_effective(dark).sun == 1); }
        CHECK(look_helper_view(ViewSun) && look_helper_view(ViewSunOnly) && look_helper_view(ViewNoSun) && !look_helper_view(ViewKind) &&
              !look_helper_view(ViewPicture) && !look_helper_view(ViewCount));
        for (uint32_t v = 0; v < ViewCount; ++v) {   // every view described, with our own light, without it, without the sun
            LookOptions d = vw; d.view = v; CHECK(!look_describe(d).empty());
            d.sun_own = 0; CHECK(!look_describe(d).empty());
            d.sun = 0; CHECK(!look_describe(d).empty());
        }
        // The tuning tab: shadow darkness -1 to 1 and characters in shade 0 to 1, live, not a
        // new picture; only with our own light (and characters with characters in the shadows); "sun tuning off" shows the
        // start without losing the picks; with our own light the shadow strength is 1.
        CHECK(LookOptions{}.sun_darkness == 0.f && LookOptions{}.sun_characters_shade == 0.f && LookOptions{}.sun_tuning == 1);
        LookOptions tn = s; tn.sun_own = 1;
        CHECK(look_apply_command(tn, "sun darkness 0.5") && tn.sun_darkness == 0.5f && look_same_picture(tn, s) && !(tn == s));
        CHECK(look_apply_command(tn, "sun darkness -1") && tn.sun_darkness == -1.f && look_apply_command(tn, "sun darkness 1"));
        CHECK(look_apply_command(tn, "sun darkness 0.003") && tn.sun_darkness == 0.f);   // a slider's 0 is exactly 0
        CHECK(look_apply_command(tn, "sun characters shade 0.5") && tn.sun_characters_shade == 0.5f);
        CHECK(look_apply_command(tn, "sun darkness -0.25") && look_effective(tn).sun_darkness == -0.25f &&
              look_effective(tn).sun_characters_shade == 0.5f && look_effective(tn).sun_strength == 1.f);
        CHECK(look_describe(tn).find("shade 25 % lighter, characters in shade 50 % darker") != npos);
        CHECK(look_values(tn).find("sun_darkness=-0.250\nsun_characters_shade=0.500\nsun_tuning=1\nview=") != npos);
        for (auto bad : {"sun darkness 1.01", "sun darkness -1.5", "sun darkness abc", "sun darkness", "sun characters shade -0.1",
                         "sun characters shade 1.2", "sun characters shade", "sun characters shade 0.5 more", "sun tuning maybe"}) {
            LookOptions before = tn; CHECK(!look_apply_command(tn, bad) && tn == before);
        }
        { LookOptions c = tn; CHECK(look_apply_command(c, "sun tuning off") && c.sun_tuning == 0 && c.sun_darkness == -0.25f &&
              look_effective(c).sun_darkness == 0.f && look_effective(c).sun_characters_shade == 0.f && look_same_picture(c, tn)); }
        { LookOptions c = tn; c.sun_own = 0; CHECK(look_effective(c).sun_darkness == 0.f && look_effective(c).sun_characters_shade == 0.f &&
              look_effective(c).sun_strength == c.sun_strength && look_describe(c).find("shade 25") == npos); }
        { LookOptions c = tn; c.sun = 0; CHECK(look_effective(c).sun_characters_shade == 0.f && look_effective(c).sun_darkness == 0.f); }
        // The checks of whose light is whose: on by default, live, only with our own light (on without it).
        CHECK(LookOptions{}.game_light == 1 && LookOptions{}.scenery_paint == 1 && LookOptions{}.characters_ambient == 1);
        { LookOptions c = tn;
          CHECK(look_apply_command(c, "sun gamelight off") && look_apply_command(c, "sun paint toggle") && look_apply_command(c, "sun charambient off") &&
                c.game_light == 0 && c.scenery_paint == 0 && c.characters_ambient == 0 && look_same_picture(c, tn) && !(c == tn));
          CHECK(look_effective(c).game_light == 0 && look_effective(c).scenery_paint == 0 && look_effective(c).characters_ambient == 0);
          CHECK(look_describe(c).find("FFXI's own light off on our scenery, the scenery's painted colours off, characters' ambient light off") != npos);
          CHECK(look_values(c).find("game_light=0\nscenery_paint=0\ncharacters_ambient=0\n") != npos);
          LookOptions d = c; d.sun_own = 0;   // the two compare switches hold our own light on while they show
          CHECK(look_effective(d).sun_own == 1 && look_effective(d).scenery_paint == 0 && look_effective(d).characters_ambient == 0);
          d.scenery_paint = d.characters_ambient = 1;   // both back: without our own light, the game's light as before
          CHECK(look_effective(d).game_light == 1 && look_effective(d).sun_own == 0);
          for (auto bad : {"sun gamelight", "sun gamelight dim", "sun paint 0", "sun charambient off now"}) {
              LookOptions before = c; CHECK(!look_apply_command(c, bad) && c == before);
          } }
        // The move itself: a surface facing the light keeps ambient + sun, nothing goes negative, a dim light moves little.
        for (float b : {-1.f, -0.5f, 0.3f, 1.f}) {
            float am[3] = {0.4f, 0.5f, 0.6f}, sun[3] = {1.f, 0.9f, 0.2f};
            look_move_light(am, sun, b);
            for (int i = 0; i < 3; ++i) {
                const float before_sum = (i == 0 ? 1.4f : i == 1 ? 1.4f : 0.8f);
                CHECK(std::fabs(am[i] + sun[i] - before_sum) < 1e-6f && am[i] >= -1e-7f && sun[i] >= -1e-7f);
            }
            if (b == 1.f) CHECK(am[0] < 1e-6f && std::fabs(am[2] - 0.4f) < 1e-6f);   // all of the ambient, but never more than a dim light (0.2)
        }
        { float am[3] = {0.5f, 0.5f, 0.5f}, sun[3] = {0, 0, 0}; look_move_light(am, sun, 0.8f);
          CHECK(am[0] == 0.5f && sun[0] == 0.f); }   // a black light (dawn and dusk) moves nothing
        { float am[3] = {0.6f, 0.6f, 0.6f}, sun[3] = {1.f, 1.f, 1.f}, wa[3] = {1, 1, 1}, ws[3] = {0.5f, 0.5f, 0.5f};
          look_move_light(am, sun, 0.5f, wa, ws);   // a character's material: ambient 1, diffuse 0.5
          CHECK(std::fabs(am[0] * 1.f + sun[0] * 0.5f - 1.1f) < 1e-6f && std::fabs(am[0] - 0.35f) < 1e-6f); }
        { float am[3] = {0.6f, 0.6f, 0.6f}, sun[3] = {1.f, 1.f, 1.f}, ws[3] = {0, 0, 0};
          look_move_light(am, sun, 0.5f, nullptr, ws);   // a weight the CPU cannot know: the ambient alone, scaled
          CHECK(std::fabs(am[0] - 0.3f) < 1e-6f && sun[0] == 1.f); }
        { float am[4] = {0.5f, 0.5f, 0.5f, 0.75f}, sun[4] = {1, 1, 1, 0.25f}; look_move_light(am, sun, 0.5f);
          CHECK(am[3] == 0.75f && sun[3] == 0.25f); }   // red, green and blue only
    }
    {   // Player settings outside the picture: vsync and the game's character shadows, live, kept with the master off.
        LookOptions p;
        CHECK(look_apply_command(p, "vsync on") && p.vsync == 1 && look_apply_command(p, "vsync toggle") && p.vsync == 0);
        CHECK(look_apply_command(p, "gameshadows on") && p.game_shadows == 1 && look_apply_command(p, "gameshadows off") && p.game_shadows == 0);
        // Full detail at every distance: live, a player setting the master leaves alone, not a new picture for motion.
        CHECK(look_apply_command(p, "detail on") && p.detail == 1 && look_apply_command(p, "detail toggle") && p.detail == 0);
        for (auto bad : {"detail high", "detail on 2"}) { LookOptions before = p; CHECK(!look_apply_command(p, bad) && p == before); }
        { LookOptions d = p; d.detail = 1; CHECK(look_same_picture(p, d) && !(p == d) && look_describe(d).find("full detail") != std::string::npos); }
        p.vsync = 1, p.game_shadows = 1, p.detail = 1, p.look = 0;
        const LookOptions e = look_effective(p);
        CHECK(e.vsync == 1 && e.game_shadows == 1 && e.detail == 1);
        LookOptions q = p; q.vsync = 0;
        CHECK(look_same_picture(p, q) && !(p == q));
        CHECK(look_describe(p).find("Vsync on") != std::string::npos && look_describe(p).find("character shadows on") != std::string::npos);
        // The options window's values: every key, in the command's own terms.
        const std::string v = look_values(p);
        for (auto key : {"look=0\n", "vsync=1\n", "gameshadows=1\n", "sun_strength=1.000\n",
                         "sun_smooth=1\n", "dlss=0\n"})
            CHECK(v.find(key) != std::string::npos);
        // The command forms the settings panel no longer builds are still taken (the renderer keeps the older ones), and
        // the values then say what was set. What the panel builds today is fed to the renderer from its own rows, at the
        // end of this file.
        const struct { const char *line, *value; } older[] = {
            {"resize game", "resize=0\n"}, {"resize sharp", "resize=1\n"}, {"names before", "names=0\n"}, {"names after", "names=1\n"},
            {"sun smooth off", "sun_smooth=0\n"}, {"sun smooth on", "sun_smooth=1\n"},
            {"lamps enclosed off", "lamps_enclosed=0\n"}, {"lamps enclosed on", "lamps_enclosed=1\n"},
            {"vr edge 40", "vr_edge=40.000\n"}, {"vr edge 0", "vr_edge=0.000\n"}, {"gameshadows on", "gameshadows=1\n"},
            {"gameshadows off", "gameshadows=0\n"},
        };
        LookOptions w;
        for (const auto &c : older) {
            const bool taken = look_apply_command(w, c.line);
            if (!taken || look_values(w).find(c.value) == std::string::npos) std::printf("older command: %s\n", c.line);
            CHECK(taken && look_values(w).find(c.value) != std::string::npos);
        }
        // A's fork: the commands its lights' rows and //xiris words send.
        for (const char *line : {"lamps personal on", "lamps personal off", "lamps personalstrength 1.500", "lamps personalreach 6.000",
                 "lamps personalheight 2.500", "lamps personalcolour 3.000", "lamps personalwhen 2.000",
                 "lamps target on", "lamps target off", "lamps targetstrength 0.750", "lamps targetreach 4.000",
                 "lamps targetheight 0.400", "lamps targetcolour 4.000", "lamps targetmove 1.000", "lamps targetmove fade",
                 "lamps spellfade 0.500", "lamps spellfade 3.000", "lamps personalflicker 0.400", "lamps named on", "lamps named off"}) {
            const bool taken = look_apply_command(w, line);
            if (!taken) std::printf("fork command: %s\n", line);
            CHECK(taken);
        }
    }
    CHECK(look_apply_command(o, "jitter big 600") && look_apply_command(o, "mipbias on"));
    CHECK(look_describe(o).find("big test shift") != std::string::npos && look_describe(o).find("sharper textures") != std::string::npos);
    CHECK(look_apply_command(o, "motion on") && look_apply_command(o, "view error"));
    CHECK(look_apply_command(o, "look off") && o.look == 0 && look_apply_command(o, "status") && o.look == 0);
    // Master off: today's path whatever the choices; the choices are kept for when it is switched back on.
    const LookOptions e = look_effective(o);
    CHECK(e.world == 0 && e.resize == 0 && e.names_after == 0 && e.motion == 0 && e.view == 0 && o.world == 67 && o.names_after == 1);
    CHECK(o.motion == 1 && o.view == ViewError && e.jitter == 0 && e.mip_bias == 0 && o.jitter == JitterBig && o.mip_bias == 1);
    CHECK(e.helper == HelperOff && o.helper == HelperMark);
    CHECK(look_effective(LookOptions{1, 50, 1, 1, 0}).world == 50);
    CHECK(look_describe(o).find("OFF") != std::string::npos && look_describe(o).find("67%") != std::string::npos);

    // The camera shift and the mip bias (NVIDIA's rules).
    CHECK(look_halton(1, 2) == 0.5f && look_halton(2, 2) == 0.25f && look_halton(3, 2) == 0.75f);
    CHECK(std::fabs(look_halton(1, 3) - 1.f / 3) < 1e-6f && std::fabs(look_halton(2, 3) - 2.f / 3) < 1e-6f && std::fabs(look_halton(3, 3) - 1.f / 9) < 1e-6f);
    CHECK(look_jitter_phases(100, 100) == 32 && look_jitter_phases(400, 100) == 32 && look_jitter_phases(900, 100) == 72);
    CHECK(look_jitter_phases(1000, 0) == 32 && look_jitter_phases(uint64_t(1) << 40, 1) == 1024);
    // AMD's (FSR): 8 x the ratio by area, at least 8: native 8, Quality (1.5 a side) 18, Performance (2) 32.
    CHECK(look_jitter_phases(100, 100, 8) == 8 && look_jitter_phases(225, 100, 8) == 18 && look_jitter_phases(400, 100, 8) == 32);
    {
        float sx = 0, sy = 0, x, y;
        for (uint64_t c = 0; c < 32; ++c) {
            look_jitter_offset(JitterOn, c, 32, x, y);
            CHECK(x >= -0.5f && x < 0.5f && y >= -0.5f && y < 0.5f);
            sx += x; sy += y;
        }
        CHECK(std::fabs(sx / 32) < 1.f / 32 && std::fabs(sy / 32) < 1.f / 32);   // centred over a cycle
        float x2, y2;
        look_jitter_offset(JitterOn, 5, 32, x, y); look_jitter_offset(JitterOn, 37, 32, x2, y2);
        CHECK(x == x2 && y == y2);   // a cycle repeats, and the same count gives the same shift
        look_jitter_offset(JitterBig, 6, 32, x, y); CHECK(x == 8 && y == 4);
        look_jitter_offset(JitterBig, 7, 32, x, y); CHECK(x == -8 && y == -4);
        look_jitter_offset(JitterOff, 7, 32, x, y); CHECK(x == 0 && y == 0);
    }
    CHECK(look_mip_bias(1920 * 1080, 1920 * 1080) == -1.f && look_mip_bias(960 * 540, 1920 * 1080) == -2.f);
    CHECK(std::fabs(look_mip_bias(1280 * 720, 1920 * 1080) - -1.585f) < 0.001f && look_mip_bias(3840 * 2160, 1920 * 1080) == 0.f);
    CHECK(std::fabs(look_mip_bias(4096ull * 4096, 5120ull * 2160) - -0.699f) < 0.001f);   // the game's own setting at 5120 x 2160
    CHECK(std::fabs(look_mip_bias(3840ull * 1620, 5120ull * 2160) - -1.415f) < 0.001f);   // 75 %

    wchar_t temp[MAX_PATH];
    CHECK(GetTempPathW(MAX_PATH, temp));
    const std::wstring cmd = std::wstring(temp) + L"xi12-look-command-" + std::to_wstring(GetCurrentProcessId()) + L".txt";
    DeleteFileW(cmd.c_str()); DeleteFileW((cmd + L".done").c_str()); DeleteFileW((cmd + L".result").c_str());
    if (FILE *f = _wfopen(cmd.c_str(), L"wb")) { std::fputs("world 50", f); std::fclose(f); }   // left by an earlier run
    // Each game's own file beside the shared one (<name>-<id>.txt); a game no longer running leaves its files, removed at the
    // next start, while those of a game that may still run (one this test may not look into: the System process) stay.
    const std::wstring stem = cmd.substr(0, cmd.size() - 4) + L"-", own = stem + std::to_wstring(GetCurrentProcessId()) + L".txt";
    DWORD gone_pid = 0;
    {
        STARTUPINFOW si{sizeof si};
        PROCESS_INFORMATION pi{};
        wchar_t line[] = L"cmd.exe /c exit";
        CHECK(CreateProcessW(nullptr, line, nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi));
        WaitForSingleObject(pi.hProcess, 10000);
        CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
        gone_pid = pi.dwProcessId;
    }
    const std::wstring gone = stem + std::to_wstring(gone_pid) + L".txt.values", system = stem + L"4.txt.values";
    for (const std::wstring &p : {gone, system})
        if (FILE *f = _wfopen(p.c_str(), L"wb")) { std::fputs("ready=1\n", f); std::fclose(f); }
    look_settings_init(LookOptions{1, 0, 0, 0, 0}, cmd);
    CHECK(GetFileAttributesW(cmd.c_str()) == INVALID_FILE_ATTRIBUTES);   // set aside at start, not applied
    CHECK(GetFileAttributesW(gone.c_str()) == INVALID_FILE_ATTRIBUTES && GetFileAttributesW(system.c_str()) != INVALID_FILE_ATTRIBUTES);
    DeleteFileW(system.c_str());
    LookOptions cached;
    Sleep(300);
    CHECK(look_settings_poll(cached) && !look_settings_poll(cached) && cached.world == 0);
    CHECK(!xi12_look_command("world 300") && xi12_look_command("world 50") && xi12_look_command("names after"));
    CHECK(look_settings_poll(cached) && cached.world == 50 && cached.names_after == 1);
    CHECK(xi12_look_command("world 50") && !look_settings_poll(cached));   // no change, no new revision
    // A statistics request reaches the frame every time, though nothing on screen changes; so does a view change.
    CHECK(xi12_look_command("stats 60") && look_settings_poll(cached) && cached.stats_frames == 60);
    CHECK(xi12_look_command("stats 60") && look_settings_poll(cached) && cached.stats_frames == 60);
    CHECK(xi12_look_command("view depth") && look_settings_poll(cached) && cached.view == ViewDepth);
    CHECK(xi12_look_command("view off") && look_settings_poll(cached) && cached.view == ViewPicture);
    // A new try of the helper reaches the frame even when the value does not change; "off" twice does not.
    CHECK(xi12_look_command("helper on") && look_settings_poll(cached) && cached.helper == HelperOn);
    { const uint32_t serial = cached.helper_serial;
      CHECK(xi12_look_command("helper on") && look_settings_poll(cached) && cached.helper_serial == serial + 1); }
    CHECK(xi12_look_command("helper off") && look_settings_poll(cached) && cached.helper == HelperOff);
    CHECK(xi12_look_command("helper off") && !look_settings_poll(cached));
    // Path tracing's upscaling rule (chosen with upscaling off: Quality; Off asked for: the mode kept) holds where path
    // tracing can run. A card with shadow maps alone (the renderer's state_rt=maps, as the panel reads it) cannot run it:
    // there choosing it sets no mode and Off stays Off, as the panel's Upscaling tab offers it.
    CHECK(xi12_look_command("dlss off") && xi12_look_command("traced on") && look_settings_poll(cached) && cached.dlss == DlssQuality);
    CHECK(xi12_look_command("dlss off") && !look_settings_poll(cached));   // (the mode kept: nothing changed)
    look_settings_state("state_vr=0\nstate_rt=maps\nstate_rt_why=\n");
    CHECK(xi12_look_command("dlss off") && look_settings_poll(cached) && cached.dlss == DlssOff && cached.traced == 1);
    CHECK(xi12_look_command("traced off") && xi12_look_command("traced on") && look_settings_poll(cached) && cached.traced == 1 &&
          cached.dlss == DlssOff);
    look_settings_state("");
    CHECK(xi12_look_command("traced off") && look_settings_poll(cached) && cached.traced == 0 && cached.dlss == DlssOff);

    auto send = [&](const char *line) {
        if (FILE *f = _wfopen(cmd.c_str(), L"wb")) { std::fputs(line, f); std::fclose(f); }
        Sleep(300);   // the channel is polled at most every 250 ms
        LookOptions seen = cached;
        look_settings_poll(seen);
        std::string answer;
        if (FILE *f = _wfopen((cmd + L".result").c_str(), L"rb")) { char b[16]{}; std::fread(b, 1, 15, f); std::fclose(f); answer = b; }
        cached = seen;
        return answer;
    };
    CHECK(send("resize sharp\r\n") == "ok\n" && cached.resize == 1);
    CHECK(send("resize sideways\n") == "rejected\n" && cached.resize == 1);
    CHECK(send("look toggle") == "ok\n" && cached.look == 0);
    CHECK(send("jitter big 30") == "ok\n" && cached.jitter == JitterBig && send("jitter wobble") == "rejected\n" && cached.jitter == JitterBig);
    CHECK(xi12_look_command("jitter big 30") && !look_settings_poll(cached));   // no change, no new revision
    CHECK(xi12_look_command("jitter big 31") && look_settings_poll(cached) && cached.jitter_frames == 31);   // a new count re-arms it
    // Every answer comes with every value (the Windower panel's only way to read them); "values" only asks.
    auto values_file = [&] {
        std::string s;
        if (FILE *f = _wfopen((cmd + L".values").c_str(), L"rb")) { char b[8192]{}; std::fread(b, 1, sizeof b - 1, f); std::fclose(f); s = b; }
        return s;
    };
    CHECK(send("vsync on") == "ok\n" && values_file().find("\nvsync=1\n") != std::string::npos);
    CHECK(values_file().rfind("format=1\nready=1\n", 0) == 0);
    { const uint32_t at = cached.revision;
      CHECK(send("values") == "ok\n" && cached.revision == at && values_file().find("\nvsync=1\n") != std::string::npos); }
    CHECK(send("vsync sideways") == "rejected\n" && values_file().find("\nvsync=1\n") != std::string::npos);
    {   // The game's own file answers the same way, in its own .result and .values.
        if (FILE *f = _wfopen(own.c_str(), L"wb")) { std::fputs("vsync off", f); std::fclose(f); }
        Sleep(300);
        look_settings_poll(cached);
        char b[16]{};
        if (FILE *f = _wfopen((own + L".result").c_str(), L"rb")) { std::fread(b, 1, 15, f); std::fclose(f); }
        CHECK(std::string(b) == "ok\n" && cached.vsync == 0 && GetFileAttributesW((own + L".values").c_str()) != INVALID_FILE_ATTRIBUTES);
        for (const wchar_t *end : {L".done", L".result", L".values"}) DeleteFileW((own + end).c_str());
        CHECK(xi12_look_command("vsync on") && look_settings_poll(cached) && cached.vsync == 1);
    }
    {   // Reset to Defaults: the start values of what changed (default_<key>), nothing for the rest; "defaults" puts all back.
        static char all[16384];
        CHECK(xi12_look_values(all, sizeof all) < sizeof all);
        std::string v = all;
        CHECK(v.find("\ndefault_vsync=0\n") != std::string::npos && v.find("\ndefault_world=0\n") != std::string::npos &&
              v.find("\ndefault_look=1\n") != std::string::npos && v.find("default_aniso=") == std::string::npos &&
              v.find("default_sharpen=") == std::string::npos);
        CHECK(send("defaults") == "ok\n" && cached.vsync == 0 && cached.world == 0 && cached.look == 1 && cached.names_after == 0 &&
              cached.jitter_frames == 0 && values_file().find("default_") == std::string::npos);
        CHECK(xi12_look_command("defaults") && !look_settings_poll(cached));   // already there: no new revision
        CHECK(xi12_look_command("vsync on") && look_settings_poll(cached) && cached.vsync == 1);
    }
    DeleteFileW((cmd + L".done").c_str()); DeleteFileW((cmd + L".result").c_str()); DeleteFileW((cmd + L".values").c_str());
    {   // aniso, sharpen and sun_tilt: their start values, their commands, the values list, and the master off.
        const LookOptions start = look_start();
        CHECK(start.aniso == 1 && start.sharpen == 0.1f && start.sun_tilt == 15.f);   // (Medium)
        CHECK(LookOptions{}.aniso == 0 && LookOptions{}.sharpen == 0.f && LookOptions{}.sun_tilt == 0.f);
        LookOptions w = start; look_preset(w, 2);   // (the lighting on, Medium: the sun's own settings are described)
        CHECK(look_apply_command(w, "aniso off") && w.aniso == 0 && look_apply_command(w, "aniso on") && w.aniso == 1);
        CHECK(look_apply_command(w, "sharpen 0.5") && w.sharpen == 0.5f && !look_apply_command(w, "sharpen 1.5") && w.sharpen == 0.5f);
        CHECK(look_apply_command(w, "sun tilt -20") && w.sun_tilt == -20.f && !look_apply_command(w, "sun tilt 50") && w.sun_tilt == -20.f);
        CHECK(!look_apply_command(w, "sun rockcurved 0.4"));
        const std::string v = look_values(w);
        CHECK(v.find("\naniso=1\nsharpen=0.500\n") != std::string::npos && v.find("\nsun_tilt=-20.000\n") != std::string::npos);
        CHECK(look_describe(w).find("16x texture filtering") != std::string::npos && look_describe(w).find("sharpened 50 %") != std::string::npos);
        CHECK(look_describe(w).find("the sun's path turned 20 degrees toward the north") != std::string::npos);
        // Cel Shading: off at start with its values kept; its switch, its commands and their ranges, the values list;
        // neither the outlines nor the tones while the switch or the master is off, or under a diagnostics view.
        CHECK(start.cel == 0 && start.cel_outline == 0.8f && start.cel_width == 2.5f && start.cel_shade == 0.5f && start.cel_tones == 3.f);
        CHECK(look_effective(start).cel_outline == 0.f && look_effective(start).cel_shade == 0.f);
        LookOptions cs = start;
        CHECK(look_apply_command(cs, "cel on") && cs.cel == 1 && look_effective(cs).cel_outline == 0.8f && look_effective(cs).cel_shade == 0.5f);
        CHECK(look_apply_command(cs, "cel outline 0.6") && cs.cel_outline == 0.6f && !look_apply_command(cs, "cel outline 1.5") && cs.cel_outline == 0.6f);
        CHECK(look_apply_command(cs, "cel width 3") && cs.cel_width == 3.f && !look_apply_command(cs, "cel width 0.2") &&
              look_apply_command(cs, "cel detail 0.25") && cs.cel_detail == 0.25f && look_apply_command(cs, "cel fade 0") && cs.cel_fade == 0.f);
        CHECK(look_apply_command(cs, "cel shade 1") && cs.cel_shade == 1.f && look_apply_command(cs, "cel tones 5") && cs.cel_tones == 5.f &&
              !look_apply_command(cs, "cel tones 1") && cs.cel_tones == 5.f && !look_apply_command(cs, "cel bands 4"));
        CHECK(!look_apply_command(cs, "cel_shading on") && !look_apply_command(cs, "outline 0.5") && !look_apply_command(cs, "cel 0.5"));
        CHECK(look_values(cs).find("\ncel=1\ncel_outline=0.600\ncel_width=3.000\ncel_detail=0.250\ncel_fade=0.000\ncel_shade=1.000\ncel_tones=5.000\n") != std::string::npos);
        CHECK(look_describe(cs).find("cel shading outlines 60 %") != std::string::npos && look_describe(cs).find("cel shading tones 100 % (5)") != std::string::npos);
        LookOptions viewed = cs;
        viewed.view = ViewDepth;
        CHECK(look_effective(viewed).cel_outline == 0.f && look_effective(viewed).cel_shade == 0.f);
        viewed = cs;   // path tracing's own views (it runs with DLSS and our own light)
        viewed.sun = viewed.sun_own = viewed.sun_bounce = viewed.bounce_ours = viewed.lamps_own = 1;
        viewed.dlss = DlssDlaa; viewed.upscaler = UpscalerDlss; viewed.traced = 1; viewed.traced_view = 1;
        CHECK(look_effective(viewed).traced_view == 1 && look_effective(viewed).cel_outline == 0.f && look_effective(viewed).cel_shade == 0.f);
        viewed.traced_view = 0;
        CHECK(look_effective(viewed).cel_outline == 0.6f && look_effective(viewed).cel_shade == 1.f);
        CHECK(look_apply_command(cs, "cel off") && cs.cel_outline == 0.6f && look_effective(cs).cel_outline == 0.f && look_effective(cs).cel_shade == 0.f &&
              look_describe(cs).find("cel shading") == std::string::npos);
        CHECK(look_apply_command(cs, "cel on") && look_apply_command(cs, "off") && look_effective(cs).cel == 0 && look_effective(cs).cel_outline == 0.f);
        // Darker nights: 0.5 at start, a command, the values list, nothing without our own light; the share by the clock.
        CHECK(start.night == 0.5f && LookOptions{}.night == 0.f && look_apply_command(w, "night 0.8") && w.night == 0.8f &&
              !look_apply_command(w, "night 2") && look_values(w).find("\nnight=0.800\n") != std::string::npos);
        CHECK(look_describe(w).find("darker nights outdoors (80 %)") != std::string::npos);
        CHECK(start.mist == 0.f && look_apply_command(w, "mist 0.4") && w.mist == 0.4f && !look_apply_command(w, "mist 3") &&
              look_values(w).find("\nmist=0.400\n") != std::string::npos && look_describe(w).find("ground mist 40 %") != std::string::npos);
        // The painted colours' dial: all of the shade kept at start; with our own light only; the check is the dial at 0.
        CHECK(start.paint_shade == 1.f && LookOptions{}.paint_shade == 1.f && look_apply_command(w, "sun paintshade 0.3") && w.paint_shade == 0.3f &&
              !look_apply_command(w, "sun paintshade 2") && !look_apply_command(w, "sun paintshade") &&
              look_values(w).find("\npaint_shade=0.300\n") != std::string::npos &&
              look_describe(w).find("the scenery's painted shade at 30 %") != std::string::npos && look_effective(w).paint_shade == 0.3f);
        {
            LookOptions p = w;
            CHECK(look_apply_command(p, "sun paint off") && look_effective(p).paint_shade == 0.f && p.paint_shade == 0.3f);
            CHECK(look_apply_command(p, "sun paint on") && look_apply_command(p, "sun own off") && look_effective(p).paint_shade == 1.f);
        }
        CHECK(look_apply_command(w, "sun paintshade 1") && look_describe(w).find("painted shade") == std::string::npos);
        // Gear shine as on the PS2: off at start, and with the master off. Path tracing's sky from the game's dome: on.
        CHECK(start.gear_shine == 0 && look_apply_command(w, "sun gearshine on") && w.gear_shine == 1 && !look_apply_command(w, "sun gearshine 2") &&
              look_values(w).find("\ngear_shine=1\n") != std::string::npos && look_describe(w).find("gear shine as on the PS2") != std::string::npos);
        {
            LookOptions g = w;
            CHECK(look_apply_command(g, "look off") && look_effective(g).gear_shine == 0);
        }
        CHECK(look_apply_command(w, "sun gearshine off"));
        CHECK(start.traced_surfaces == 1 && look_apply_command(w, "traced surfaces off") && w.traced_surfaces == 0 &&
              look_values(w).find("\ntraced_surfaces=0\n") != std::string::npos && look_apply_command(w, "traced surfaces on"));
        CHECK(start.streaks == 0.f && look_apply_command(w, "shafts streaks 0.6") && w.streaks == 0.6f && !look_apply_command(w, "shafts streaks 2") &&
              look_values(w).find("\nstreaks=0.600\n") != std::string::npos && look_apply_command(w, "shafts streaks 0"));
        CHECK(start.traced_screen == 1 && look_apply_command(w, "traced screen off") && w.traced_screen == 0 &&
              look_values(w).find("\ntraced_screen=0\n") != std::string::npos && look_apply_command(w, "traced screen on"));
        CHECK(start.halos == 0.f && look_apply_command(w, "lamps halos 0.5") && w.halos == 0.5f && !look_apply_command(w, "lamps halos 2") &&
              look_values(w).find("\nhalos=0.500\n") != std::string::npos && look_apply_command(w, "lamps halos 0"));
        CHECK(start.traced_water == 0.f && look_apply_command(w, "traced water 0.7") && w.traced_water == 0.7f && !look_apply_command(w, "traced water 2") &&
              look_values(w).find("\ntraced_water=0.700\n") != std::string::npos && look_apply_command(w, "traced water 0"));
        CHECK(start.material_maps == 0.f && look_apply_command(w, "traced maps 1.2") && w.material_maps == 1.2f && !look_apply_command(w, "traced maps -1") &&
              look_apply_command(w, "traced maps 3") && w.material_maps == 1.25f &&   // (a look saved with the old top of 3: at the top)
              look_values(w).find("\nmaterial_maps=1.250\n") != std::string::npos && look_apply_command(w, "traced maps 0"));
        CHECK(start.material_check == 0 && look_apply_command(w, "traced mapscheck on") && w.material_check == 1 &&
              look_values(w).find("\nmaterial_check=1\n") != std::string::npos && look_apply_command(w, "traced mapscheck off"));
        // The air by the game's fog range: off at start.
        CHECK(start.air_fog == 0.f && look_apply_command(w, "shafts fog 0.5") && w.air_fog == 0.5f && !look_apply_command(w, "shafts fog 2") &&
              look_values(w).find("\nair_fog=0.500\n") != std::string::npos && look_apply_command(w, "shafts fog 0"));
        // Path tracing: off at start. Chosen, it turns on what it starts from (our own light, bounce light, lamps as our own
        // lights) and has an upscaling mode of its own, also with the Upscaling tab off; shadow maps still keep it off.
        CHECK(start.traced == 0 && start.traced_bounces == 1 && look_apply_command(w, "traced on") && w.traced == 1 &&
              look_apply_command(w, "traced bounces 2") && w.traced_bounces == 2 && !look_apply_command(w, "traced bounces 9") &&
              look_values(w).find("\ntraced=1\ntraced_bounces=2\n") != std::string::npos);
        {
            LookOptions t = w;
            t.dlss = DlssDlaa;
            const bool with = look_effective(t).traced == 1;
            t.lamps_own = 0, t.sun_bounce = 0, t.bounce_ours = 0, t.sun_own = 0;
            const LookOptions te = look_effective(t);
            const bool turned_on = te.traced == 1 && te.sun == 1 && te.sun_own == 1 && te.lamps_own == 1 && te.sun_bounce == 1 && te.bounce_ours == 1;
            t.upscaler = UpscalerFsr;   // (FSR too: our own grain remover in Ray Reconstruction's place)
            const bool with_fsr = look_effective(t).traced == 1 && look_traced_needs(t, false).empty();
            t.upscaler = UpscalerAuto, t.dlss = DlssOff;
            CHECK(with && turned_on && with_fsr);
            // Its mode: the Upscaling tab's, Quality with that off (an ini, or Off chosen on a card with shadow maps alone:
            // on a card that can ray trace commands never leave it off with path tracing).
            CHECK(look_traced_dlss(t) == DlssQuality && look_traced_needs(t, false).empty());
            t.dlss = DlssBalanced;
            CHECK(look_traced_dlss(t) == DlssBalanced);
            t.sun_maps = 1;
            CHECK(look_traced_dlss(t) == 0 && look_effective(t).traced == 0 && look_traced_needs(t, false) == "needs ray tracing (Shadow Maps is on)");
            t.sun_maps = 0, t.vr_dlss = DlssOff;
            CHECK(look_traced_needs(t, true) == "needs a VR upscaling mode (the VR tab)");
            t.sun = 0;
            CHECK(look_traced_dlss(t) == 0 && look_effective(t).sun_own == 0);   // (Lighting Off still wins)
            t.sun = 1, t.look = 0;
            CHECK(look_traced_dlss(t) == 0 && look_effective(t).sun == 0);   // (and the master switch)
            t.look = 1, t.traced = 0;
            CHECK(look_traced_dlss(t) == 0);
        }
        // Lamp Intensity at 0 %: our lamps stay on, dark (0 itself would hand characters back the game's lamp light).
        CHECK(look_lamp_direct(0.f) > 0.f && look_lamp_direct(0.f) < 0.001f && look_lamp_direct(1.5f) == 1.5f);
        CHECK(look_apply_command(w, "traced off") && w.traced == 0 && look_apply_command(w, "traced bounces 1"));
        // One upscaling mode: path tracing chosen with it off sets Quality, off asked for with path tracing keeps the mode,
        // and path tracing's own mode is gone.
        {
            LookOptions u = start;
            CHECK(u.dlss == DlssOff && look_apply_command(u, "traced on") && u.dlss == DlssQuality);
            CHECK(look_apply_command(u, "dlss balanced") && u.dlss == DlssBalanced && look_apply_command(u, "dlss off") && u.dlss == DlssBalanced);
            CHECK(look_apply_command(u, "dlss toggle") && u.dlss == DlssBalanced && look_apply_command(u, "traced off") && u.dlss == DlssBalanced);
            CHECK(look_apply_command(u, "dlss off") && u.dlss == DlssOff);   // (without path tracing: off)
            u.dlss = DlssDlaa;
            CHECK(look_apply_command(u, "traced on") && u.dlss == DlssDlaa);   // (a mode already chosen stays)
            CHECK(!look_apply_command(u, "dlss traced balanced") && look_values(u).find("traced_dlss") == std::string::npos);
        }
        CHECK(start.traced_shine == 0.f && look_apply_command(w, "traced shine 0.5") && w.traced_shine == 0.5f && !look_apply_command(w, "traced shine 2") &&
              look_apply_command(w, "traced rough 0.2") && look_apply_command(w, "traced lamps 2") && w.traced_lamps == 2 &&
              look_apply_command(w, "traced preset e") && w.traced_preset == 2 && look_apply_command(w, "traced view bounced") && w.traced_view == 2 &&
              LookOptions{}.traced_characters == 1.f && look_apply_command(w, "traced characters 1.5") && look_apply_command(w, "lamps spells 0.5") && w.spell_light == 0.5f &&
              look_apply_command(w, "lamps spellreach 12") && w.spell_reach == 12.f);
        CHECK(look_apply_command(w, "traced shine 0") && look_apply_command(w, "traced rough 0.35") && look_apply_command(w, "traced lamps 1") &&
              look_apply_command(w, "traced preset default") && look_apply_command(w, "traced view off") && look_apply_command(w, "traced characters 1") &&
              look_apply_command(w, "lamps spells 1") && look_apply_command(w, "lamps spellreach 7"));
        // Weapon glows' light (issue 135): on at full by default, 0 to 3, reported.
        CHECK(LookOptions{}.weapon_light == 1.f && look_apply_command(w, "lamps weapons 0.5") && w.weapon_light == 0.5f &&
              !look_apply_command(w, "lamps weapons 4") && look_values(w).find("\nweapon_light=0.500\n") != std::string::npos &&
              look_apply_command(w, "lamps weapons 0") && w.weapon_light == 0.f && look_apply_command(w, "lamps weapons 1"));
        // Job emotes' light (issue 221): the same, on its own dial.
        CHECK(LookOptions{}.emote_light == 1.f && look_apply_command(w, "lamps emotes 0.5") && w.emote_light == 0.5f && w.weapon_light == 1.f &&
              !look_apply_command(w, "lamps emotes 4") && look_values(w).find("\nemote_light=0.500\n") != std::string::npos &&
              look_apply_command(w, "lamps emotes 0") && w.emote_light == 0.f && look_apply_command(w, "lamps emotes 1"));
        CHECK(LookOptions{}.spell_most == 512.f && look_apply_command(w, "lamps spellmost 128") && w.spell_most == 128.f &&
              !look_apply_command(w, "lamps spellmost 32") && !look_apply_command(w, "lamps spellmost 1024") &&
              look_values(w).find("\nspell_most=128.000\n") != std::string::npos && look_apply_command(w, "lamps spellmost 512"));
        CHECK(start.dlss_effects == 1 && LookOptions{}.dlss_effects == 0 && look_apply_command(w, "dlss effects off") && w.dlss_effects == 0 &&
              look_values(w).find("\ndlss_effects=0\n") != std::string::npos && look_apply_command(w, "dlss effects on"));
        CHECK(look_night_share(12 * 60) == 0.f && look_night_share(7 * 60) == 0.f && look_night_share(17 * 60) == 0.f);
        CHECK(look_night_share(20 * 60) == 1.f && look_night_share(0) == 1.f && look_night_share(3 * 60 + 59) == 1.f);
        CHECK(look_night_share(18 * 60 + 30) == 0.5f && look_night_share(5 * 60 + 30) == 0.5f);
        LookOptions off = w; off.look = 0;
        const LookOptions e = look_effective(off);
        CHECK(e.aniso == 0 && e.sharpen == 0.f);
        LookOptions game_light = w; game_light.sun_own = 0;
        const LookOptions g = look_effective(game_light);
        CHECK(g.sun_tilt == 0.f && g.ao == 0 && g.night == 0.f);
        LookOptions read = LookOptions{};
        look_read_ini(read, [](const char *key) -> std::string {
            const std::string k = key;
            return k == "native.aniso" ? "on" : k == "native.sharpen" ? "0.25" : k == "native.rt_sun_tilt" ? "10" : "";
        }, [](const std::string &) {});
        CHECK(read.aniso == 1 && read.sharpen == 0.25f && read.sun_tilt == 10.f);
    }
    {   // HDR output: off at start and outside the master; its switch, Paper White's range (200 nits at start; 0: Windows'
        // own, else 80 to 480 nits), the values list, the description and the ini keys.
        const LookOptions start = look_start();
        CHECK(start.hdr == 0 && start.hdr_white == 200.f && start.hdr_peak == 0.f && start.hdr_sun == 1.5f && start.hdr_sky == 1.5f &&
              LookOptions{}.hdr == 0);
        LookOptions w = start;
        CHECK(look_apply_command(w, "hdr on") && w.hdr == 1 && look_apply_command(w, "hdr white 250") && w.hdr_white == 250.f);
        CHECK(!look_apply_command(w, "hdr white 50") && !look_apply_command(w, "hdr white 500") && w.hdr_white == 250.f);
        CHECK(look_apply_command(w, "hdr white 0") && w.hdr_white == 0.f && look_apply_command(w, "hdr white 80") && w.hdr_white == 80.f);
        CHECK(look_apply_command(w, "hdr peak 1000") && w.hdr_peak == 1000.f && !look_apply_command(w, "hdr peak 100") &&
              !look_apply_command(w, "hdr peak 20000") && w.hdr_peak == 1000.f && look_apply_command(w, "hdr peak 0") && w.hdr_peak == 0.f);
        // The sunlight's and the sky's dials: 1 to 3.
        CHECK(look_apply_command(w, "hdr sun 2") && w.hdr_sun == 2.f && look_apply_command(w, "hdr sky 1") && w.hdr_sky == 1.f &&
              !look_apply_command(w, "hdr sun 0.5") && !look_apply_command(w, "hdr sky 4") && w.hdr_sun == 2.f && w.hdr_sky == 1.f);
        CHECK(look_values(w).find("\nhdr_sun=2.00\nhdr_sky=1.00\n") != std::string::npos);
        CHECK(look_values(w).find("\nhdr=1\nhdr_white=80\n") != std::string::npos);
        CHECK(look_describe(w).find("HDR on an HDR screen (paper white 80 nits, peak the screen's own, sunlight 200 %, sky 100 %)") != std::string::npos);
        LookOptions off = w; off.look = 0;
        CHECK(look_effective(off).hdr == 1 && look_effective(off).hdr_white == 80.f);
        CHECK(look_apply_command(w, "hdr off") && w.hdr == 0 && look_describe(w).find("HDR") == std::string::npos);
        LookOptions read = LookOptions{};
        look_read_ini(read, [](const char *key) -> std::string {
            const std::string k = key;
            return k == "native.hdr" ? "1" : k == "native.hdr_white" ? "300" : k == "native.hdr_peak" ? "800" : k == "native.hdr_sun" ? "2.5" :
                   k == "native.hdr_sky" ? "1.25" : "";
        }, [](const std::string &) {});
        CHECK(read.hdr == 1 && read.hdr_white == 300.f && read.hdr_peak == 800.f && read.hdr_sun == 2.5f && read.hdr_sky == 1.25f);
    }
    {   // The headset's own settings through the look's command file (the Windower panel): refused until XIris VR's settings
        // are configured, then passed on, and reported in the values under the panels' keys.
        char values[8192];
        CHECK(!xi12_look_command("headset ui_dist 2") && xi12_look_values(values, sizeof values) &&
              !std::strstr(values, "headset_ready=1"));
        wchar_t temp[MAX_PATH];
        CHECK(GetTempPathW(MAX_PATH, temp));
        const std::wstring file = std::wstring(temp) + L"xiris-look-headset-test.ini";
        DeleteFileW(file.c_str());
        vr_settings_init(file);
        CHECK(xi12_look_command("headset ui_dist 2") && !xi12_look_command("headset ui_dist 9") && xi12_look_values(values, sizeof values) &&
              std::strstr(values, "\nheadset_ready=1\nheadset_ui_dist=2\n") && std::strstr(values, "\nheadset_menu_width=3440\n"));
        // Every line the settings panel can build (panel/panel_rows.cpp): each row of every tab, flat and in the headset, at
        // its ends, its middle and each of its choices, and every button pressed. The renderer takes each one, by the
        // panel's own way in (xi12_look_command), and its values then show the row what it was set to.
        using namespace xi12::panel;
        struct Line { std::string key, value, text; };   // a row's key and value (none for a bare line), and what is sent
        std::vector<Line> lines;
        std::set<std::string> keys;
        const Send bare = [&](const std::string &text) { lines.push_back({"", "", text}); };
        const Set set = [&](const std::string &key, const std::string &value) {   // (as panel.cpp's set())
            keys.insert(key);
            if (key == "lighting") {   // (the Lighting choice: the switches it sets)
                for (const auto &[k, x] : lighting_keys(std::atoi(value.c_str()))) set(k, x);
                return;
            }
            if (local(key) || key == "panel_lang") return;   // (the panel's language: its own, PC-wide)
            if (key == "effect_window") return;   // (Effect Lighting's button: opens its window, sends nothing)
            if (const auto *actions = headset_actions(key)) { for (const auto &a : *actions) bare("headset " + a); return; }
            lines.push_back({key, value, headset(key) ? "headset " + headset_line(key, value) : command(key, value)});
        };
        const auto number = [](double n) { char s[32]; snprintf(s, sizeof s, "%.6g", n); return std::string(s); };   // (panel.cpp's text())
        std::vector<std::string> pages = {"top"};   // (over the tabs, each tab, and the lighting tab's own)
        for (const Tab &t : tabs()) if (t.word != "lighting") pages.push_back(t.word);
        for (const Tab &t : subtabs()) pages.push_back(t.word);
        pages.push_back("effect_lights");   // (Effect Lighting's own window)
        for (const char *vr : {"0", "1"})
            for (const std::string lit : {"rays", "traced", "maps"})
            for (const std::string &page : pages) {
                // (a failed upscaler and every diagnostic on: the buttons only there then, each doing all it can; the
                // lighting on, with rays, with path tracing and with shadow maps (Enhanced Sun & Moon Lighting off, for
                // Shadow Strength): each lighting's own rows)
                // (a mode chosen: Retry sends it again, and path tracing never has Off)
                const Values v = {{"ready", "1"}, {"state_vr", vr}, {"headset_ready", "1"}, {"state_dlss", "failed"}, {"dlss", "2"}, {"lamps_balls", "1"},
                                  {"material_check", "1"}, {"sun_stage", "1"}, {"sun_run", "1"}, {"sun", "1"},
                                  {"traced", lit == "traced" ? "1" : "0"}, {"sun_maps", lit == "maps" ? "1" : "0"},
                                  {"sun_own", lit == "maps" ? "0" : "1"}};
                for (const Row &r : rows(page, v)) {
                    // Every row's setting is saved, or it would be lost at the next start: all but the diagnostics (they
                    // reset at every start), the headset's own and the language (each kept in its own file). The Lighting
                    // choice is the switches it sets.
                    const bool kept = r.key.empty() || r.key == "lighting" || r.check || r.headset ||
                                      r.key == "panel_lang" || remembered(r.key);
                    if (!kept) std::printf("panel row %s is not saved: its key is not in order()\n", r.key.c_str());
                    CHECK(kept);
                    switch (r.kind) {
                    case Kind::Toggle: set(r.key, "0"); set(r.key, "1"); break;
                    case Kind::Slider: for (double at : {r.lo, (r.lo + r.hi) / 2, r.hi}) set(r.key, number(at / r.scale)); break;
                    case Kind::Choice: for (const Item &i : r.items) set(r.key, number(i.value)); break;
                    case Kind::Modes:   // (upscaling Off only without path tracing, which an earlier line may have left on)
                        if (r.key == "dlss" && !r.first) set("traced", "0");
                        for (int mode = r.first; mode < 5; ++mode) set(r.key, number(mode));
                        break;
                    case Kind::View: for (const Item &i : r.items) lines.push_back({r.key, number(i.value), "view " + i.word}); break;
                    case Kind::Button: r.act(set, bare); break;
                    default: break;
                    }
                }
            }
        for (const std::string &key : order()) CHECK(keys.count(key));   // what is saved and sent at login: all of it on some row
        // (a headset slider let go, Restart Lighting & Upscaling, Reset to Defaults)
        for (const char *text : {"headset save", "helper on", "defaults"}) bare(text);
        for (const Line &l : lines) {
            const bool taken = !l.text.empty() && xi12_look_command(l.text.c_str());
            std::string all(xi12_look_values(nullptr, 0) + 1, '\0');
            xi12_look_values(all.data(), unsigned(all.size()));
            const size_t at = all.find("\n" + l.key + "=");
            const bool shown = l.key.empty() || (at != std::string::npos &&
                std::fabs(std::atof(all.c_str() + at + l.key.size() + 2) - std::atof(l.value.c_str())) < 0.0006);
            if (!taken || !shown) std::printf("panel line: \"%s\" for %s=%s: %s\n", l.text.c_str(), l.key.c_str(), l.value.c_str(),
                                              taken ? "taken, but the values do not show it" : "refused");
            CHECK(taken && shown);
        }
        DeleteFileW(file.c_str());
    }
    {   // What the lighting always has (look_always_on): our own sun and moon light with rays, nothing else changed; the
        // choice kept for shadow maps; nothing of ours with the lighting off.
        LookOptions o = look_start();
        o.sun_own = 0, o.sun = 1, o.sun_maps = 0;
        LookOptions a = o;
        look_always_on(a);
        CHECK(a.sun_own == 1 && look_effective(a).sun_cutouts == 1);
        a.sun_own = 0;
        CHECK(a == o);
        LookOptions m = o;
        m.sun_maps = 1;
        LookOptions before = m;
        look_always_on(m);
        CHECK(m == before && m.sun_own == 0);
        LookOptions game = o;
        game.sun = 0;
        look_always_on(game);
        CHECK(game.sun_own == 0 && look_effective(game).sun_cutouts == 0);   // (Lighting Off: nothing of ours)
    }
    {   // The settings' table (look_settings.hpp): every setting has every part it needs. Its typed command takes its words
        // with a value in its range (a switch's two words) and sets it, and refuses one outside; its xiris.ini key sets it, and
        // a text not understood is told and changes nothing; the values give each key once, in the table's order; what the
        // panels save has its line and a command the renderer takes; and operator== sees every setting.
        std::set<std::string> keys, commands, inis;
        std::set<size_t> members;
        const LookOptions start = look_start();
        const auto at_of = [&](const LookSetting &k) {
            const char *m = k.u ? reinterpret_cast<const char *>(&(start.*k.u)) : reinterpret_cast<const char *>(&(start.*k.f));
            return size_t(m - reinterpret_cast<const char *>(&start));
        };
        const auto text_of = [](double v) { char s[32]; snprintf(s, sizeof s, "%g", v); return std::string(s); };
        std::string order_of;   // the keys as the table has them
        for (const LookSetting &k : kLookSettings) {
            const std::string name = k.key ? k.key : k.command ? k.command : "?";
            if (k.key) order_of += std::string(k.key) + ",";
            CHECK(!k.key || keys.insert(k.key).second);
            if (k.command) CHECK(commands.insert(k.command).second);
            if (k.ini) CHECK(inis.insert(k.ini).second);
            if (k.u || k.f) CHECK(members.insert(at_of(k)).second);
            CHECK(!(k.u && k.f) && (k.key || k.u || k.f));
            CHECK(!k.off == !k.on && (!k.off || k.u) && (!k.whole_ini || k.off) && (!k.command || k.off || k.lo < k.hi));
            std::vector<std::string> good, bad;   // values typed, and their own refused
            if (k.off) good = {k.on, k.off, "toggle"}, bad = {"maybe"};
            else if (k.lo < k.hi) {
                good = {text_of(k.lo), text_of(k.hi)};
                if (k.f) good.push_back(text_of((k.lo + k.hi) / 2));
                bad = {"maybe", text_of(k.lo - 1)};
                if (!k.own_command && !k.cap_above) bad.push_back(text_of(k.hi + 1));   // (DLSS 5's own dials and a capped setting take one above their top as the top)
            }
            if (k.command) {
                LookOptions o = start;
                for (const std::string &v : good) {
                    const bool taken = look_apply_command(o, (std::string(k.command) + " " + v).c_str());
                    const bool set = !k.off ? (k.u ? o.*k.u == uint32_t(std::atof(v.c_str()) + 0.5) : o.*k.f == std::strtof(v.c_str(), nullptr))
                                            : v == "toggle" || o.*k.u == (v == k.on ? 1u : 0u);
                    if (!taken || !set) std::printf("setting %s: \"%s %s\" %s\n", name.c_str(), k.command, v.c_str(), taken ? "does not set it" : "refused");
                    CHECK(taken && set);
                }
                for (const std::string &v : bad) {
                    const LookOptions before = o;
                    CHECK(!look_apply_command(o, (std::string(k.command) + " " + v).c_str()) && o == before);
                }
            }
            if (k.ini) {
                for (const std::string &v : good) {
                    LookOptions o = start;
                    std::string said;
                    if (v == "toggle") continue;   // (typed only)
                    const std::string text = !k.whole_ini ? v : v == k.on ? "1" : "0";
                    look_read_ini(o, [&](const char *key) { return key == std::string(k.ini) ? text : std::string(); },
                                  [&](const std::string &line) { said += line; });
                    CHECK(said.empty() && (k.off ? o.*k.u == (v == k.on ? 1u : 0u) : o.*k.f == std::strtof(v.c_str(), nullptr)));
                }
                LookOptions o = start;
                std::string said;
                look_read_ini(o, [&](const char *key) { return key == std::string(k.ini) ? std::string("maybe") : std::string(); },
                              [&](const std::string &line) { said += line; });
                CHECK(said.find(k.ini) == 0 && o == start);
            }
        }
        std::string shown;   // the values' keys, in order
        const std::string values = look_values(start);
        for (size_t a = 0; a < values.size();) {
            const size_t eq = values.find('=', a), end = values.find('\n', a);
            CHECK(eq < end && end != std::string::npos);
            shown += values.substr(a, eq - a) + ",";
            a = end + 1;
        }
        CHECK(shown == order_of + "check_on,check_off,");
        for (const std::string &key : xi12::panel::order()) {   // (the panel's own two are not the renderer's)
            const bool ok = xi12::panel::local(key) || (keys.count(key) && !xi12::panel::command(key, "1").empty());
            if (!ok) std::printf("saved setting %s has no line in the settings' table or no command\n", key.c_str());
            CHECK(ok);
        }
        // operator== sees every 4-byte member (each a setting, or one the commands keep beside them) but these, not settings.
        static_assert(sizeof(LookOptions) % 4 == 0, "LookOptions: 4-byte members only");
        const std::set<size_t> not_settings = {offsetof(LookOptions, revision), offsetof(LookOptions, stats_frames),
            offsetof(LookOptions, stats_serial), offsetof(LookOptions, helper_serial), offsetof(LookOptions, sun_cutouts)};
        for (size_t at = 0; at < sizeof(LookOptions); at += 4) {
            LookOptions other = start;
            uint32_t bits;
            std::memcpy(&bits, reinterpret_cast<char *>(&other) + at, 4);
            bits ^= 1u << 22;
            std::memcpy(reinterpret_cast<char *>(&other) + at, &bits, 4);
            const bool seen = !(other == start);
            if (seen == bool(not_settings.count(at))) std::printf("LookOptions' member at byte %zu: operator== %s it\n", at, seen ? "sees" : "misses");
            CHECK(seen != bool(not_settings.count(at)));
        }
    }
    {   // The old settings the lighting always has (look_always_on): their typed commands, which the add-ons of releases
        // 1.0.0 to 1.0.8 still send, taken and changing nothing; their xiris.ini keys read as nothing, beside the others.
        for (const LookOptions &from : {look_start(), LookOptions{}})
            for (const char *c : {"sun cutouts off", "sun characters off", "sun layers off", "sun gamelayers on", "sun everything off",
                                  "sun pixel off", "sun plantself 0.25", "lamps place off", "lamps add off", "lamps single off",
                                  "lamps models off", "lamps characters off", "traced sky 0.25", "traced dome off", "ao bodies on",
                                  "bounce speed 0.05", "bounce lamps off"}) {
                LookOptions o = from;
                CHECK(look_apply_command(o, c) && o == from && look_values(o) == look_values(from));
            }
        for (const char *bad : {"sun characters shade", "bounce lamps maybe", "traced dome", "lamps models 1x"}) {   // (as before: refused)
            LookOptions o = look_start();
            CHECK(!look_apply_command(o, bad) && o == look_start());
        }
        const std::map<std::string, std::string> others = {{"native.rt_sun", "on"}, {"native.rt_sun_own", "on"}, {"native.rt_traced", "on"},
            {"native.sharpen", "0.25"}, {"native.rt_bounce", "on"}, {"native.rt_bounce_lamp_strength", "0.5"}, {"native.rt_ao", "on"},
            {"native.rt_lamps", "on"}, {"native.rt_sun_rocksoft", "0.4"}, {"native.rt_traced_rough", "0.2"}};
        std::map<std::string, std::string> old = others;
        old.insert({{"native.rt_sun_cutouts", "off"}, {"native.rt_sun_characters", "off"}, {"native.rt_sun_layers", "off"},
            {"native.rt_sun_layers_drawn", "on"}, {"native.rt_sun_all", "off"}, {"native.rt_sun_plantself", "0.25"},
            {"native.rt_characters_pixel", "off"}, {"native.rt_ao_characters", "off"}, {"native.rt_bounce_lamps", "off"},
            {"native.rt_bounce_speed", "0.05"}, {"native.rt_lamps_characters", "off"}, {"native.rt_lamps_place", "off"},
            {"native.rt_lamps_add", "off"}, {"native.rt_lamps_single", "off"}, {"native.rt_lamps_models", "off"},
            {"native.rt_traced_sky", "0.25"}, {"native.rt_traced_dome", "off"}});
        old.insert({{"native.rt_sun_turned", "off"}, {"native.rt_sun_turned_gate", "5"}});   // (the turned faces' rule: always on)
        old.insert({{"native.rt_sun_path", "0.6"}, {"native.rt_sun_lowest", "5"}, {"native.rt_sun_hold", "on"}});   // (the path's shape: fixed)
        old.insert({{"native.eyes", "on"}, {"native.eyes_strength", "1"}, {"native.eyes_speed", "5"}});   // (eyes that adapt: gone)
        const auto read = [](const std::map<std::string, std::string> &ini, std::vector<std::string> &said) {
            LookOptions o = look_start();
            look_read_ini(o, [&](const char *k) { const auto it = ini.find(k); return it == ini.end() ? std::string() : it->second; },
                          [&](const std::string &line) { said.push_back(line); });
            return o;
        };
        std::vector<std::string> said_old, said_now;
        const LookOptions a = read(old, said_old), b = read(others, said_now);
        CHECK(a == b && look_values(a) == look_values(b) && said_old == said_now && !(b == look_start()));
    }
    {   // helper-start.txt (helper_start_note.hpp): what the last game used, for the next one's start
        wchar_t folder[MAX_PATH];
        CHECK(GetTempPathW(MAX_PATH, folder));
        const std::wstring file = std::wstring(folder) + L"xiris-helper-start-test-" + std::to_wstring(GetCurrentProcessId()) + L".txt";
        DeleteFileW(file.c_str());
        CHECK(read_helper_start_note(file) == HelperStartNote{});   // no file: neither
        CHECK(write_helper_start_note(file, {true, true}) && read_helper_start_note(file) == (HelperStartNote{true, true}));
        CHECK(write_helper_start_note(file, {true, false}) && read_helper_start_note(file) == (HelperStartNote{true, false}));
        CHECK(write_helper_start_note(file, {false, true}) && read_helper_start_note(file) == HelperStartNote{});   // (NVIDIA's part is the helper's)
        // The light's parts it used (the sun alone; none: DLSS alone), and an older XIris's note without them: all three.
        CHECK(write_helper_start_note(file, {true, true, 1}) && read_helper_start_note(file) == (HelperStartNote{true, true, 1}));
        CHECK(write_helper_start_note(file, {true, false, 0}) && read_helper_start_note(file) == (HelperStartNote{true, false, 0}));
        CHECK(!(read_helper_start_note(file) == (HelperStartNote{true, false, 7})));
        {
            FILE *f = _wfopen(file.c_str(), L"wb");
            CHECK(f && std::fputs("helper 1 nvidia 1\n", f) >= 0 && !std::fclose(f));
            CHECK(read_helper_start_note(file) == (HelperStartNote{true, true, 7}));
        }
        for (const char *other : {"", "helper", "helper 2 nvidia 1", "helper yes nvidia yes", "nvidia 1 helper 1", "\xff\xfe"}) {
            FILE *f = _wfopen(file.c_str(), L"wb");
            CHECK(f && std::fputs(other, f) >= 0 && !std::fclose(f));
            CHECK(read_helper_start_note(file) == HelperStartNote{});   // not understood: neither
        }
        // Several games from one folder: the first is alone, a later one is not (here a second ask stands for a second
        // game: the same named mutex), whatever the path's case; another folder's game is alone.
        std::wstring upper = file;
        CharUpperBuffW(upper.data(), DWORD(upper.size()));
        CHECK(alone_on_note(file) && !alone_on_note(file) && !alone_on_note(upper));
        CHECK(alone_on_note(file + L".other-folder"));
        CHECK(DeleteFileW(file.c_str()));
        // Its place is xiris\settings beside d3d8.dll: written where neither folder is there yet, both are made.
        const std::wstring base = std::wstring(folder) + L"xiris-helper-start-test-" + std::to_wstring(GetCurrentProcessId());
        const std::wstring placed = base + L"\\xiris\\settings\\helper-start.txt";
        CHECK(CreateDirectoryW(base.c_str(), nullptr));
        CHECK(write_helper_start_note(placed, {true, true}) && read_helper_start_note(placed) == (HelperStartNote{true, true}));
        CHECK(DeleteFileW(placed.c_str()) && RemoveDirectoryW((base + L"\\xiris\\settings").c_str()) && RemoveDirectoryW((base + L"\\xiris").c_str()) &&
              RemoveDirectoryW(base.c_str()));
        CHECK(!write_helper_start_note(base + L"\\none\\xiris\\settings\\helper-start.txt", {true, true}));   // (no folder to make them in: not written)
    }
    std::printf("look settings: %u checks passed\n", checks);
    return 0;
}
