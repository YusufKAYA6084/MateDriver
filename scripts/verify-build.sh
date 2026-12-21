#!/usr/bin/env bash
# Compile-tests all 3 C kernel modules + patched Rust sil6250d daemon + Python tools
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
STAGE="/tmp/flmh-driver-verify"

rm -rf "$STAGE"
mkdir -p "$STAGE"
cp -a "$REPO_ROOT/kernel" "$STAGE/kernel"
cp -a "$REPO_ROOT/fingerprint" "$STAGE/fingerprint"
cp -a "$REPO_ROOT/tools" "$STAGE/tools"

find "$STAGE" -type f -exec sed -i 's/\r$//' {} +

KVER="$(ls /usr/lib/modules | sort -V | tail -n 1)"
echo "[1/3] Compiling C kernel modules against Linux $KVER..."
make -C "/usr/lib/modules/$KVER/build" M="$STAGE/kernel" modules
ls -lh "$STAGE/kernel/"*.ko
modinfo "$STAGE/kernel/sil6250.ko" "$STAGE/kernel/huawei_ftsc1000.ko" "$STAGE/kernel/huawei_ntag0001.ko" | grep -E '^filename:|^description:|^alias:'

echo "[2/3] Compiling FLMH-XX tuned Rust sil6250d daemon..."
(cd "$STAGE/fingerprint/sil6250-daemon" && cargo build --release -p sil6250d && cargo test --release -p sil6250d)
ls -lh "$STAGE/fingerprint/sil6250-daemon/target/release/sil6250d"

echo "[3/3] Checking Python syntax..."
python3 -m py_compile "$STAGE/tools/matebook-ctl" "$STAGE/fingerprint/gui/matebook-fingerprint-gui.py"

echo "[OK] ALL KERNEL MODULES, RUST DAEMON & UNIT TESTS, AND PYTHON TOOLS VERIFIED CLEAN!"
