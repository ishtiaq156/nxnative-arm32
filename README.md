# nxnative-arm32

Build macOS apps from your own 32-bit ARM Nintendo Switch game dumps. This project extends [NXNative](https://github.com/seedds/nxnative) with AArch32-to-AArch64 translation and uses its Mac launcher, Horizon services, and Metal renderer.

## Game support

| Game | Version | Platform | Status |
| --- | --- | --- | --- |
| [Luigi’s Mansion 2 HD](dm/games/010048701995E000/README.md) | 1.0.0 | Apple silicon Mac | Gameplay tested |
| [New Super Mario Bros. U Deluxe](dm/games/0100EA80032EA000/README.md) | 1.0.2 | Apple silicon Mac | Gameplay tested |
| [Pikmin 3 Deluxe](dm/games/0100F4C009322000/README.md) | 1.2.0 | Apple silicon Mac | Gameplay tested (30 FPS target) |
| [Super Mario 3D All-Stars](dm/games/010049900F546000/README.md) | 1.1.4 | Apple silicon Mac | Gameplay tested with ARM32 Galaxy in the collection |

New titles need validation of their CPU code, SDK calls, graphics, audio, input, and save behavior. macOS is the supported target for ARM32. Local co-op and LAN play have yet to be validated for the listed games.

## How to play

Choose **Mac app** in the NXNative GUI, or run `scripts/build_ipa_from_nsp.py` on your NSP folder with `--platform mac-app`. The builder detects the selected game's architecture. The [ARM32 build guide](dm/tools/arm32/README.md) covers one-time dependency setup. You will need your own dump and keys, and [Xcode](https://developer.apple.com/download/all/?q=Xcode%2027.2) 27.2 with the Metal toolchain. Keep game data, translated CPU blocks, shaders, keys, saves, and app bundles outside this repository.

If you have multiple Xcode installations, select Xcode 27.2 for the build.

Open the resulting Mac app and select Play in the settings launcher.

## Community front ends

NXNative lists [community front ends](https://github.com/seedds/nxnative#community-front-ends) for its standard build workflow. ARM32 Mac builds use the same command and JSON progress events.

## Sync with NXNative

The downstream `main` branch shares Git history with NXNative. Keep `origin` pointed at this repository and add the original project as `upstream`:

```sh
git remote add upstream https://github.com/seedds/nxnative.git
git fetch upstream
git switch -c sync/nxnative-main main
git merge upstream/main
```

Review host, shader, and packaging changes on the sync branch. Rebuild the app against the resulting shader chain. Validate the launcher, title screen, gameplay and saves before merging the branch into downstream `main`. Keep the previous playable build available during validation.

The standard [NXNative build and development documentation](docs/development.md) covers the shared engine and its 64-bit game workflow.

The ARM32 bridge builds on the [original ARM32 work shared by zatteogit](https://github.com/seedds/nxnative/issues/583), with CPU translation through [Dynarmic](https://github.com/lioncash/dynarmic).
