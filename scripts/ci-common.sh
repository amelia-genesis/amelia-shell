#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT_DIR"

OUT_DIR="${OUT_DIR:-out/Amelia}"
CMD="${1:-}"

free_disk() {
  echo "Disk before cleanup:"
  df -h /
  sudo rm -rf \
    /usr/share/dotnet \
    /usr/local/lib/android \
    /opt/ghc \
    /opt/hostedtoolcache \
    /usr/local/share/boost \
    /usr/local/share/powershell || true
  docker system prune -af --volumes >/dev/null 2>&1 || true
  echo "Disk after cleanup:"
  df -h /
}

install_deps() {
  sudo apt-get update
  sudo DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
    ca-certificates curl xz-utils unzip rsync \
    ccache meson ninja-build debhelper dpkg-dev fakeroot pkgconf \
    python3 python3-jinja2 default-jre-headless \
    libasound2-dev libatk-bridge2.0-dev libatk1.0-dev libatspi2.0-dev \
    libcairo2-dev libcap-dev libcups2-dev libcurl4-openssl-dev libdbus-1-dev \
    libdrm-dev libevdev-dev libexpat1-dev libffi-dev libfontconfig1-dev \
    libfreetype-dev libgbm-dev libgl-dev libglib2.0-dev libgtk-3-dev \
    libharfbuzz-dev libinput-dev libkrb5-dev libnspr4-dev libnss3-dev \
    libpam0g-dev libpango1.0-dev libpci-dev libpipewire-0.3-dev libpixman-1-dev libpulse-dev \
    libseat-dev libsecret-1-dev libspeechd-dev libsystemd-dev libudev-dev \
    libusb-1.0-0-dev libva-dev libvulkan-dev libwayland-bin libwayland-dev wayland-protocols \
    libx11-dev libx11-xcb-dev libxcb-composite0-dev libxcb-dri3-dev libxcb-shape0-dev \
    libxcb-xfixes0-dev libxcb1-dev libxcomposite-dev \
    libxcursor-dev libxdamage-dev libxext-dev libxfixes-dev libxi-dev \
    libxkbcommon-dev libxrandr-dev libxrender-dev libxshmfence-dev libxss-dev \
    libxtst-dev zlib1g-dev
}

configure_gn() {
  local args
  args="$(tr -d '\r' < args.gn.amelia)"
  if command -v ccache >/dev/null 2>&1; then
    args="${args}"$'\n''cc_wrapper = "ccache"'
    ccache -z || true
  fi
  ./buildtools/linux64/gn gen "$OUT_DIR" --args="$args"
}

build_obj_shard() {
  local idx="${1:?Usage: $0 build-obj-shard <idx> <total> [--dry-run]}"
  local total="${2:?Usage: $0 build-obj-shard <idx> <total> [--dry-run]}"
  local dry_run="${3:-}"
  OUT_DIR="$OUT_DIR" SHARD_IDX="$idx" SHARD_TOTAL="$total" DRY_RUN="$dry_run" python3 - <<'PY'
import os, subprocess, sys

out_dir = os.environ["OUT_DIR"]
idx = int(os.environ["SHARD_IDX"])
total = int(os.environ["SHARD_TOTAL"])
dry_run = os.environ.get("DRY_RUN", "") == "--dry-run"
if not (0 <= idx < total):
    sys.exit(f"Invalid shard {idx}/{total}")

inp = subprocess.run(
    ["ninja", "-C", out_dir, "-t", "inputs", "default"],
    capture_output=True, text=True, check=True,
)
objs = sorted({
    line.strip().strip("'")
    for line in inp.stdout.splitlines()
    if line.strip().strip("'").endswith(".o")
})
start = idx * len(objs) // total
end = (idx + 1) * len(objs) // total
chunk = objs[start:end]
print(f"Object shard {idx}/{total}: {len(chunk)} targets of {len(objs)} total .o", flush=True)
if not chunk:
    sys.exit(0)

cmd = ["ninja", "-C", out_dir]
if dry_run:
    cmd.append("-n")
else:
    cmd.append(f"-j{os.cpu_count() or 4}")
cmd.extend(chunk)
subprocess.run(cmd, check=True)
PY
  if [[ "$dry_run" != "--dry-run" ]]; then
    ccache -s || true
  fi
}

build_helpers() {
  local helpers_out="$OUT_DIR/helpers"
  mkdir -p "$helpers_out"

  local sommelier_build="$OUT_DIR/sommelier-build"
  if [[ ! -f "$sommelier_build/build.ninja" ]]; then
    meson setup "$sommelier_build" third_party/sommelier \
      --prefix=/usr \
      -Dxwayland_path=/usr/bin/Xwayland \
      -Dxwayland_gl_driver_path=/usr/lib/x86_64-linux-gnu/dri \
      -Dwith_tests=false
  fi
  ninja -C "$sommelier_build" -j"$(nproc)" sommelier
  install -m 0755 "$sommelier_build/sommelier" "$helpers_out/sommelier"

  local portal_build="$OUT_DIR/portal-build"
  rm -rf "$portal_build"
  cp -a third_party/xdg-desktop-portal-ash "$portal_build"
  make -j"$(nproc)" -C "$portal_build"
  install -m 0755 "$portal_build/xdg-desktop-portal-ash" "$helpers_out/xdg-desktop-portal-ash"
}

build_final() {
  ninja -C "$OUT_DIR" -j"$(nproc)" default
  build_helpers
  ccache -s || true
}

package_deb() {
  mkdir -p dist
  SKIP_BUILD=1 OUT_DIR="$OUT_DIR" dpkg-buildpackage -b -uc -us -d
  mv -f ../amelia-shell_*.deb dist/
  ls -lh dist/*.deb
  dpkg-deb -I dist/*.deb
}

case "$CMD" in
  free-disk) free_disk ;;
  install-deps) install_deps ;;
  configure-gn) configure_gn ;;
  build-obj-shard) build_obj_shard "${2:-}" "${3:-}" "${4:-}" ;;
  build-helpers) build_helpers ;;
  build-final) build_final ;;
  package-deb) package_deb ;;
  *)
    echo "Usage: $0 {free-disk|install-deps|configure-gn|build-obj-shard|build-helpers|build-final|package-deb}" >&2
    exit 1
    ;;
esac
