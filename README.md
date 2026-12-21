# MateBook 14 2024 (FLMH-XX) Fedora Drivers

[![CI](https://github.com/YusufKAYA6084/MateDriver/actions/workflows/ci.yml/badge.svg)](https://github.com/YusufKAYA6084/MateDriver/actions/workflows/ci.yml)
[![Release](https://img.shields.io/github/v/release/YusufKAYA6084/MateDriver)](https://github.com/YusufKAYA6084/MateDriver/releases)

Linux kernel modules and system configs for the **Huawei MateBook 14 2024 (`FLMH-XX`, Intel Core Ultra 5/7 Meteor Lake)** on Fedora.

Tested on Fedora 45 (GNOME, kernels `7.2.11` and `7.3.9`, BIOS `1.21`). Should also work on Fedora 40+.

## What's included

| Hardware | Component | Notes |
|---|---|---|
| Touchscreen & stylus (`FTSC1000` / `2808:5662`) | `kernel/huawei_ftsc1000.c` | Drives `TPRS` (reset) and `BSEN` (bus select) GPIOs from `ACPI\HUAWEI_THP_DRIVER` (`STHP._CRS`), runs a two-stage `i2c_hid_acpi` rebind on boot/resume, and keeps LPSS I2C-0/I2C-1 awake so the Goodix touchpad doesn't drop out |
| Power-button fingerprint (`ACPI\SIL6250`) | `kernel/sil6250.c`, `fingerprint/sil6250-daemon`, `fingerprint/open-fprintd` | Works with GNOME Settings, lock screen, and `sudo` via `open-fprintd` + `authselect` |
| Touchpad NFC (`ACPI\NTAG0001` @ `0x57`) | `kernel/huawei_ntag0001.c` | Basic I2C driver exposing sysfs attributes under `/sys/bus/i2c/devices/i2c-NTAG0001:00/` |
| Fn-Lock inversion | `kernel/huawei_fn_invert.c` | Huawei's EC ties the Fn LED backwards (LED on = hotkeys, LED off = F1-F12). This keeps the Fn LED off at boot while making F1/F2/F4/F5/F6/F7 act as brightness/volume/micmute keys directly, without breaking `Alt+F4` or `Ctrl+F5` |
| Speakers (Realtek ALC256 + Intel SOF) | `configs/modprobe.d/`, `configs/pipewire/` | Forces SOF (`dsp_driver=3`) and adds a lightweight PipeWire speaker EQ filter |
| Wi-Fi 6 (`AX201 CNVi`) | `tools/matebook14-ax201-recover` | PCI FLR reset service if `iwlwifi` fails with `-110` after a warm reboot from Windows |
| CLI helper | `tools/matebook-ctl` | Status check, battery thresholds, Fn-Lock, manual touchscreen reset, NFC helper |

## Install (Fedora)

Disable Secure Boot in BIOS (`F2`), or enroll the DKMS signing key afterwards (`sudo mokutil --import /var/lib/dkms/mok.pub`).

```bash
git clone https://github.com/YusufKAYA6084/MateDriver.git
cd MateDriver
sudo ./install-fedora.sh
```

To uninstall everything and restore stock `fprintd`:

```bash
sudo ./uninstall-fedora.sh
```

## Usage

```bash
# Check status of all hardware/drivers
matebook-ctl status

# Enroll fingerprints from GNOME Settings -> System -> Users,
# or use the standalone test GUI:
matebook-fingerprint-gui

# Battery charge limits (GNOME Settings -> Power also supports this natively)
matebook-ctl battery-limit --mode office   # 70% - 90%
matebook-ctl battery-limit --mode home     # 40% - 70%

# Manually reset touchscreen if needed
sudo matebook-ctl reset-touch
sudo matebook-ctl reset-touch --full
```

## Notes / Known Issues

- **Touchscreen (`FTSC1000`)**: In `FLMH-XX` DSDT, `\_SB.PC00.SPI0.STHP._CRS` lists `GpioInt` at index 0, `TPRS` at index 1, `BSEN` at index 2, and `INTH` at index 3. `BSEN=1` selects I2C-HID mode; the panel needs a clean unbind/rebind settle cycle after reset before it starts firing touch IRQs continuously.
- **Fn-Lock**: `huawei_fn_invert` remaps F1, F2, F4, F5, F6, F7. Keyboard backlight (`F3`) is handled directly in the EC via `Fn+F3`. You can toggle the filter at runtime via `/sys/module/huawei_fn_invert/parameters/enabled`.
- **Fingerprint tuning**: SIFT match threshold (`SIL6250_SIFT_THRESHOLD=4`), enrollment quality floor (`SIL6250_QUALITY_MIN=0.45`), and duplicate-angle rejection (`SIL6250_ENROLL_MAX_NCC=0.92`) can be adjusted in `/etc/default/sil6250d`.
- **GNOME 51.2 / GDM login screen (current GNOME bug)**: On Fedora 45 / GNOME 51.2, fingerprint login on the GDM initial login / user-list screen currently does not work properly due to a known upstream GNOME/GDM bug (and GDM requiring a password on cold boot to unlock the `oo7-daemon` login keyring). This is expected to be resolved once a GNOME update is released. In the meantime, log in with your password on initial boot — fingerprint authentication works normally on the lock screen (`Super+L` / wake from suspend), Polkit unlock dialogs (e.g. Settings → Users), and `sudo`.
- **3.5mm headset mic**: Built-in SOF DMICs work, but the analog TRRS headset mic pin on ALC256 (`19e5:32b0`) is not patched yet.

## Credits

- Fingerprint kernel broker and Rust protocol/matcher based on [AlexDaichendt/sil6250-linux](https://github.com/AlexDaichendt/sil6250-linux)
- D-Bus manager based on [uunicorn/open-fprintd](https://github.com/uunicorn/open-fprintd) (patched to read `num-enroll-stages` and `name` from the backend instead of hardcoding `5`)
- Battery thresholds & WMI hotkeys handled by upstream `huawei-wmi`

## License

GPL-2.0 (see `LICENSE`).
