# Checks one APK and only then gives it its final name. Dot-sourced by tools\build-android.ps1 after a build and by its
# -VerifyOnly, so both run the same checks.
Write-Step 'Verifying 16 KiB alignment'
$zipalign = Join-Path $buildToolsDir 'zipalign.exe'
$code = Invoke-Logged $zipalign @('-c', '-P', '16', '-v', '4', $apk)
if ($code -ne 0) { Stop-Tool 'zipalign -P 16 check failed: uncompressed native libraries are not 16 KiB-aligned' }
Write-Ok 'zip entries: 16 KiB-aligned'
$verify = Join-Path $androidOut 'verify'
Remove-AndroidOutput $verify
New-Item -ItemType Directory -Force -Path $verify | Out-Null
Add-Type -AssemblyName System.IO.Compression.FileSystem
$zip = [IO.Compression.ZipFile]::OpenRead($apk)
try {
    foreach ($entry in @($zip.Entries | Where-Object { $_.FullName -like 'lib/*.so' })) {
        $out = Join-Path $verify ($entry.FullName -replace '/', '_')
        [IO.Compression.ZipFileExtensions]::ExtractToFile($entry, $out, $true)
    }
} finally { $zip.Dispose() }
$readelf = Join-Path $ndk 'toolchains\llvm\prebuilt\windows-x86_64\bin\llvm-readelf.exe'
foreach ($lib in @(Get-ChildItem -LiteralPath $verify -Filter '*.so')) {
    $loads = @(& $readelf -lW $lib.FullName | Where-Object { $_ -match '^\s*LOAD\s' })
    $bad = @($loads | Where-Object { $align = [Convert]::ToInt64(($_ -split '\s+')[-1], 16); $align -lt 0x4000 })
    if (-not $loads.Count -or $bad.Count) { Stop-Tool "$($lib.Name): LOAD segments are not 16 KiB-aligned" }
    $machine = @(& $readelf -hW $lib.FullName | Where-Object { $_ -match '^\s*Machine:' }) -join ''
    if ($machine -notmatch [regex]::Escape($elfMachine)) { Stop-Tool "$($lib.Name) is not a $Abi library ($($machine.Trim()))" }
    Write-Ok "$($lib.Name): $elfMachine, $($loads.Count) LOAD segments, 16 KiB-aligned"
}
$signerOutput = ''
$signerExit = 1
if ($Configuration -eq 'Debug' -or $releaseSigned) {
    $ErrorActionPreference = 'Continue'
    $signerOutput = (& (Join-Path $buildToolsDir 'apksigner.bat') verify --verbose --print-certs $apk 2>&1 | Out-String)
    $signerExit = $LASTEXITCODE
    $ErrorActionPreference = 'Stop'
    Write-Host $signerOutput
    if ($signerExit -ne 0) { Stop-Tool 'apksigner verify failed' }
}
if ($RequireSigned) {
    $signatureError = Get-ReleaseSignatureError $signerExit $signerOutput (Read-ReleaseCertificatePin (Join-Path $root 'android\release-certificate.txt'))
    if ($signatureError) { Stop-Tool $signatureError }
    Write-Ok 'signed by the pinned release certificate'
}
if ($Configuration -eq 'Debug') {
    Write-Ok 'signed with the local debug keystore (development package, never published)'
} elseif ($releaseSigned) {
    Write-Ok 'signed by the release signing configuration'
} else {
    Write-Warn 'unsigned release APK (no release signing configuration): it cannot be installed and is never a public artifact'
}

Write-Step 'Validating the package contents'
$zip = [IO.Compression.ZipFile]::OpenRead($apk)
try { $entryNames = @($zip.Entries | ForEach-Object { $_.FullName }) } finally { $zip.Dispose() }
if ((Get-Item -LiteralPath $apk).Length -le 0) { Stop-Tool "$apk is empty" }
$abiLibs = @($entryNames | Where-Object { $_ -like 'lib/*/*.so' })
$otherAbis = @($abiLibs | Where-Object { $_ -notlike "lib/$Abi/*" })
if ($otherAbis.Count) { Stop-Tool "the APK holds native libraries for another ABI than $Abi`: $($otherAbis -join ', ')" }
foreach ($required in @("lib/$Abi/libsos_android.so", "lib/$Abi/libc++_shared.so")) {
    if ($entryNames -notcontains $required) { Stop-Tool "the APK has no $required" }
}
Write-Ok "$Abi only; libsos_android.so and libc++_shared.so packaged"
$nativeLib = Join-Path $verify "lib_$Abi`_libsos_android.so"
$nm = Join-Path $ndk 'toolchains\llvm\prebuilt\windows-x86_64\bin\llvm-nm.exe'
$jniSymbols = @(& $nm -D --defined-only $nativeLib | ForEach-Object { ($_ -split '\s+')[-1] } | Where-Object { $_ -like 'Java_io_github_sonsofspartapc_NativeBridge_*' })
if (-not $jniSymbols.Count) { Stop-Tool 'libsos_android.so exports no NativeBridge JNI symbols' }
Write-Ok "$($jniSymbols.Count) JNI symbols exported"
foreach ($lib in @(Get-ChildItem -LiteralPath $verify -Filter '*.so')) {
    $needed = @(& $readelf -d $lib.FullName | ForEach-Object { if ($_ -match '\(NEEDED\)\s+Shared library: \[(.+)\]') { $Matches[1] } })
    $name = $lib.Name.Substring("lib_$Abi`_".Length)
    $unpackaged = @(Get-UnpackagedNeededLibraries $needed $entryNames $Abi)
    if ($unpackaged.Count) { Stop-Tool "$name needs libraries that are neither system libraries nor packaged: $($unpackaged -join ', ')" }
    Write-Ok "$name dependencies: $($needed -join ', ')"
}
$triple = @{ 'arm64-v8a' = 'aarch64-linux-android'; 'x86_64' = 'x86_64-linux-android' }[$Abi]
$stubDirectory = Join-Path $ndk "toolchains\llvm\prebuilt\windows-x86_64\sysroot\usr\lib\$triple\$FexApi"
$missingStubs = @(Get-MissingSystemStubs $stubDirectory)
if ($missingStubs.Count) { Stop-Tool "the NDK has no API $FexApi stub for the system libraries $($missingStubs -join ', ')" }
$nativeBytes = [IO.File]::ReadAllBytes($nativeLib)
$nativeText = [Text.Encoding]::ASCII.GetString($nativeBytes)
if ($Fex -and $Abi -eq 'arm64-v8a') {
    $fexError = Test-FexCorePackage $nativeBytes
    if ($fexError) { Stop-Tool $fexError }
    Write-Ok "FEXCore backend integrated (FEX $($FexCommit.Substring(0, 7)))"
} elseif ($Abi -eq 'x86_64') {
    if (-not $nativeText.Contains('native x86-64')) { Stop-Tool 'libsos_android.so lacks the native x86-64 guest CPU backend' }
    $fexEntries = @($entryNames | Where-Object { $_ -like 'assets/licenses/fex/*' -or ($_ -like 'lib/*' -and $_ -match '(?i)fex') })
    if ($nativeText.Contains('FEXCore JIT') -or $fexEntries.Count) { Stop-Tool "the x86_64 package contains FEXCore: $($fexEntries -join ', ')" }
    Write-Ok 'native x86-64 guest CPU backend; no FEXCore code or notices'
} else {
    Write-Warn 'built without -Fex: the package starts but reports the guest CPU as unavailable'
}
if (-not $nativeText.Contains("OpenSSL $OpensslVersion ")) { Stop-Tool "libsos_android.so was not linked with OpenSSL $OpensslVersion" }
Write-Ok "OpenSSL $OpensslVersion libcrypto linked statically"
$videoCoreError = Test-VideoCorePackage -NativeBytes $nativeBytes -GpuRequested ([bool]$Gpu)
if ($videoCoreError) { Stop-Tool $videoCoreError }
if ($Gpu) { Write-Ok 'video core linked into libsos_android.so (capability identity verified)' }
$adrenotoolsError = Test-AdrenotoolsPackage -NativeBytes $nativeBytes -Entries $entryNames -Abi $Abi -Expected $withAdrenotools
if ($adrenotoolsError) { Stop-Tool $adrenotoolsError }
if ($withAdrenotools) { Write-Ok "libadrenotools $($AdrenotoolsCommit.Substring(0, 7)) linked; hooks packaged" }
$packagedDrivers = @{}
if ($withAdrenotools) {
    $zip = [IO.Compression.ZipFile]::OpenRead($apk)
    try {
        foreach ($pin in $driverPins) {
            $bytes = Read-ZipEntryBytes $zip "assets/drivers/$($pin.id)/$($pin.package)"
            if ($bytes) { $packagedDrivers[$pin.id] = Get-BytesSha256 $bytes }
        }
    } finally { $zip.Dispose() }
}
$driverError = Test-DriverAssets -Entries $entryNames -PackageSha256 $packagedDrivers -Pins $(if ($withAdrenotools) { $driverPins } else { @() }) -Expected $withAdrenotools
if ($driverError) { Stop-Tool $driverError }
if ($withAdrenotools) { Write-Ok "GPU drivers bundled (pinned SHA-256): $(@($driverPins | ForEach-Object { "$($_.name) $($_.version)" }) -join ', ')" }
$requiredNotices = @('assets/licenses/PROJECT-LICENSE.txt', 'assets/licenses/THIRD_PARTY_NOTICES.md',
    'assets/licenses/freetype/FTL.TXT', 'assets/licenses/openssl/LICENSE.txt', 'assets/licenses/libcxx/LICENSE', 'assets/licenses/fonts/LICENSE-NotoSans.txt')
if ($Gpu) { $requiredNotices += @('assets/licenses/gpu/shadPS4-LICENSE', 'assets/licenses/gpu/imgui-LICENSE.txt', 'assets/licenses/gpu/DejaVu-LICENSE.txt', 'assets/licenses/libpng/LICENSE', 'assets/licenses/ffmpeg/COPYING.GPLv2', 'assets/licenses/ffmpeg/x264-COPYING.txt') }
if ($withAdrenotools) { $requiredNotices += @('assets/licenses/adrenotools/libadrenotools-LICENSE', 'assets/licenses/adrenotools/linkernsbypass-LICENSE') }
if ($Fex -and $Abi -eq 'arm64-v8a') { $requiredNotices += @('assets/licenses/fex/FEX-LICENSE', 'assets/licenses/fex/External_SoftFloat-3e-LICENSE.txt', 'assets/licenses/fex/External_cephes-LICENSE') }
$missingNotices = @($requiredNotices | Where-Object { $entryNames -notcontains $_ })
if ($missingNotices.Count) { Stop-Tool "license notices missing from the APK: $($missingNotices -join ', ')" }
Write-Ok "license notices packaged ($($requiredNotices.Count) required files present)"
$gameData = @(Get-GameDataEntries $entryNames)
if ($gameData.Count) { Stop-Tool "the APK contains names that look like game data: $($gameData -join ', ')" }
Write-Ok 'no game data in the package'
if ($Configuration -eq 'Release') {
    $needles = @(Get-LocalPathNeedles @($root, $sdk, (Get-Msys2Root), $env:USERPROFILE))
    $zip = [IO.Compression.ZipFile]::OpenRead($apk)
    try {
        # Bundled driver archives are compressed upstream downloads, pinned by SHA-256.
        foreach ($entry in @($zip.Entries | Where-Object { $_.FullName -notlike 'assets/drivers/*.zip' })) {
            $leaks = @(Get-LocalPathLeaks (Read-ZipEntryBytes $zip $entry.FullName) $needles)
            if ($leaks.Count) { Stop-Tool "$($entry.FullName) in the APK holds a local path or marker: $($leaks -join ', ')" }
        }
    } finally { $zip.Dispose() }
    Write-Ok 'no local build paths or debug markers in the package'
}
$resourceDump = @(& (Join-Path $buildToolsDir 'aapt2.exe') dump resources $apk) -join "`n"
if ($LASTEXITCODE -ne 0) { Stop-Tool 'aapt2 dump resources failed' }
$iconError = Get-LauncherIconError $resourceDump
if ($iconError) { Stop-Tool $iconError }
Write-Ok 'launcher icon: adaptive, round and legacy resources in every density'
$zip = [IO.Compression.ZipFile]::OpenRead($apk)
try {
    $dexBuffers = @()
    foreach ($entry in @($zip.Entries | Where-Object { $_.FullName -match '^classes\d*\.dex$' })) {
        $buffer = New-Object IO.MemoryStream
        $stream = $entry.Open()
        try { $stream.CopyTo($buffer) } finally { $stream.Dispose() }
        $dexBuffers += ,($buffer.ToArray())
    }
} finally { $zip.Dispose() }
$fingerprintError = Test-PackageFingerprints -NativeBytes $nativeBytes -DexBuffers $dexBuffers -BuildFingerprint $BuildFingerprint
if ($fingerprintError) { Stop-Tool $fingerprintError }
Write-Ok "Java code and libsos_android.so carry build $BuildFingerprint"
$cmakeText = Get-Content -Raw -LiteralPath (Join-Path $root 'CMakeLists.txt')
if ($cmakeText -notmatch '(?m)^project\(sons_of_sparta_pc VERSION ([0-9]+\.[0-9]+\.[0-9]+)') { Stop-Tool 'project VERSION not found in CMakeLists.txt' }
$portVersion = $Matches[1]
$portVersionError = Test-PortVersionMarker $nativeBytes $portVersion 'libsos_android.so'
if ($portVersionError) { Stop-Tool $portVersionError }
Write-Ok "libsos_android.so tells the lobby version $portVersion"
Move-Item -LiteralPath $apk -Destination $finalApk -Force
$apk = $finalApk
$apkSha256 = Get-FileSha256 $apk
[IO.File]::WriteAllText($buildInfo, ((@("fingerprint=$BuildFingerprint", "sha256=$apkSha256", "abi=$Abi",
    "configuration=$Configuration", "application=$applicationId") -join "`n") + "`n"), [Text.UTF8Encoding]::new($false))
Write-Ok "validated APK: $apk"
Write-Ok "build fingerprint: $BuildFingerprint"
Write-Ok "APK SHA-256: $apkSha256"

if ($Configuration -eq 'Release' -and $NoDist) {
    Write-Ok 'dist left untouched (-NoDist)'
} elseif ($Configuration -eq 'Release') {
    Write-Step 'Public release APK'
    $dist = Join-Path $root 'dist'
    $publicName = "SonsOfSpartaPC-v$portVersion-android-arm64.apk"
    $publicApk = Join-Path $dist $publicName
    $pin = Read-ReleaseCertificatePin (Join-Path $root 'android\release-certificate.txt')
    $publicError = Get-PublicApkError $Configuration $Abi ([bool]$Fex) ([bool]$Gpu) $signerExit $signerOutput $pin
    if ($publicError) {
        Write-Warn "no public APK: $publicError (earlier files in dist are kept)"
    } else {
        $publishError = Publish-PublicApk $apk $apkSha256 $publicApk
        if ($publishError) { Stop-Tool $publishError }
        Write-Ok "public APK (nothing was published): $publicApk"
        Write-Ok "SHA-256: $apkSha256 ($publicName.sha256)"
    }
}

Write-Host ''
Write-Host "Install and watch the log (application ID $applicationId; device or emulator connected over ADB):"
Write-Host "  adb install -r `"$apk`""
Write-Host '  adb logcat -s SOS:V AndroidRuntime:E DEBUG:V libc:F'
Close-BuildLog 0
