$ErrorActionPreference = 'Stop'
$ScriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$Root = Split-Path -Parent $ScriptDir
$Emu = Join-Path $Root 'emulator'
$Build = Join-Path $Emu 'build'

$cmake = Join-Path $Root '.local-tools\cmake\cmake-3.31.6-windows-x86_64\bin\cmake.exe'
$ninjaDir = Join-Path $Root '.local-tools\ninja'
$zig = Join-Path $Root '.local-tools\zig\zig-windows-x86_64-0.13.0\zig.exe'

$env:PATH = "$ninjaDir;$env:PATH"

& $cmake -S $Emu -B $Build -G Ninja `
  "-DCMAKE_BUILD_TYPE=Debug" `
  "-DCMAKE_CXX_COMPILER=$zig" `
  "-DCMAKE_CXX_COMPILER_ARG1=c++"
if ($LASTEXITCODE -ne 0) { throw "CMake configure failed with exit code $LASTEXITCODE" }

& $cmake --build $Build
if ($LASTEXITCODE -ne 0) { throw "Build failed with exit code $LASTEXITCODE" }

Write-Host "Build complete. Run:"
Write-Host "  $Build\ipodemu.exe"
