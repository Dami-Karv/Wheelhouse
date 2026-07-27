param(
  [string]$Rom = "assets/rom/rom.bin",
  [string]$Firmware = "assets/firmware/firmware.bin",
  [string]$Disk = "assets/storage/disk.img",
  [ValidateSet("cli", "win32")]
  [string]$Frontend = "cli",
  [string]$ReplayFile = "input_replay.txt",
  [string]$StateFile = "save_state.bin",
  [string]$FsRoot = "assets/emulated_fs",
  [string]$CompatManifest = "",
  [int]$CompatSteps = 10000,
  [switch]$RunCompatTests,
  [switch]$IngestOnly,
  [string[]]$IngestIpg
)

$ErrorActionPreference = 'Stop'
$ScriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$Root = Split-Path -Parent $ScriptDir
$Exe = Join-Path $Root 'emulator\build\ipodemu.exe'

if (!(Test-Path $Exe)) {
  throw "Executable not found: $Exe. Run tools/build.ps1 first."
}

$args = @(
  '--rom', $Rom,
  '--firmware', $Firmware,
  '--disk', $Disk,
  '--frontend', $Frontend,
  '--replay-file', $ReplayFile,
  '--state-file', $StateFile,
  '--fs-root', $FsRoot,
  '--compat-steps', "$CompatSteps"
)

if ($CompatManifest -ne '') {
  $args += @('--compat-manifest', $CompatManifest)
}

if ($RunCompatTests) {
  $args += '--run-compat-tests'
}

if ($IngestOnly) {
  $args += '--ingest-only'
}

foreach ($ipg in $IngestIpg) {
  $args += @('--ingest-ipg', $ipg)
}

& $Exe @args
