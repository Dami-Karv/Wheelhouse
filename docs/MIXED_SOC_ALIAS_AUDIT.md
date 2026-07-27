# Mixed SoC Alias Audit

Date: 2026-04-11

Goal: keep PP5022 default runtime profile clean, and gate mixed-family memory aliases behind explicit opt-in.

## Audited Aliases

1. `kS5lRamAliasBase` / `kS5lRamAliasSize` (`0x22000000` range)
- Origin: S5L8702-class bring-up traces.
- PP5022 default policy: not justified as always-on.
- Action: gated behind `BootConfig.enable_mixed_soc_aliases`.

2. `kSdramBankAliasBase` / `kSdramBankAliasSize` (`0x12000000..0x15FFFFFF`)
- Origin: Rockbox-style SDRAM command-alias writes used in mixed bring-up flows.
- PP5022 default policy: not required for strict Apple-OF profile by default.
- Action: gated behind `BootConfig.enable_mixed_soc_aliases`.

## Runtime Behavior

Default:
- Mixed aliases are OFF.

Opt-in:
- Enable via CLI: `--enable-mixed-soc-aliases`.
- Intended for diagnostic/bring-up scenarios, not the default PP5022 Apple-OF policy path.

