# mt7601u-ap-dkms

Modern out-of-tree Linux `mac80211` / `nl80211` **Access Point (AP)** mode support for **MediaTek / Ralink MT7601U** USB Wi-Fi adapters (`148f:7601` and compatible OEM IDs), packaged for **DKMS** based on Linux `v7.2` / `v7.3`.

## Upstream Status
Mainline `mt7601u` intentionally omits AP mode: the upstream AP patch series was [`Nacked-by`](https://lore.kernel.org/r/20261223084939.7beeee79@kernel.org) the `mt7601u` maintainer because MT7601U USB hardware has no TBTT/beacondone interrupt for standards-compliant DTIM broadcast/multicast power-save buffering. This repository is maintained strictly as an **out-of-tree DKMS** package for home/lab AP use. See [`UPSTREAM.md`](UPSTREAM.md) for details.

## Why this exists
The mainline Linux `mt7601u` driver only exposes `STATION` (`managed`) and `monitor` modes, while legacy vendor forks (`RT2870AP`) do not use `mac80211`/`hostapd` and fail to compile on modern `6.x` / `7.x` kernels.

This repository patches the modern upstream `mt7601u` driver so standard `hostapd` + `dnsmasq` / `NetworkManager` work out of the box.

## What was changed vs mainline `mt7601u`
1. **TSF & STA fixes (`mac.c`, `main.c`)**:
   - Fix the missing `mt7601u_wr(dev, MT_BEACON_TIME_CFG, val)` write in `mt7601u_mac_config_tsf()`, select STA sync mode (`SYNC_MODE = 1`), clamp `beacon_int` to 4095 TU, guard `BSS_CHANGED_BEACON_INT` on a valid BSSID/interval, and ignore failed `~0U` USB reads.
   - Fix `mt7601u_set_key()` on `DISABLE_KEY` for group keys (`!msta`) so the hardware WCID key slot is actually cleared before resetting `wcid->hw_key_idx`.
2. **Single-VIF AP mode (`init.c`, `mac.c`, `main.c`, `mcu.c`, `mt7601u.h`, `phy.c`, `tx.c`, `dma.c`)**:
   - Expose `BIT(NL80211_IFTYPE_AP)` in `wiphy->interface_modes`, program `MT_MAC_BSSID_DW0/DW1`, skip STA-only `mt7601u_agc_tune()` in AP mode, and synchronize `cal_work` before resetting BBP R66 to the sensitive AP baseline.
   - Select free-running AP TSF mode (`MT_BEACON_TIME_CFG_SYNC_MODE = 3`), upload 4-byte-aligned beacon templates (`ieee80211_beacon_get_template()`) into hardware `MT_BEACON_BASE` (`0xc000`) via endian-safe `mt7601u_burst_write_raw()`, retry once on transient failure without re-enabling TX on torn writes, and zero TXWI in SRAM on disable.
   - Implement event-driven `.set_tim` via a one-shot `ap_beacon_work` item with duplicate-write suppression and race-free teardown in `stop()`, `remove_interface()`, and `bss_info_changed()`.
   - Set `MT_TXWI_FLAGS_TS` on outgoing Probe Response / Beacon frames, zero-allocate `dev->mon_wcid`, route software-encrypted protected group (`AP_VLAN`) and keyed-WCID frames through `dev->mon_wcid` without regressing unicast A-MPDU on keyless software-encrypted links, and pass a single sampled `WIV` flag into `mt7601u_dma_enqueue_tx()`.
   - Guard `mt7601u_rx_is_our_beacon()` against zeroed `ap_bssid` in AP mode.

## Tested Hardware & Environment
- **Adapter:** `148f:7601` Ralink/MediaTek `MT7601U` (`ASIC 76010001`, `MAC 76010500`, `firmware mt7601u.bin`)
- **Kernel:** Linux `7.2` / `7.3` (`x86_64`)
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
- **No hardware DTIM broadcast/multicast PS buffering:** MT7601U over USB has no hardware TBTT/beacondone interrupt (`IEEE80211_HW_HOST_BROADCAST_PS_BUFFERING` is intentionally unset) and SRAM beaconing does not decrement `dtim_count` per TBTT. Unicast PS buffering works via `.set_tim`, while broadcast/multicast frames are transmitted immediately over EDCA (fine for typical home/lab hotspots; deeply sleeping clients may miss broadcast/multicast frames like ARP/MDNS).
- **2.4 GHz 1x1 (802.11n) only:** hardware limitation of MT7601U (~25–35 Mbps real-world throughput).
- **No concurrent AP + STA:** `interface combinations are not supported`; use the dongle either as an AP or as a managed client, not both simultaneously.
- Under heavy multi-client saturation, occasional `Error: send MCU cmd failed:-110` messages may appear in `dmesg` during background calibration; the driver recovers automatically without dropping clients.

## License
`GPL-2.0-only` — derived from Linux kernel `drivers/net/wireless/mediatek/mt7601u`. See [`LICENSE`](LICENSE).
