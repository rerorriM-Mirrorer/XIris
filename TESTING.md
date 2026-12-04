# TESTING.md

## Current Development Status — 2026-12-04 (America/Chicago)

- Repo/branch: rerorriM-Mirrorer/XIris, `dev/ci-build`, branched from `main` = upstream XIris 1.0.10 (0482e22). Verified.
- installed_base: XIris 1.0.8 official release (built Dec 2 2026), in `D:\FFXI Setup\FFXI\SquareEnix\PlayOnlineViewer`. Verified from A's xiris.log. A to update to 1.0.10 (official or this fork's unchanged CI build).
- Changes: fork bootstrap only. AGENTS.md/WORKFLOW.md/TESTING.md added (docs), GitHub Actions Windows build that produces an install package like the official release zip.
- Checks: CI build result per push (Actions tab). No local Windows build in Claude sessions.
- Live: none yet.
- Pending: (1) CI build green; (2) A confirms the unchanged fork build runs like official 1.0.10; (3) personal light feature on its own branch.
- Next: personal light (a light following the player character), then spell light linger/fade, then light from avatars and glowing bodies.

---

## History

### 2026-12-04 — fork set up
- A forked KraturLabs/XIris. Goal: a personal light that follows the character; later, spell lights that linger and fade, and light from avatars/spirits.
- A's setup from logs (Verified): RTX 5060, 4K TV at 60 Hz fixed refresh (120 Hz available), Windower, 3 clients, XIris 1.0.8. Main client: render scale 50 % (A likes the crunchy look), upscaling off, frame generation 2x, V-Sync on, Max FPS = display; alts: sun shadows, background FPS 15.
