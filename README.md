# nxnative-arm32

Build macOS apps from your own 32-bit ARM Nintendo Switch game dumps. This project extends [NXNative](https://github.com/seedds/nxnative) with AArch32-to-AArch64 translation and uses its Mac launcher, Horizon services, and Metal renderer.

## Game support

| Game | Version | Platform | Status |
| --- | --- | --- | --- |
| New Super Mario Bros. U Deluxe | 1.0.2 | Apple silicon Mac | Gameplay tested |

New titles need validation of their CPU code, SDK calls, graphics, audio, input, and save behavior. macOS is the supported target for ARM32. Local co-op and LAN play have yet to be validated for the listed game.

## Build an app

The [ARM32 build guide](dm/tools/arm32/README.md) covers prerequisites, game extraction, CPU translation, shader compilation, and Mac app packaging. You will need your own dump and keys. Keep game data, translated CPU blocks, shaders, keys, saves, and app bundles outside this repository.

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
