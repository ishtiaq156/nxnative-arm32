# Pikmin 3 Deluxe (`0100F4C009322000`)

Switch update 1.2.0 (`v327680`) uses Nintendo SDK 8.2.0, AArch32 game code and NVN. The [profile](game.tsv) registers the exact build IDs of main, sdk and subsdk0 for the Mac ARM32 host. The game targets its native 30 FPS; no frame-rate patch is required.

## Profile and building

Follow the [ARM32 build guide](../../tools/arm32/README.md) with the base NSP and 1.2.0 update, using title ID `0100F4C009322000`. Generate the shader tables and matching shader library from your own game files. The packer uses the registered profile only when the display version and every module build ID match. The `arm32_env` row specifies the tested runtime settings for that build, including bounded inline recording, grouped streamed submissions, wall-only submit timing, callback-free command-buffer lifecycle and the recursive object registry lock. Full NVN barriers are retained. No guest-code state-setter prototype is included.

## Mac verification

Apple silicon Mac mini, M6, macOS 27.0.1; runtime commit `e0c6bbb2`, shader chain `f0265348d7e3`. The user verified the final signed app after the title-screen improvements. Opening gameplay, in-game menus and cinematic video reached 30 FPS; cinematic audio was corrected by the HE-AAC/ESDS decoder fix. A title-only benchmark of the final packaged executable measured 33.052 ms median frame time (30.25 FPS), 36.12 ms p95, with no reported runtime errors. Tropical Forest Mission mode was also smoke-tested in solo play during bring-up. These are tested scenes, not a guarantee of locked 30 FPS throughout the game.

## Open

Local co-op, other versions, iOS, LAN play and full-game completion have not been validated. Generated shader tables and game data are not part of the repository.
