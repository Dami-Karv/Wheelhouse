# Target Firmware Policy

Date locked: 2026-04-11

## Decision

Primary target firmware is **Apple retail iPod Video 5G/5.5G OF** on **PP5022**.

Rockbox and iPodLoader2 remain useful for hardware bring-up and reference behavior, but they are **not** the success-path firmware for clickwheel game execution.

## Why this is locked

1. Real commercial clickwheel `.ipg` titles were designed for Apple's runtime path.
2. Reaching Rockbox menu or iPodLoader2 handoff does not prove game-launch capability.
3. Device-model priorities change significantly depending on firmware family, so an explicit target avoids mixed-map drift.

## Scope impact

In scope:
- PP5022-oriented memory map and MMIO modeling sufficient for Apple OF boot/menu/game-launch path.
- Compatibility checkpoints aligned to Apple OF progress (not "any trap happened").
- Disk/IDE behavior and filesystem shape expected by Apple OF launch flow.

Out of scope for now:
- Claiming `.ipg` ingestion equals runnable game support.
- Treating Rockbox boot as a proxy for clickwheel game readiness.

## Legal / assets

This project uses only user-provided, legally obtained firmware/ROM/disk assets.
No proprietary assets are committed to the repository.

## Engineering rules derived from this policy

1. New MMIO work is prioritized by Apple OF traces first.
2. Compatibility runner must fail on CPU traps.
3. "Checkpoint reached" requires concrete runtime evidence (PC/LCD milestones), not trap occurrence.
4. Hybrid SoC map additions (S5L-era aliases) are temporary diagnostics unless justified for the PP5022 target path.

