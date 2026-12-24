# mt7601u-ap-dkms

Modern Linux `mac80211` / `nl80211` **Access Point (AP)** mode support for **MediaTek / Ralink MT7601U** USB Wi-Fi adapters (`148f:7601` and compatible OEM IDs), packaged for **DKMS** based on Linux `v7.2`.

## Why this exists
The mainline Linux `mt7601u` driver only exposes `STATION` (`managed`) and `monitor` modes, while legacy vendor forks (`RT2870AP`) do not use `mac80211`/`hostapd` and fail to compile on modern `6.x` / `7.x` kernels.

This repository patches the modern upstream `mt7601u` driver so standard `hostapd` + `dnsmasq` / `NetworkManager` work out of the box.

## What was changed vs Linux v7.2
See the upstream-ready 2-patch series in [`patches/`](patches/) and submission guide in [`UPSTREAM.md`](UPSTREAM.md):
1. **Patch 1/2 (`mac.c`, `main.c`)**: Fix the missing `mt7601u_wr(dev, MT_BEACON_TIME_CFG, val)` write in `mt7601u_mac_config_tsf()` (`Fixes: c869f77d6abb`), select STA sync mode (`SYNC_MODE = 1`), clamp `beacon_int` to 4095 TU, guard `BSS_CHANGED_BEACON_INT` on a valid BSSID/interval, and ignore failed `~0U` USB reads.
2. **Patch 2/2 (`init.c`, `mac.c`, `main.c`, `mcu.c`, `mt7601u.h`, `phy.c`, `tx.c`)**:
   - Expose `BIT(NL80211_IFTYPE_AP)` in `wiphy->interface_modes`, program `MT_MAC_BSSID_DW0/DW1`, skip STA-only `mt7601u_agc_tune()` in AP mode, and reset BBP R66 to the sensitive AP baseline.
   - Select free-running AP TSF mode (`MT_BEACON_TIME_CFG_SYNC_MODE = 3`), upload 4-byte-aligned beacon templates (`ieee80211_beacon_get_template()`) into hardware `MT_BEACON_BASE` (`0xc000`) via endian-safe `mt7601u_burst_write_raw()`, abort beacon TX enable if upload fails, and zero TXWI in SRAM on disable.
   - Implement event-driven `.set_tim` via a one-shot `ap_beacon_work` item with duplicate-write suppression and race-free teardown in `stop()`, `remove_interface()`, and `bss_info_changed()`.
   - Set `MT_TXWI_FLAGS_TS` on outgoing Probe Response / Beacon frames, zero-allocate `dev->mon_wcid`, and route software-encrypted protected frames (including `AP_VLAN` group traffic) through `dev->mon_wcid` to prevent hardware double encryption.
   - Guard `mt7601u_rx_is_our_beacon()` against zeroed `ap_bssid` in AP mode.

## Tested Hardware & Environment
- **Adapter:** `148f:7601` Ralink/MediaTek `MT7601U` (`ASIC 76010001`, `MAC 76010500`, `firmware mt7601u.bin`)
- **Kernel:** Linux `7.2` (`x86_64`)
- **Security:** WPA2-PSK (`AES-CCMP`, `hostapd` via `nl80211`)
- **Clients tested simultaneously:** Android + iOS, sustained dual-client traffic

## Installation (DKMS)

Prerequisites: kernel headers matching your running kernel (`linux-headers`), `dkms`, `base-devel`.

```bash
git clone https://github.com/veltoscore/mt7601u-ap-dkms.git
cd mt7601u-ap-dkms

sudo mkdir -p /usr/src/mt7601u-ap-0.2.0
sudo cp -a src/* /usr/src/mt7601u-ap-0.2.0/
sudo sed -i 's/^PACKAGE_VERSION=.*/PACKAGE_VERSION="0.2.0"/' /usr/src/mt7601u-ap-0.2.0/dkms.conf

sudo dkms add -m mt7601u-ap -v 0.2.0
sudo dkms build -m mt7601u-ap -v 0.2.0
sudo dkms install -m mt7601u-ap -v 0.2.0 --force
sudo depmod -a

sudo ip link set <wlan_iface> down 2>/dev/null || true
sudo rmmod mt7601u 2>/dev/null || true
sudo modprobe mt7601u
```

Verify AP capability:
```bash
iw list | grep -A 6 "Supported interface modes"
# Should include:
#   * managed
#   * AP
#   * AP/VLAN
#   * monitor
```

### Arch Linux (PKGBUILD)
```bash
cd pkgbuild
makepkg -si
```

## Example `hostapd.conf`
```ini
interface=wlp0s20f0u5
driver=nl80211
ssid=MyHotspot
hw_mode=g
channel=6
country_code=US
ieee80211d=1
ieee80211n=1
wmm_enabled=1
auth_algs=1
wpa=2
wpa_passphrase=MyStrongPassword
wpa_key_mgmt=WPA-PSK
rsn_pairwise=CCMP
```
*(Tip: set your AP interface unmanaged in NetworkManager before starting `hostapd`, otherwise background scans will interfere with AP mode.)*

## Uninstall / Revert to Stock Driver
```bash
sudo dkms remove mt7601u-ap/0.2.0 --all
sudo rm -rf /usr/src/mt7601u-ap-0.2.0
sudo depmod -a
sudo rmmod mt7601u && sudo modprobe mt7601u
```

## Known Limitations
- **2.4 GHz 1x1 (802.11n) only:** hardware limitation of MT7601U (~25–35 Mbps real-world throughput).
- **No concurrent AP + STA:** `interface combinations are not supported`; use the dongle either as an AP or as a managed client, not both simultaneously.
- Under heavy multi-client saturation, occasional `Error: send MCU cmd failed:-110` messages may appear in `dmesg` during background calibration; the driver recovers automatically without dropping clients.

## License
`GPL-2.0-only` — derived from Linux kernel `drivers/net/wireless/mediatek/mt7601u`. See [`LICENSE`](LICENSE).
