# TESTING.md

## Current Development Status — 2026-12-04 (America/Chicago), lights batch 2

- Repo/branch: rerorriM-Mirrorer/XIris `dev/lights-2`. STACK: main@0482e22 → dev/ci-build@80db25c → dev/personal-light@d67c8cb..c7a401d → dev/lights-2@7c247dd (feature; head = this docs commit).
- installed_base: Test 1 package XIris-1.0.10-dev-personal-light-1a6420c (Live: A installed 2026-12-04).
- Changes since installed_base: personal light defaults = A's values (c7a401d); personal light over your own character (self_at: actor object with entity_id == player_id_), dark zones also = no sky dome for 120 frames (sky_unseen); Target Light (new, off); Spell Light Fade (new, 0.5 s on); //xiris light|target|spellfade commands (panel.cpp fork_light_command).
- Tunables (defaults): personal as before (strength 1, reach 6, height 3.15, Candle, night & dark zones). target off, target_strength 0.75, target_reach 4, target_height 0.4, target_colour 4 Crystal, target_glide 0 (fade). kTargetApart 1.5, kTargetJump 3, kTargetEase 0.15/frame, kTargetGlide 0.12/frame. spell_fade 0.5 s (0-2); kSpellGlowMatch 3 units, kSpellGlowLeast 0.01, kSpellGlowMost 64. kDarkAfter 120 frames.
- Checks: CI run 47330014066 green, no compiler warnings in changed files (Verified). panel_rows.cpp g++ -fsyntax-only (Verified). Offline tests not run.
- Live: personal light Test 1 (see history). Batch 2: none.
- Pending: A's batch-2 checklist; Inferred risks: self_at may miss when mounted or in events (falls back to the game's point); Palborough Mines dark detection relies on no sky dome there (Unknown).
- Next: A's report; then avatar lanterns, or lights driven by Windower addons (skillchains, buffs).

---

## History

### 2026-12-04 22:00 — Test 3/4 report; who channel (dev/lights-2 @ cf7a147, CI 47475970496, built Dec 5 03:57 UTC)
- Live (A, f4f6c35 "Test 3"): named lights work and look great (portals; avatars being tuned; Undulating Confluence a bit bright). Flicker: A dislikes it (stays off). spellfade 3 looks good. Glide preferred (now default). Bugs: personal light still went to a targeted player; target light vanished up close; target light never came to A or to other players when targeted.
- Cause (Inferred from code + Live): player_id_ comes from the user/control handles, which name a targeted player character; the target light relied on the game's character-light point being away from you.
- Fix: Windower add-on sends "who <id> <index> <target id> <target index>" on change (newest only, 10/s check); renderer look_who() → entity_feet(); fallback to old guesses without it (Ashita). A must copy the new windower\xiris\xiris.lua this time.

### 2026-12-04 18:40 — named lights (dev/lights-2 @ f4f6c35, CI 47454865135, built Dec 5 00:31 UTC)
- named_lights.inl: xiris\named-lights.txt (written with A's list when missing; reloads on change): name [*], colour (palette or #RRGGBB), intensity %, range, height. Nearest kNamedMost 16 within kNamedNear 60 units; kNamedEase 0.08; roster walked every 15 frames; name at entity+0x7C (Inferred from resources.cpp labels), position entity_layout.position, skips invisible (bit 64).
- First list: Undulating Confluence magenta 150/8/1.5; Ethereal Junction, Eschan Portal gold 120/8/1.5; avatars (Carbuncle emerald 0.8, Fenrir moon 1.5, Ifrit ember 2.5, Titan earth 3.0, Leviathan water 2.5, Garuda wind 2.2, Shiva ice 1.8, Ramuh thunder 2.2, Diabolos dusk 3.0, Cait Sith holy 1.0, Siren wind 1.8, Atomos dusk 2.5, Alexander holy 4.0, Odin dusk 3.0); spirits 70/5/1.2. Heights Inferred from appearance.
- Toggle named (on at start), lamps named on|off, //xiris named [on|off].

### 2026-12-04 evening — Test 2 report and fix (dev/lights-2 @ 072407e, CI 47453093284)
- Live (A, Test 2 7c247dd, log built 11:59:36): commands work for reach/height/target/glide/spellfade (Verified in look lines); "light strength" seemed not to work (likely A typed "intensity", the panel's word: Inferred); target light never lit; personal light still followed the target.
- Cause: ~~self_at required SceneStatus::Current, which only XI12_SCENE_DEBUG builds assign~~ (2026-12-04 18:40 correction: d3d8to9 is built with XI12_SCENE_INSPECTOR, so status is assigned; real cause Unknown). Symptom Verified in log ("over the game's character light point"). Changed: match by server id + known position only; f4f6c35 logs once why, if your character is still not found.
- Added: personal_flicker (0-1, off), spell_fade max 5 s, command aliases intensity/brightness/range, on-screen feedback 3 s, usage on unknown words.
- A's new asks (backlog): named-object lights (Undulating Confluence red/magenta, Ethereal Junction + Eschan Portal golden-white); casting light (dimmer than landing), colours by spell type, light in front of caster; personal light offset left/right/front; character sun/moon shadows following Soft Shadows.

### 2026-12-04 — lights batch 2 (dev/lights-2 @ 7c247dd)
- A (Live, Test 1): light moves to an enemy as soon as it is Tabbed; returns over self on enemy death even when self is not targeted. A liked it and asked for a separate target light; also a light at the feet idea, glide option, fade on target switch; Palborough Mines should count as dark; spell light's sudden drop-off unimmersive (flicker fine); //xiris commands only for the fork's own lights.
- Finding (Verified in code): the position XIris follows (ZoneEnvironment, "stock actor-light path" getter on the user-control actor) is the game's character-light point, which A observed follows the target. Your own position comes from the actor objects by server id instead.

### 2026-12-04 — personal light, Test 1
- dev/ci-build: CI green on first run (Verified). Artifact XIris-1.0.10-dev-ci-build-80db25c holds d3d8.dll, xiris\ (helper + NVIDIA/AMD DLLs), addons\xiris, windower\xiris, licenses, README, CHANGELOG.
- dev/personal-light: personal light added (8c1675c). Uses light_centre_ (the character's position, Verified found on A's client: "our light: ... follow the character" in A's logs). Never placed on the camera: no light when the character's position is not known.
- Live 2026-12-04: A installed the package (loose 1.0.8 helper/DLLs moved into a backup; d3d8.dll beside pol.exe, xiris\ folder) and confirmed the light in town: above the head, diffuse, Candle.
- Live 2026-12-04: A's settings (Cioara): personal on, strength 1.0, reach 6, height 3.15, Candle, night & dark zones. No dark patches at the feet at that height. The light follows the targeted enemy when one is targeted (A likes it; cause Inferred: XIris's position reader may be the camera's focus point). Made A's values the defaults (personal stays off at start).
- Inferred risk: with the light low (chest height) the character's own body may shadow the ground at its feet; kind 3 keeps the wearer lit. Height 2.5 chosen for that.

### 2026-12-04 — fork set up
- A forked KraturLabs/XIris. Goal: a personal light that follows the character; later, spell lights that linger and fade, and light from avatars/spirits.
- A's setup from logs (Verified): RTX 5060, 4K TV at 60 Hz fixed refresh (120 Hz available), Windower, 3 clients, XIris 1.0.8. Main client: render scale 50 % (A likes the crunchy look), upscaling off, frame generation 2x, V-Sync on, Max FPS = display; alts: sun shadows, background FPS 15.
