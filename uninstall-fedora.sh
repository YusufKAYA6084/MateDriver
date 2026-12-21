#!/usr/bin/env bash
# Clean uninstaller for Huawei MateBook 14 2024 Fedora Driver Suite
set -euo pipefail

if [[ $EUID -ne 0 ]]; then
  echo "Please run with sudo: sudo ./uninstall-fedora.sh" >&2
  exit 1
fi

REPO_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
DKMS_NAME="$(sed -n 's/^PACKAGE_NAME="\(.*\)"$/\1/p' "$REPO_DIR/kernel/dkms.conf" 2>/dev/null || true)"
DKMS_NAME="${DKMS_NAME:-huawei-flmh-drivers}"

systemctl disable --now sil6250d.service open-fprintd.service matebook14-ax201-recover.service 2>/dev/null || true
modprobe -r huawei_fn_invert huawei_ntag0001 huawei_ftsc1000 sil6250 2>/dev/null || true

while read -r installed_ver; do
  [[ -n "$installed_ver" ]] || continue
  dkms remove -m "$DKMS_NAME" -v "$installed_ver" --all 2>/dev/null || true
  rm -rf "/usr/src/${DKMS_NAME}-${installed_ver}"
done < <(dkms status "$DKMS_NAME" 2>/dev/null | sed -n "s/^${DKMS_NAME}[,/][[:space:]]*\([^,:]*\).*/\1/p" | sort -u)
rm -rf /usr/src/"${DKMS_NAME}"-*

rm -rf /usr/lib/open-fprintd
python3 - << 'PYEOF' 2>/dev/null || true
import glob, shutil, site
for sp in site.getsitepackages():
    for pattern in ("openfprintd", "open_fprintd-*.egg-info", "open_fprintd-*.dist-info"):
        for match in glob.glob(f"{sp}/{pattern}"):
            shutil.rmtree(match, ignore_errors=True)
PYEOF
rm -f /usr/local/bin/sil6250d \
      /usr/local/bin/matebook-ctl \
      /usr/local/bin/matebook14-ax201-recover \
      /usr/local/bin/matebook-fingerprint-gui \
      /usr/share/applications/matebook-fingerprint.desktop \
      /etc/default/sil6250d \
      /etc/systemd/system/sil6250d.service \
      /etc/systemd/system/open-fprintd.service \
      /etc/systemd/system/matebook14-ax201-recover.service \
      /etc/udev/rules.d/69-sil6250.rules \
      /etc/udev/rules.d/99-huawei-matebook14-2024.rules \
      /etc/modprobe.d/huawei-matebook14-2024.conf \
      /etc/modules-load.d/huawei-matebook14-2024.conf \
      /etc/pipewire/pipewire.conf.d/99-matebook14-alc256-dsp.conf \
      /usr/share/dbus-1/system.d/io.github.uunicorn.Fprint.conf \
      /usr/share/dbus-1/system.d/net.reactivated.Fprint.conf \
      /usr/share/dbus-1/system-services/net.reactivated.Fprint.service

systemctl unmask fprintd.service 2>/dev/null || true
systemctl daemon-reload
udevadm control --reload

echo "Huawei MateBook 14 2024 custom drivers removed and stock fprintd restored."
echo "Note: Enrolled fingerprint data in /var/lib/open-fprintd/sil6250 was preserved."
echo "      Run 'sudo authselect disable-feature with-fingerprint' if you no longer use fingerprint auth."
