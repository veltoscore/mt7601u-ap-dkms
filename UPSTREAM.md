# Upstream Status (Archived — Out-of-Tree Only)

AP mode support for `mt7601u` was submitted (`v1`–`v4`) to `linux-wireless` and **explicitly rejected (`Nacked-by`)** by the `mt7601u` maintainer, Jakub Kicinski:

- **Maintainer Nack (v3):** https://lore.kernel.org/r/20261223084939.7beeee79@kernel.org
- **v4 submission & withdrawal:** https://lore.kernel.org/linux-wireless/20261224-mt7601u-ap-mode-v4-0-737ce73381dd@proton.me/

## Why AP Mode Remains Out-of-Tree
Mainline `mt7601u` intentionally leaves out `NL80211_IFTYPE_AP` because USB MT7601U chips lack a hardware TBTT interrupt and are not intended by the maintainer for upstream AP support.

**Do not re-submit AP mode patches for `mt7601u` to `linux-wireless`.**

## Archived Patch Snapshot
The [`patches/`](patches/) directory is kept strictly as a historical archive of the `v4` single-VIF series formatted against Linux `wireless-next`. Subsequent out-of-tree features and fixes (`v0.3.0`: concurrent AP + STA, `MT_TBTT_TIMER_CFG` 64 us `hrtimer` + `MT_BCN_BYPASS_MASK` DTIM PS buffering, `debugfs` `ap_stat`; `v0.4.0`: hardware channel survey `.get_survey` and LSB-first `MT_BCN_BYPASS_MASK` fix; `v0.5.0`: 4-VIF combinations, AP CSA, TX power control, and `hwmon` temperature sensor) live directly in [`src/`](src/). Note: the standalone `.get_survey` patch is independent of AP mode and is maintained separately against `wireless-next`.
