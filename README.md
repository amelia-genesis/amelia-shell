# Amelia Shell

Standalone desktop shell & Wayland compositor for **common Linux distributions outside ChromiumOS** (Debian Testing initially), carved directly out of **ChromiumOS Ash + Exo (`160.0.8177.0`)** without the Chromium browser (`chrome/`), `content/`, `third_party/blink/renderer/`, or `pdfium/`.

## Architecture & Scope

- **Included**: `ash/` (including the standalone `//ash/amelia_shell:amelia_shell` entry binary and `//ash/amelia_store:amelia_store_ui`), `chromeos/ash/`, `components/exo/` (+ Wayland server), `ui/{aura,compositor,views,ozone,display,events,gl}`, `skia/`, `cc/`, `gpu/`, `net/`, `media/`, `base/`, `mojo/`, `services/`, `third_party/sommelier`, `third_party/xdg-desktop-portal-ash`, and required `third_party/` dependencies.
- **Root GN Target**: `//:default` -> `//ash:ash`, `//ash/amelia_shell:amelia_shell`, `//ash/amelia_shell:amelia_shell_100_percent`, `//components/exo/wayland:wayland` (plus helper binaries `sommelier` and `xdg-desktop-portal-ash` built via `scripts/ci-common.sh build-helpers`).
- **Session Launcher**: `amelia-session` (`debian/bin/amelia-session`) starts `dbus-run-session` if needed, launches `amelia-shell` with the Exo Wayland server, bridges client apps through `sommelier` + `Xwayland`, updates D-Bus/systemd activation environments, and starts `xdg-desktop-portal-ash`.
- **Excluded binary toolchains** (fetched via `scripts/fetch-toolchains.sh`): Clang/LLD 24, Rust/Crubit, `llvm-libclang`, `node`, `jdk`, `cpython3`, `esbuild`, `tsc`, `closure_compiler`, and Dawn Go.
- **Lean standalone build graph**: `args.gn.amelia` sets `amelia_standalone = true`, `is_p2p_enabled = false`, and `enable_on_device_translation = false`. This removes `v8`/`gin` and the heavy `components/live_caption` UI from `//:default`; the Exo `text-input-v3`/`input-method-v2` protocol wiring (`0002`) and `libseat` DRM/evdev event loop (`0003`) are active in-tree.
- **Remaining WebRTC edge**: `//third_party/webrtc_overrides:webrtc_component` is still reachable through `//third_party/blink/public:blink_headers`, `//media/capture`, and `chromeos/ash/components/boca`; disabling P2P removes the `services/network` WebRTC sockets but cannot remove those UI-facing dependencies.

## Installing & Adding to the Debian Login Screen

The recommended way to run Amelia Shell on Debian Testing (`amd64`) is via the `.deb` package (either downloaded from the [Nightly GitHub Release](https://github.com/amelia-genesis/amelia-shell/releases/tag/nightly) or built locally below). The nightly release contains automated CI build artifacts, not certified reference-machine daily-use builds:

```bash
sudo apt install ./amelia-shell_*_amd64.deb
```

Installing the `.deb` automatically installs:

- `/usr/share/wayland-sessions/amelia-shell.desktop` — registers **Amelia Shell** as a desktop session on your display manager (**GDM3**, **SDDM**, **LightDM**, etc.) right alongside GNOME/KDE.
- `/usr/bin/amelia-session` — session wrapper executed by the display manager.
- `/usr/bin/amelia-shell`, `/usr/bin/sommelier`, `/usr/libexec/xdg-desktop-portal-ash`, and desktop portal / icon / wallpaper assets.

Log out of your current desktop, select **Amelia Shell** from the login screen's session menu, and sign in.

## Running Amelia Shell

Always prefer launching through **`amelia-session`** rather than calling `./amelia-shell` directly. `amelia-shell` already runs in-process GPU single-process mode and auto-selects Ozone (`drm` on a bare VT/DM, `x11` when `DISPLAY` is set), so manual Chromium flags like `--in-process-gpu`, `--use-gl=angle`, `--use-angle=gles-egl`, or `--ash-host-window-bounds` on DRM are **not** required.

### 1. From a Display Manager (GDM3 / SDDM / LightDM)

Install the `.deb` package (see above) and select **Amelia Shell** on the Debian login screen.

### 2. From a Bare-Metal TTY (No Display Manager)

Switch to an unused virtual terminal (e.g. `Ctrl+Alt+F3`), log in, and run:

```bash
# If installed via .deb:
amelia-session

# Or directly from a local build tree (auto-detects out/Amelia or out/Default):
./debian/bin/amelia-session
```

`amelia-session` automatically wraps itself in `dbus-run-session`, selects `--ozone-platform=drm` (using `libseat` via `systemd-logind` or `seatd`), and brings up Exo + `sommelier` + `Xwayland`.

### 3. Nested Window Inside an Existing Desktop (Testing)

From an existing X11 or Wayland desktop session:

```bash
# If installed via .deb:
amelia-session --ozone-platform=x11 --ash-host-window-bounds=1280x720

# Or directly from a local build tree:
./debian/bin/amelia-session --ozone-platform=x11 --ash-host-window-bounds=1280x720
```

*(Note: `--ash-host-window-bounds` is intended for nested/windowed sessions; on bare-metal DRM, display modes are probed directly from KMS.)*

### Logs, Overrides & Troubleshooting

- **Session log**: `~/.local/state/amelia-shell/amelia-shell.log` (previous run saved to `amelia-shell.log.old`).
- **Custom binary paths** (when running from a custom `out/` directory):
  ```bash
  AMELIA_SHELL_BIN=./out/Default/amelia-shell \
  AMELIA_SOMMELIER_BIN=./out/Default/helpers/sommelier \
  ./debian/bin/amelia-session
  ```
- **Useful environment flags**:
  - `AMELIA_ENABLE_XWAYLAND=0` — disable Xwayland bridge.
  - `AMELIA_XWAYLAND_GLAMOR=0` — disable Glamor GPU acceleration in Xwayland (useful if X11 apps render blank on older/virtual GPUs).
  - `--amelia-fake-dbus` — pass to `amelia-session` to bypass PulseAudio/UPower D-Bus clients during headless/container testing.
- **DRM / seat permissions on a bare TTY**: ensure either `systemd-logind` (default on Debian) or `seatd` is running (`sudo systemctl status seatd`), and if not using a DM, verify your user can access the active seat (`loginctl` / `video`, `render`, `input` groups).

## Building from Source & Packaging `.deb` (Debian Testing)

```bash
# 1. Install Debian Testing build dependencies
bash scripts/ci-common.sh install-deps

# 2. Populate binary toolchains (or link a local Chromium checkout)
./scripts/fetch-toolchains.sh
# or: ./scripts/fetch-toolchains.sh --link-local ~/chromium-ash-build/src

# 3. Generate Ninja build graph (defaults to OUT_DIR=out/Amelia)
bash scripts/ci-common.sh configure-gn
# or manually: ./buildtools/linux64/gn gen out/Default --args="$(tr -d '\r' < args.gn.amelia)"

# 4. Build Amelia Shell + helpers (sommelier, xdg-desktop-portal-ash)
ninja -j"$(nproc)" -C out/Amelia default
OUT_DIR=out/Amelia bash scripts/ci-common.sh build-helpers

# 5. (Optional) Package as a Debian .deb and install for the login screen
OUT_DIR=out/Amelia bash scripts/ci-common.sh package-deb
sudo apt install ./dist/amelia-shell_*.deb
```

### Non-Debian Distributions (Arch, Fedora, Generic Linux)

`scripts/install-prefix.sh` stages the same layout on any distribution and honors `DESTDIR`, `PREFIX`, `LIBDIR`, `LIBEXECDIR`, and `OUT_DIR`:

```bash
sudo DESTDIR= PREFIX=/usr LIBDIR=/usr/lib LIBEXECDIR=/usr/lib \
  OUT_DIR=out/Amelia bash scripts/install-prefix.sh
```

Use `LIBDIR=/usr/lib64` on Fedora and `LIBEXECDIR=/usr/libexec` where the distribution reserves `libexec`. `scripts/ci-common.sh build-helpers` detects the Xwayland DRI directory through `pkg-config --variable=dridriverdir dri`; override it with `AMELIA_DRI_DIR=/usr/lib64/dri` or `AMELIA_DRI_DIR=/usr/lib/dri` when pkg-config is unavailable.

## Upstream Adaptation Status

Amelia Shell inherits the `neo-lacros/aur-chromium-ash-de` Linux adaptation patches (`0001`–`0012`, dropping `0007`/`0008` browser-only bits). `0002` (Exo `text-input-v3` / `input-method-v2` with `wayland-scanner` protocol wiring) and `0003` (`libseat` DRM/evdev event loop) are active in-tree. The remaining heavy dependency edge is WebRTC through `blink_headers`, `media/capture`, and `boca`; `services/network` P2P sockets are disabled in the standalone build.

## Licensing

- Amelia Shell original additions/packaging: **BSD 3-Clause** ([LICENSE](LICENSE)).
- Upstream Chromium / ChromiumOS code & `neo-lacros` Linux patches: **BSD 3-Clause** ([LICENSE.chromium](LICENSE.chromium), [NOTICE](NOTICE)).
- Individual libraries under `third_party/` keep their respective upstream licenses and `README.chromium` files.

## Desktop capability status

The desktop overhaul is under validation. The Ash portal advertises `ScreenCast`
(whole-monitor PipeWire sharing), `Settings` (chained as `ash;gtk` with live
`org.freedesktop.appearance` bridge updates), `Screenshot` (including
`PickColor`), `Wallpaper` (`SetWallpaperURI`), and `Inhibit` (refcounted
`systemd-logind` locks). `GlobalShortcuts`, per-window sharing, and Ash
`AppChooser` remain unadvertised and unavailable. Hardware daily-use and
browser screen-sharing acceptance remain to be run before promoting Wave 1
portals from `unverified` to `supported`.
GTK FileChooser routing is retained and exercised by private-bus routing tests;
AppChooser routing is retained and static-checked only, and neither has been
verified in the real desktop runtime here.

[Capability records](docs/amelia/capabilities.json) distinguish unavailable and
unverified features. Native Wayland and Xwayland applications, Vietnamese input,
clipboard transfer, application launch and D-Bus activation, notifications,
audio, Wi-Fi, screenshot, screen lock, suspend/resume, and logout still require
acceptance evidence before a usable-desktop claim. This change establishes the
capability contract, not that acceptance run.

Automated CI builds are development artifacts, not certified reference-machine
builds. The nightly release and uploaded package are labeled as build artifacts;
a certified build requires an exact-commit daily-use acceptance report validated
by `scripts/validate-hardware-report.py --kind daily-use`, binding the commit,
package SHA256, environment snapshot, 10 session starts/exits, an uninterrupted
two-hour work session, and per-scenario logs for every R5 workflow plus screen
capture and rendering. No such acceptance report has been recorded; all desktop
runtime capabilities remain unverified. Absent Vietnamese input, suspend/resume,
or working screen-capture evidence prevents the corresponding support claim.
See [daily-use acceptance](docs/amelia/daily-use-acceptance.md).

[Upstream baseline](docs/amelia/upstream-baseline.json) records Chromium
160.0.8177.0 and the extraction commit. The original upstream revision is
unresolved; a matching version tag alone does not establish extraction provenance.
Imports are blocked until provenance is resolved; local checks remain available.
The maintenance checklist for immutable upstream comparison, vulnerability
intake, dependency/license review, minimal imports, and omitted-dependency
rationale is in [upstream maintenance](docs/amelia/upstream-maintenance.md).
Run `python3 scripts/verify-desktop-contract.py` and
`python3 -m unittest discover -s tests/desktop -p test_contract.py -v` to check the
contract. The integration test requires g++, pkg-config, libdbus development
files, dbus-run-session, and gdbus. Non-system development prefixes can be supplied
through PKG_CONFIG_PATH.
