[CmdletBinding()]
param(
    [switch]$SkipTests
)

$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$dist = Join-Path $repo 'dist'
$stable = Join-Path $dist 'CustomAndroidEmulator'
$candidate = Join-Path $dist '.candidate-CustomAndroidEmulator'
$backup = Join-Path $dist ('CustomAndroidEmulator.rollback-' + (Get-Date -Format 'yyyyMMdd-HHmmss'))
$externalRoot = 'Z:/AndroidEmulator/executables'
$noLoggingBuild = Join-Path $repo 'build_no_logging'
$storageRoot = 'Z:/AndroidEmulator/data'
$qemuRoot = 'Z:/Projects/CustomAndroidQEMU/build_pgo'
$qemuSource = Join-Path $qemuRoot 'qemu-system-aarch64.exe'
$qemuExpected = 'EA4E6F9EF23419C45DE60D6CF9EAB063B8A8528E3AF2A2D4B67278B2364C436E'
$romSource = Join-Path $repo 'build/launcher/roms/PixelExperience_violet-13.0-20240127-0711-OFFICIAL'
$bootAssets = 'Z:/Projects/qemu_work/boot_assets/phase813_optimized'
$bootAssetHashes = @{
    'kernel_virtio_gpu.img' = '10C387ACE98FC7AE734A6C1A1FFBB8D991C2E4263EA98A8698818F4776477052'
    'boot_ramdisk_phase813_optimized.gz' = '5825D1FE59B6D237337373152E99A8CD00FD2CB60A4B244334D1E3E91B026C36'
    'virt_virtio_gpu_4core.dtb' = '9B3D08A415D82B793E9CF459143EE245A559D9DDF2F1F0134E970FB243604987'
    'virt_virtio_gpu_6core.dtb' = 'E90812186E030EFF58EDBF38A3648DDB3208DC8DE2604C67C9E165E78831D0D6'
    'virt_virtio_gpu_7core.dtb' = '83B1ADB6BED5087CB2F4B6C4DC8E463E17C25B17D965861B0F3171363C12A6DD'
    'virt_virtio_gpu_8core.dtb' = 'CAD3B4ACDDBE8BB48A8EBF4B4042493965D2A7E9164D0E25835DA94F446D9AFE'
}
$objdump = 'C:/msys64/mingw64/bin/objdump.exe'
$mingwBin = 'C:/msys64/mingw64/bin'
$windeployqt = Join-Path $mingwBin 'windeployqt.exe'

function Copy-PeDependencyClosure([string]$Executable, [string]$Destination) {
    $pending = [Collections.Generic.Queue[string]]::new()
    $seen = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
    $pending.Enqueue((Resolve-Path $Executable).Path)
    while ($pending.Count -gt 0) {
        $binary = $pending.Dequeue()
        $imports = & $objdump -p $binary 2>$null | Select-String 'DLL Name:'
        foreach ($line in $imports) {
            $name = ($line.Line -split 'DLL Name:')[1].Trim()
            if (Test-Path -LiteralPath (Join-Path $env:SystemRoot "System32/$name")) { continue }
            if ($name -match '^(api-ms-win-|ext-ms-win-)' -or
                $name -match '^(ADVAPI32|BCRYPT|CRYPT32|GDI32|KERNEL32|MSVCRT|NTDLL|OLE32|OLEAUT32|SHELL32|USER32|WINSOCK32|WS2_32|WINMM|COMDLG32|IMM32|VERSION|SETUPAPI|IPHLPAPI|DNSAPI|SECUR32|RPCRT4|SHLWAPI|WINTRUST|PSAPI|DWMAPI|UXTHEME)\.dll$') { continue }
            if (-not $seen.Add($name)) { continue }
            $source = Join-Path (Split-Path $binary -Parent) $name
            if (-not (Test-Path -LiteralPath $source)) { $source = Join-Path $mingwBin $name }
            if (-not (Test-Path -LiteralPath $source)) {
                throw "Unresolved runtime dependency '$name' imported by '$binary'."
            }
            $target = Join-Path $Destination $name
            if ([IO.Path]::GetFullPath($source) -ne [IO.Path]::GetFullPath($target)) {
                Copy-Item -LiteralPath $source -Destination $target -Force
            }
            $pending.Enqueue((Resolve-Path $target).Path)
        }
    }
}

if ((Get-FileHash -LiteralPath $qemuSource -Algorithm SHA256).Hash -ne $qemuExpected) {
    throw 'Known-good QEMU hash mismatch; deployment stopped.'
}
foreach ($asset in $bootAssetHashes.GetEnumerator()) {
    $assetPath = Join-Path $bootAssets $asset.Key
    if (-not (Test-Path -LiteralPath $assetPath -PathType Leaf) -or
        (Get-FileHash -LiteralPath $assetPath -Algorithm SHA256).Hash -ne $asset.Value) {
        throw "Verified Android boot asset hash mismatch: $assetPath"
    }
}
if (Get-Process -Name CustomAndroidEmulator -ErrorAction SilentlyContinue) {
    throw 'A CustomAndroidEmulator process is running; deployment will not replace its files.'
}
if (Test-Path -LiteralPath $candidate) {
    $partialCandidate = Join-Path $dist ('.partial-CustomAndroidEmulator-' + (Get-Date -Format 'yyyyMMdd-HHmmss'))
    Move-Item -LiteralPath $candidate -Destination $partialCandidate
    Write-Warning "Preserved the earlier failed staging attempt at: $partialCandidate"
}
if (-not (Test-Path -LiteralPath $bootAssets) -or -not (Test-Path -LiteralPath $romSource)) {
    throw 'Validated runtime boot assets or ROM boot metadata are missing.'
}

Push-Location $repo
try {
    if ($SkipTests) {
        cmake --build build --target launcher -j 4
    } else {
        cmake --build build --target launcher test_vnc_display_pipeline test_drm_discovery_cancellation test_runtime_storage_config test_tap_dhcp_server test_photos_upload_monitor test_shared_display_receiver -j 4
    }
    if ($LASTEXITCODE -ne 0) { throw 'Build failed.' }

    $noLoggingConfigureArgs = @(
        '-S', $repo,
        '-B', $noLoggingBuild,
        '-G', 'MinGW Makefiles',
        '-DCMAKE_BUILD_TYPE=Debug',
        '-DCMAKE_CXX_COMPILER=C:/msys64/mingw64/bin/g++.exe',
        '-DCMAKE_MAKE_PROGRAM=C:/msys64/mingw64/bin/mingw32-make.exe',
        '-DCMAKE_PREFIX_PATH=C:/msys64/mingw64',
        '-DQt6_DIR=C:/msys64/mingw64/lib/cmake/Qt6',
        '-Dnlohmann_json_DIR=C:/msys64/mingw64/share/cmake/nlohmann_json',
        '-Dspdlog_DIR=C:/msys64/mingw64/lib/cmake/spdlog',
        '-DCUSTOM_ANDROID_NO_LOGGING=ON'
    )
    & cmake @noLoggingConfigureArgs
    if ($LASTEXITCODE -ne 0) { throw 'No-logging CMake configuration failed.' }
    & cmake --build $noLoggingBuild --target launcher -j 4
    if ($LASTEXITCODE -ne 0) { throw 'No-logging launcher build failed.' }
    if (-not $SkipTests) {
        foreach ($test in @('test_vnc_display_pipeline','test_drm_discovery_cancellation','test_runtime_storage_config','test_tap_dhcp_server','test_photos_upload_monitor','test_shared_display_receiver')) {
            $testPath = Join-Path $repo "build/tests/$test.exe"
            & $testPath
            if ($LASTEXITCODE -ne 0) { throw "Regression test failed: $test" }
        }
    }

    New-Item -ItemType Directory -Path $candidate | Out-Null
    cmake --install build --prefix $candidate
    if ($LASTEXITCODE -ne 0) { throw 'CMake install failed.' }
    $builtExe = Join-Path $candidate 'launcher.exe'
    if (-not (Test-Path -LiteralPath $builtExe)) { throw 'Installed launcher.exe is missing.' }
    Move-Item -LiteralPath $builtExe -Destination (Join-Path $candidate 'CustomAndroidEmulator.exe')
    & $windeployqt --qtpaths (Join-Path $mingwBin 'qtpaths6.exe') --compiler-runtime --no-translations (Join-Path $candidate 'CustomAndroidEmulator.exe')
    if ($LASTEXITCODE -ne 0) { throw 'Qt runtime deployment failed.' }

    $qemuDir = Join-Path $candidate 'runtime/qemu/bin'
    $biosDir = Join-Path $candidate 'runtime/qemu/pc-bios'
    New-Item -ItemType Directory -Path $qemuDir,$biosDir | Out-Null
    $qemu = Join-Path $qemuDir 'qemu-system-aarch64.exe'
    Copy-Item -LiteralPath $qemuSource -Destination $qemu
    Copy-PeDependencyClosure $qemu $qemuDir
    Copy-Item -LiteralPath (Join-Path $mingwBin 'qemu-img.exe') -Destination (Join-Path $qemuDir 'qemu-img.exe')
    Copy-PeDependencyClosure (Join-Path $qemuDir 'qemu-img.exe') $qemuDir
    $biosSource = if (Test-Path -LiteralPath (Join-Path $qemuRoot 'pc-bios/edk2-aarch64-code.fd')) {
        Join-Path $qemuRoot 'pc-bios'
    } else {
        'Z:/Projects/CustomAndroidQEMU/build/pc-bios'
    }
    Get-ChildItem -LiteralPath $biosSource -Force |
        Copy-Item -Destination $biosDir -Recurse
    foreach ($firmware in @('efi-virtio.rom','pxe-virtio.rom')) {
        $firmwareSource = Join-Path 'C:/msys64/mingw64/share/qemu' $firmware
        if (-not (Test-Path -LiteralPath $firmwareSource)) {
            throw "Required QEMU firmware ROM is missing: $firmwareSource"
        }
        Copy-Item -LiteralPath $firmwareSource -Destination (Join-Path $biosDir $firmware) -Force
    }
    $keymapsSource = 'C:/msys64/mingw64/share/qemu/keymaps'
    if (-not (Test-Path -LiteralPath (Join-Path $keymapsSource 'en-us'))) {
        throw "Required QEMU keymap directory is missing: $keymapsSource"
    }
    $packagedKeymaps = Join-Path $biosDir 'keymaps'
    New-Item -ItemType Directory -Path $packagedKeymaps -Force | Out-Null
    Get-ChildItem -LiteralPath $keymapsSource -Force |
        Copy-Item -Destination $packagedKeymaps -Recurse -Force
    if (-not (Test-Path -LiteralPath (Join-Path $biosDir 'keymaps/en-us'))) {
        throw 'Packaged QEMU en-us keymap is missing.'
    }

    $romDir = Join-Path $candidate 'roms/PixelExperience_violet-13.0-20240127-0711-OFFICIAL'
    New-Item -ItemType Directory -Path $romDir | Out-Null
    foreach ($file in @('boot.img','boot_config.json','metadata.json')) {
        Copy-Item -LiteralPath (Join-Path $romSource $file) -Destination (Join-Path $romDir $file)
    }
    if (Test-Path -LiteralPath (Join-Path $stable 'settings.json')) {
        Copy-Item -LiteralPath (Join-Path $stable 'settings.json') -Destination (Join-Path $candidate 'settings.json') -Force
    }
    if (Test-Path -LiteralPath (Join-Path $stable 'vm_profiles.json')) {
        Copy-Item -LiteralPath (Join-Path $stable 'vm_profiles.json') -Destination (Join-Path $candidate 'vm_profiles.json') -Force
    }
    Copy-Item -LiteralPath (Join-Path $repo 'build/launcher/native_sd') -Destination $candidate -Recurse
    Copy-Item -LiteralPath (Join-Path $repo 'build/launcher/native_sd_tools') -Destination $candidate -Recurse
    Copy-Item -LiteralPath (Join-Path $repo 'build/launcher/shared_folder') -Destination $candidate -Recurse
    Copy-Item -LiteralPath (Join-Path $repo 'build/launcher/display_power') -Destination $candidate -Recurse
    if (Test-Path -LiteralPath (Join-Path $repo 'build/launcher/notification_bridge')) {
        Copy-Item -LiteralPath (Join-Path $repo 'build/launcher/notification_bridge') -Destination $candidate -Recurse
    }
    foreach ($name in @('kernel_virtio_gpu.img','virt_virtio_gpu_4core.dtb','virt_virtio_gpu_6core.dtb','virt_virtio_gpu_7core.dtb','virt_virtio_gpu_8core.dtb','boot_ramdisk_phase813_optimized.gz')) {
        if (-not (Test-Path -LiteralPath (Join-Path $bootAssets $name))) { throw "Missing stable boot asset: $name" }
    }

    $assets = [ordered]@{
        qemu = @{path='runtime/qemu/bin/qemu-system-aarch64.exe'; purpose='Known-good ARM64 QEMU (cmd19 / SMC fix)'; required=$true; sha256=(Get-FileHash $qemu -Algorithm SHA256).Hash; architecture='x86_64 Windows host'; compatibility_group='cmd19-phase813-android13'}
        qemu_img = @{path='runtime/qemu/bin/qemu-img.exe'; purpose='QCOW2 validation and disposable overlay creation'; required=$true; sha256=(Get-FileHash (Join-Path $qemuDir 'qemu-img.exe') -Algorithm SHA256).Hash; architecture='x86_64 Windows host'; compatibility_group='qemu-build'}
        qemu_bios = @{path='runtime/qemu/pc-bios'; purpose='QEMU firmware and device ROMs'; required=$true; sha256='directory'; architecture='ARM64 guest'; compatibility_group='phase712x'}
        qemu_dll_directory = @{path='runtime/qemu/bin'; purpose='QEMU runtime DLL closure'; required=$true; sha256='directory'; architecture='x86_64 Windows host'; compatibility_group='phase712x'}
        virtio_gpu_kernel = @{path='Z:/Projects/qemu_work/boot_assets/phase813_optimized/kernel_virtio_gpu.img'; purpose='Verified VirtIO-GPU kernel'; required=$true; sha256=(Get-FileHash (Join-Path $bootAssets 'kernel_virtio_gpu.img') -Algorithm SHA256).Hash; architecture='ARM64 Android 13'; compatibility_group='phase813-optimized'}
        virtio_gpu_ramdisk = @{path='Z:/Projects/qemu_work/boot_assets/phase813_optimized/boot_ramdisk_phase813_optimized.gz'; purpose='Phase 8.13 optimized no-overlay ramdisk'; required=$true; sha256=(Get-FileHash (Join-Path $bootAssets 'boot_ramdisk_phase813_optimized.gz') -Algorithm SHA256).Hash; architecture='ARM64 Android 13'; compatibility_group='phase813-optimized'}
        virtio_gpu_dtb = @{path='Z:/Projects/qemu_work/boot_assets/phase813_optimized/virt_virtio_gpu_4core.dtb'; purpose='Matching four-core VirtIO-GPU device tree'; required=$true; sha256=(Get-FileHash (Join-Path $bootAssets 'virt_virtio_gpu_4core.dtb') -Algorithm SHA256).Hash; architecture='ARM64 Android 13'; compatibility_group='phase813-optimized'}
        virtio_gpu_dtb_6core = @{path='Z:/Projects/qemu_work/boot_assets/phase813_optimized/virt_virtio_gpu_6core.dtb'; purpose='Matching six-core VirtIO-GPU device tree'; required=$true; sha256=(Get-FileHash (Join-Path $bootAssets 'virt_virtio_gpu_6core.dtb') -Algorithm SHA256).Hash; architecture='ARM64 Android 13'; compatibility_group='phase813-optimized'}
        virtio_gpu_dtb_7core = @{path='Z:/Projects/qemu_work/boot_assets/phase813_optimized/virt_virtio_gpu_7core.dtb'; purpose='Matching seven-core VirtIO-GPU device tree (N+1 split)'; required=$true; sha256=(Get-FileHash (Join-Path $bootAssets 'virt_virtio_gpu_7core.dtb') -Algorithm SHA256).Hash; architecture='ARM64 Android 13'; compatibility_group='phase813-optimized'}
        virtio_gpu_dtb_8core = @{path='Z:/Projects/qemu_work/boot_assets/phase813_optimized/virt_virtio_gpu_8core.dtb'; purpose='Matching eight-core VirtIO-GPU device tree'; required=$true; sha256=(Get-FileHash (Join-Path $bootAssets 'virt_virtio_gpu_8core.dtb') -Algorithm SHA256).Hash; architecture='ARM64 Android 13'; compatibility_group='phase813-optimized'}
        persistent_storage = @{path="$storageRoot/overlays/persistantStorage.qcow2"; purpose='Normal persistent Android writable overlay'; required=$true; sha256='external; never copied or rewritten by deployment'; architecture='QCOW2 ARM64 Android 13'; compatibility_group='phase712x-phase813-optimized'}
        emmc_base = @{path='Z:/Projects/qemu_work/emmc.img'; purpose='Read-only eMMC backing image'; required=$true; sha256='external; backing chain preserved'; architecture='raw ARM64 Android 13'; compatibility_group='phase712x-phase813-optimized'}
        rom_boot_image = @{path='roms/PixelExperience_violet-13.0-20240127-0711-OFFICIAL/boot.img'; purpose='Selected ROM boot image'; required=$true; sha256=(Get-FileHash (Join-Path $romDir 'boot.img') -Algorithm SHA256).Hash; architecture='ARM64 Android 13'; compatibility_group='violet-13.0-20240127'}
        rom_metadata = @{path='roms/PixelExperience_violet-13.0-20240127-0711-OFFICIAL/metadata.json'; purpose='Selected ROM metadata'; required=$true; sha256=(Get-FileHash (Join-Path $romDir 'metadata.json') -Algorithm SHA256).Hash; architecture='ARM64 Android 13'; compatibility_group='violet-13.0-20240127'}
        native_sd = @{path='native_sd'; purpose='Optional Native SD device tree'; required=$false; sha256='directory'; architecture='ARM64 Android 13'; compatibility_group='native-sd-optional'}
        native_sd_tools = @{path='native_sd_tools'; purpose='Optional FAT image preparation utilities'; required=$false; sha256='directory'; architecture='x86_64 Windows host'; compatibility_group='native-sd-optional'}
    }
    $jsonEncoding = [Text.UTF8Encoding]::new($false)
    $manifestJson = @{schema_version=1; generated_utc=[DateTime]::UtcNow.ToString('o'); assets=$assets} |
        ConvertTo-Json -Depth 8
    [IO.File]::WriteAllText((Join-Path $candidate 'runtime_assets.json'), $manifestJson, $jsonEncoding)
    if (-not (Test-Path -LiteralPath (Join-Path $candidate 'settings.json'))) {
        @{
            qemu_path='runtime/qemu/bin/qemu-system-aarch64.exe'
            graphics_mode='angle_d3d11'
            cpu_cores=7
            memory_mb=4096
            split_display_core=$true
            mttcg_enabled=$true
            tb_size=1024
        } | ConvertTo-Json -Depth 4 | ForEach-Object {
            [IO.File]::WriteAllText((Join-Path $candidate 'settings.json'), $_, $jsonEncoding)
        }
    }

    $hash = (Get-FileHash $qemu -Algorithm SHA256).Hash
    if ($hash -ne $qemuExpected) { throw 'Staged QEMU hash changed during packaging.' }
    & $qemu --version | Out-Null
    if ($LASTEXITCODE -ne 0) { throw 'Staged known-good QEMU did not start.' }

    if (Test-Path -LiteralPath $stable) { Move-Item -LiteralPath $stable -Destination $backup }
    try {
        Move-Item -LiteralPath $candidate -Destination $stable
    } catch {
        if (Test-Path -LiteralPath $backup) { Move-Item -LiteralPath $backup -Destination $stable }
        throw
    }
    New-Item -ItemType Directory -Path $externalRoot -Force | Out-Null
    $externalRootPath = (Resolve-Path -LiteralPath $externalRoot).Path
    $stableVersionDir = Join-Path $externalRootPath 'stable'
    $previousVersionDir = Join-Path $externalRootPath 'previous'
    $testVersionDir = Join-Path $externalRootPath 'test'
    $noLoggingVersionDir = Join-Path $externalRootPath 'no-logging'
    $supportingExeDir = Join-Path $externalRootPath 'supporting'
    New-Item -ItemType Directory -Path $stableVersionDir,$previousVersionDir,
        $testVersionDir,$noLoggingVersionDir,$supportingExeDir -Force | Out-Null

    $stableExe = Join-Path $stableVersionDir 'CustomAndroidEmulator.exe'
    $previousExe = Join-Path $previousVersionDir 'CustomAndroidEmulator.exe'
    $testExe = Join-Path $testVersionDir 'CustomAndroidEmulator.exe'
    $stagedStableExe = Join-Path $externalRootPath '.CustomAndroidEmulator.staging.exe'
    $legacyStableExe = Join-Path $externalRootPath 'CustomAndroidEmulator.exe'
    if (-not (Test-Path -LiteralPath $stableExe) -and
        (Test-Path -LiteralPath $legacyStableExe)) {
        Copy-Item -LiteralPath $legacyStableExe -Destination $stableExe
    }
    $deployedLauncher = Join-Path $stable 'CustomAndroidEmulator.exe'
    $launcherHash = (Get-FileHash -LiteralPath $deployedLauncher -Algorithm SHA256).Hash
    $launcherNeedsRotation = (-not (Test-Path -LiteralPath $stableExe)) -or
        ((Get-FileHash -LiteralPath $stableExe -Algorithm SHA256).Hash -ne $launcherHash)
    if ($launcherNeedsRotation) {
        Copy-Item -LiteralPath $deployedLauncher -Destination $stagedStableExe -Force
        if (Test-Path -LiteralPath $previousExe) { Remove-Item -LiteralPath $previousExe -Force }
        $rotatedStable = $false
        if (Test-Path -LiteralPath $stableExe) {
            Move-Item -LiteralPath $stableExe -Destination $previousExe
            $rotatedStable = $true
        }
        try {
            Move-Item -LiteralPath $stagedStableExe -Destination $stableExe
        } catch {
            if ($rotatedStable -and (Test-Path -LiteralPath $previousExe)) {
                Move-Item -LiteralPath $previousExe -Destination $stableExe
            }
            throw
        }
    }
    Copy-Item -LiteralPath $stableExe -Destination $testExe -Force

    $qemuStableDir = Join-Path $externalRootPath 'qemu/stable'
    $qemuPreviousDir = Join-Path $externalRootPath 'qemu/previous'
    New-Item -ItemType Directory -Path $qemuStableDir,$qemuPreviousDir -Force | Out-Null
    $qemuStableExe = Join-Path $qemuStableDir 'qemu-system-aarch64.exe'
    $qemuPreviousExe = Join-Path $qemuPreviousDir 'qemu-system-aarch64.exe'
    $supportingQemuExe = Join-Path $supportingExeDir 'qemu-system-aarch64.exe'
    if (-not (Test-Path -LiteralPath $qemuStableExe) -and
        (Test-Path -LiteralPath $supportingQemuExe)) {
        Copy-Item -LiteralPath $supportingQemuExe -Destination $qemuStableExe
    }
    $qemuNeedsRotation = (-not (Test-Path -LiteralPath $qemuStableExe)) -or
        ((Get-FileHash -LiteralPath $qemuStableExe -Algorithm SHA256).Hash -ne $hash)
    if ($qemuNeedsRotation) {
        $stagedStableQemu = Join-Path $externalRootPath '.qemu-system-aarch64.staging.exe'
        Copy-Item -LiteralPath (Join-Path $stable 'runtime/qemu/bin/qemu-system-aarch64.exe') -Destination $stagedStableQemu -Force
        if (Test-Path -LiteralPath $qemuPreviousExe) { Remove-Item -LiteralPath $qemuPreviousExe -Force }
        $rotatedQemuStable = $false
        if (Test-Path -LiteralPath $qemuStableExe) {
            Move-Item -LiteralPath $qemuStableExe -Destination $qemuPreviousExe
            $rotatedQemuStable = $true
        }
        try {
            Move-Item -LiteralPath $stagedStableQemu -Destination $qemuStableExe
        } catch {
            if ($rotatedQemuStable -and (Test-Path -LiteralPath $qemuPreviousExe)) {
                Move-Item -LiteralPath $qemuPreviousExe -Destination $qemuStableExe
            }
            throw
        }
    }

    Get-ChildItem -LiteralPath $stable -Recurse -File -Filter '*.exe' |
        Where-Object { $_.Name -ne 'CustomAndroidEmulator.exe' } |
        ForEach-Object { Copy-Item -LiteralPath $_.FullName -Destination (Join-Path $supportingExeDir $_.Name) -Force }

    foreach ($legacyPackage in Get-ChildItem -LiteralPath $externalRootPath -Directory |
                 Where-Object { $_.Name -match '^CustomAndroidEmulator(?:\.rollback-\d{8}-\d{6})?$' }) {
        $legacyPath = (Resolve-Path -LiteralPath $legacyPackage.FullName).Path
        if (-not $legacyPath.StartsWith($externalRootPath + '\',[StringComparison]::OrdinalIgnoreCase)) {
            throw "Refusing to remove a package outside the executable folder: $legacyPath"
        }
        Remove-Item -LiteralPath $legacyPath -Recurse -Force
    }
    Get-ChildItem -LiteralPath $externalRootPath -File -Filter '*.exe' |
        Remove-Item -Force

    Write-Output "Deployed validated launcher: $(Join-Path $stable 'CustomAndroidEmulator.exe')"
    Write-Output "Stable launcher: $stableExe"
    Write-Output "Previous launcher: $previousExe"
    Write-Output "Test launcher: $testExe"
    Write-Output "Stable QEMU: $qemuStableExe"
    Write-Output "Previous QEMU: $qemuPreviousExe"
    Write-Output "Frozen no-logging bundle left untouched: $noLoggingVersionDir"
    if (Test-Path -LiteralPath $backup) { Write-Output "Rollback preserved at: $backup" }
} finally {
    Pop-Location
}
