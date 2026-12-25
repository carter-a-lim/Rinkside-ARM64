# Host regression for the portable iOS touch gesture recogniser
# (shared/input/touch_controls.cpp). No game, GPU, audio or device needed.
param([string]$Out = "$PSScriptRoot/../../out/touch-controls")
$ErrorActionPreference = 'Stop'
New-Item -ItemType Directory -Force -Path $Out | Out-Null
$Out = (Resolve-Path -LiteralPath $Out).Path
$vcvarsCandidates = @(
    'C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvarsarm64.bat',
    'C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat',
    'C:\Program Files\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat',
    'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat',
    'C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvarsarm64.bat'
)
$vcvars = $vcvarsCandidates | Where-Object { Test-Path -LiteralPath $_ } | Select-Object -First 1
if (!$vcvars) { throw 'Requires Visual Studio 2022 C++ Build Tools' }
$root = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '../..')).Path
$source = Join-Path $PSScriptRoot 'test_touch_controls.cpp'
$impl = Join-Path $root 'shared/input/touch_controls.cpp'
$exe = Join-Path $Out 'touch-controls.exe'
$obj = Join-Path $Out 'touch-controls.obj'
$objImpl = Join-Path $Out 'touch_controls.obj'
$savedCompilerPath = $env:Path
try {
    # Some developer PATH entries contain stray quotes that break vcvars64.cmd.
    $env:Path = $env:Path.Replace('"', '')
    & "$env:SystemRoot/System32/cmd.exe" /d /c "call `"$vcvars`" >nul && cl /nologo /EHsc /std:c++17 /Od /I `"$root`" `"$source`" `"$impl`" /Fe:`"$exe`" /Fo:`"$Out\\`"" 2>&1 | Tee-Object -FilePath (Join-Path $Out 'compile.txt')
} finally {
    $env:Path = $savedCompilerPath
}
if ($LASTEXITCODE -ne 0) { throw 'Touch controls test compilation failed' }
& $exe 2>&1 | Tee-Object -FilePath (Join-Path $Out 'result.txt')
if ($LASTEXITCODE -ne 0) { throw 'Touch controls regression failed' }
