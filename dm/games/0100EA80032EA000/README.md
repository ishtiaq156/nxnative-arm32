# New Super Mario Bros. U Deluxe (`0100EA80032EA000`)

Switch update 1.0.2 (`v131072`) uses Nintendo SDK 4.4 and NVN. The [profile](game.tsv) registers the build IDs of `main` and `sdk` for the Mac ARM32 host.

## Profile

- The profile records the memory layout used for the Mac playtest. The NPDM declares zero bytes of system resource.
- The game uses its native 60 FPS target.
- The ARM32 packer selects this profile when the display version and the full set of module build IDs match. The build generates shader tables from the local game files.

## Running on the Mac

Follow the [ARM32 build guide](../../tools/arm32/README.md) with the base NSP and 1.0.2 update. Open the packaged app and select Play in the launcher.

## Mac verification

Gameplay passed on the signed 1.0.2 Mac app based on NXNative `39f77b69`, using shader chain `de489f269296`. A separate startup check rendered the title screen and produced non-silent audio blocks. Two shader keys were missing during startup (`d79a1aad09d1bfb9` and `494d94d8f9efbd70`).

Local co-op, LAN play, and other game versions still need verification.
