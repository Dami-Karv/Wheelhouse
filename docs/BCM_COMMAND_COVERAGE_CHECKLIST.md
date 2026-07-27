# BCM2722 Command Coverage Checklist

Last updated: 2026-04-11

Trace source:
- `downloads/firmware/blessed_apple_of_5g/mmio_trace.log`

Trace-derived baseline:
- MMIO hits in BCM window (`0x30000000..0x300FFFFF`): **0**
- Observed BCM command writes (`BCMA_COMMAND @ 0x1F8`): **none**

Interpretation:
- Current blessed boot does not yet reach the BCM command path.
- Command coverage is therefore tracked as "implemented in emulator" vs "seen in blessed trace".

## Checklist

| Command | Value | Implemented | Seen in Blessed Trace | Notes |
|---|---:|---|---|---|
| LCD update | `0xFFFF0000` | yes | no | `BCM_CMD(0)` path exists in `bcm2722_lcd.cpp` |
| LCD rect update | `0xFFFA0005` | yes | no | `BCM_CMD(5)` path exists in `bcm2722_lcd.cpp` |
| Panel/power init sequence | unknown (trace TBD) | no | no | Add once traces reach BCM window |
| Window/stride setup | unknown (trace TBD) | no | no | Add after capturing OF menu render trace |
| Palette/gamma path | unknown (trace TBD) | no | no | Add only if command appears in real traces |
| Sleep/wake/display-on | unknown (trace TBD) | no | no | Needed for long-run stability |

## Next capture steps

1. Close MMIO tickets MMIO-001 and MMIO-002 so boot exits early vector/bridge loops.
2. Re-run blessed trace with `--mmio-trace` and verify first `0x300xxxxx` access appears.
3. Promote newly observed BCM commands into this checklist and implement in first-seen order.
