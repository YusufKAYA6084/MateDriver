#!/usr/bin/env bash
# Clean uninstaller for Huawei MateBook 14 2024 Fedora Driver Suite
set -euo pipefail

if [[ $EUID -ne 0 ]]; then
  echo "Lutfen sudo ile calistir: sudo ./uninstall-fedora.sh" >&2
  exit 1
fi

systemctl disable --now sil6250d.service open-fprintd.service matebook14-ax201-recover.service 2>/dev/null || true
modprobe -r huawei_fn_invert huawei_ntag0001 huawei_ftsc1000 sil6250 2>/dev/null || true

dkms remove -m huawei-flmh-drivers -v 1.0.0 --all 2>/dev/null || true
rm -rf /usr/src/huawei-flmh-drivers-1.0.0

rm -rf /usr/lib/open-fprintd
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

echo "Huawei MateBook 14 2024 ozel suruculeri kaldirildi ve stok fprintd geri acildi."
