# Build an ARM32 Mac app

Run the commands from the repository root. The example builds New Super Mario Bros. U Deluxe 1.0.2 (title ID `0100EA80032EA000`, base package `v0`, update `v131072`). For [Pikmin 3 Deluxe 1.2.0](../../games/0100F4C009322000/README.md), use title ID `0100F4C009322000`, base package `v0`, update `v327680`, and change the output filename accordingly.

## Prerequisites

- Apple silicon Mac running macOS 26.6 or later, with full Xcode and the Metal toolchain.
- Python 3.12 or later with the NXNative build dependencies, .NET 10, CMake, Git, curl, and a few GiB of free space on an APFS volume.
- The base and update NSPs and the keys from your own console. Use absolute paths outside the source checkout.
- The bundled shader tools and matching Xcode Metal compiler. Run `python3 dm/gfx/tools/tool_lock.py --check-tools` to check the active toolchain.

## Build from the GUI or terminal

Prepare the pinned dependencies once in `~/Library/Application Support/nxnative/arm32-deps`, or set `DM_ARM32_DEPS` to their directory when starting the build. In the macOS GUI, choose the NSP folder, keys, and **Mac app** as for an AArch64 game. From the terminal, use the same builder:

```sh
python3 scripts/build_ipa_from_nsp.py "/absolute/path/to/NSP folder" \
  -k "/absolute/path/to/prod.keys" --platform mac-app --package v131072
```

The builder selects the architecture from the chosen program and update. It uses the normal registered, derived, or provisional profile workflow and the same progress output consumed by the GUI. Use `--program N` to build the ARM32 program of a collection as a separate app. `--provisional --survey-only` produces a survey without compiling the game. A provisional app may need further runtime bring-up.

## Prepare pinned dependencies

Set the following paths to your local files and build directory:

```sh
export WORK="/absolute/path/to/arm32-work"
BASE="/absolute/path/to/base.nsp"
UPDATE="/absolute/path/to/update.nsp"
KEYS="/absolute/path/to/prod.keys"
DEPS="${DM_ARM32_DEPS:-$HOME/Library/Application Support/nxnative/arm32-deps}"
PIPELINE="$WORK/pipeline"
mkdir -p "$DEPS" "$WORK/tmp"

git clone https://github.com/lioncash/dynarmic.git "$DEPS/dynarmic"
git -C "$DEPS/dynarmic" switch --detach a41c380246d3d9f9874f0f792d234dc0cc17c180
git -C "$DEPS/dynarmic" submodule update --init --recursive
git clone https://github.com/fmtlib/fmt.git "$DEPS/fmt"
git -C "$DEPS/fmt" switch --detach 40626af88bd7df9a5fb80be7b25ac85b122d6c21
curl -fL https://archives.boost.io/release/1.84.0/source/boost_1_84_0.tar.bz2 \
  -o "$DEPS/boost_1_84_0.tar.bz2"
printf '%s  %s\n' cc4b893acf645c9d4b698e9a0f08ca8846aa5d6c68275c14c3e7949c24109454 \
  "$DEPS/boost_1_84_0.tar.bz2" | shasum -a 256 -c -
tar -xf "$DEPS/boost_1_84_0.tar.bz2" -C "$DEPS" boost_1_84_0/boost
```

The ARM32 scripts apply the reviewed Dynarmic changes automatically. The revisions and archive checksum are recorded in [dependencies.json](dependencies.json).

## Compile and package by hand

These commands are for working on an individual ARM32 stage outside the shared builder.

```sh
python3 scripts/build_arm32.py --base "$BASE" --update "$UPDATE" --keys "$KEYS" \
  --work-dir "$PIPELINE" --deps-dir "$DEPS"

extractor="$PIPELINE/nx_extract/nx_extract.dll"
dotnet "$extractor" "$KEYS" "$BASE" "$UPDATE" "$WORK/image" --romfs-image
dotnet "$extractor" "$KEYS" "$BASE" "$UPDATE" "$WORK/files"
```

The compiler validates the module inputs and can reuse matching translated blocks. The extractor checks the merged game data before it writes the files or image.

## Compile shaders and package

```sh
export DM_GAME=0100EA80032EA000 # Pikmin 3 Deluxe: 0100F4C009322000
export DM_GAMES_DIR="$WORK/profile" DM_GAMES_FIRST=1
profile="$DM_GAMES_DIR/$DM_GAME"
image="$WORK/image/RomFS.img"

python3 scripts/pack_arm32_app.py --compile-work "$PIPELINE" --deps-dir "$DEPS" \
  --work-dir "$WORK" --romfs "$image" --title-id "$DM_GAME" --prepare-profile

python3 dm/gfx/tools/shader_split.py "$WORK/files/RomFS" "$PIPELINE/extract/ExeFS/main" \
  "$WORK/pkg" "$profile/shader_map.tsv" "$profile/shader_facts.tsv" \
  "$profile/shader_pairs.tsv" "$profile/pso_pairs.tsv"

chain=$(python3 dm/gfx/tools/dmsh_chain.py)
WORK="$WORK/tmp" DMSH_TARGETS=mac python3 dm/gfx/tools/own_compilers.py "$WORK/pkg" "$WORK/msl"

python3 scripts/pack_arm32_app.py --compile-work "$PIPELINE" --deps-dir "$DEPS" \
  --work-dir "$WORK" --romfs "$image" --msl "$WORK/msl/b-$chain.img" \
  --title-id "$DM_GAME" --direct-memory --core-handoff semaphore \
  --core-executor --cached-cpu-maps --out "$WORK/NewSuperMarioBrosUDeluxe-1.0.2.app"
```

For an exact registered build, the packer applies its optional `arm32_env` profile row to the bundled runtime environment. Pikmin 3 Deluxe uses this to reproduce the tested 30 FPS configuration. Explicit direct-memory, core-handoff, core-executor and cached-CPU-map arguments override those corresponding defaults. Other builds retain the ordinary defaults; generated shader tables and their input stamp must match the prepared profile. The optional row accepts only the checked runtime switches recognized by the packer.

Open the resulting app on your Mac. The app includes the NXNative settings launcher. Saves and logs remain keyed by the title ID. After an upstream merge, regenerate the shader libraries for the new chain and repeat the app validation.

The app records and reuses prewarm keys locally in `pso_user.tsv`. By default, it also sends eligible pipeline keys to the nxnative-arm32 contribution inbox. Players can turn off **Contribute prewarm lists automatically** in the launcher. To package an app with another inbox, pass its Apps Script deployment URL to `scripts/pack_arm32_app.py` with `--prewarm-upload-url`. Pass `--prewarm-upload-url ''` to package an app with uploads disabled. Local prewarming works independently.

**Update prewarm list** fetches the game's `pso_manifest.tsv.gz` from this repository. To contribute a list, use the [prewarm seed importer](../../../docs/development.md#prewarm-lists) with your build's shader map, then submit the resulting manifest in a pull request.

## Runtime tests

Use matching `nx_arm32_compile` and `nx_arm32_cli` binaries in `NX_ARM32_COMPILER` and `NX_ARM32_RUNTIME`. For the host-callback tests, build [the fixture host](../tests/fixtures/Arm32HostCallbacks.cpp) with C++20, `-I dm/third_party/vulkan-headers/include`, and the ARM32 runtime, Dynarmic, mcl, and fmt, and set `NX_ARM32_CALLBACK_HOST` to that executable.

```sh
python3 -m unittest discover -s dm/tools/tests -p 'test_arm32*.py' -v
python3 -m unittest discover -s dm/tools/tests -p 'test_nsp_mac_app.py' -v
```

Some tests are skipped when external fixture binaries are unavailable. Use an isolated save when comparing a new app with an earlier build.

### Optional ARM32 object-registry lock

`DM_ARM32_OBJECT_MUTEX=1` selects the recursive Apple unfair-lock implementation for the native-object registry. It preserves the existing lock scopes, native object type/lifetime checks and nested adapter acquisitions. The default remains the standard recursive mutex. Compare frame pacing on the target game before enabling it in a packaged build; the authored object-mutex stress test covers recursion, exclusivity, independent locks and host-thread turnover.
