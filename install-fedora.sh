#!/usr/bin/env bash
# Fedora installer for Huawei MateBook 14 2024 (FLMH-XX) drivers
set -euo pipefail

if [[ $EUID -ne 0 ]]; then
  echo "Please run with sudo: sudo ./install-fedora.sh" >&2
  exit 1
fi

REPO_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
DKMS_NAME="$(sed -n 's/^PACKAGE_NAME="\(.*\)"$/\1/p' "$REPO_DIR/kernel/dkms.conf")"
DKMS_VER="$(sed -n 's/^PACKAGE_VERSION="\(.*\)"$/\1/p' "$REPO_DIR/kernel/dkms.conf")"
if [[ -z "$DKMS_NAME" || -z "$DKMS_VER" ]]; then
  echo "Failed to read PACKAGE_NAME/PACKAGE_VERSION from kernel/dkms.conf" >&2
  exit 1
fi
KVER="$(uname -r)"

echo "Huawei MateBook 14 2024 (FLMH-XX) - Fedora driver install (kernel: $KVER)"

echo "[1/7] Installing Fedora dependencies (dnf)..."
dnf install -y \
  dkms "kernel-devel-uname-r == $KVER" kernel-headers gcc make \
  cargo rust openssl-devel pkgconf-pkg-config \
  fprintd fprintd-pam authselect \
  python3 python3-dbus python3-gobject python3-setuptools python3-pyqt6 \
  alsa-sof-firmware thermald mokutil || \
dnf install -y \
  dkms kernel-devel kernel-devel-matched kernel-headers gcc make \
  cargo rust openssl-devel pkgconf-pkg-config \
  fprintd fprintd-pam authselect \
  python3 python3-dbus python3-gobject python3-setuptools python3-pyqt6 \
  alsa-sof-firmware thermald mokutil

echo "[2/7] Building and installing kernel modules via DKMS (sil6250, huawei_ftsc1000, huawei_ntag0001, huawei_fn_invert)..."
# Clean up any previously installed version of this DKMS package before adding the new one
while read -r old_ver; do
  [[ -n "$old_ver" ]] || continue
  dkms remove -m "$DKMS_NAME" -v "$old_ver" --all 2>/dev/null || true
  rm -rf "/usr/src/${DKMS_NAME}-${old_ver}"
done < <(dkms status "$DKMS_NAME" 2>/dev/null | sed -n "s/^${DKMS_NAME}[,/][[:space:]]*\([^,:]*\).*/\1/p" | sort -u)
rm -rf "/usr/src/${DKMS_NAME}-${DKMS_VER}"
install -dm755 "/usr/src/${DKMS_NAME}-${DKMS_VER}"
install -m644 "$REPO_DIR/kernel/"*.c "$REPO_DIR/kernel/"*.h "$REPO_DIR/kernel/Makefile" "$REPO_DIR/kernel/dkms.conf" \
  "/usr/src/${DKMS_NAME}-${DKMS_VER}/"

dkms add -m "$DKMS_NAME" -v "$DKMS_VER"
dkms build -m "$DKMS_NAME" -v "$DKMS_VER" -k "$KVER"
dkms install -m "$DKMS_NAME" -v "$DKMS_VER" -k "$KVER" --force

echo "[3/7] Installing open-fprintd and masking stock fprintd service..."
OF_TMP="$(mktemp -d)"
cp -a "$REPO_DIR/fingerprint/open-fprintd/." "$OF_TMP/"
rm -rf "$OF_TMP/build" "$OF_TMP/open_fprintd.egg-info"
(
  cd "$OF_TMP"
  python3 setup.py install --force --prefix=/usr --root=/
)
rm -rf "$OF_TMP"
chmod 755 /usr/lib/open-fprintd/open-fprintd /usr/lib/open-fprintd/suspend.py /usr/lib/open-fprintd/resume.py 2>/dev/null || true
chmod 644 /usr/share/dbus-1/system.d/net.reactivated.Fprint.conf /usr/share/dbus-1/system-services/net.reactivated.Fprint.service 2>/dev/null || true

cat > /etc/systemd/system/open-fprintd.service << 'EOF'
[Unit]
Description=Open Fprintd D-Bus Manager
After=dbus.service

[Service]
Type=dbus
BusName=net.reactivated.Fprint
ExecStart=/usr/bin/python3 /usr/lib/open-fprintd/open-fprintd

[Install]
WantedBy=multi-user.target
EOF

systemctl stop fprintd.service 2>/dev/null || true
systemctl mask fprintd.service

echo "[4/7] Building FLMH-XX tuned sil6250d biometric daemon (Rust)..."
BUILD_TMP="$(mktemp -d)"
cp -a "$REPO_DIR/fingerprint/sil6250-daemon/." "$BUILD_TMP/"
if [[ -n "${SUDO_USER:-}" ]]; then
  chown -R "$SUDO_USER:$SUDO_USER" "$BUILD_TMP"
  sudo -u "$SUDO_USER" cargo build --release --manifest-path "$BUILD_TMP/Cargo.toml" -p sil6250d
else
  cargo build --release --manifest-path "$BUILD_TMP/Cargo.toml" -p sil6250d
fi

install -Dm755 "$BUILD_TMP/target/release/sil6250d" /usr/local/bin/sil6250d
rm -rf "$BUILD_TMP"

install -Dm644 "$REPO_DIR/fingerprint/69-sil6250.rules" /etc/udev/rules.d/69-sil6250.rules
install -Dm644 "$REPO_DIR/fingerprint/sil6250-daemon/sil6250d/io.github.uunicorn.Fprint.conf" \
  /usr/share/dbus-1/system.d/io.github.uunicorn.Fprint.conf

if [[ ! -f /etc/default/sil6250d ]]; then
  cat > /etc/default/sil6250d << 'EOF'
# Huawei MateBook 14 2024 (FLMH-XX) SIL6250 Matcher Tuning
SIL6250_SIFT_THRESHOLD=4
SIL6250_ENROLL_MAX_NCC=0.92
SIL6250_QUALITY_MIN=0.45
EOF
elif ! grep -q '^SIL6250_QUALITY_MIN=' /etc/default/sil6250d; then
  echo 'SIL6250_QUALITY_MIN=0.45' >> /etc/default/sil6250d
fi

cat > /etc/systemd/system/sil6250d.service << 'EOF'
[Unit]
Description=Silead SIL6250 Fingerprint Daemon (Huawei MateBook 14 2024)
After=dbus.socket open-fprintd.service
Wants=open-fprintd.service
ConditionPathExists=/dev/sil6250

[Service]
Type=dbus
BusName=io.github.uunicorn.Fprint
Environment=SIL6250_DEV=/dev/sil6250
EnvironmentFile=-/etc/default/sil6250d
ExecStart=/usr/local/bin/sil6250d
User=root
Group=root
UMask=0077
StateDirectory=open-fprintd/sil6250
StateDirectoryMode=0700
Restart=on-failure
RestartSec=2

[Install]
WantedBy=multi-user.target
EOF

echo "[5/7] Installing touchscreen, touchpad, audio (SOF + ALC256 DSP), Wi-Fi CNVi configs and helper tools..."
install -Dm644 "$REPO_DIR/configs/modprobe.d/huawei-matebook14-2024.conf" /etc/modprobe.d/huawei-matebook14-2024.conf
install -Dm644 "$REPO_DIR/configs/modules-load.d/huawei-matebook14-2024.conf" /etc/modules-load.d/huawei-matebook14-2024.conf
install -Dm644 "$REPO_DIR/configs/udev/99-huawei-matebook14-2024.rules" /etc/udev/rules.d/99-huawei-matebook14-2024.rules
install -Dm644 "$REPO_DIR/configs/pipewire/99-matebook14-alc256-dsp.conf" /etc/pipewire/pipewire.conf.d/99-matebook14-alc256-dsp.conf
install -Dm644 "$REPO_DIR/configs/systemd/matebook14-ax201-recover.service" /etc/systemd/system/matebook14-ax201-recover.service

install -Dm755 "$REPO_DIR/tools/matebook-ctl" /usr/local/bin/matebook-ctl
install -Dm755 "$REPO_DIR/tools/matebook14-ax201-recover" /usr/local/bin/matebook14-ax201-recover
install -Dm755 "$REPO_DIR/fingerprint/gui/matebook-fingerprint-gui.py" /usr/local/bin/matebook-fingerprint-gui
install -Dm644 "$REPO_DIR/fingerprint/gui/matebook-fingerprint.desktop" /usr/share/applications/matebook-fingerprint.desktop

echo "[6/7] Restoring Fedora SELinux contexts (restorecon) and enabling PAM fingerprint auth (authselect)..."
if command -v restorecon >/dev/null 2>&1; then
  restorecon -Rv /usr/local/bin /usr/lib/open-fprintd /etc/systemd/system /etc/udev/rules.d /usr/share/dbus-1/system.d /usr/share/dbus-1/system-services >/dev/null 2>&1 || true
fi

authselect enable-feature with-fingerprint >/dev/null 2>&1 || true

echo "[7/7] Loading kernel modules and starting services..."
udevadm control --reload
udevadm trigger

modprobe -r huawei_ftsc1000 huawei_fn_invert 2>/dev/null || true
modprobe sil6250 || true
modprobe huawei_ftsc1000 || true
modprobe huawei_ntag0001 || true
modprobe huawei_fn_invert || true
modprobe huawei_wmi || true
modprobe acpi_als || true
if [[ -w /sys/devices/platform/huawei-wmi/fn_lock_state ]]; then
  echo 0 > /sys/devices/platform/huawei-wmi/fn_lock_state 2>/dev/null || true
fi

systemctl daemon-reload
systemctl enable --now thermald.service matebook14-ax201-recover.service open-fprintd.service sil6250d.service
systemctl restart open-fprintd.service sil6250d.service

if command -v mokutil >/dev/null 2>&1 && mokutil --sb-state 2>/dev/null | grep -qi "enabled"; then
  echo ""
  echo "[!] WARNING: Secure Boot is ENABLED in BIOS!"
  echo "    To load DKMS modules, either disable Secure Boot in BIOS (F2)"
  echo "    or enroll the Fedora DKMS signing key with: sudo mokutil --import /var/lib/dkms/mok.pub"
fi

echo ""
echo "Installation complete."
echo "  Check status : matebook-ctl status"
echo "  Fingerprint  : Settings -> System -> Users (or matebook-fingerprint-gui)"
