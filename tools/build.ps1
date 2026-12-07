$ErrorActionPreference = 'Stop'
$ScriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$Root = Split-Path -Parent $ScriptDir
$Emu = Join-Path $Root 'emulator'
$Build = Join-Path $Emu 'build'

$bundledCmake = Join-Path $Root '.local-tools\cmake\cmake-3.31.6-windows-x86_64\bin\cmake.exe'
$bundledNinjaDir = Join-Path $Root '.local-tools\ninja'
$bundledZig = Join-Path $Root '.local-tools\zig\zig-windows-x86_64-0.13.0\zig.exe'

if (Test-Path -LiteralPath $bundledCmake) {
  $cmake = $bundledCmake
} else {
  $cmake = (Get-Command cmake -ErrorAction Stop).Source
}

if (Test-Path -LiteralPath $bundledNinjaDir) {
  $env:PATH = "$bundledNinjaDir;$env:PATH"
}

$configureArgs = @('-S', $Emu, '-B', $Build, '-G', 'Ninja', '-DCMAKE_BUILD_TYPE=Debug')
if (Test-Path -LiteralPath $bundledZig) {
  $configureArgs += "-DCMAKE_CXX_COMPILER=$bundledZig"
  $configureArgs += '-DCMAKE_CXX_COMPILER_ARG1=c++'
}

& $cmake @configureArgs
if ($LASTEXITCODE -ne 0) { throw "CMake configure failed with exit code $LASTEXITCODE" }

& $cmake --build $Build
if ($LASTEXITCODE -ne 0) { throw "Build failed with exit code $LASTEXITCODE" }

Write-Host "Build complete. Run:"
Write-Host "  $Build\ipodemu.exe"
