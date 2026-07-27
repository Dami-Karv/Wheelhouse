$ScriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$Root = Split-Path -Parent $ScriptDir

$cmakeBin = Join-Path $Root '.local-tools\cmake\cmake-3.31.6-windows-x86_64\bin'
$ninjaBin = Join-Path $Root '.local-tools\ninja'

$env:PATH = "$cmakeBin;$ninjaBin;$env:PATH"

Write-Host "PATH updated for this shell:"
Write-Host "  $cmakeBin"
Write-Host "  $ninjaBin"
