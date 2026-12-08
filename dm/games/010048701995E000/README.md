# Luigi’s Mansion 2 HD (`010048701995E000`)

Switch base 1.0.0 (`v0`) uses Nintendo SDK 16.2.4, AArch32 code and NVN. The [profile](game.tsv) registers the exact build IDs for `main`, `sdk`, `subsdk0` and `subsdk1`. It preserves the ARM32 memory layout used in the Mac playtest. The NPDM declares zero bytes of system resource.

## Building on the Mac

Follow the [ARM32 build guide](../../tools/arm32/README.md) using the base NSP. Select **Mac app** in the GUI or use `--platform mac-app` in the NSP builder. The build generates shader tables and libraries from the game files. Open the packaged app and select **Play**.

## Found on this game

- [Next Level Games archives of revision 1](../../../docs/reference/shaders.md#next-level-games-archives-of-revision-1) supply 985 shaders in the base RomFS, including all 96 distinct keys seen during a headless boot.

## Mac verification

The provisional Apple silicon Mac build at `e5790b38c` reached gameplay, committed a save and exited cleanly. The game used its native 30 FPS timing. The registered build at `88c3a2df9` loaded the existing save and reached gameplay. Its log reported iCloud in sync and a clean exit with no `[RED]` lines. Other game builds and iOS remain unverified.
