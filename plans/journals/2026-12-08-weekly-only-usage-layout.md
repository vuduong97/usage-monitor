---
title: "Weekly-only plans: This week + the model-scoped limit (fwSeq 10, style API 3)"
date: 2026-12-08
summary: "Max Ultra lost its 5-hour window (five_hour: null); the app fell back to the Enterprise 'Spending 0%' screen. App, firmware and all 46 style packs now show 'This week' + the highest weekly_scoped limit (Fable)."
---

# Weekly-only plans: This week + the model-scoped limit

## What happened
From 2026-12 the owner's Claude Max "Ultra" plan has no 5-hour window: `/api/oauth/usage` returns
`five_hour: null`, `seven_day` (27 %), and `limits[]` with `weekly_all` and a `weekly_scoped`
limit for one model (Fable, 0 %, `weekly_scoped_shares` allowance 50 %). The app treated the
missing window as "not applicable", fell back to the rate-limit headers (Haiku probe), and sent
`acct: "ent"`: the clock showed the Enterprise "Spending 0%" screen.

## Changes
- **App** (`clawd-usage/src/oauth.rs`): no `five_hour` but `seven_day.utilization` -> the weekly
  payload: `s/sr` and `w/wr` both carry the week (old clocks show the right number on both
  cards), plus `lay: "wk"`, `w2 w2r l2 w2cap` from the most used `weekly_scoped` limit
  (`percent_precise`). `l2` is ASCII letters/digits/space/`-`, at most 6 characters, from
  `scope.model.display_name` ("Model" when empty). No Haiku probe when the week is known. Status
  from `group == "weekly"` limits. Accounts with `five_hour` keep the old payload byte for byte.
- **Contracts/pet/tray**: `PAYLOAD_KEYS` gains the five keys; the low-usage pet line says
  "Week N%"; the tray popover shows "Tuần" + the model row.
- **Firmware** (fwSeq 10, `STYLE_API` 3): parses the new keys; the classic screen draws "This
  week" + the model card ("Up to 50% - Fri 18:00"), or "Week elapsed" with pace when there is no
  scoped limit. Style packs get the data remapped (slot 1 = week over 10,080 min, slot 2 = the
  model limit or the week elapsed), a `wk` condition (bit 11) and a `{l2}` token (13).
  `/api/heap` and `/api/style` name the installed pack from `/style.pak`'s header before the
  usage screen attaches it (`styleStorePeek`).
- **Packs** (`style_pack.js`): `Style.text()` twins every label naming a window (`!wk` original,
  `wk` twin from `weeklyLabel()`); per-pack `weekly` overrides (text, dx/dy, hide) for the narrow
  ones (ambercrt, biossetup, c64, eggpet, hifivfd, hiscore, jrpgstatus, monitor, scope, sonar,
  synth, zxspec, ink). `MAX_PACK` 20 -> 22 KB (tufte 21,168 B with the `{l2}` glyphs).
- **Settings**: a note on the Update tab and the gallery when the payload is `lay: "wk"` and the
  clock is older than fwSeq 10; neutral style descriptions; `preview.js` draws the weekly cards.
- **Docs**: PROTOCOL.md (keys, example), STYLE_PACK.md (weekly layout, `wk`, `{l2}`, API 3,
  22 KB), README.

## Bugs found on the real clock
1. **All packs vanished from the app.** `clawd-firmware::STYLE_MAX` was still 20,480 B; one pack
   over it makes `load_styles` drop the whole set, so the update offered no packs and never
   re-sent the clock's. Now 22,528 B, plus a test that loads `clock/firmware/styles` itself.
2. **The old pack stayed after the OTA.** `refresh_style` read the pack id from `/api/heap`, but
   a clock that boots on the desk screen attaches its pack only when the usage screen starts:
   `style: ""`, so the refresh thought "classic" and stopped. Fixed in the firmware (peek the file
   header) and in the app (fall back to the pack shown before the install; log and retry each
   step, 3 tries 3 s apart). Without it an updated clock would label the week "5H".

## Evidence
- Renderer: with a 5-hour payload all 46 packs and the classic screen are pixel-identical to HEAD;
  weekly renders checked by eye (`.pi/tmp/shots/`).
- Clock 10.97.40.175, three OTA rounds from fwSeq 9 + the old monitor pack (crc 3ccdd522) via
  Settings > Cập nhật firmware; last round: fwSeq 10, styleApi 3, `style refresh: sent monitor
  (3ccdd522 -> e1fd8cf1)`, minHeap 23,080. Payload `{"s":29,...,"lay":"wk","w2":0,"l2":"Fable",
  "w2cap":50,"acct":"pro"}`; no "rate-limit headers" line since the new app.
- After boot the loop peaks at ~2 s while desk.pak is checksummed, then ~115 ms (same as fwSeq 9).
- `cargo fmt/clippy/test` (usage, contracts, events, firmware, app, e2e), firmware host test,
  `smoke_renderer.sh`, `publish_packs.py` (api 3, 46 packs), `bundle_firmware.py --check`,
  `verify.js` PASS. Firmware 503,127 B flash, 56.4 % RAM.

## Decisions
- One payload for every clock (legacy slots + new keys), not a payload per firmware version.
- The firmware remaps, the packs only relabel: no pack geometry changed.
- Day names in `{sr@}` / `{out}` were tried and dropped: they cost font glyphs in every pack.

## Open
- `pusher.rs` tests failed 8/10 once in a background run, then passed three times: flaky.
- Remote packs go to `packs-api3`; installed 0.2.2 apps keep reading `packs-api2`.
