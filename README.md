# D-Link DWA-131 [Realtek RTL8191SU (USB `0bda:8192`)] driver for Linux

The driver adaptation has been made with `Claude Opus 5.5`.

Realtek RTL8191SU, and its siblings RTL8188SU and RTL8192SU, are USB 2.0
802.11n adapters (2.4 GHz only) from around 2009–2010.
![D-Link_adapter_back.png](images/D-Link_adapter_back.png)
![D-Link_adapter_front.png](images/D-Link_adapter_front.png)
| | Status |
|---|---|
| **Linux** | `linux/`: the `r8712u` driver, brought back as an out-of-tree DKMS module and rewritten to use **cfg80211/nl80211**. Builds for Linux 6.1 through 7.3. |

> **Testing.** The Linux driver **should be working** on the following Linux
> kernels 6.1.x - 7.3.x., including kernels built without Wireless
> Extensions. Really tested on hardware on the kernel 7.0.0-38-generic.

---

## Linux

### Why the adapter stopped working

Linux had this chip in `drivers/staging/rtl8712` (`r8712u`) from 2.6.37
onwards. The driver was **deleted in Linux 6.13** because it only spoke the
obsolete Wireless Extensions (WEXT) API. Even before that it had become
close to useless:

* NetworkManager no longer drives WEXT devices.
* Fedora, and other distributions, build kernels without `CONFIG_WIRELESS_EXT`.
* `iw`, iwd and the nl80211 backend of wpa_supplicant don't see it.

### What this package changes

* It restores the last upstream `r8712u` code, from Linux 6.12.
* **New `rtl8712_cfg80211.c`:** a cfg80211 "full-MAC" interface. The chip's
  firmware does scanning and association itself, so the driver implements
  `scan`, `connect`, `disconnect`, `add_key`, `set_default_key` and
  `get_station`, and reports the firmware's events back to cfg80211: scan
  done, connect result, disconnect. The assoc-request
  IE that the firmware really sends is passed to the supplicant, so the WPA2
  4-way handshake matches.
* The WEXT handlers, the private ioctls and the Realtek MP test ioctls are
  removed. The module no longer needs any WEXT symbols.
* It is ported to the current kernel API (`timer_delete*`,
  `timer_container_of`, `<linux/hex.h>`, the 7.1 `wireless_dev`-based key ops,
  the 6.17 `radio_idx`). `compat.h` maps these back for older kernels.
* SSIDs with non-ASCII bytes, such as UTF-8 names, are accepted. The old
  driver refused to join them.
* Every USB ID from the original driver is kept (78 devices). That includes
  `0bda:8192`, and adapters sold under D-Link, Edimax, TRENDnet, ASUS and
  other brands.

### Install

Requirements:

* kernel headers
* `dkms`
* the firmware file `rtlwifi/rtl8712u.bin`, which ships in `linux-firmware`
  (package `linux-firmware`, or `firmware-realtek` on Debian)

```sh
# Debian/Ubuntu:  sudo apt install dkms linux-headers-$(uname -r) firmware-realtek
# Fedora:         sudo dnf install dkms kernel-devel linux-firmware
# Arch:           sudo pacman -S dkms linux-headers linux-firmware
cd linux
sudo ./install.sh            # builds, installs and loads r8712u
sudo ./install.sh --remove   # uninstall
```

To build without DKMS, run `make && sudo make install`. You then have to
rebuild by hand after every kernel update.

**Secure Boot:** DKMS signs the module, but the signing key has to be
enrolled once. Run `sudo mokutil --import /var/lib/dkms/mok.pub`, or
`/var/lib/shim-signed/mok/MOK.der` on Ubuntu, then reboot and confirm the key.

### Use

```sh
ip link                       # the adapter shows up as wlan0 / wlx…
nmcli device wifi list
nmcli device wifi connect "MyNetwork" password "secret"
# or, without NetworkManager:
iw dev wlan0 scan | grep SSID
wpa_supplicant -i wlan0 -D nl80211 -c /etc/wpa_supplicant.conf
```

### Supported and not supported

* **Supported:**
  * station (client) mode
  * open, WEP, WPA-PSK and WPA2-PSK networks with TKIP or CCMP
  * WPA/WPA2-Enterprise (802.1X)
  * hidden SSIDs (directed scan)
  * 802.11b/g/n on 2.4 GHz, with 20/40 MHz channels
* **Not supported:**
  * WPA3/SAE, OWE and 802.11r/FT. The 2010 firmware cannot do these, and the
    driver refuses such connections cleanly.
  * AP, monitor and ad-hoc modes
  * 5 GHz, because the hardware has no 5 GHz radio
* **Power saving:** set with the `power_mgnt` module parameter, for example
  `options r8712u power_mgnt=0` in `/etc/modprobe.d/r8712u.conf`. The
  `iw … set power_save` command is accepted but has no effect.
* **Other module parameters** work as before: `ht_enable`, `cbw40_enable`,
  `rf_config`, `wmm_enable`, `initmac`, and so on (see `modinfo r8712u`).

### Troubleshooting

* `dmesg | grep r8712u` shows firmware loading, the MAC address and errors.
* `Failed to load firmware`: install `linux-firmware`/`firmware-realtek`,
  or copy `rtl8712u.bin` to `/lib/firmware/rtlwifi/`.
* If the connection never finishes, run `sudo iw event -t` while connecting
  and include its output in a bug report.

---

## Files

```
linux/
  rtl8712_cfg80211.[ch]   new cfg80211 interface
  compat.h                kernel API compatibility (6.1 … 7.3)
  *.c, *.h                r8712u core (from Linux 6.12, ported)
  Makefile, dkms.conf, install.sh
```

License: GPL-2.0, the same as the original kernel driver. The firmware is
Realtek's redistributable `rtl8712u.bin` from linux-firmware.
