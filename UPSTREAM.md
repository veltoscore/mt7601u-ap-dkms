# Upstream Status (Archived — Out-of-Tree Only)

AP mode support for `mt7601u` was submitted (`v1`–`v4`) to `linux-wireless` and **explicitly rejected (`Nacked-by`)** by the `mt7601u` maintainer, Jakub Kicinski:

- **Maintainer Nack (v3):** https://lore.kernel.org/r/20261223084939.7beeee79@kernel.org
- **v4 submission & withdrawal:** https://lore.kernel.org/linux-wireless/20261224-mt7601u-ap-mode-v4-0-737ce73381dd@proton.me/

## Why AP Mode Is Not Accepted Upstream
MT7601U over USB lacks a hardware TBTT / beacondone interrupt needed to release buffered broadcast/multicast frames deterministically after a DTIM beacon, and its SRAM beacon engine does not decrement `dtim_count` per TBTT. Mainline `mt7601u` intentionally leaves out `NL80211_IFTYPE_AP` because these USB chips cannot satisfy full AP power-save broadcast/multicast semantics.

**Do not re-submit AP mode patches for `mt7601u` to `linux-wireless`.**

## Archived Patch Snapshot
The [`patches/`](patches/) directory is kept strictly as a historical archive of the `v4` series formatted against Linux `wireless-next`. Subsequent out-of-tree fixes (such as `cal_work` synchronization on AP start, single-retry torn-beacon protection, and the `mt7601u_set_key()` group-key clear fix) live directly in [`src/`](src/).
