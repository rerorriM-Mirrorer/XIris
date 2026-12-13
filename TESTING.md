# TESTING.md

## Current Development Status — 2026-12-13 (America/Chicago), dev/lights-5: upstream merged

- Repo/branch: rerorriM-Mirrorer/XIris `dev/lights-5` @ d3de427. CI 49093446250 green; package XIris-1.0.15-dev-lights-5-d3de427.
- STACK: upstream main b695b06 (1.0.15 + 12-12 work) merged into dev/lights-4@2448ec6 → dev/lights-5.
- installed_base: dev/lights-4 86e0c5c (a78fe54 delivered, maybe not installed).
- Changes: upstream's Effect Lighting (Customize window, kinds, whose), weapon glows, crafting, HDR/DLSS 5 trials, xiris folder layout, settings table, helper with the game, memory/speed. Fork kept on My Lights: settings as kLookSettings rows (words in fork_option); Spell Light Fade rebuilt on Effect Lighting (kind bits, emote peak kept; faded lights have no own body); personal light falls back on upstream's local player reader (player_id_ gone); Row::step gone.
- Found (Verified in code): Slot.small_soft sat after the bodies, but look_link.cpp copies a slot only up to its last body in use, so small shadows' softness never reached the helper (A: no change). Now before the lamps; protocol 59.
- Checks: CI build + package (Verified). Nothing seen in game yet.
- 2e5ee08 (CI 49116063845 green): facing (add-on who line + facings; Offset From Camera/Facing for personal and target; sign learned from walking), Target Body Light (target2*), named lights scan every 0.5 s, freed-texture burst log ("native: textures freed: …"). No crash record in A's uploaded logs (all end normally; Inferred: the crashed sessions' logs were overwritten by restarts).
- Pending: A's test — facing (log "facing: forward taken as …" if the sign flips), body light; settings kept; My Lights tab; Effect Lighting with spell fade; casting glow beside the casting circle; pets arriving vs named lights; small softness (helper log line); personal light intensity.

---

## History

### 2026-12-09 (America/Chicago), lights batch 5

- Repo/branch: rerorriM-Mirrorer/XIris `dev/lights-4` @ a2ab844. CI 48354596513 green; package XIris-1.0.14-dev-lights-4-a2ab844 (named by the latest KraturLabs release; code is still upstream 6cce682 + A's lights).
- STACK: main@6cce682 → dev/lights-3@e9daced → dev/lights-4@a2ab844.
- installed_base: dev/lights-4 521f5b5 (batch 4b: small shadow softness as edge width, sun/moon only; named lights fade on release).
- Changes: new top-level tab My Lights (/xiris mylights; also my, mine, own) holding every fork setting, taken out of the Light and Shadows tabs: Personal Light, Target Light, Casting Glow (who switches in fine-tune), Spell Light Fade + Named Lights, Sky (Seasons, Midwinter Tilt, Moon Phases), Shadows (Small Shadow Softness). Toward Camera for the personal light, target light and casting glows: -4 to 4 units (0 default), along the ground toward this frame's eye (below 0: away), same height, at most 90 % of the way to the eye. Fork's command words parsed in fork_option() (MSVC C1061 on the long else-if chain, a2ab844 fixes 81499bc).
- Commands: `lamps personaltoward|targettoward|casttoward <-4..4>`.
- Checks: CI build + package (Verified). Panel tab and toward offset not yet seen in game.
- 2026-12-09 20:52 A: moon not seen in a while; nights very dark; Escha Zi'Tah dark until a drastic switch at 06:00. Findings (Verified in code): fork's moon phase gain and season tilt switched exactly at 06:00/18:00 → bf61bc9 eases both over 05-07/17-19 (CI 48460162611 green). Moon by the common clock formula ~21 % waxing on 12-09 evening, new ~9 game days earlier (Inferred). Hourly log line "native: night: ..." added for A's log.
- 2026-12-10 10:04 A log (bf61bc9 installed, line 2 built Dec 10 02:54:41): "working pretty well", moon seen, Zi'Tah better, some stutter. Log (Verified): XIris look OFF from 08:34:40 to the end (no later "look ON"), so no "native: night:" lines — the session was the game's own picture. Stutter: game behind another window most of the session; Background FPS 15 → typical frame 66.7 ms there (Inferred: other multibox client in front).
- 2026-12-10 10:18 A: daytime tree/foliage light jumps every few seconds in Escha Zi'Tah (not background FPS). xiris-2.log (main client, pid 17980; xiris.log was the other client with look off): night lines smooth (dark 0→0.23→0.67→0.90, 06:00 eased; Verified). In zone f_li (Inferred: Escha Zi'Tah) every arc call "passed through while smoothing was on" (smoothed count frozen, epochs 3/8/11; Verified) → sun steps each game minute (2.4 s). 69bf00f fork_clock smooths a clock with a steady distance from the stock value or the minute start (CI 48591385880 green); logs "sun and moon clock (fork): ...".
- 2026-12-13 A logs (86e0c5c on 3 clients): Escha Zi'Tah (f_li) has a fixed time 2160000 (10:00) — "passed through: the zone has a fixed time" (Verified); zone light constant (-0.50,0.87,0) 0.83 grey all session. So the game's sun never moves there; XIris's night_clock_ followed the world clock (darker nights, moon, season tilt). a78fe54: fixed time kept for XIris's clock; command words 31 wide (personalstrength fix); small softness in the look line + helper log. Correction: characters and cut-outs ARE in the soft path when our own light is on (look_sun.hlsl `ours` branch, marked); the hard second path is only for pixels not ours. xiris-3 client: in use own 0 soft 0 (cause unknown). CI 49082747871 green.
- Pending: A's test — My Lights tab shows all rows; each Toward Camera slider moves its light toward/away from the camera as the camera turns.

### 2026-12-08 (America/Chicago), lights batch 4

- Repo/branch: rerorriM-Mirrorer/XIris `dev/lights-4` @ 825efe9 (on dev/lights-3 @ e9daced = upstream 6cce682 + A's lights). CI 48117482844 green; package XIris-1.0.13-dev-lights-4-825efe9 (build started 17:22 UTC).
- STACK: main@6cce682 → dev/lights-3@e9daced → dev/lights-4@825efe9.
- installed_base: dev/lights-2 cf7a147 (Live: target light "works great"); dev/lights-3 not yet installed (A tests on next restart).
- Changes: fork rows in upstream's section layout (Light tab: Your Own Lights; Spells & Abilities with Spell Light Fade + Casting Glow fine-tune; Sun & Moon: Seasons, Midwinter Tilt, Moon Phases); Target Light leads toward the game's point for 0.6 s after a jump + Glide Speed; Seasons (Vana'diel calendar, off); Moon Phases (50 %); Casting Glow (40 %, by magic type, who switches); add-on batches its lines as "fork a|b|c" ahead of the queue (renderer reads every 250 ms).
- Tunables (defaults): target_glide_speed 0.2; kTargetAhead 0.6 s; seasons off, season_tilt 45, kMidsummer day 170 (6/21); moon_phase 0.5; cast_light 0.4, cast_reach 4, kCastHeight 1.2, kCastEase 0.12, cast_self/party/mobs_ours on, cast_others/mobs_others off; kCastColours white (1,.95,.8) black (.6,.45,1) summon (.45,1,.8) ninjutsu (.55,.9,.85) song (1,.8,.5) blue (.35,.65,1) geo (.9,.6,1) trust (.6,.85,1).
- Checks: CI build + package (Verified); Lua load-checked with lupa (Verified). Vana'diel clock anchor 2002-06-23 15:00 UTC = 0898/02/01 00:00 (Verified against a published clock script); computed now 1518/07/03 — A to compare with the log line "seasons: Vana'diel ..." and /clock.
- Live (A, 2026-12-08 16:13): batch 4 installed; "everything else seems to be working great". Reported: shadows cast by characters (PCs, NPCs) and by grass/small ground plants stay sharp and stair-stepped while scenery shadows soften with Soft Shadows at sun size 0.3 (screenshots, Windurst Woods 7:35-7:40).
- Finding (Verified in code): look_soft.hlsl widens a shadow by its blocker distance (half-width 0.5 x distance x 2 tan(sun size/2)); a character or blade of grass blocks from 1-3 units, so its penumbra stays under a pixel and the filter returns it as is (line 124) — physically right, but sharp; at A's 50 % render scale its edge shows the pixels. Same reason they seem not to move: a near blocker's shadow shifts little as the sun turns, a tree's 20 units off shifts a lot.
- Pending: A's test. Not done: weekday-element moon tint (needs a colour path through several renderers; next), character-shadow softness (needs A's screenshot), "in front of caster" (needs facing), landing-light who filters.

### 2026-12-09 10:40 — small softness reworked (dev/lights-4 @ 521f5b5, CI 48351055693, built 16:36 UTC)
- Live (A): Small Shadow Softness showed no visible change; A does not want lamps' character shadows changed.
- Cause (Inferred from the filter's math, look_soft.hlsl): half-width = 0.5 x distance x 2 tan(size/2) / pixel span; at A's 0.3 degrees a 16-unit floor gives under 2 pixels.
- Now: small_soft = widest edge spread in units (0-0.5; panel 100% = 0.5), floor distance = small_soft / gate.y in the helper (capped 400); applied in the sun pass only (nearest()'s `small`), lamps' shadows unchanged. A's saved value (old units) may be refused (range 0-0.5): set the slider again.
- Investigated, not built: who-filters for spell/ability lights (effects only know their action's kind; attribution by the add-on's action packets — actor and targets — plus nearest entity); personal/target/casting lights toward the camera (eye from the inverse view; offset from the feet toward the eye).

### 2026-12-08 17:30 — small shadow softness; named-light fade (dev/lights-4 @ 4374b41, CI 48185989031, built 23:22 UTC)
- small_soft (0-16 units, off): in look_sun.hlsl nearest() (ray path; not the shadow-map path), a body hit or a card (non-opaque cut-out) hit counts at least small_soft units away; passed as a negative gate.x in the sun pass (own light only); Slot.small_soft appended after body (offset 21012, size 21024), protocol version 47. Panel: Sun & Moon Shadows, under Sun & Moon Size (percent of 16 units). Also widens lamp shadows of characters (same nearest()).
- Named lights: lost entity → fades from its last place (kNamedFade 0.05/frame); add-on sends "gone <pet id>" when your pet leaves/changes (get_mob_by_target('pet') nil or hpp 0) → fades at once.
- Note: upstream released 1.0.14 since the merge; CI names the package after the latest release (XIris-1.0.14-...) though the code is 6cce682 + fork. Merge 1.0.14 next.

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
