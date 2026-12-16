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

install_helper_deps() {
  sudo apt-get update
  sudo DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
    build-essential meson ninja-build pkgconf python3 python3-jinja2 \
    libdbus-1-dev libdrm-dev libgbm-dev libpixman-1-dev \
    libwayland-bin libwayland-dev wayland-protocols \
    libxcb1-dev libxcb-composite0-dev libxcb-shape0-dev libxcb-xfixes0-dev \
    libxkbcommon-dev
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
chunk = objs[idx::total]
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
    ccache -sv || ccache -s || true
  fi
}

build_helpers() {
  local helpers_out="$OUT_DIR/helpers"
  mkdir -p "$helpers_out"

  local sommelier_build="$OUT_DIR/sommelier-build"
  local dri_dir="${AMELIA_DRI_DIR:-}"
  if [[ -z "$dri_dir" ]] && command -v pkg-config >/dev/null 2>&1; then
    dri_dir="$(pkg-config --variable=dridriverdir dri 2>/dev/null || true)"
  fi
  dri_dir="${dri_dir:-/usr/lib/x86_64-linux-gnu/dri}"
  if [[ ! -f "$sommelier_build/build.ninja" ]]; then
    meson setup "$sommelier_build" third_party/sommelier \
      --prefix=/usr \
      -Dxwayland_path=/usr/bin/Xwayland \
      -Dxwayland_gl_driver_path="$dri_dir" \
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
  if [[ "${SKIP_HELPERS:-0}" != "1" ]]; then
    build_helpers
  fi
  ccache -sv || ccache -s || true
}

prune_caches() {
  local keep_key="${1:-}"
  if ! command -v gh >/dev/null 2>&1; then
    return 0
  fi
  KEEP_KEY="$keep_key" python3 - <<'PY' || true
import json, os, subprocess

keep_key = os.environ.get("KEEP_KEY", "")
res = subprocess.run(
    ["gh", "cache", "list", "--limit", "100", "--json", "id,key"],
    capture_output=True, text=True,
)
if res.returncode != 0 or not res.stdout.strip():
    raise SystemExit(0)

caches = json.loads(res.stdout)
for entry in caches:
    key = entry.get("key", "")
    cid = str(entry.get("id", ""))
    if not cid or key == keep_key:
        continue
    is_legacy = key.startswith("amelia-ccache-main-") or key.startswith("amelia-ccache-s")
    is_old_v2 = key.startswith("amelia-ccache-v2-main-") or key.startswith("amelia-ccache-v2-s")
    if is_legacy or is_old_v2:
        subprocess.run(["gh", "cache", "delete", cid], check=False)
PY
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
  install-helper-deps) install_helper_deps ;;
  install-deps) install_deps ;;
  configure-gn) configure_gn ;;
  build-obj-shard) build_obj_shard "${2:-}" "${3:-}" "${4:-}" ;;
  build-helpers) build_helpers ;;
  build-final) build_final ;;
  prune-caches) prune_caches "${2:-}" ;;
  package-deb) package_deb ;;
  *)
    echo "Usage: $0 {free-disk|install-helper-deps|install-deps|configure-gn|build-obj-shard|build-helpers|build-final|prune-caches|package-deb}" >&2
    exit 1
    ;;
esac
