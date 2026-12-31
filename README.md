# mt7601u-ap-dkms

Modern out-of-tree Linux `mac80211` / `nl80211` **Access Point (AP)**, **concurrent AP + STA**, and **hardware DTIM broadcast/multicast PS buffering** support for **MediaTek / Ralink MT7601U** USB Wi-Fi adapters (`148f:7601` and compatible OEM IDs), packaged for **DKMS** based on Linux `v7.2` / `v7.3`.

## Upstream Status
Mainline `mt7601u` intentionally omits AP mode: the upstream AP patch series was [`Nacked-by`](https://lore.kernel.org/r/20261223084939.7beeee79@kernel.org) the `mt7601u` maintainer because MT7601U USB hardware has no hardware TBTT interrupt. This repository is maintained strictly as an **out-of-tree DKMS** package for home/lab AP and repeater use. See [`UPSTREAM.md`](UPSTREAM.md) for details.

## Why this exists
The mainline Linux `mt7601u` driver only exposes `STATION` (`managed`) and `monitor` modes, while legacy vendor forks (`RT2870AP`) do not use `mac80211`/`hostapd` and fail to compile on modern `6.x` / `7.x` kernels.

This repository patches the modern upstream `mt7601u` driver so standard `hostapd` + `dnsmasq` / `NetworkManager` work out of the box — including **concurrent AP + STA** (Wi-Fi repeater on one dongle) and **`mt76x02u`-style hardware-synced DTIM PS buffering**.

## What was changed vs mainline `mt7601u`
1. **TSF & STA fixes (`mac.c`, `main.c`)**:
   - Fix the missing `mt7601u_wr(dev, MT_BEACON_TIME_CFG, val)` write in `mt7601u_mac_config_tsf()`, select STA sync mode (`SYNC_MODE = 1`), clamp `beacon_int` to 4095 TU, guard `BSS_CHANGED_BEACON_INT` on a valid BSSID/interval, and ignore failed `~0U` USB reads.
   - Fix `mt7601u_set_key()` on `DISABLE_KEY` for group keys (`!msta`) so the hardware WCID key slot is cleared before resetting `wcid->hw_key_idx`.
2. **Multi-VIF AP / AP + STA / Quad-SSID (`init.c`, `mac.c`, `main.c`, `mt7601u.h`, `phy.c`, `tx.c`, `dma.c`)**:
   - Expose `BIT(NL80211_IFTYPE_AP)` and `wiphy->iface_combinations` allowing up to **4 interfaces** (`#{ managed } <= 2`, `#{ AP } <= 4`, `total <= 4`, `#channels <= 1`) — supporting `AP + STA`, Dual-SSID `AP + AP`, Triple-mode `AP + AP + STA`, or up to `4 AP` simultaneously with 8 derived local MAC addresses (`wiphy->addresses`).
   - Enable `MBSS_MODE = 3` (8 AP BSS `0..7` + 8 STA BSS `8..15`), `MT_MAC_BSSID_DW1_MBSS_LOCAL_BIT`, `MBEACON_N = 7`, `MT_MAC_APC_BSSID` for STA interfaces, 16-BSS shared key initialization (`MT_SKEY_MODE_BASE_0/1`), and WCID reservation for all 16 group WCIDs.
   - Skip STA-only `mt7601u_agc_tune()` in AP mode and synchronize `cal_work` before resetting BBP R66 to the sensitive AP baseline.
   - Set `MT_TXWI_FLAGS_TS` on outgoing Probe Response / Beacon frames, zero-allocate `dev->mon_wcid`, and keep unicast keyless SW-encrypted peers on their station WCID without TOCTOU races.
3. **Hardware-synced DTIM PS buffering (`init.c`, `mac.c`, `mcu.c`, `regs.h`, `debugfs.c`)**:
   - Enable `IEEE80211_HW_HOST_BROADCAST_PS_BUFFERING` using 5 × 1600-byte slots in the 8 KB beacon SRAM (`MT_BEACON_BASE` `0xc000..0xd900`) and `MT_BCN_BYPASS_MASK` (`0x108c`) slot gating using **LSB-first bit order** (`BIT(0) = slot 0 .. BIT(4) = slot 4`, verified on live MT7601U silicon as opposite to `mt76x02`'s MSB-first order).
   - Synchronize an `hrtimer` (`pre_tbtt_timer`, 12 ms lead window + 64-TBTT drift correction) to hardware `MT_TBTT_TIMER_CFG` (`0x1124`, verified on live MT7601U silicon to count down in **64 us / 1/16 TU** ticks rather than `mt76x02`'s 32 us ticks).
   - Upload fresh `ieee80211_beacon_get()` frames (with live `dtim_count`) and queued `ieee80211_get_buffered_bc()` frames via endian-safe `mt7601u_burst_write_raw()`, falling back to software GTK encryption (`-EOPNOTSUPP` for non-pairwise keys) so buffered bc/mc frames enter SRAM already encrypted.
   - Mask `MT_BCN_BYPASS_MASK = 0xffff` during scans and channel switches so AP beacons never leak off-channel.
   - Expose zero-spam diagnostics at `/sys/kernel/debug/ieee80211/phy*/mt7601u/ap_stat`.
4. **Hardware channel survey & ACS (`.get_survey` in `regs.h`, `mt7601u.h`, `init.c`, `mac.c`, `main.c`)**:
   - Enable the MT7601U hardware channel time counters (`MT_CH_TIME_CFG` `0x110c`, clear-on-read `MT_CH_IDLE` `0x1130` and `MT_CH_BUSY` `0x1134`, 1 us resolution) on `mt7601u_start()`, poll periodically in `mt7601u_mac_work()` to prevent 32-bit wraparound, pause/flush/reset across channel switches and off-channel scans, and expose `SURVEY_INFO_TIME`, `SURVEY_INFO_TIME_BUSY`, and `SURVEY_INFO_IN_USE` via `.get_survey`.
   - Enables `iw dev <iface> survey dump` and `hostapd` Automatic Channel Selection (`channel=acs_survey`).
5. **AP CSA, TX power control, and `hwmon` temperature sensor (`init.c`, `mac.c`, `phy.c`, `main.c`, `usb.c`)**:
   - Advertise `WIPHY_FLAG_HAS_CHANNEL_SWITCH` and `NL80211_FEATURE_AP_MODE_CHAN_WIDTH_CHANGE`, and complete Channel Switch Announcement countdowns inside `mt7601u_pre_tbtt_work()` (`ieee80211_beacon_cntdwn_is_complete()` -> `ieee80211_csa_finish()`) for seamless channel switches without disconnecting clients.
   - Implement `IEEE80211_CONF_CHANGE_POWER` and `.get_txpower`, scaling `MT_TX_ALC_CFG_0` safely within factory EEPROM `chan_pwr[]` limits (never overdriving the PA).
   - Register a `hwmon` thermal sensor (`mt7601u_phyX`, `temp1_input` in millidegrees C from the chip's calibrated temperature delta) for `sensors` / system monitors, with clean teardown in `mt7601u_disconnect()`, and advertise `available_antennas_tx/rx = 1`.

## Tested Hardware & Soak Verification
- **Adapter:** `148f:7601` Ralink/MediaTek `MT7601U` (`ASIC 76010001`, `MAC 76010500`, `firmware mt7601u.bin`)
- **Kernel:** Linux `7.2` / `7.3` (`x86_64`), compiled cleanly with `W=1`
- **47-hour live soak telemetry (`ap_stat`, 12 ms pre-TBTT window):**
  - `1,652,511 / 1,652,578` beacons written (`99.996%`), `tbtt_late_rollover` `0.021%`
  - `40,040` buffered DTIM broadcast/multicast frames delivered with `0` errors
  - `0` `MT_TBTT_TIMER_CFG` read errors
- **Channel survey verified:** `iw dev wlp0s20f0u5 scan ap-force` populates all 13 2.4 GHz channels with ~61–66 ms dwell `active time` and live `busy time` (37–44% on congested channels 1–2, 0–3% on idle channels 4–9, `[in use]` on operating channel 11).
- **Concurrent AP + STA verified:** `wlp0s20f0u5` (STA, 65 Mbps MCS 6, >10,000 packets) + `ap0` (WPA2-CCMP + DHCP + 0% loss ICMP ping) simultaneously on the same channel.
- **Dual-SSID (`AP + AP`) & WPA3-SAE verified:** two independent AP interfaces (`wlp0s20f0u5` + virtual `ap1`) running simultaneously on the same channel with WPA3-SAE (`EAPOL-4WAY-HS-COMPLETED`, `ieee80211w=1`) and split VPN / direct routing.
- **TX power & `hwmon` verified:** `iw phy <phy> set txpower fixed 1000 / 500 / auto` scales `MT_TX_ALC_CFG_0` (`0x05` / `0x02` / `0x09`); `hwmon` reports live chip die temperature (`mt7601u_phy12: 52.3 °C`).

## Installation (DKMS)

Prerequisites: kernel headers matching your running kernel (`linux-headers`), `dkms`, `base-devel`.

```bash
git clone https://github.com/veltoscore/mt7601u-ap-dkms.git
cd mt7601u-ap-dkms

sudo mkdir -p /usr/src/mt7601u-ap-0.5.1
sudo cp -a src/* /usr/src/mt7601u-ap-0.5.1/
sudo sed -i 's/^PACKAGE_VERSION=.*/PACKAGE_VERSION="0.5.1"/' /usr/src/mt7601u-ap-0.5.1/dkms.conf

sudo dkms add -m mt7601u-ap -v 0.5.1
sudo dkms build -m mt7601u-ap -v 0.5.1
sudo dkms install -m mt7601u-ap -v 0.5.1 --force
sudo depmod -a

sudo ip link set <wlan_iface> down 2>/dev/null || true
sudo rmmod mt7601u 2>/dev/null || true
sudo modprobe mt7601u
```

Verify AP & multi-VIF capability:
```bash
iw list | grep -A 6 "valid interface combinations"
# Should include:
#   * #{ managed } <= 2, #{ AP } <= 4,
#     total <= 4, #channels <= 1, STA/AP BI must match
```

Check live AP/DTIM telemetry, channel survey, and chip temperature:
```bash
sudo sh -c 'cat /sys/kernel/debug/ieee80211/phy*/mt7601u/ap_stat'
iw dev <wlan_iface> survey dump
sensors | grep -A 3 mt7601u
```

### Arch Linux (PKGBUILD)
```bash
cd pkgbuild
makepkg -si
```

## Example `hostapd.conf` (WPA2 / WPA3-SAE)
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
wpa_key_mgmt=SAE WPA-PSK
rsn_pairwise=CCMP
ieee80211w=1
sae_pwe=2
```
*(Tip: set your AP interface unmanaged in NetworkManager before starting `hostapd`, otherwise background scans or MAC randomization will interfere with AP mode. For pure WPA2, set `wpa_key_mgmt=WPA-PSK` and omit `ieee80211w`/`sae_pwe`.)*

### Dual-SSID (`AP + AP`, e.g. VPN + Direct)
With `v0.4.0` you can run a second independent AP on the same channel (for example, primary AP routed through VPN and `ap1` routed directly to WAN via policy routing):
```bash
sudo iw dev wlp0s20f0u5 interface add ap1 type __ap
nmcli dev set ap1 managed no
sudo ip link set ap1 down
sudo ip link set ap1 address 6e:xx:xx:xx:xx:xx
```
Assign a separate subnet (e.g. `10.43.0.1/24`), run a second `hostapd` on the exact same `channel=` as the primary AP, and bind `dnsmasq --interface=ap1 --bind-dynamic --port=0`.

### Concurrent AP + STA Quick Notes
1. Connect the primary STA interface (`wlp0s20f0u5`) to a 2.4 GHz network and check its channel (`iw dev wlp0s20f0u5 info | grep channel`).
2. Create a virtual AP interface, mark it unmanaged in NetworkManager immediately, and give it the derived local MAC (bit 1 of byte 0 set, e.g. `6c:...` -> `6e:...`):
   ```bash
   sudo iw dev wlp0s20f0u5 interface add ap0 type __ap
   nmcli dev set ap0 managed no
   sudo ip link set ap0 down
   sudo ip link set ap0 address 6e:xx:xx:xx:xx:xx
   ```
3. Start `hostapd` on `ap0` using the **exact same `channel=`** (and matching `beacon_int`) as the STA connection.

### Resuming AP After System Suspend
Linux `cfg80211` stops all AP interfaces in `wiphy_suspend()` before deep sleep (`cfg80211_leave_all()` -> `cfg80211_stop_ap()`). To automatically bring `hostapd` back up after resume, install a `systemd-sleep` hook (e.g. `/usr/lib/systemd/system-sleep/mt7601u-ap-resume`) that runs `systemctl restart <your-hostapd-service>` on `post` if the service is active.

## Uninstall / Revert to Stock Driver
```bash
sudo dkms remove mt7601u-ap/0.5.1 --all
sudo rm -rf /usr/src/mt7601u-ap-0.5.1
sudo depmod -a
sudo rmmod mt7601u && sudo modprobe mt7601u
```

## Known Limitations
- **2.4 GHz 1x1 (802.11n) only:** hardware limitation of MT7601U (~25–35 Mbps real-world throughput).
- **Single-channel AP + STA:** concurrent AP and STA (or 2 APs) must share the same 2.4 GHz channel and beacon interval.
- **USB pre-TBTT jitter:** because MT7601U USB has no hardware TBTT IRQ, DTIM scheduling relies on an `hrtimer` synced to `MT_TBTT_TIMER_CFG` (12 ms lead window). Under heavy USB saturation or background calibration, occasional `Error: send MCU cmd failed:-110` warnings may appear in `dmesg`; the driver recovers automatically without dropping clients.

## License
`GPL-2.0-only` — derived from Linux kernel `drivers/net/wireless/mediatek/mt7601u`. See [`LICENSE`](LICENSE).
