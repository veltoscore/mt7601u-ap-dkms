# Submitting Upstream to Linux `wireless-next`

The `patches/` directory contains a clean, bisectable 2-patch `wireless-next` v3 series formatted against Linux `wireless-next` (`drivers/net/wireless/mediatek/mt7601u/`):

1. [`patches/0000-cover-letter.patch`](patches/0000-cover-letter.patch) — v3 series overview, changelog, & hardware test report.
2. [`patches/0001-wifi-mt7601u-write-MT_BEACON_TIME_CFG-on-TSF-enable.patch`](patches/0001-wifi-mt7601u-write-MT_BEACON_TIME_CFG-on-TSF-enable.patch) — standalone bugfix (`Fixes: c869f77d6abb ("add mt7601u driver")`) adding the missing `MT_BEACON_TIME_CFG` register write, STA `SYNC_MODE = 1`, 4095 TU clamping, `~0U` read guard, and unassociated STA `BSS_CHANGED_BEACON_INT` guard.
3. [`patches/0002-wifi-mt7601u-add-Access-Point-AP-mode-support.patch`](patches/0002-wifi-mt7601u-add-Access-Point-AP-mode-support.patch) — single-VIF `NL80211_IFTYPE_AP` implementation (`.set_tim`, endian-safe raw SRAM write, AP BSSID, Probe Response TSF, `AP_VLAN` SW-crypto routing).

## Verification Checklist
- Both Patch 1/2 (standalone) and Patch 2/2 compile with **0 errors and 0 warnings** under `W=1`.
- Checked with official Linux kernel `scripts/checkpatch.pl --strict` (**0 errors, 0 checks**; only the expected `--no-tree` notice on commit hash lookup outside a full kernel git tree).

## Maintainers & Mailing List (`MAINTAINERS`)
- **Maintainer (`To:`):** `Jakub Kicinski <kuba@kernel.org>`
- **Wireless Maintainer (`Cc:`):** `Johannes Berg <johannes@sipsolutions.net>`
- **List (`Cc:`):** `linux-wireless@vger.kernel.org`
- **Kernel List (`Cc:`):** `linux-kernel@vger.kernel.org`

## Option 1: Sending with `b4` Web Relay (no SMTP required)
Ideal when using webmail providers without direct SMTP (such as Proton Mail Free):

```bash
git clone --depth=50 https://git.kernel.org/pub/scm/linux/kernel/git/wireless/wireless-next.git
cd wireless-next
b4 prep -n mt7601u-ap-mode
git am /path/to/mt7601u-ap-dkms/patches/0001-*.patch \
       /path/to/mt7601u-ap-dkms/patches/0002-*.patch

# Verify in full kernel tree
./scripts/checkpatch.pl --strict HEAD~2..HEAD
b4 prep --auto-to-cc

# Register web-relay token once, then dry-run before sending
b4 send --web-auth-new
b4 send --dry-run -o /tmp/b4-out
b4 send
```

## Option 2: Sending with `git send-email` (SMTP)
Always inspect headers with `--dry-run` first:

```bash
git send-email --dry-run \
  --to="Jakub Kicinski <kuba@kernel.org>" \
  --cc="Johannes Berg <johannes@sipsolutions.net>" \
  --cc="linux-wireless@vger.kernel.org" \
  --cc="linux-kernel@vger.kernel.org" \
  patches/0000-cover-letter.patch \
  patches/0001-wifi-mt7601u-write-MT_BEACON_TIME_CFG-on-TSF-enable.patch \
  patches/0002-wifi-mt7601u-add-Access-Point-AP-mode-support.patch
```
