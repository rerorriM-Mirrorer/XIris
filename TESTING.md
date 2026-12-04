# TESTING.md

## Current Development Status — 2026-12-04 (America/Chicago)

- Repo/branch: rerorriM-Mirrorer/XIris, `dev/personal-light`. STACK: main@0482e22 (upstream 1.0.10) → dev/ci-build@80db25c → dev/personal-light@8c1675c (feature; head = this docs commit).
- installed_base: XIris 1.0.8 official (Verified from A's xiris.log). This package replaces it with 1.0.10 + the personal light.
- Changes: Personal Light (Local Lights tab, "Your Own Light"): a ray-traced lamp over the character, handed over as a spell's light (kind 3). Commands `lamps personal on|off`, `lamps personalstrength|personalreach|personalheight|personalcolour|personalwhen <n>`.
- Tunables (defaults): personal off; personal_strength 1.0 (0-3); personal_reach 6 units (2-15); personal_height 3.15 units over the feet (0.5-4; was 2.5); personal_colour 1 Candle (0 Lantern, 2 Soft White, 3 Moonlight, 4 Crystal, 5 Rose; kPersonalColours in look_settings.hpp; was Lantern); personal_when 1 night & dark zones (0 Always, 2 night only; was Always). New defaults = A's live values (Cioara.txt, 2026-12-04); kPersonalEase 0.06 a frame; kPersonalSize 0.3 units.
- Checks: CI build of dev/ci-build passed (Verified: run 47319658939, package layout matches the official zip). CI for this branch: Pending. panel_rows.cpp syntax-checked with g++ -fsyntax-only on Linux (Verified). Offline tests (scripts/Test.ps1) not run.
- Live: A installed Test 1 (1a6420c) on 2026-12-04 and confirmed in town: the personal light works and looks right, set above the head, diffuse, Candle colour; lights nearby things "just enough" in dark areas. Exact slider values, FPS cost and the night/dark-zone modes: Pending.
- Pending: A installs the package and runs the checklist; the light needs Ray-Traced Local Lights on (and Enhanced Sun & Moon Lighting, which it needs).
- Next: tune the defaults from A's report; then spell light linger/fade.

---

## History

### 2026-12-04 — personal light, Test 1
- dev/ci-build: CI green on first run (Verified). Artifact XIris-1.0.10-dev-ci-build-80db25c holds d3d8.dll, xiris\ (helper + NVIDIA/AMD DLLs), addons\xiris, windower\xiris, licenses, README, CHANGELOG.
- dev/personal-light: personal light added (8c1675c). Uses light_centre_ (the character's position, Verified found on A's client: "our light: ... follow the character" in A's logs). Never placed on the camera: no light when the character's position is not known.
- Live 2026-12-04: A installed the package (loose 1.0.8 helper/DLLs moved into a backup; d3d8.dll beside pol.exe, xiris\ folder) and confirmed the light in town: above the head, diffuse, Candle.
- Live 2026-12-04: A's settings (Cioara): personal on, strength 1.0, reach 6, height 3.15, Candle, night & dark zones. No dark patches at the feet at that height. The light follows the targeted enemy when one is targeted (A likes it; cause Inferred: XIris's position reader may be the camera's focus point). Made A's values the defaults (personal stays off at start).
- Inferred risk: with the light low (chest height) the character's own body may shadow the ground at its feet; kind 3 keeps the wearer lit. Height 2.5 chosen for that.

### 2026-12-04 — fork set up
- A forked KraturLabs/XIris. Goal: a personal light that follows the character; later, spell lights that linger and fade, and light from avatars/spirits.
- A's setup from logs (Verified): RTX 5060, 4K TV at 60 Hz fixed refresh (120 Hz available), Windower, 3 clients, XIris 1.0.8. Main client: render scale 50 % (A likes the crunchy look), upscaling off, frame generation 2x, V-Sync on, Max FPS = display; alts: sun shadows, background FPS 15.
