#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT_DIR"

GN_VERSION="git_revision:f126a26ef94d5c4620d0e7d06e2390bc621d846a"
LIBCLANG_URL="https://commondatastorage.googleapis.com/chromium-browser-clang/Linux_x64/rust-libclang-96a18bf5ffa2b24f9cf3d1c731a9eb121c1acad9-5-llvmorg-24-init-17044-gc3223914.tar.xz"
NODE_LINUX_URL="https://commondatastorage.googleapis.com/chromium-nodejs/4ed1feeeaab164c5be794cc58f6ba87a50e8718a"
NODE_MODULES_URL="https://commondatastorage.googleapis.com/chromium-nodejs/8b170cc9b6a9725b4082b7b2255ca797bc80ea5f"
TS_VERSION="version:2@7.0.2"
ESBUILD_VERSION="version:3@0.28.2.chromium.2"
DAWN_GO_VERSION="version:3@1.26.6"

TOOLCHAIN_LINKS=(
  buildtools/linux64/gn
  third_party/llvm-build
  third_party/rust-toolchain
  third_party/llvm-libclang
  third_party/node/linux
  third_party/node/node_modules
  third_party/jdk
  third_party/cpython3
  third_party/typescript/linux-amd64
  third_party/devtools-frontend/src/third_party/esbuild
  third_party/dawn/tools/golang
)

if [[ "${1:-}" == "--link-local" ]]; then
  SRC_BASE="${2:?Usage: $0 --link-local /path/to/chromium/src}"
  for rel in "${TOOLCHAIN_LINKS[@]}"; do
    src="$SRC_BASE/$rel"
    dst="$ROOT_DIR/$rel"
    if [[ -e "$src" ]]; then
      mkdir -p "$(dirname "$dst")"
      if [[ -L "$dst" ]]; then
        rm -f "$dst"
      elif [[ -e "$dst" ]]; then
        echo "Skip existing non-symlink: $dst"
        continue
      fi
      ln -s "$src" "$dst"
      echo "Linked $rel -> $src"
    fi
  done
  exit 0
fi

fetch_cipd_zip() {
  local pkg="$1"
  local ver="$2"
  local dest="$3"
  local tmp_zip
  tmp_zip="$(mktemp)"
  mkdir -p "$dest"
  curl -fsSL "https://chrome-infra-packages.appspot.com/dl/${pkg}/+/${ver}" -o "$tmp_zip"
  unzip -qo "$tmp_zip" -d "$dest"
  rm -f "$tmp_zip"
}

if [[ ! -x buildtools/linux64/gn ]]; then
  echo "[1/8] Fetching gn (${GN_VERSION})..."
  fetch_cipd_zip "gn/gn/linux-amd64" "$GN_VERSION" "buildtools/linux64"
  chmod +x buildtools/linux64/gn
fi

if [[ ! -x third_party/llvm-build/Release+Asserts/bin/clang++ ]]; then
  echo "[2/8] Fetching Chromium Clang/LLD 24 toolchain..."
  python3 tools/clang/scripts/update.py
fi
if [[ -f third_party/llvm-build/Release+Asserts/llvmobjdump_build_revision ]] && \
   [[ ! -s third_party/llvm-build/Release+Asserts/cr_build_revision ]]; then
  cp third_party/llvm-build/Release+Asserts/llvmobjdump_build_revision \
     third_party/llvm-build/Release+Asserts/cr_build_revision
fi

if [[ ! -x third_party/rust-toolchain/bin/rustc ]]; then
  echo "[3/8] Fetching Chromium Rust / Crubit / Bindgen toolchain..."
  python3 tools/rust/update_rust.py
fi

if [[ ! -f third_party/llvm-libclang/lib/libclang.so ]]; then
  echo "[4/8] Fetching llvm-libclang..."
  mkdir -p third_party/llvm-libclang
  curl -fsSL "$LIBCLANG_URL" | tar -xJ -C third_party/llvm-libclang
fi

if [[ ! -x third_party/node/linux/node-linux-x64/bin/node ]]; then
  echo "[5/8] Fetching Chromium Node.js binary..."
  mkdir -p third_party/node/linux
  curl -fsSL "$NODE_LINUX_URL" | tar -xz -C third_party/node/linux
fi

if [[ ! -d third_party/node/node_modules/@bufbuild/protobuf ]]; then
  echo "[6/8] Fetching Chromium node_modules bundle..."
  # The bundle has no top-level node_modules/ dir; extract straight into it.
  mkdir -p third_party/node/node_modules
  curl -fsSL "$NODE_MODULES_URL" | tar -xz -C third_party/node/node_modules
fi

if [[ ! -f third_party/typescript/linux-amd64/src/lib/lib.d.ts ]]; then
  echo "[7/8] Fetching TypeScript (${TS_VERSION})..."
  fetch_cipd_zip "chromium/third_party/typescript/linux-amd64" "$TS_VERSION" "third_party/typescript/linux-amd64/src"
fi

if [[ ! -x third_party/devtools-frontend/src/third_party/esbuild/esbuild ]]; then
  echo "[8/9] Fetching esbuild (${ESBUILD_VERSION})..."
  fetch_cipd_zip "infra/3pp/tools/esbuild/linux-amd64" "$ESBUILD_VERSION" "third_party/devtools-frontend/src/third_party/esbuild"
  chmod +x third_party/devtools-frontend/src/third_party/esbuild/esbuild
fi

if [[ ! -x third_party/dawn/tools/golang/linux-amd64/bin/go ]]; then
  echo "[9/9] Fetching Dawn Go toolchain (${DAWN_GO_VERSION})..."
  fetch_cipd_zip "infra/3pp/tools/go/linux-amd64" "$DAWN_GO_VERSION" "third_party/dawn/tools/golang/linux-amd64"
  chmod +x third_party/dawn/tools/golang/linux-amd64/bin/go
fi

if [[ ! -e third_party/jdk/current/bin/java ]]; then
  for jvm in /usr/lib/jvm/default-java /usr/lib/jvm/java-*-openjdk-amd64; do
    if [[ -x "$jvm/bin/java" ]]; then
      mkdir -p third_party/jdk
      ln -sfn "$jvm" third_party/jdk/current
      break
    fi
  done
fi

echo "All toolchains ready."
