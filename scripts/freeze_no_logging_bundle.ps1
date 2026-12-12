[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$runtime = Join-Path $repo 'dist/CustomAndroidEmulator'
$launcherSource = Join-Path $repo 'build_no_logging/launcher/launcher.exe'
$qemuSource = 'Z:/Projects/CustomAndroidQEMU/build_no_logging/qemu-system-aarch64.exe'
$externalRoot = 'Z:/AndroidEmulator/executables'
$target = Join-Path $externalRoot 'no-logging'
$staging = Join-Path $externalRoot '.no-logging-freeze-staging'
$mingwBin = 'C:/msys64/mingw64/bin'
$windeployqt = Join-Path $mingwBin 'windeployqt.exe'
$qemuBinSource = Join-Path $runtime 'runtime/qemu/bin'

foreach ($processName in @('CustomAndroidEmulator', 'qemu-system-aarch64')) {
    if (Get-Process -Name $processName -ErrorAction SilentlyContinue) {
        throw "Close '$processName' before freezing the no-logging bundle."
    }
}
if (-not (Test-Path -LiteralPath $runtime -PathType Container) -or
    -not (Test-Path -LiteralPath (Join-Path $runtime 'runtime_assets.json') -PathType Leaf)) {
    throw "The validated runtime package is missing: $runtime"
}
if (-not (Test-Path -LiteralPath $launcherSource -PathType Leaf)) {
    throw "The no-logging launcher build is missing: $launcherSource"
}
if (-not (Test-Path -LiteralPath $qemuSource -PathType Leaf)) {
    throw "The no-trace QEMU build is missing: $qemuSource"
}
if (Test-Path -LiteralPath (Join-Path $target 'FROZEN_NO_UPDATES.txt')) {
    throw 'The no-logging bundle is already frozen; refusing to update it.'
}
if (Test-Path -LiteralPath $staging) {
    throw "Preserving existing staging directory; inspect it before retrying: $staging"
}
$existingFiles = @(Get-ChildItem -LiteralPath $target -Force -ErrorAction SilentlyContinue)
if ($existingFiles.Count -gt 1 -or
    ($existingFiles.Count -eq 1 -and
     ($existingFiles[0].PSIsContainer -or
      $existingFiles[0].Name -ne 'CustomAndroidEmulator.exe'))) {
    throw "The existing no-logging directory has unexpected content: $target"
}

New-Item -ItemType Directory -Path $staging | Out-Null
try {
    $launcher = Join-Path $staging 'CustomAndroidEmulator.exe'
    Copy-Item -LiteralPath $launcherSource -Destination $launcher
    & $windeployqt --qtpaths (Join-Path $mingwBin 'qtpaths6.exe') `
        --compiler-runtime --no-translations $launcher
    if ($LASTEXITCODE -ne 0) { throw 'Qt runtime deployment failed for the frozen launcher.' }

    $qemuBin = Join-Path $staging 'runtime/qemu/bin'
    New-Item -ItemType Directory -Path $qemuBin -Force | Out-Null
    Copy-Item -Path (Join-Path $qemuBinSource '*') -Destination $qemuBin -Recurse -Force
    $frozenQemu = Join-Path $qemuBin 'qemu-system-aarch64.exe'
    Copy-Item -LiteralPath $qemuSource -Destination $frozenQemu -Force
    $targetQemuBin = Join-Path $target 'runtime/qemu/bin'
    $targetQemu = Join-Path $targetQemuBin 'qemu-system-aarch64.exe'

    $manifestPath = Join-Path $staging 'runtime_assets.json'
    $manifest = Get-Content -LiteralPath (Join-Path $runtime 'runtime_assets.json') -Raw |
        ConvertFrom-Json
    $manifest.assets.qemu.path = $targetQemu.Replace('\', '/')
    $manifest.assets.qemu.sha256 = (Get-FileHash -LiteralPath $frozenQemu -Algorithm SHA256).Hash
    $manifest.assets.qemu.purpose = 'Frozen QEMU build with the nop trace backend'
    $manifest.assets.qemu_dll_directory.path = $targetQemuBin.Replace('\', '/')
    $manifest.assets.qemu_img.path = (Join-Path $targetQemuBin 'qemu-img.exe').Replace('\', '/')
    $manifest.assets.qemu_img.sha256 = (Get-FileHash -LiteralPath (Join-Path $qemuBin 'qemu-img.exe') -Algorithm SHA256).Hash
    $encoding = [Text.UTF8Encoding]::new($false)
    [IO.File]::WriteAllText($manifestPath, ($manifest | ConvertTo-Json -Depth 8), $encoding)

    $env:PATH = "$qemuBin;$env:PATH"
    & $frozenQemu --version | Out-Null
    if ($LASTEXITCODE -ne 0) { throw 'The frozen no-trace QEMU failed its version check.' }

    $emulatorCommit = (& git -C $repo rev-parse HEAD).Trim()
    $qemuCommit = (& git -C 'Z:/Projects/CustomAndroidQEMU' rev-parse HEAD).Trim()
    $marker = @"
Frozen no-logging emulator bundle.
This folder is intentionally excluded from routine launcher deployment.
Launcher SHA256: $((Get-FileHash -LiteralPath $launcher -Algorithm SHA256).Hash)
QEMU SHA256: $((Get-FileHash -LiteralPath $frozenQemu -Algorithm SHA256).Hash)
Emulator source commit: $emulatorCommit
QEMU source commit: $qemuCommit
Frozen at UTC: $([DateTime]::UtcNow.ToString('o'))
Trace backend: nop
"@
    [IO.File]::WriteAllText((Join-Path $staging 'FROZEN_NO_UPDATES.txt'), $marker, $encoding)

    New-Item -ItemType Directory -Path $target -Force | Out-Null
    Copy-Item -Path (Join-Path $staging '*') -Destination $target -Recurse -Force
    if ((Get-FileHash -LiteralPath (Join-Path $target 'CustomAndroidEmulator.exe') -Algorithm SHA256).Hash -ne
        (Get-FileHash -LiteralPath $launcher -Algorithm SHA256).Hash) {
        throw 'Frozen launcher verification failed after copying.'
    }
    if ((Get-FileHash -LiteralPath (Join-Path $target 'runtime/qemu/bin/qemu-system-aarch64.exe') -Algorithm SHA256).Hash -ne
        (Get-FileHash -LiteralPath $frozenQemu -Algorithm SHA256).Hash) {
        throw 'Frozen QEMU verification failed after copying.'
    }

    Write-Output "Frozen no-logging launcher: $(Join-Path $target 'CustomAndroidEmulator.exe')"
    Write-Output "Frozen no-trace QEMU: $(Join-Path $target 'runtime/qemu/bin/qemu-system-aarch64.exe')"
    Write-Output "Runtime assets and ROMs: $runtime"
} finally {
    if (Test-Path -LiteralPath $staging) {
        $resolvedStaging = (Resolve-Path -LiteralPath $staging).Path
        $resolvedRoot = (Resolve-Path -LiteralPath $externalRoot).Path
        if (-not $resolvedStaging.StartsWith($resolvedRoot + '\', [StringComparison]::OrdinalIgnoreCase)) {
            throw "Refusing to clean staging outside executable directory: $resolvedStaging"
        }
        Remove-Item -LiteralPath $resolvedStaging -Recurse -Force
    }
}
