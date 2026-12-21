# Huawei MateBook 14 (2024 / `FLMH-XX`) — Linux Sürücü Paketi

Kendi **Huawei MateBook 14 2024 (`FLMH-XX`, Intel Core Ultra 5 125H / 155H)** laptopumda Fedora Linux altında çalışmayan veya kararsız kalan tüm donanımlar (güç tuşu parmak izi okuyucusu, dokunmatik ekran & kalem, touchpad kopmaları, touchpad içi NFC, ses DSP ve Wi-Fi CNVi) için hazırladığım çekirdek (DKMS) ve sistem sürücüleri.

Doğrudan cihazdan aldığım ACPI `DSDT` tablosuna göre yazıldı; öncelikli hedefim **Fedora 40 / 41 / 42+ (KDE Plasma & Workstation GNOME)**.

---

## İçindeki Sürücüler ve Çözdüğü Sorunlar

### 1. Dokunmatik Ekran & Touchpad Köprü Sürücüsü (`kernel/huawei_ftsc1000.c`)
- **Sorun**: MateBook 14 2024'teki FocalTech `FTSC1000` (`2808:5662`) ekran, Windows'ta `HUAWEI_THP_DRIVER` üzerinden SPI THP moduna geçiriliyor. Windows'tan normal yeniden başlatmalarda veya soğuk açılış / uyku dönüşlerinde `BSEN` pini SPI modunda kilitli kaldığı ya da `i2c_hid_acpi` erken bağlandığı için dokunmatik ekran tepki vermiyor (`-121` / `-5`). Ayrıca Intel Meteor Lake LPSS I2C-0 (`8086:7e78`) güç tasarrufu (autosuspend) yüzünden Goodix `GXTP7863` touchpad kullanımda kopup geri geliyor.
- **Çözüm**: `ACPI\HUAWEI_THP_DRIVER` (`spi-HUAWEI_THP_DRIVER:00`) aygıtına bağlanan gerçek C kernel modülü. DSDT'deki `BSEN` (`GpioIo[1]`) pinini I2C-HID moduna çeker, `TPRS` (`GpioIo[0]`) donanımsal reset pinine darbe gönderip `i2c-FTSC1000:00` sürücüsünü touchpad'e hiç dokunmadan temizce bağlar (hem açılışta hem `s2idle` uyku dönüşünde). Aynı zamanda LPSS I2C-0/I2C-1 runtime autosuspend'i kilitleyerek touchpad kopmalarını tamamen bitirir.

### 2. Parmak İzi Okuyucu (`kernel/sil6250.c` + `fingerprint/sil6250-daemon`)
- **Donanım**: Güç tuşundaki Silead / Petaic `ACPI\SIL6250` (`0xFE800000` 4 KB EC paylaşımlı bellek + TLS-PSK).
- **Taban & `FLMH-XX` Yamalarım**: `AlexDaichendt/sil6250-linux` tabanı üzerine `FLMH-XX` için iki kritik düzeltme eklendi:
  1. Kayıt sırasında aynı noktaya tekrar dokunulduğunda sessiz kalmak yerine anında `enroll-finger-not-centered` D-Bus sinyali üretir (`SIL6250_ENROLL_MAX_NCC=0.92`).
  2. `FLMH-XX` doğrulama eşiği `/etc/default/sil6250d` üzerinden ayarlanabilir (`SIL6250_SIFT_THRESHOLD=4`) ve her doğrulamada skor `journalctl -u sil6250d` içine yazılır.
- **Fedora Entegrasyonu**: Stok `fprintd` maskelenir, `open-fprintd` + `authselect enable-feature with-fingerprint` ve SELinux `restorecon` otomatik ayarlanır. Ayrıca 60 FPS Touch ID tarzı 15 çizgili animasyonlu kayıt/test arayüzü (`matebook-fingerprint-gui`) içerir.

### 3. Touchpad İçi NFC Sürücüsü (`kernel/huawei_ntag0001.c`)
- `ACPI\NTAG0001` (`i2c-0` adres `0x57` üzerindeki NXP NTAG I2C Plus) için yazdığım Linux `i2c_driver` modülü.
- `/sys/bus/i2c/devices/i2c-NTAG0001:00/` altında `uid`, `capability_container`, `field_events` (telefon yaklaştırma sayacı) ve 128 baytlık `ndef_memory` (okuma/yazma) sunar. `sudo matebook-ctl nfc-write-url https://...` ile touchpad'e NDEF bağlantı yazılabilir.

### 4. Ses (`Realtek ALC256` + Intel SOF), Wi-Fi 6 (`AX201 CNVi`) ve Huawei WMI (`tools/matebook-ctl`)
- Intel Meteor Lake SOF (`dsp_driver=3`) + Windows'taki Huawei Histen APO yerine özel PipeWire hoparlör EQ/DSP filtresi (`99-matebook14-alc256-dsp.conf`).
- Windows sıcak yeniden başlatma sonrası görülen `iwlwifi -110 / CSR_RESET` hatası için otomatik PCI FLR kurtarma servisi (`matebook14-ax201-recover.service`).
- `matebook-ctl` ile pil şarj koruma sınırları (`--mode home|office|travel`), Fn-Lock, dokunmatik donanım sıfırlama ve NFC yönetimi.

---

## Fedora Kurulumu

> **Not**: BIOS'ta (`F2`) **Secure Boot** kapalı olmalıdır (veya kurulum sonunda Fedora'nın `/var/lib/dkms/mok.pub` anahtarını `mokutil --import` ile kaydedebilirsin).

```bash
git clone https://github.com/<KULLANICI_ADIN>/matebook-14-2024-linux-drivers.git
cd matebook-14-2024-linux-drivers
sudo ./install-fedora.sh
```

### Kullanım

```bash
# Tüm sürücülerin durumunu göster
matebook-ctl status

# Animasyonlu 15 aşamalı parmak izi kayıt ve canlı test arayüzü
matebook-fingerprint-gui

# Pil şarj koruma sınırı (%70 - %90 ofis modu)
matebook-ctl battery-limit --mode office

# Gerekirse dokunmatik ekrana donanımsal GPIO reset at
sudo matebook-ctl reset-touch

# Touchpad NFC etiketine URL yaz (telefonu touchpad'e dokundurunca açılır)
sudo matebook-ctl nfc-write-url https://github.com
```

Kaldırmak istersen:
```bash
sudo ./uninstall-fedora.sh
```

---

## English Summary

Complete Linux kernel (DKMS) and userspace driver suite for the **Huawei MateBook 14 (2024 / `FLMH-XX`, Intel Core Ultra Meteor Lake)**, primarily targeting **Fedora 40/41/42+ (KDE & GNOME)**:

- **`huawei_ftsc1000.ko`**: Binds to `ACPI\HUAWEI_THP_DRIVER` to drive the `BSEN` bus-select GPIO back from Windows SPI-THP mode into I2C-HID mode, pulses the `TPRS` hardware reset line for the FocalTech `FTSC1000` (`2808:5662`) touchscreen/stylus on boot & `s2idle` resume, and locks Meteor Lake LPSS I2C runtime PM awake so the Goodix `GXTP7863` touchpad never drops out.
- **`sil6250.ko` + `sil6250d` (`FLMH-XX` tuned) + `open-fprintd`**: Power-button Silead/Petaic `ACPI\SIL6250` fingerprint driver with per-touch duplicate-angle feedback, configurable `FLMH-XX` SIFT threshold, Fedora SELinux + `authselect` PAM setup, and an animated 60 FPS Touch ID-style enrollment GUI (`matebook-fingerprint-gui`).
- **`huawei_ntag0001.ko`**: Linux `i2c_driver` for the touchpad-embedded NXP NTAG I2C Plus (`ACPI\NTAG0001` @ `0x57`), exposing UID, RF tap counter IRQ, and read/write NDEF EEPROM sysfs attributes.
- **SOF + Realtek ALC256 PipeWire DSP, AX201 CNVi `-110` PCI FLR recovery, and `matebook-ctl` CLI**.
