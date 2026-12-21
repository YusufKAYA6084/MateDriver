#!/usr/bin/env bash
# Huawei MateBook 14 2024 (FLMH-XX) — Complete Fedora Linux Driver Installer
# Tested target: Fedora 40 / 41 / 42+ (Workstation GNOME & KDE Plasma Spin)
set -euo pipefail

if [[ $EUID -ne 0 ]]; then
  echo "Lutfen sudo ile calistir: sudo ./install-fedora.sh" >&2
  exit 1
fi

REPO_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
DKMS_NAME="huawei-flmh-drivers"
DKMS_VER="1.0.0"
KVER="$(uname -r)"

echo "=================================================================="
echo "  Huawei MateBook 14 2024 (FLMH-XX) — Fedora Surucu Kurulumu"
echo "  Hedef Cekirdek: $KVER"
echo "=================================================================="

echo "[1/7] Fedora bagimliliklari kuruluyor (dnf)..."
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

echo "[2/7] Kernel modulleri DKMS ile derlenip kuruluyor (sil6250, huawei_ftsc1000, huawei_ntag0001)..."
dkms remove -m "$DKMS_NAME" -v "$DKMS_VER" --all 2>/dev/null || true
rm -rf "/usr/src/${DKMS_NAME}-${DKMS_VER}"
install -dm755 "/usr/src/${DKMS_NAME}-${DKMS_VER}"
install -m644 "$REPO_DIR/kernel/"*.c "$REPO_DIR/kernel/"*.h "$REPO_DIR/kernel/Makefile" "$REPO_DIR/kernel/dkms.conf" \
  "/usr/src/${DKMS_NAME}-${DKMS_VER}/"

dkms add -m "$DKMS_NAME" -v "$DKMS_VER"
dkms build -m "$DKMS_NAME" -v "$DKMS_VER" -k "$KVER"
dkms install -m "$DKMS_NAME" -v "$DKMS_VER" -k "$KVER" --force

echo "[3/7] open-fprintd kuruluyor ve stok fprintd servisi maskeleniyor..."
(
  cd "$REPO_DIR/fingerprint/open-fprintd"
  python3 setup.py install --force --prefix=/usr --root=/
)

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

echo "[4/7] FLMH-XX ayarli sil6250d biyometrik servisi derleniyor (Rust)..."
BUILD_TMP="$(mktemp -d)"
cp -a "$REPO_DIR/fingerprint/sil6250-daemon/." "$BUILD_TMP/"
if [[ -n "${SUDO_USER:-}" ]]; then
  chown -R "$SUDO_USER:$SUDO_USER" "$BUILD_TMP"
  sudo -u "$SUDO_USER" bash -c "cd '$BUILD_TMP' && cargo build --release -p sil6250d"
else
  (cd "$BUILD_TMP" && cargo build --release -p sil6250d)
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
EOF
fi

cat > /etc/systemd/system/sil6250d.service << 'EOF'
[Unit]
Description=Silead SIL6250 Fingerprint Daemon (Huawei MateBook 14 2024)
After=open-fprintd.service
Wants=open-fprintd.service
ConditionPathExists=/dev/sil6250

[Service]
Type=simple
EnvironmentFile=-/etc/default/sil6250d
ExecStart=/usr/local/bin/sil6250d
Restart=on-failure
RestartSec=2

[Install]
WantedBy=multi-user.target
EOF

echo "[5/7] Dokunmatik, Touchpad, Ses (SOF + ALC256 DSP), Wi-Fi CNVi ve Kontrol araclari kuruluyor..."
install -Dm644 "$REPO_DIR/configs/modprobe.d/huawei-matebook14-2024.conf" /etc/modprobe.d/huawei-matebook14-2024.conf
install -Dm644 "$REPO_DIR/configs/modules-load.d/huawei-matebook14-2024.conf" /etc/modules-load.d/huawei-matebook14-2024.conf
install -Dm644 "$REPO_DIR/configs/udev/99-huawei-matebook14-2024.rules" /etc/udev/rules.d/99-huawei-matebook14-2024.rules
install -Dm644 "$REPO_DIR/configs/pipewire/99-matebook14-alc256-dsp.conf" /etc/pipewire/pipewire.conf.d/99-matebook14-alc256-dsp.conf
install -Dm644 "$REPO_DIR/configs/systemd/matebook14-ax201-recover.service" /etc/systemd/system/matebook14-ax201-recover.service

install -Dm755 "$REPO_DIR/tools/matebook-ctl" /usr/local/bin/matebook-ctl
install -Dm755 "$REPO_DIR/tools/matebook14-ax201-recover" /usr/local/bin/matebook14-ax201-recover
install -Dm755 "$REPO_DIR/fingerprint/gui/matebook-fingerprint-gui.py" /usr/local/bin/matebook-fingerprint-gui
install -Dm644 "$REPO_DIR/fingerprint/gui/matebook-fingerprint.desktop" /usr/share/applications/matebook-fingerprint.desktop

echo "[6/7] Fedora SELinux etiketleri (restorecon) ve PAM parmak izi (authselect) aktiflestiriliyor..."
if command -v restorecon >/dev/null 2>&1; then
  restorecon -Rv /usr/local/bin /usr/lib/open-fprintd /etc/systemd/system /etc/udev/rules.d /usr/share/dbus-1/system.d >/dev/null 2>&1 || true
fi

authselect enable-feature with-fingerprint >/dev/null 2>&1 || true

echo "[7/7] Moduller ve servisler baslatiliyor..."
udevadm control --reload
udevadm trigger

modprobe sil6250 || true
modprobe huawei_ftsc1000 || true
modprobe huawei_ntag0001 || true
modprobe huawei_wmi || true
modprobe acpi_als || true

systemctl daemon-reload
systemctl enable --now thermald.service matebook14-ax201-recover.service open-fprintd.service sil6250d.service

if command -v mokutil >/dev/null 2>&1 && mokutil --sb-state 2>/dev/null | grep -qi "enabled"; then
  echo ""
  echo "[!] UYARI: BIOS'ta Secure Boot ACIK gorunuyor!"
  echo "    DKMS modullerinin yuklenebilmesi icin BIOS'tan (F2) Secure Boot kapatabilir"
  echo "    veya 'sudo mokutil --import /var/lib/dkms/mok.pub' ile Fedora DKMS anahtarini kaydedebilirsin."
fi

echo ""
echo "=================================================================="
echo "  Kurulum tamamlandi! Durumu kontrol etmek icin:"
echo "    matebook-ctl status"
echo "  Animasyonlu parmak izi kaydi ve canli test icin:"
echo "    matebook-fingerprint-gui   (veya Fedora Ayarlar -> Kullanicilar)"
echo "=================================================================="
