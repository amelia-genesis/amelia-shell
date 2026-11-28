#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT_DIR"

TOOLCHAIN_LINKS=(
  third_party/llvm-build
  third_party/rust-toolchain
  third_party/llvm-libclang
  third_party/node
  third_party/jdk
  third_party/cpython3
  third_party/typescript/linux-amd64
  third_party/devtools-frontend/src/third_party/esbuild
  third_party/closure_compiler/compiler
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

echo "[1/4] Fetching Chromium Clang/LLD 24 toolchain..."
python3 tools/clang/scripts/update.py
if [[ -f third_party/llvm-build/Release+Asserts/llvmobjdump_build_revision ]]; then
  if [[ ! -s third_party/llvm-build/Release+Asserts/cr_build_revision ]]; then
    cp third_party/llvm-build/Release+Asserts/llvmobjdump_build_revision \
       third_party/llvm-build/Release+Asserts/cr_build_revision
  fi
fi

echo "[2/4] Fetching Chromium Rust / Crubit / Bindgen toolchain..."
python3 tools/rust/update_rust.py

echo "[3/4] Wiring system node and Java runtime..."
if command -v node >/dev/null 2>&1; then
  mkdir -p third_party/node/linux/node-linux-x64/bin
  ln -sf "$(command -v node)" third_party/node/linux/node-linux-x64/bin/node
fi
if [[ -x /usr/lib/jvm/default-java/bin/java ]]; then
  mkdir -p third_party/jdk
  ln -sfn /usr/lib/jvm/default-java third_party/jdk/current
fi

echo "[4/4] Done. Note: llvm-libclang / closure_compiler / esbuild / tsc are only needed if JS/bindgen regeneration targets are enabled."
