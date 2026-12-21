# Changelog

All notable changes to this project will be documented in this file.

## [1.1.0] - 2026-12-22

### Added
- `.gitattributes` to enforce LF line endings for all Linux scripts, kernel sources, configs, and unit files.
- GitHub Actions CI & Release workflow (`.github/workflows/ci.yml`) running ShellCheck, Python syntax checks, `sil6250d` release build/tests, and automated release tarball publishing with SHA-256 checksums on `v*` tags.
- `matebook-ctl --version` flag and `huawei_fn_invert` status reporting in `matebook-ctl status`.
- `CHANGELOG.md`.

### Changed
- `kernel/dkms.conf`: bumped `PACKAGE_VERSION` from `1.0.0` to `1.1.0`.
- `install-fedora.sh`: read `PACKAGE_NAME`/`PACKAGE_VERSION` directly from `kernel/dkms.conf`, remove any previously installed DKMS versions cleanly on upgrade, and include `/usr/share/dbus-1/system-services` in `restorecon`.
- `uninstall-fedora.sh`: remove any installed version of `huawei-flmh-drivers` from DKMS dynamically, clean up `openfprintd` Python site-packages, and print notes about preserved fingerprint templates and `authselect`.

### Fixed
- `tools/matebook-ctl`: validate NDEF URI payload length before writing to the 128-byte NTAG buffer to prevent `ValueError` or truncated TLV records.
- `tools/matebook-ctl`: safely handle non-numeric `charge_control_start_threshold` sysfs values, use `time.sleep()` instead of spawning `sleep`, and return a non-zero exit code when the fallback `i2c_hid_acpi` rebind fails.

## [1.0.0]

- Initial Fedora release for Huawei MateBook 14 2024 (`FLMH-XX`).
