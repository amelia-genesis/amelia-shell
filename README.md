# Amelia Shell

Standalone desktop shell & Wayland compositor for **Amelia Linux** (Debian Testing), carved directly out of **ChromiumOS Ash + Exo (`160.0.8177.0`)** without the Chromium browser (`chrome/`), `content/`, `third_party/blink/renderer/`, or `pdfium/`.

## Architecture & Scope

- **Included**: `ash/`, `chromeos/ash/`, `components/exo/` (+ Wayland server), `ui/{aura,compositor,views,ozone,display,events,gl}`, `skia/`, `cc/`, `gpu/`, `net/`, `media/`, `base/`, `mojo/`, `services/`, and required `third_party/` dependencies (~36.9k source files, ~561 MB uncompressed).
- **Root GN Target**: `//:default` -> `//ash:ash` + `//components/exo/wayland:wayland`.
- **Excluded binary toolchains** (fetched via `scripts/fetch-toolchains.sh`): Clang/LLD 24, Rust/Crubit, `llvm-libclang`, `node`, `jdk`, `cpython3`, `esbuild`, `tsc`, `closure_compiler`.

## Quick Start (Debian Testing / WSL2)

```bash
# 1. Populate toolchains (either download via upstream scripts or link local Chromium checkout)
./scripts/fetch-toolchains.sh
# or: ./scripts/fetch-toolchains.sh --link-local ~/chromium-ash-build/src

# 2. Generate Ninja build graph
gn gen out/Default --args="$(cat args.gn.amelia)"

# 3. Build standalone Ash + Exo libraries
ninja -j2 -C out/Default //:default
```

## Known Upstream Patch Roadmap

Amelia Shell inherits the `neo-lacros/aur-chromium-ash-de` Linux adaptation patches (`0001`–`0012`, dropping `0007`/`0008` browser-only bits):

1. **Fix `0002` (Exo `text-input-v3` / `input-method-v2`)**: replace the 0-request stub interface definitions with real `wayland-scanner` generated protocol wiring so `cros-imed` / `fcitx5` and text input work reliably.
2. **Fix `0003` (`libseat` DRM/evdev)**: hook `libseat_get_fd()` + `libseat_dispatch()` into the Ozone event loop and pass the `libseat_open_device` fd cleanly instead of discarding `raw_fd`.
3. **Create `//ash/amelia_shell:amelia_shell` entry binary**: minimal standalone executable hosting `ash::Shell` + `exo::WaylandServerController` + `.desktop` app launcher (replacing `chrome/browser` dependencies).
4. **Sever remaining non-UI heavy subtrees**: decouple transitive deps pulling `v8` (`ui/accessibility/platform -> gin`), `webrtc` (`services/network:cpp_p2p`), and `xnnpack`/`tflite` (`components/live_caption`).

## Licensing

- Amelia Shell original additions/packaging: **BSD 3-Clause** ([LICENSE](LICENSE)).
- Upstream Chromium / ChromiumOS code & `neo-lacros` Linux patches: **BSD 3-Clause** ([LICENSE.chromium](LICENSE.chromium), [NOTICE](NOTICE)).
- Individual libraries under `third_party/` keep their respective upstream licenses and `README.chromium` files.
