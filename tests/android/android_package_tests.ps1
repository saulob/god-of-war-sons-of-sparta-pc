# tools\build-android.ps1's package rules without a build: system libraries, packaged libraries, the strict rejection of
# everything else, the API-level stub check, the build fingerprint, which earlier outputs may be removed, the MSYS2
# packages and shell environment of the OpenSSL build, its cache and pinned version (in the empty scratch directory given
# as the only argument). The shell preflight runs only with MSYS2 and the pinned NDK; nothing is compiled.
param([Parameter(Mandatory = $true)][string]$Scratch)
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot '..\..\tools\_common.ps1')
. (Join-Path $PSScriptRoot '..\..\tools\_android_package.ps1')

$Scratch = [IO.Path]::GetFullPath($Scratch)
if (-not (Test-Path -LiteralPath $Scratch -PathType Container) -or @(Get-ChildItem -LiteralPath $Scratch -Force).Count) {
    Write-Output "FAIL  the scratch directory must exist and be empty: $Scratch"
    exit 2
}

$script:Failures = 0
function Test-Case([bool]$Ok, [string]$Name) {
    if ($Ok) { Write-Output "PASS  $Name" } else { Write-Output "FAIL  $Name"; $script:Failures++ }
}

$arm = 'arm64-v8a'
$packaged = @("lib/$arm/libsos_android.so", "lib/$arm/libc++_shared.so")

function Get-Unpackaged([string[]]$Needed, [string[]]$Entries) {
    @(Get-UnpackagedNeededLibraries -Needed $Needed -Entries $Entries -Abi $arm)
}

$unpackaged = @(Get-Unpackaged @('libz.so', 'libc.so', 'libdl.so', 'libm.so', 'liblog.so', 'libandroid.so') $packaged)
Test-Case ($unpackaged.Count -eq 0) 'the zlib and Android system libraries need no APK entry'
Test-Case (@(Get-Unpackaged @('libz.so') @()).Count -eq 0) 'libz.so is accepted without being bundled'
Test-Case (@(Get-Unpackaged @('libc++_shared.so') $packaged).Count -eq 0) 'a packaged library is accepted'
Test-Case (((Get-Unpackaged @('libc++_shared.so') @()) -join ',') -eq 'libc++_shared.so') 'a library the APK lacks is reported'
Test-Case (((Get-Unpackaged @('libvulkan.so') $packaged) -join ',') -eq 'libvulkan.so') 'an unlisted system library is reported'
Test-Case (((Get-Unpackaged @('libz.so.1') @()) -join ',') -eq 'libz.so.1') 'only the exact libz.so name is allowed'
Test-Case (((Get-Unpackaged @('libfoo.so') @('lib/x86_64/libfoo.so')) -join ',') -eq 'libfoo.so') 'a library packaged for another ABI does not count'
Test-Case (((Get-Unpackaged @('libz.so', 'libfoo.so', 'libbar.so') @()) -join ',') -eq 'libfoo.so,libbar.so') 'every unknown library is reported, system ones are not'
Test-Case (@(Get-Unpackaged @() @()).Count -eq 0) 'no NEEDED entries is valid'

Test-Case (@(Get-Unpackaged @('libaaudio.so') @()).Count -eq 0) 'libaaudio.so (NDK API 26) is accepted without being bundled'
Test-Case (@(Get-Unpackaged @('libaaudio.so') $packaged).Count -eq 0) 'libaaudio.so stays accepted next to the packaged libraries'
Test-Case (((Get-Unpackaged @('libaaudio.so', 'libvulkan.so', 'libOpenSLES.so') $packaged) -join ',') -eq 'libvulkan.so,libOpenSLES.so') 'other system libraries are still reported beside libaaudio.so'
Test-Case (((Get-Unpackaged @('libaaudio.so.1') @()) -join ',') -eq 'libaaudio.so.1') 'only the exact libaaudio.so name is allowed'
Test-Case (((Get-Unpackaged @('libaaudio_extra.so', 'libmediandk_extra.so', 'libnativewindow.so') @()) -join ',') -eq 'libaaudio_extra.so,libmediandk_extra.so,libnativewindow.so') 'lookalike and unlisted NDK libraries are reported'
Test-Case (((Get-Unpackaged @('libaaudio.so') @()) -join ',') -eq '' -and ((Get-Unpackaged @('libaaudio.so') @('lib/x86_64/libaaudio.so')) -join ',') -eq '') 'libaaudio.so is a system library for every ABI, never an APK entry'
Test-Case (@(Get-Unpackaged @('libmediandk.so') @()).Count -eq 0) 'libmediandk.so (NDK MediaCodec, used by FFmpeg) is accepted without being bundled'
Test-Case (((Get-Unpackaged @('libmediandk.so.1') @()) -join ',') -eq 'libmediandk.so.1') 'only the exact libmediandk.so name is allowed'
$private = @('libbinder.so', 'libcutils.so', 'libgui.so', 'libmedia.so', 'libstagefright.so', 'libui.so', 'libutils.so')
Test-Case (((Get-Unpackaged $private $packaged) -join ',') -eq ($private -join ',')) 'private Android libraries are still rejected'
$expectedSystem = 'libaaudio.so,libandroid.so,libc.so,libdl.so,libEGL.so,libGLESv3.so,libjnigraphics.so,liblog.so,libm.so,libmediandk.so,libz.so'
Test-Case ((($script:AndroidSystemLibraries | Sort-Object) -join ',') -eq $expectedSystem) 'the system library allowlist is exactly the audited set'

$stubs = Join-Path $Scratch 'api30'
New-Item -ItemType Directory -Path $stubs | Out-Null
$allStubs = @('libaaudio.so', 'libandroid.so', 'libEGL.so', 'libGLESv3.so', 'libjnigraphics.so', 'liblog.so', 'libdl.so', 'libm.so', 'libmediandk.so', 'libc.so', 'libz.so')
Test-Case (@(Get-MissingSystemStubs $stubs).Count -eq $allStubs.Count) 'an empty stub directory lacks every system library'
foreach ($name in $allStubs) { Set-Content -LiteralPath (Join-Path $stubs $name) -Value 'stub' -NoNewline }
Test-Case (@(Get-MissingSystemStubs $stubs).Count -eq 0) 'a complete API 30 stub directory passes'
Remove-Item -LiteralPath (Join-Path $stubs 'libz.so') -Force
Test-Case (((Get-MissingSystemStubs $stubs) -join ',') -eq 'libz.so') 'a missing libz.so stub is reported'
Test-Case (@(Get-MissingSystemStubs (Join-Path $Scratch 'absent')).Count -eq $allStubs.Count) 'a missing directory is reported, not treated as present'
Set-Content -LiteralPath (Join-Path $stubs 'libz.so') -Value 'stub' -NoNewline
Remove-Item -LiteralPath (Join-Path $stubs 'libaaudio.so') -Force
Test-Case (((Get-MissingSystemStubs $stubs) -join ',') -eq 'libaaudio.so') 'a stub directory below API 26 without libaaudio.so is reported'
Set-Content -LiteralPath (Join-Path $stubs 'libaaudio.so') -Value 'stub' -NoNewline

$packageSource = (Get-Content -LiteralPath (Join-Path $PSScriptRoot '..\..\tools\build-android.ps1') -Raw) + (Get-Content -LiteralPath (Join-Path $PSScriptRoot '..\..\tools\_android_verify.ps1') -Raw)
$gradleSource = Get-Content -LiteralPath (Join-Path $PSScriptRoot '..\..\android\app\build.gradle') -Raw
Test-Case ($gradleSource -match 'minSdk 30\b' -and $packageSource -match '(?m)^\$FexApi = 30\b') 'minimum API 30 and the API 30 stub directory stay in step (libaaudio.so needs API 26)'
Test-Case ($packageSource.Contains('Get-UnpackagedNeededLibraries $needed $entryNames $Abi') -and $packageSource.Contains('Get-MissingSystemStubs $stubDirectory')) 'the validator still checks NEEDED entries and the stub directory'
Test-Case ($packageSource.Contains('the APK holds native libraries for another ABI than')) 'the ABI check of the package is still enforced'
$helperSource = Get-Content -LiteralPath (Join-Path $PSScriptRoot '..\..\tools\_android_package.ps1') -Raw
Test-Case ($packageSource.Contains('Test-AdrenotoolsPackage') -and $packageSource.Contains('OpenSSL $OpensslVersion') -and $packageSource.Contains('zipalign -P 16 check failed') -and $helperSource.Contains('$elf = Test-AndroidDriverElf $library')) 'OpenSSL, Turnip, zip and ELF alignment validation are still wired in'
Test-Case ($packageSource.Contains('foreach ($required in @("lib/$Abi/libsos_android.so", "lib/$Abi/libc++_shared.so"))')) 'the project libraries are still required in the APK'
Test-Case ($packageSource.Contains('LOAD segments are not 16 KiB-aligned') -and $packageSource.Contains('is not a $Abi library') -and $packageSource.Contains('apksigner verify failed')) 'the ELF alignment, architecture and signature checks are still enforced'

$linked = @(foreach ($file in 'CMakeLists.txt', 'gpu.cmake') {
        $cmake = Get-Content -LiteralPath (Join-Path $PSScriptRoot "..\..\android\native\$file") -Raw
        foreach ($call in [regex]::Matches($cmake, 'target_link_libraries\(\s*\S+\s+([^)]*)\)')) {
            $call.Groups[1].Value -split '\s+' | Where-Object { $_ -cnotmatch '^(PRIVATE|PUBLIC|INTERFACE|atomic|freetype|miniz|sirit|sos_\w+|[-$].*)?$' }
        }
    }) | Sort-Object -Unique
$unlisted = @($linked | Where-Object { "lib$_.so" -notin $script:AndroidSystemLibraries })
Test-Case ($linked -contains 'mediandk' -and $linked -contains 'jnigraphics' -and $unlisted.Count -eq 0) "every system library the native build links is allowlisted $($unlisted -join ', ')"

$utc = [DateTime]::new(2026, 12, 7, 15, 4, 5, [DateTimeKind]::Utc)
Test-Case ((New-BuildFingerprint $utc '4c4915a1' $true) -eq '20261207-150405-4c4915a1+local') 'fingerprint: UTC time, commit and local changes'
Test-Case ((New-BuildFingerprint $utc '4c4915a1' $false) -eq '20261207-150405-4c4915a1') 'fingerprint: a clean tree has no +local'
Test-Case ((New-BuildFingerprint $utc '' $false) -eq '20261207-150405-nocommit') 'fingerprint: without git'
Test-Case ((New-BuildFingerprint $utc 'not a hash; rm' $false) -eq '20261207-150405-nocommit') 'fingerprint: a malformed commit is not embedded'
$header = Get-FingerprintHeader '20261207-150405-4c4915a1+local'
Test-Case ($header.Contains('#define SOS_BUILD_FINGERPRINT "20261207-150405-4c4915a1+local"') -and -not $header.Contains("`r")) 'fingerprint header: one define, LF'
$threw = $false
try { Get-FingerprintHeader 'bad"value' | Out-Null } catch { $threw = $true }
Test-Case $threw 'fingerprint header: a quote is refused'
$bytes = [byte[]](0, 1, 2) + [Text.Encoding]::ASCII.GetBytes('xx20261207-150405-4c4915a1+localyy') + [byte[]](0xff, 0)
Test-Case (Test-BytesContain $bytes '20261207-150405-4c4915a1+local') 'embedded fingerprint: found among binary bytes'
Test-Case (-not (Test-BytesContain $bytes '20261207-150405-4c4915a1+other')) 'embedded fingerprint: another build is not found'
Test-Case (-not (Test-BytesContain $bytes '')) 'embedded fingerprint: an empty one is never found'

$apkDir = Join-Path $Scratch 'apk'
New-Item -ItemType Directory -Path (Join-Path $apkDir 'sub') | Out-Null
$old = Join-Path $apkDir 'sons-of-sparta-pc-android-arm64-v8a-debug.apk'
Set-Content -LiteralPath $old -Value 'old' -NoNewline
Test-Case (Test-RemovableOutput $old $apkDir) 'removable: a file directly in the output directory'
Test-Case (-not (Test-RemovableOutput (Join-Path $apkDir 'sub') $apkDir)) 'removable: never a directory'
Test-Case (-not (Test-RemovableOutput (Join-Path $apkDir 'sub\x.apk') $apkDir)) 'removable: never deeper than the output directory'
Test-Case (-not (Test-RemovableOutput (Join-Path $Scratch 'x.apk') $apkDir)) 'removable: never outside the output directory'
Test-Case (-not (Test-RemovableOutput (Join-Path $apkDir '..\x.apk') $apkDir)) 'removable: a parent path is resolved and refused'
Test-Case (-not (Test-RemovableOutput $apkDir $apkDir)) 'removable: never the output directory itself'
Test-Case (-not (Test-RemovableOutput '' $apkDir) -and -not (Test-RemovableOutput $old '')) 'removable: never with an empty path'
Test-Case (-not (Test-RemovableOutput 'C:\x.apk' 'C:\')) 'removable: never a drive root'

# The Android video core compiles every source the desktop one names; only the desktop-only ones are left out.
$root = Join-Path $PSScriptRoot '..\..'
$desktop = Get-Content -LiteralPath (Join-Path $root 'gpu\CMakeLists.txt') -Raw
$android = Get-Content -LiteralPath (Join-Path $root 'android\native\gpu.cmake') -Raw
$common = [regex]::Match($desktop, '(?s)set\(COMMON\s(.*?)\)').Groups[1].Value
$library = [regex]::Match($desktop, '(?s)add_library\(dcpgpu STATIC(.*?)\)').Groups[1].Value
$sources = @([regex]::Matches("$common $library", '[\w./]+\.cpp') | ForEach-Object { $_.Value })
$loop = @([regex]::Matches($android, '(?s)foreach \(name\s(.*?)\)') | ForEach-Object { $_.Groups[1].Value -split '\s+' } | Where-Object { $_ })
$desktopOnly = @('decoder.cpp', 'imgui_impl_opengl3.cpp')
$absent = @($sources | Where-Object {
        $leaf = Split-Path $_ -Leaf
        $desktopOnly -notcontains $leaf -and -not $android.Contains($_) -and $loop -notcontains ($leaf -replace '\.cpp$', '')
    })
Test-Case ($sources.Count -ge 15 -and $absent.Count -eq 0) "video core: every desktop source is built on Android $($absent -join ', ')"
# Public identity and release signing: the release keeps one application ID and one certificate for every update.
$gradleText = Get-Content -LiteralPath (Join-Path $root 'android\app\build.gradle') -Raw
$debugType = [regex]::Match($gradleText, '(?s)\n        debug \{.*?\n        \}').Value
$releaseType = [regex]::Match($gradleText, '(?s)\n        release \{\r?\n            minifyEnabled.*?\n        \}').Value
Test-Case ($gradleText.Contains("x86Development ? 'io.github.sonsofspartapc.dev.x86_64' : 'io.github.sonsofspartapc'") -and
    $gradleText.Contains("x86Development ? `"Sons of Sparta PC (Android dev x86-64)`" : `"Sons of Sparta PC`"")) 'Android identity: the release is io.github.sonsofspartapc, labelled Sons of Sparta PC'
Test-Case ($gradleText.Contains('versionCode projectVersion.code') -and $gradleText.Contains('versionName x86Development ? "${projectVersion.name}-android-dev" : projectVersion.name') -and
    $gradleText.Contains("code: match.group(1).toInteger() * 10000 + match.group(2).toInteger() * 100 + match.group(3).toInteger()")) 'Android identity: versionName and versionCode come from the CMakeLists.txt VERSION (2.0.0 -> 20000)'
Test-Case ($debugType.Contains("applicationIdSuffix '.dev'") -and $debugType.Contains("versionNameSuffix '-android-dev'") -and
    $debugType.Contains("(Android dev)")) 'Android identity: Debug keeps the development ID io.github.sonsofspartapc.dev beside the release'
Test-Case ($releaseType -and $releaseType.Contains('if (releaseSigned) signingConfig signingConfigs.release') -and -not $releaseType.Contains('signingConfigs.debug') -and
    -not $gradleText.Contains('signingConfigs.debug')) 'Android signing: the release is never signed with the debug key'
Test-Case ($gradleText -match "prop\('sosReleaseStorePassword', ''\)" -and $gradleText -notmatch '(?i)(storePassword|keyPassword)\s+[''"]' -and
    $gradleText.Contains('the release keystore must be kept outside the repository')) 'Android signing: credentials come from outside the repository, never literals'
# libc++_shared.so ships in the APK, so its license text does too.
Test-Case ((Test-Path -LiteralPath (Join-Path $root 'packaging\licenses\components\libc++\LICENSE') -PathType Leaf) -and
    $gradleText.Contains("from(new File(repoRoot, 'packaging/licenses/components/libc++')) { into 'libcxx' }") -and
    $packageSource.Contains("'assets/licenses/libcxx/LICENSE'")) 'Android notices: the packaged C++ runtime carries its license'
$gitignoreText = Get-Content -LiteralPath (Join-Path $root '.gitignore') -Raw
$unignored = @(@('*.jks', '*.keystore', 'keystore.properties', 'signing.properties') | Where-Object { $gitignoreText -notmatch "(?m)^$([regex]::Escape($_))\s*$" })
Test-Case ($unignored.Count -eq 0) ".gitignore: keystores and signing properties are never tracked $($unignored -join ', ')"
$trackedSigning = @(& git -C $root ls-files -- '*.jks' '*.keystore' '*.p12' 'keystore.properties' 'signing.properties' 2>$null)
Test-Case ($trackedSigning.Count -eq 0) "repository: no keystore or signing file is tracked $($trackedSigning -join ', ')"
$cmakeVersion = [regex]::Match((Get-Content -LiteralPath (Join-Path $root 'CMakeLists.txt') -Raw), '(?m)^project\(sons_of_sparta_pc VERSION (\d+)\.(\d+)\.(\d+)')
Test-Case ($cmakeVersion.Success -and ([int]$cmakeVersion.Groups[1].Value * 10000 + [int]$cmakeVersion.Groups[2].Value * 100 + [int]$cmakeVersion.Groups[3].Value) -gt 0) 'Android identity: the CMakeLists.txt VERSION gives a positive versionCode'

$pinned = 'ab' * 32
$debugSigner = "Verified using v1 scheme (JAR signing): false`nVerified using v2 scheme (APK Signature Scheme v2): true`nVerified using v3 scheme (APK Signature Scheme v3): true`nNumber of signers: 1`nSigner #1 certificate DN: C=US, O=Android, CN=Android Debug`nSigner #1 certificate SHA-256 digest: $('cd' * 32)`n"
$releaseSigner = $debugSigner.Replace('C=US, O=Android, CN=Android Debug', 'CN=Sons of Sparta PC, O=release').Replace('cd' * 32, $pinned)
Test-Case ($null -eq (Get-PublicApkError 'Release' 'arm64-v8a' $true $true 0 $releaseSigner $pinned)) 'public APK: a Release signed once by the pinned release certificate is accepted'
$releaseSignerV3Only = $releaseSigner -replace 'v2 scheme \(APK Signature Scheme v2\): true', 'v2 scheme (APK Signature Scheme v2): false'
Test-Case ($releaseSignerV3Only -ne $releaseSigner -and $null -eq (Get-PublicApkError 'Release' 'arm64-v8a' $true $true 0 $releaseSignerV3Only $pinned)) 'public APK: a v3-only signature is accepted (minSdk 30: AGP omits v2 when v3 covers every supported Android)'
Test-Case ((Get-PublicApkError 'Release' 'arm64-v8a' $true $true 1 '' $pinned) -match 'not signed') 'public APK: an unsigned APK is refused'
Test-Case ((Get-PublicApkError 'Release' 'arm64-v8a' $true $true 0 $debugSigner $pinned) -match 'debug key') 'public APK: an APK signed by the Android debug key is refused'
Test-Case ((Get-PublicApkError 'Release' 'arm64-v8a' $true $true 0 $releaseSigner ('ef' * 32)) -match 'not the pinned release certificate') 'public APK: another release certificate is refused (Android would not update)'
Test-Case ((Get-PublicApkError 'Release' 'arm64-v8a' $true $true 0 $releaseSigner $null) -match 'no release certificate is pinned') 'public APK: without a pinned certificate nothing is public'
Test-Case ((Get-PublicApkError 'Release' 'arm64-v8a' $true $true 0 ($releaseSigner -replace 'v2\): true', 'v2): false' -replace 'v3\): true', 'v3): false') $pinned) -match 'v2 or v3') 'public APK: a v1-only signature is refused'
Test-Case ((Get-PublicApkError 'Release' 'arm64-v8a' $true $true 0 ($releaseSigner + "Signer #2 certificate DN: CN=Other`nSigner #2 certificate SHA-256 digest: $('01' * 32)`n") $pinned) -match 'exactly one') 'public APK: a second signer is refused'
Test-Case ((Get-PublicApkError 'Debug' 'arm64-v8a' $true $true 0 $releaseSigner $pinned) -match 'Debug') 'public APK: a Debug build is refused'
Test-Case ((Get-PublicApkError 'Release' 'x86_64' $true $true 0 $releaseSigner $pinned) -match 'development package') 'public APK: the x86_64 development package is refused'
Test-Case ((Get-PublicApkError 'Release' 'arm64-v8a' $false $true 0 $releaseSigner $pinned) -match '-Fex and -Gpu') 'public APK: a package without FEXCore or the video core is refused'
$pinFile = Join-Path $Scratch 'release-certificate.txt'
Test-Case ($null -eq (Read-ReleaseCertificatePin $pinFile)) 'certificate pin: a missing file pins nothing'
[IO.File]::WriteAllText($pinFile, "# release certificate`n$($pinned.ToUpperInvariant())`n")
Test-Case ((Read-ReleaseCertificatePin $pinFile) -eq $pinned) 'certificate pin: one digest, comments ignored, case folded'
[IO.File]::WriteAllText($pinFile, "not-a-digest`n")
$pinThrew = $false
try { Read-ReleaseCertificatePin $pinFile | Out-Null } catch { $pinThrew = $true }
Test-Case $pinThrew 'certificate pin: a malformed file stops the build'
Remove-Item -LiteralPath $pinFile -Force
$buildScript = $packageSource
Test-Case ($buildScript.Contains('Get-PublicApkError $Configuration $Abi ([bool]$Fex) ([bool]$Gpu) $signerExit $signerOutput $pin') -and
    $buildScript.Contains('SonsOfSpartaPC-v$portVersion-android-arm64.apk') -and
    ([regex]::Matches($buildScript, 'Publish-PublicApk \$apk \$apkSha256 \$publicApk').Count -eq 1) -and
    $buildScript.IndexOf('Publish-PublicApk $apk') -gt $buildScript.IndexOf('Get-PublicApkError $Configuration') -and
    $buildScript -notmatch 'Remove-Item[^\r\n]*\$public') 'build-android.ps1: the public APK is written only after the signature check'
Test-Case ($buildScript.Contains("if (`$Configuration -eq 'Release' -and `$NoDist) {") -and $buildScript.Contains("Write-Ok 'dist left untouched (-NoDist)'")) 'build-android.ps1 -NoDist: dist is neither written nor cleared'

# A public APK replaces the earlier one only once its copy is verified; a failed copy keeps the earlier files.
$distFixture = Join-Path $Scratch 'dist'
New-Item -ItemType Directory -Path $distFixture | Out-Null
$newApkFile = Join-Path $Scratch 'new.apk'
[IO.File]::WriteAllBytes($newApkFile, [byte[]](1, 2, 3, 4))
$publicFixture = Join-Path $distFixture 'SonsOfSpartaPC-v0.0.0-android-arm64.apk'
[IO.File]::WriteAllBytes($publicFixture, [byte[]](9, 9))
[IO.File]::WriteAllText("$publicFixture.sha256", "old  SonsOfSpartaPC-v0.0.0-android-arm64.apk`n")
$wrongSha = Publish-PublicApk $newApkFile ('00' * 32) $publicFixture
Test-Case ($wrongSha -like '*differs from the validated APK*' -and [IO.File]::ReadAllBytes($publicFixture).Length -eq 2 -and
    [IO.File]::ReadAllText("$publicFixture.sha256").StartsWith('old') -and @(Get-ChildItem -LiteralPath $distFixture -Filter '*.new').Count -eq 0) 'public APK: a copy that differs keeps the earlier APK and SHA-256, and leaves no temporary file'
$goodSha = Get-FileSha256 $newApkFile
Test-Case ($null -eq (Publish-PublicApk $newApkFile $goodSha $publicFixture) -and (Get-FileSha256 $publicFixture) -eq $goodSha -and
    [IO.File]::ReadAllText("$publicFixture.sha256") -eq "$goodSha  SonsOfSpartaPC-v0.0.0-android-arm64.apk`n") 'public APK: a verified copy replaces the earlier APK and its SHA-256 file'
Test-Case ((Publish-PublicApk $newApkFile $goodSha 'C:\SonsOfSpartaPC-v0.0.0-android-arm64.apk') -like 'refusing to write*') 'public APK: never written to a drive root'
Test-Case ((Get-ReleaseSignatureError 0 $releaseSigner $pinned) -eq $null -and (Get-ReleaseSignatureError 0 $debugSigner $pinned) -match 'debug key' -and
    (Get-ReleaseSignatureError 0 $releaseSigner $null) -match 'no release certificate is pinned') 'release signature: the -RequireSigned check accepts only the pinned certificate'
Test-Case ($gradleText.Contains('def releaseSigned = !x86Development && releaseSigningSet.size() == releaseSigningNames.size()') -and
    -not $gradleText.Contains("GradleException('the x86_64 development package")) 'Android identity: configured signing leaves the x86_64 package unsigned instead of stopping its build'

# Video core capability identity: independent of diagnostic wording, present in stripped GPU ELF, absent in CPU-only.
$elfHeader = [byte[]](0x7f, 0x45, 0x4c, 0x46, 0x02, 0x01, 0x01, 0x00, 0x00, 0xff, 0xfe)
$gpuNative = $elfHeader + [Text.Encoding]::ASCII.GetBytes("renamed milestone: first game flip`0$($script:AndroidVideoCoreCapability)`020261207-231634-4c4915a1+local`0") + [byte[]](0x00, 0xaa)
$cpuNative = $elfHeader + [Text.Encoding]::ASCII.GetBytes("FEXCore JIT (ARM64)`0GPU milestone: first guest flip presented`020261207-231634-4c4915a1+local`0") + [byte[]](0x00, 0xbb)
$staleNative = $elfHeader + [Text.Encoding]::ASCII.GetBytes("$($script:AndroidVideoCoreCapability)`020261207-210155-4c4915a1+local`0")
$dexMatch = [Text.Encoding]::ASCII.GetBytes("dex`020261207-231634-4c4915a1+local`0")
$dexStale = [Text.Encoding]::ASCII.GetBytes("dex`020261207-210155-4c4915a1+local`0")

Test-Case ($null -eq (Test-VideoCorePackage -NativeBytes $gpuNative -GpuRequested $true)) 'video core capability: GPU-enabled stripped library accepted even when diagnostic text changed'
Test-Case ($null -eq (Test-VideoCorePackage -NativeBytes $cpuNative -GpuRequested $false)) 'video core capability: CPU-only library accepted in CPU-only mode'
Test-Case ($null -ne (Test-VideoCorePackage -NativeBytes $cpuNative -GpuRequested $true)) 'video core capability: CPU-only library rejected when -Gpu is requested (even with old milestone text)'
Test-Case ($null -ne (Test-VideoCorePackage -NativeBytes $gpuNative -GpuRequested $false)) 'video core capability: stale GPU library rejected when -Gpu is not requested'
Test-Case ($null -ne (Test-VideoCorePackage -NativeBytes $elfHeader -GpuRequested $true)) 'video core capability: missing identity rejected when -Gpu is requested'

$adrenoNative = [Text.Encoding]::ASCII.GetBytes("ELF`0adrenotools-libvulkan`0")
$hookEntries = $packaged + @("lib/$arm/libhook_impl.so", "lib/$arm/libmain_hook.so")
Test-Case ($null -eq (Test-AdrenotoolsPackage -NativeBytes $adrenoNative -Entries $hookEntries -Abi $arm -Expected $true)) 'libadrenotools: linked library with both hooks accepted'
Test-Case ($null -ne (Test-AdrenotoolsPackage -NativeBytes $adrenoNative -Entries ($packaged + @("lib/$arm/libhook_impl.so")) -Abi $arm -Expected $true)) 'libadrenotools: a missing hook is rejected'
Test-Case ($null -ne (Test-AdrenotoolsPackage -NativeBytes $cpuNative -Entries $hookEntries -Abi $arm -Expected $true)) 'libadrenotools: a library built without it is rejected'
Test-Case ($null -eq (Test-AdrenotoolsPackage -NativeBytes $cpuNative -Entries $packaged -Abi 'x86_64' -Expected $false)) 'libadrenotools: absent from a build that does not use it'
Test-Case ($null -ne (Test-AdrenotoolsPackage -NativeBytes $cpuNative -Entries $hookEntries -Abi $arm -Expected $false)) 'libadrenotools: stale hooks rejected when it is not used'

Test-Case ($null -eq (Test-PackageFingerprints -NativeBytes $gpuNative -DexBuffers @(,$dexMatch) -BuildFingerprint '20261207-231634-4c4915a1+local')) 'fingerprint check: matching Java and native fingerprints accepted'
Test-Case ($null -ne (Test-PackageFingerprints -NativeBytes $staleNative -DexBuffers @(,$dexMatch) -BuildFingerprint '20261207-231634-4c4915a1+local')) 'fingerprint check: stale native library rejected'
Test-Case ($null -ne (Test-PackageFingerprints -NativeBytes $gpuNative -DexBuffers @(,$dexStale) -BuildFingerprint '20261207-231634-4c4915a1+local')) 'fingerprint check: Java/native build fingerprint mismatch rejected'

$marked = { param([string]$Text) $elfHeader + [Text.Encoding]::ASCII.GetBytes($Text) }
Test-Case ($null -eq (Test-PortVersionMarker (& $marked "x`0SOS_PORT_VERSION=9.8.7`0y") '9.8.7' 'lib')) 'port version: the CMake version accepted'
Test-Case ($null -eq (Test-PortVersionMarker (& $marked "-DSOS_PORT_VERSION=`"9.8.6`"`0SOS_PORT_VERSION=9.8.7`0") '9.8.7' 'lib')) 'port version: a compile-line define in debug text is not the marker'
Test-Case ($null -ne (Test-PortVersionMarker (& $marked "SOS_PORT_VERSION=9.8.6`0") '9.8.7' 'lib')) 'port version: a stale version rejected'
Test-Case ($null -ne (Test-PortVersionMarker (& $marked "SOS_PORT_VERSION=9.8.7`0SOS_PORT_VERSION=9.8.6`0") '9.8.7' 'lib')) 'port version: two versions in one binary rejected'
Test-Case ($null -ne (Test-PortVersionMarker $elfHeader '9.8.7' 'lib')) 'port version: a binary without the marker rejected'
foreach ($odd in @('98.7', '9.8.70', '9.8')) {
    Test-Case ($null -ne (Test-PortVersionMarker (& $marked "SOS_PORT_VERSION=$odd`0") '9.8.7' 'lib')) "port version: $odd rejected"
}
Test-Case ($packageSource.Contains("Test-PortVersionMarker `$nativeBytes")) 'port version: checked on the packaged Android library'

function Read-SourceText([string]$Relative) {
    $path = Join-Path $root $Relative
    if (Test-Path -LiteralPath $path -PathType Leaf) { return Get-Content -LiteralPath $path -Raw }
    return ''
}
$dcpgpuSource = Read-SourceText 'gpu\shim\dcpgpu.cpp'
$jniSource = Read-SourceText 'android\native\jni_bridge.cpp'
Test-Case ($dcpgpuSource.Contains($script:AndroidVideoCoreCapability)) 'video core capability: defined in gpu/shim/dcpgpu.cpp'
Test-Case ($jniSource -and -not $jniSource.Contains($script:AndroidVideoCoreCapability)) 'video core capability: absent from the CPU-only JNI bridge'
Test-Case ($dcpgpuSource -match '(?s)dcpgpu_init\(const DcpGpuConfig\s*\*\s*config\)\s*\{.*?std::printf\("GPU: %s\\n", kVideoCoreCapabilityIdentity\);' -and $dcpgpuSource -notmatch 'identity_anchor') 'video core capability: dcpgpu_init uses the identity, no write-only anchor the optimizer can drop'

# The bundled drivers: the real descriptors, then synthetic packages served from the scratch directory.
$driverPins = Read-DriverCatalog (Join-Path $root 'android\drivers')
$byId = @{}
foreach ($p in $driverPins) { $byId[$p.id] = $p }
$mandatory = @{
    'turnip'          = @('bundled', 'turnip', '34', '16384', 'a5f5b7b3e053eae38a5609d7ea2f8d98a89eec62fa2c0997e9084f4ebf696601', '1598dca8e9c1078927a366c48e58abd6994ac552bbf2e3726c3144740cfb0cd8')
    'turnip-legacy'   = @('legacy', 'turnip', '29', '16384', '82304941a888888f2795c61fb1162d5833b4a12a071db7fda88d18b2612c500c', '95b68b3c3b4002de7ce50a910cf2e40116434994e3dc7a63e5554a0f32788e2e')
    'turnip-faux123'  = @('extra', 'turnip', '30', '16384', 'b1c473f9ed922e3ceaa58f05ec242310bdf3dc759dbe0d210ffbcc2218157180', 'c82ca60b1f4e112bde8a0f933fbcc606fe9e028b3cd45df152b480d5781600e2')
    'panvk-faux123'   = @('extra', 'panvk', '29', '4096', '8f22191c20683d75e83bcd975a9263e1d24467a8ae8cc29df7d6b946ef425f1b', '31fdc15e5a8becd21e813bcd363eec4fcb50efc7f9df957149b696e72a6b15ba')
    'panvk-jimvulkan' = @('extra', 'panvk', '31', '16384', '7e97db4d79d81ec9461d1e0676b62a865561cb56e21c151693aa25ffbe749f1c', '80acd461bdf07f5fb99af5c7f516e272103340b6775c22dcd347a6d418c7ac0d')
    'panvk-kbase'     = @('extra', 'panvk', '29', '16384', '7e2e9987bbebefb06f52b2570e61e6208503d4d3a10a395b97aea9b6e1fad9e4', '62c2b3f98ca987d5ab50b6f01e2d2c1c5b3ee995fe93666aa5da9415f65c3348')
    'turnip-stable-v2' = @('extra', 'turnip', '34', '16384', '426846964f9b9c3f182b9298a805e85c1f062a590f622cf4ddc9b0b5934a581e', 'c2dc3ff00a1016bfc96e1513a7b0e21b92ea79d33fc8076b34e5fa70b0af8e9e')
}
Test-Case ((@($byId.Keys | Sort-Object) -join ',') -eq (@($mandatory.Keys | Sort-Object) -join ',')) 'driver catalog: exactly the seven mandatory drivers are bundled'
foreach ($id in $mandatory.Keys) {
    $p = $byId[$id]
    if (-not $p) { Test-Case $false "driver catalog: $id is bundled"; continue }
    $want = $mandatory[$id]
    Test-Case ($p.role -eq $want[0] -and $p.family -eq $want[1] -and $p['min-api'] -eq $want[2] -and $p['page-size'] -eq $want[3]) "driver catalog: $id role, family, minimum API and page size"
    Test-Case ($p.sha256 -eq $want[4] -and $p['library-sha256'] -eq $want[5]) "driver catalog: $id package and library SHA-256 are the audited ones"
    Test-Case ($p.url.StartsWith('https://github.com/') -and $p.url.EndsWith("/$($p.tag)/$($p.package)") -and $p['corresponding-source'].StartsWith('https://')) "driver catalog: $id is a pinned HTTPS release asset with its corresponding source"
    Test-Case (Test-Path -LiteralPath (Join-Path $root "android\licenses\drivers\$($p.license)") -PathType Leaf) "driver catalog: $id license notice present"
    Test-Case (($p.family -eq 'panvk' -or $id -eq 'turnip-stable-v2') -eq ($p.experimental -eq 'yes')) "driver catalog: $id is experimental exactly when it is PanVK or the community Turnip"
    Test-Case (-not @($p.Needs | Where-Object { $_ -match '^(libc\.so\.\d|ld-linux|libpthread|libkgsl|libadreno|libgsl)' }).Count) "driver catalog: $id needs only Bionic and platform libraries, no glibc or KGSL"
}
Test-Case ($byId['panvk-kbase'].package -match 'Android' -and $byId['panvk-kbase'].package -notmatch 'glibc|linux') 'driver catalog: PanVK Kbase is the Android/Bionic build'
Test-Case ($byId['turnip'].generations -eq '6 7' -and $byId['turnip-legacy'].generations -eq '6 7' -and $byId['turnip-faux123'].generations -eq '6 7 8' -and $byId['turnip-stable-v2'].generations -eq '6 7 8') 'driver catalog: Adreno generations of each Turnip'
Test-Case (-not @('turnip', 'turnip-legacy', 'turnip-faux123', 'turnip-stable-v2' | Where-Object { $byId[$_]['memory-modes'] -ne 'sysmem gmem' }).Count -and -not @($driverPins | Where-Object { $_.family -eq 'panvk' -and $_['memory-modes'] }).Count) 'driver catalog: the GPU memory modes are declared by every bundled Turnip and no PanVK'
$stable = $byId['turnip-stable-v2']
Test-Case ($stable.name -eq 'Stable Turnip v2' -and $stable.version -eq '26.2.3' -and $stable.author -eq 'whitebelyash' -and $stable.tag -eq 'stu_v2' -and $stable.package -ceq 'stable-turnip-V2.zip' -and $stable['mesa-commit'].StartsWith('fbc44a3bcc')) 'driver catalog: Stable Turnip v2 is the plain stu_v2 build, not the sync variant'
Test-Case ($stable['package-min-api'] -eq '28' -and $stable['sysmem-gpus'] -eq '710 720 722 830' -and $stable['experimental-gpus'] -eq '710 720 722 812' -and $stable['suggest-gpus'] -eq '830') 'driver catalog: Stable Turnip v2 keeps its real minimum API and its SYSMEM, experimental and suggested GPUs'
Test-Case (-not @($driverPins | Where-Object { $_.id -ne 'turnip-stable-v2' -and ($_['sysmem-gpus'] -or $_['suggest-gpus'] -or $_['package-min-api']) }).Count) 'driver catalog: no other driver is forced into SYSMEM or suggested'
Test-Case ($stable['auto-gpus'] -eq '830' -and $stable['min-api'] -eq '34' -and $stable.version -eq '26.2.3' -and $stable.sha256 -eq '426846964f9b9c3f182b9298a805e85c1f062a590f622cf4ddc9b0b5934a581e' -and $stable['library-sha256'] -eq 'c2dc3ff00a1016bfc96e1513a7b0e21b92ea79d33fc8076b34e5fa70b0af8e9e') 'driver catalog: Automatic loads Stable Turnip v2 on Adreno 830 only, from Android API 34, and its hashes are the verified ones'
Test-Case (-not @($driverPins | Where-Object { $_.id -ne 'turnip-stable-v2' -and $_['auto-gpus'] }).Count) 'driver catalog: no other driver is loaded by Automatic on a GPU model'
Test-Case (@($driverPins | Where-Object { $_.id -eq 'turnip-stable-v2' }).Count -eq 1 -and @($driverPins | Where-Object { $_['library-sha256'] -eq $stable['library-sha256'] -or $_.sha256 -eq $stable.sha256 }).Count -eq 1) 'driver catalog: Stable Turnip v2 is bundled once, not duplicated under another id'
Test-Case ($byId['panvk-faux123'].models -eq 'G57 G77 G610 G615 G710' -and $byId['panvk-kbase'].models -eq 'G72 G52 G57 G78 G710 G615 G715 G720 G925 G1-Ultra' -and $byId['panvk-jimvulkan'].models -eq 'G31 G51 G52 G71 G72 G76 G57 G68 G77 G78 G610 G615 G710 G715 G720 G925 G1-Ultra') 'driver catalog: Mali models each PanVK upstream declares'
Test-Case (-not $byId['panvk-faux123'].models.Contains('G715') -and $byId['panvk-faux123']['page-size'] -eq '4096') 'driver catalog: PanVK faux123 declares no G715 and needs 4 KiB pages'
$turnipPin = $byId['turnip']

$descriptors = Join-Path $Scratch 'descriptors'
New-Item -ItemType Directory -Path $descriptors | Out-Null
$validDescriptor = (Get-Content -LiteralPath (Join-Path $root 'android\drivers\panvk-kbase.txt') -Raw) -replace "`r", ''
function Test-DescriptorRejected([string]$Name, [string]$Text) {
    $file = Join-Path $descriptors "$Name.txt"
    [IO.File]::WriteAllText($file, $Text)
    try { $null = Read-DriverPin $file; return $false } catch { return $true }
}
Test-Case (-not (Test-DescriptorRejected 'panvk-kbase' $validDescriptor)) 'driver pin: a copy of a real descriptor is accepted'
Test-Case (Test-DescriptorRejected 'other-name' $validDescriptor) 'driver pin: the id must be the file name'
Test-Case (Test-DescriptorRejected 'panvk-kbase' ($validDescriptor -replace '(?m)^role\s+extra', 'role bundled')) 'driver pin: Automatic never loads PanVK'
Test-Case (Test-DescriptorRejected 'panvk-kbase' ($validDescriptor -replace '(?m)^sha256\s+\w+', 'sha256 ABC')) 'driver pin: a malformed SHA-256 is rejected'
Test-Case (Test-DescriptorRejected 'panvk-kbase' ($validDescriptor -replace '(?m)^needs.*\n', '')) 'driver pin: the library dependencies are required'
Test-Case (Test-DescriptorRejected 'panvk-kbase' ($validDescriptor -replace '(?m)^library\s+\S+', 'library ../libvulkan.so')) 'driver pin: the library is a plain file name'
Test-Case (Test-DescriptorRejected 'panvk-kbase' ($validDescriptor -replace '(?m)^page-size\s+\d+', 'page-size 8192')) 'driver pin: only 4 KiB and 16 KiB pages'
Test-Case (Test-DescriptorRejected 'panvk-kbase' ($validDescriptor -replace '(?m)^family\s+panvk', "family turnip")) 'driver pin: a Turnip descriptor needs generations'
Test-Case (Test-DescriptorRejected 'panvk-kbase' ($validDescriptor -replace '(?m)^models.*\n', '')) 'driver pin: a PanVK descriptor needs its Mali models'
Test-Case (Test-DescriptorRejected 'panvk-kbase' ($validDescriptor -replace '(?m)^models\s+.*', 'models Mali-G57, G610')) 'driver pin: Mali models are plain G tokens'
Test-Case (Test-DescriptorRejected 'panvk-kbase' ($validDescriptor + "memory-modes sysmem`n")) 'driver pin: a PanVK driver takes no TU_DEBUG memory mode'
$stableDescriptor = (Get-Content -LiteralPath (Join-Path $root 'android\drivers\turnip-stable-v2.txt') -Raw) -replace "`r", ''
Test-Case (-not (Test-DescriptorRejected 'turnip-stable-v2' $stableDescriptor)) 'driver pin: the Stable Turnip v2 descriptor is accepted'
Test-Case (Test-DescriptorRejected 'turnip-stable-v2' ($stableDescriptor -replace '(?m)^package-min-api\s+\d+', 'package-min-api 35')) 'driver pin: the package minimum API cannot exceed the real one'
Test-Case (Test-DescriptorRejected 'turnip-stable-v2' ($stableDescriptor -replace '(?m)^memory-modes\s+.*', 'memory-modes sysmem all')) 'driver pin: only the sysmem and gmem memory modes'
Test-Case (Test-DescriptorRejected 'turnip-stable-v2' ($stableDescriptor -replace '(?m)^memory-modes\s+.*', 'memory-modes gmem')) 'driver pin: SYSMEM GPUs need the sysmem mode'
Test-Case (Test-DescriptorRejected 'turnip-stable-v2' ($stableDescriptor -replace '(?m)^sysmem-gpus\s+.*', 'sysmem-gpus A830')) 'driver pin: Adreno models are plain numbers'
$catalogDir = Join-Path $Scratch 'catalog'
New-Item -ItemType Directory -Path $catalogDir | Out-Null
foreach ($id in 'turnip', 'turnip-legacy') { Copy-Item -LiteralPath (Join-Path $root "android\drivers\$id.txt") -Destination $catalogDir }
Test-Case ((Read-DriverCatalog $catalogDir).Count -eq 2) 'driver catalog: Turnip and Turnip Legacy alone form a catalog'
Remove-Item -LiteralPath (Join-Path $catalogDir 'turnip-legacy.txt') -Force
$threw = $false
try { $null = Read-DriverCatalog $catalogDir } catch { $threw = $true }
Test-Case $threw 'driver catalog: a catalog without Turnip Legacy is rejected'
[IO.File]::WriteAllText((Join-Path $catalogDir 'turnip-legacy.txt'), ((Get-Content -LiteralPath (Join-Path $root 'android\drivers\turnip-legacy.txt') -Raw) -replace '(?m)^package\s+\S+', "package $($turnipPin.package)"))
$threw = $false
try { $null = Read-DriverCatalog $catalogDir } catch { $threw = $true }
Test-Case $threw 'driver catalog: the same package bundled twice is rejected'

function New-DriverElf([int]$Machine, [int]$Alignment) {
    $bytes = New-Object byte[] 256
    $bytes[0] = 0x7f; $bytes[1] = 0x45; $bytes[2] = 0x4c; $bytes[3] = 0x46; $bytes[4] = 2; $bytes[5] = 1
    $bytes[16] = 3; $bytes[18] = $Machine; $bytes[32] = 64; $bytes[54] = 56; $bytes[56] = 1; $bytes[64] = 1
    [BitConverter]::GetBytes([uint64]$Alignment).CopyTo($bytes, 64 + 48)
    return ,$bytes
}
Test-Case ($null -eq (Test-AndroidDriverElf (New-DriverElf 183 0x4000))) 'driver elf: 16 KiB-aligned AArch64 accepted'
Test-Case ($null -ne (Test-AndroidDriverElf (New-DriverElf 183 0x1000))) 'driver elf: 4 KiB alignment rejected for 16 KiB pages'
Test-Case ($null -eq (Test-AndroidDriverElf (New-DriverElf 183 0x1000) 0x1000)) 'driver elf: 4 KiB alignment accepted for a 4 KiB-page driver'
Test-Case ($null -ne (Test-AndroidDriverElf (New-DriverElf 62 0x4000))) 'driver elf: x86-64 rejected'

function New-AndroidNote([int]$Api) {
    $bytes = New-Object byte[] 96
    [BitConverter]::GetBytes([uint32]8).CopyTo($bytes, 40)
    [BitConverter]::GetBytes([uint32]84).CopyTo($bytes, 44)
    [BitConverter]::GetBytes([uint32]1).CopyTo($bytes, 48)
    [Text.Encoding]::ASCII.GetBytes("Android`0").CopyTo($bytes, 52)
    [BitConverter]::GetBytes([uint32]$Api).CopyTo($bytes, 60)
    return ,$bytes
}
Test-Case ((Get-AndroidNoteApi (New-AndroidNote 29)) -eq 29 -and (Get-AndroidNoteApi (New-AndroidNote 34)) -eq 34) 'driver note: the API level the library was compiled for'
Test-Case ((Get-AndroidNoteApi (New-Object byte[] 96)) -eq 0) 'driver note: a library without the note reports none'
$libPin = @{ library = 'libvulkan_panfrost.so'; 'min-api' = '29'; Needs = @('libc.so', 'libm.so', 'libdl.so') }
Test-Case ($null -eq (Test-DriverLibrary $libPin @('libc.so', 'libm.so') @('LIBC', 'LIBC_N', 'LIBC_P', 'LIBC_Q') 29)) 'driver library: Bionic symbols up to the declared API accepted'
Test-Case ($null -ne (Test-DriverLibrary $libPin @('libc.so') @('LIBC_R') 29)) 'driver library: LIBC_R (C11 threads, API 30) under a minimum of 29 rejected'
Test-Case ($null -ne (Test-DriverLibrary $libPin @('libc.so') @('LIBC') 33)) 'driver library: compiled for a newer API than declared rejected'
Test-Case ($null -ne (Test-DriverLibrary $libPin @('libc.so', 'libc.so.6') @('LIBC') 29)) 'driver library: an undeclared dependency (glibc) rejected'
Test-Case ($null -ne (Test-DriverLibrary $libPin @() @() 29)) 'driver library: no dependencies at all is not a driver'
Test-Case ($null -ne (Test-DriverLibrary $libPin @('libc.so') @('GLIBC_2.17') 29)) 'driver library: an unknown symbol version rejected'

Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem
function New-DriverZip([string]$Path, [hashtable]$Files) {
    $zip = [IO.Compression.ZipFile]::Open($Path, [IO.Compression.ZipArchiveMode]::Create)
    try {
        foreach ($name in $Files.Keys) {
            $stream = $zip.CreateEntry($name).Open()
            try { $stream.Write([byte[]]$Files[$name], 0, $Files[$name].Length) } finally { $stream.Dispose() }
        }
    } finally { $zip.Dispose() }
}
$driver = New-DriverElf 183 0x4000
$meta = [Text.Encoding]::UTF8.GetBytes('{"name":"Turnip","libraryName":"vulkan.turnip.so","minApi":34}')
$published = Join-Path $Scratch 'published.zip'
New-DriverZip $published @{ 'meta.json' = $meta; 'vulkan.turnip.so' = $driver }
$pin = @{ id = 'turnip'; name = 'Mesa Turnip'; version = '26.3.1'; family = 'turnip'; package = 'turnip.zip'; library = 'vulkan.turnip.so'; 'min-api' = '34'; 'page-size' = '16384'
    license = 'turnip-LICENSE.txt'; 'library-sha256' = (Get-BytesSha256 $driver); sha256 = (Get-FileSha256 $published) }
Test-Case ($null -eq (Test-DriverPackage $published $pin)) 'driver package: matching archive accepted'
$other = $pin.Clone(); $other['library-sha256'] = '0' * 64
Test-Case ($null -ne (Test-DriverPackage $published $other)) 'driver package: wrong library hash rejected'
$other = $pin.Clone(); $other['min-api'] = '29'
Test-Case ($null -ne (Test-DriverPackage $published $other)) 'driver package: a descriptor minimum other than the package''s rejected'
$other = $pin.Clone(); $other['family'] = 'panvk'
Test-Case ($null -ne (Test-DriverPackage $published $other)) 'driver package: a package of another family than its descriptor rejected'
$other = $pin.Clone(); $other['min-api'] = '35'; $other['package-min-api'] = '34'
Test-Case ($null -eq (Test-DriverPackage $published $other)) 'driver package: a declared package minimum is compared with meta.json'
$other['package-min-api'] = '28'
Test-Case ($null -ne (Test-DriverPackage $published $other)) 'driver package: a package minimum other than meta.json''s rejected'
$nested = Join-Path $Scratch 'nested.zip'
New-DriverZip $nested @{ 'meta.json' = $meta; '../vulkan.turnip.so' = $driver }
Test-Case ($null -ne (Test-DriverPackage $nested $pin)) 'driver package: an entry outside the root rejected'
$extraLib = Join-Path $Scratch 'extra-library.zip'
New-DriverZip $extraLib @{ 'meta.json' = $meta; 'vulkan.turnip.so' = $driver; 'libunpinned.so' = $driver }
Test-Case ($null -ne (Test-DriverPackage $extraLib $pin)) 'driver package: a library the descriptor does not pin rejected'
$smallPage = Join-Path $Scratch 'small-page.zip'
$panvkElf = New-DriverElf 183 0x1000
$panvkMeta = [Text.Encoding]::UTF8.GetBytes('{"name":"PanVK","libraryName":"libvulkan_panfrost.so","minApi":29}')
New-DriverZip $smallPage @{ 'meta.json' = $panvkMeta; 'libvulkan_panfrost.so' = $panvkElf }
$panvkPin = @{ id = 'panvk-faux123'; name = 'PanVK faux123'; version = '2.0.0'; family = 'panvk'; package = 'p.zip'; library = 'libvulkan_panfrost.so'; 'min-api' = '29'; 'page-size' = '4096'
    license = 'panvk-faux123-LICENSE.txt'; 'library-sha256' = (Get-BytesSha256 $panvkElf); sha256 = (Get-FileSha256 $smallPage) }
Test-Case ($null -eq (Test-DriverPackage $smallPage $panvkPin)) 'driver package: a 4 KiB-page PanVK declared as such accepted'
$other = $panvkPin.Clone(); $other['page-size'] = '16384'
Test-Case ($null -ne (Test-DriverPackage $smallPage $other)) 'driver package: a 4 KiB-page library declared for 16 KiB pages rejected'

$url = ([Uri]$published).AbsoluteUri
$cached = Join-Path $Scratch 'cached.zip'
$null = Get-PinnedDownload $url $pin.sha256 $cached 'test driver'
Test-Case (Test-Sha256 $cached $pin.sha256) 'driver download: fetched automatically and verified'
$null = Get-PinnedDownload 'file:///nonexistent/turnip.zip' $pin.sha256 $cached 'test driver'
Test-Case (Test-Sha256 $cached $pin.sha256) 'driver download: a verified cache needs no network'
$rejected = Join-Path $Scratch 'rejected.zip'
$failure = ''
try { $null = Get-PinnedDownload $url ('0' * 64) $rejected 'test driver' } catch { $failure = $_.Exception.Message }
Test-Case ($failure -match 'does not match its pinned SHA-256' -and -not (Test-Path -LiteralPath $rejected) -and -not (Test-Path -LiteralPath "$rejected.part")) 'driver download: a wrong hash stops the build and keeps nothing'

$assetPins = @($pin, $panvkPin)
$assetSha = @{ 'turnip' = $pin.sha256; 'panvk-faux123' = $panvkPin.sha256 }
$driverEntries = @('assets/drivers/turnip/driver.txt', 'assets/drivers/turnip/turnip.zip', 'assets/licenses/drivers/turnip-LICENSE.txt',
    'assets/drivers/panvk-faux123/driver.txt', 'assets/drivers/panvk-faux123/p.zip', 'assets/licenses/drivers/panvk-faux123-LICENSE.txt')
Test-Case ($null -eq (Test-DriverAssets -Entries $driverEntries -PackageSha256 $assetSha -Pins $assetPins -Expected $true)) 'driver assets: every bundled package accepted'
Test-Case ($null -ne (Test-DriverAssets -Entries ($driverEntries | Where-Object { $_ -notlike '*panvk-faux123-LICENSE*' }) -PackageSha256 $assetSha -Pins $assetPins -Expected $true)) 'driver assets: a missing license notice rejected'
Test-Case ($null -ne (Test-DriverAssets -Entries ($driverEntries | Where-Object { $_ -ne 'assets/drivers/panvk-faux123/p.zip' }) -PackageSha256 $assetSha -Pins $assetPins -Expected $true)) 'driver assets: a mandatory driver missing from the APK rejected'
$wrongSha = $assetSha.Clone(); $wrongSha['panvk-faux123'] = '0' * 64
Test-Case ($null -ne (Test-DriverAssets -Entries $driverEntries -PackageSha256 $wrongSha -Pins $assetPins -Expected $true)) 'driver assets: a wrong packaged hash rejected'
Test-Case ($null -ne (Test-DriverAssets -Entries ($driverEntries + 'assets/turnip/turnip.zip') -PackageSha256 $assetSha -Pins $assetPins -Expected $true)) 'driver assets: the 2.0.0 Turnip asset layout is stale'
Test-Case ($null -ne (Test-DriverAssets -Entries ($driverEntries + 'assets/drivers/panvk-faux123/copy.zip') -PackageSha256 $assetSha -Pins $assetPins -Expected $true)) 'driver assets: a duplicate driver binary rejected'
Test-Case ($null -eq (Test-DriverAssets -Entries $packaged -PackageSha256 @{} -Pins @() -Expected $false)) 'driver assets: a CPU-only APK holds no driver'
Test-Case ($null -ne (Test-DriverAssets -Entries $driverEntries -PackageSha256 @{} -Pins @() -Expected $false)) 'driver assets: a stale driver in a CPU-only APK rejected'

Test-Case ($packageSource.Contains("Read-DriverCatalog (Join-Path `$root 'android\drivers')") -and $packageSource.Contains('Test-DriverPackage') -and
    $packageSource.Contains('Test-DriverLibrary') -and $packageSource.Contains('Test-DriverAssets')) 'driver build: every descriptor is downloaded, validated and checked in the APK'
Test-Case ($gradleSource.Contains("prop('sos.driverAssets'") -and $gradleSource.Contains('licenses/drivers')) 'driver build: Gradle packages the staged drivers and their licenses'

$msys = Join-Path $Scratch 'msys64'
$msysBin = Join-Path $msys 'usr\bin'
New-Item -ItemType Directory -Path $msysBin | Out-Null
$allPackages = @($script:OpensslMsysPackages.Keys)
Test-Case ((@(Get-MissingMsysPackages $msys) -join ',') -eq ($allPackages -join ',')) 'msys2: every package of an empty installation is reported at once'
Test-Case ((@(Get-MissingMsysPackages '') -join ',') -eq ($allPackages -join ',')) 'msys2: no MSYS2 root means every package'
foreach ($tool in @($script:OpensslMsysPackages.Values | ForEach-Object { $_ })) { Set-Content -LiteralPath (Join-Path $msysBin "$tool.exe") -Value '' -NoNewline }
Test-Case (@(Get-MissingMsysPackages $msys).Count -eq 0) 'msys2: a complete installation needs nothing'
foreach ($case in @(@('head', 'coreutils'), @('make', 'make'), @('perl', 'perl'))) {
    $file = Join-Path $msysBin "$($case[0]).exe"
    Remove-Item -LiteralPath $file -Force
    Test-Case ((@(Get-MissingMsysPackages $msys) -join ',') -eq $case[1]) "msys2: a missing $($case[0]) installs only $($case[1])"
    New-Item -ItemType Directory -Path $file | Out-Null
    Test-Case ((@(Get-MissingMsysPackages $msys) -join ',') -eq $case[1]) "msys2: a directory is not the tool $($case[0])"
    Remove-Item -LiteralPath $file -Force
    Set-Content -LiteralPath $file -Value '' -NoNewline
}

$opensslScript = Join-Path $script:RepoRoot 'tools\build-openssl-android.sh'
$required = [regex]::Match((Get-Content -LiteralPath $opensslScript -Raw), '(?s)\nrequired=\(([^)]*)\)').Groups[1].Value -split '\s+' | Where-Object { $_ }
$ffmpegTools = [regex]::Match((Get-Content -LiteralPath (Join-Path $script:RepoRoot 'tools\build-ffmpeg-android.sh') -Raw), '(?m)^for tool in ([^;]+); do').Groups[1].Value -split '\s+' | Where-Object { $_ }
$x264Tools = @('bzip2', 'pkg-config')
Test-Case (@($x264Tools | Where-Object { $ffmpegTools -notcontains $_ }).Count -eq 0) 'msys2: the FFmpeg script requires bzip2 and pkg-config for x264'
$required = @($required) + $x264Tools
$provided = @($script:OpensslMsysPackages.Values | ForEach-Object { $_ }) | Where-Object { $_ -ne 'cygpath' }
Test-Case ((@($required | Sort-Object) -join ',') -eq (@($provided | Sort-Object) -join ',')) 'msys2: every tool the OpenSSL script and the x264 step require has a package, and no other'
$ffmpegStep = [regex]::Match((Get-Content -LiteralPath (Join-Path $script:RepoRoot 'tools\build-android.ps1') -Raw), '(?s)Write-Step "FFmpeg for AvPlayer.*?Invoke-MsysScript').Value
Test-Case ($ffmpegStep.Contains('$msysMissing = @(Get-MissingMsysPackages $msys)') -and $ffmpegStep.Contains('Install-MsysPackages $msys $msysMissing')) 'msys2: the FFmpeg step installs its packages even when OpenSSL is already built'

$tree = Join-Path $Scratch 'openssl-tree'
New-Item -ItemType Directory -Path $tree | Out-Null
$inputs = @('ndk=1', 'openssl=abc', 'api=30')
Test-Case (-not (Test-OpensslCurrent $tree $inputs)) 'openssl cache: an empty tree is built'
Set-Content -LiteralPath (Join-Path $tree 'libcrypto.a') -Value 'a'
Set-Content -LiteralPath (Join-Path $tree 'libssl.a') -Value 'a'
Test-Case (-not (Test-OpensslCurrent $tree $inputs)) 'openssl cache: a library without its stamp is built again'
[IO.File]::WriteAllText((Join-Path $tree 'sos-openssl-build.txt'), ($inputs -join "`n"))
Test-Case (Test-OpensslCurrent $tree $inputs) 'openssl cache: the same inputs reuse libcrypto.a and libssl.a'
Remove-Item -LiteralPath (Join-Path $tree 'libssl.a')
Test-Case (-not (Test-OpensslCurrent $tree $inputs)) 'openssl cache: a tree built before libssl.a is built again'
Set-Content -LiteralPath (Join-Path $tree 'libssl.a') -Value 'a'
Test-Case ((@($script:OpensslLibraries) -join ',') -eq 'libcrypto.a,libssl.a') 'openssl cache: both static libraries are required'
$opensslText = Get-Content -LiteralPath $opensslScript -Raw
Test-Case ($opensslText -match '(?m)^make -j"\$jobs" CC="\$cc" libcrypto\.a libssl\.a$') 'openssl build: the script makes libcrypto.a and libssl.a'
Test-Case ($opensslText -match 'for library in libcrypto\.a libssl\.a; do \[ -f "\$library" \] \|\| die') 'openssl build: the script fails when either library is missing'
Test-Case ($opensslText -notmatch '\bno-(ssl|tls|sock)\b') 'openssl build: TLS and sockets stay enabled'
Test-Case ($opensslText -notmatch 'Configure[^\n]*-D__ANDROID_API__' -and $opensslText.Contains("grep -q '__ANDROID_API__' Makefile")) 'openssl build: the API level is the compiler target only, never a -D that redefines the NDK macro'
$nativeCmake = Read-SourceText 'android\native\CMakeLists.txt'
Test-Case ($nativeCmake -match 'IMPORTED_LOCATION "\$\{SOS_OPENSSL_DIR\}/libssl\.a"') 'openssl build: the native library imports libssl.a'
Test-Case (-not (Test-OpensslCurrent $tree @('ndk=2', 'openssl=abc', 'api=30'))) 'openssl cache: another NDK rebuilds'

# -Check against an MSYS2 root that only has pacman.exe: it reports, installs nothing and writes nothing there.
$bare = Join-Path $Scratch 'bare-msys'
New-Item -ItemType Directory -Path (Join-Path $bare 'usr\bin') | Out-Null
Set-Content -LiteralPath (Join-Path $bare 'usr\bin\pacman.exe') -Value '' -NoNewline
$savedRoot = $env:MSYS2_ROOT
try {
    $env:MSYS2_ROOT = $bare
    $shell = (Get-Process -Id $PID).Path
    $report = @(& $shell -NoProfile -NonInteractive -ExecutionPolicy Bypass -File (Join-Path $script:RepoRoot 'tools\build-android.ps1') -Check 2>&1 | ForEach-Object { "$_" })
    $reportCode = $LASTEXITCODE
} finally {
    if ($null -eq $savedRoot) { Remove-Item env:MSYS2_ROOT -ErrorAction SilentlyContinue } else { $env:MSYS2_ROOT = $savedRoot }
}
Test-Case ($reportCode -eq 1 -and ($report -join "`n") -match 'MSYS2 .*coreutils.*installed by the build') '-Check: missing MSYS2 packages are reported and fail'
Test-Case (($report -join "`n") -notmatch 'installing|Build log:' -and @(Get-ChildItem -LiteralPath $bare -Recurse -Force).Count -eq 3) '-Check: nothing installed, logged or written'

# The build's own shell invocation in preflight mode (no compilation).
$realMsys = Get-Msys2Root
$sdk = Get-AndroidSdk
$ndkVersion = (Get-Content -LiteralPath (Join-Path $script:RepoRoot 'android\gradle.properties') | Where-Object { $_ -match '^sos\.ndkVersion=' }) -replace '^.*=', ''
$ndk = if ($sdk) { Join-Path $sdk "ndk\$ndkVersion" } else { '' }
if (-not $realMsys -or -not $ndk -or -not (Test-Path -LiteralPath $ndk) -or @(Get-MissingMsysPackages $realMsys).Count) {
    Write-Output 'SKIP  shell preflight: MSYS2 with the OpenSSL packages and the pinned NDK are needed'
} else {
    $saved = @{ PATH = $env:PATH; CC = $env:CC; MSYSTEM = $env:MSYSTEM; CHERE_INVOKING = $env:CHERE_INVOKING }
    try {
        $env:PATH = "$env:SystemRoot\System32;$env:SystemRoot"
        $env:CC = 'gcc'
        $preflight = @('--preflight', ($ndk -replace '\\', '/'), 'android-arm64', '30')
        $ErrorActionPreference = 'Continue'
        $old = @(& (Join-Path $realMsys 'usr\bin\bash.exe') --noprofile --norc ($opensslScript -replace '\\', '/') @preflight 2>&1 | ForEach-Object { "$_" }) -join "`n"
        $oldCode = $LASTEXITCODE
        $ErrorActionPreference = 'Stop'
        $new = @(Invoke-MsysScript $realMsys $opensslScript $preflight 6>&1 | ForEach-Object { "$_" })
        $text = $new -join "`n"
        $pathAfter = $env:PATH
    } finally {
        $ErrorActionPreference = 'Stop'
        foreach ($name in $saved.Keys) {
            if ($null -eq $saved[$name]) { Remove-Item "env:$name" -ErrorAction SilentlyContinue } else { Set-Item "env:$name" $saved[$name] }
        }
    }
    Test-Case ($oldCode -ne 0 -and $old -match 'head \(not found\)' -and $old -match 'perl \(not found\)' -and $old -match 'make \(not found\)') 'preflight: a shell without usr/bin on PATH reports every missing tool at once'
    Test-Case ($new[-1] -eq '0' -and $text -match 'preflight: passed') 'preflight: the build invocation works with only System32 on the Windows PATH'
    Test-Case ($text -match 'preflight: PATH=/usr/local/bin:/usr/bin:') 'preflight: the login shell puts /usr/bin first'
    Test-Case ($pathAfter -eq "$env:SystemRoot\System32;$env:SystemRoot") 'preflight: the Windows process PATH is not changed'
    Test-Case ($text -match 'preflight: compiler \S+/toolchains/llvm/prebuilt/[^/ ]+/bin/clang --target=aarch64-linux-android30;') 'preflight: the NDK clang is used even with CC=gcc'
}

function New-VersionFile([string]$Name, [string]$Patch, [string]$PreRelease = '') {
    $path = Join-Path $Scratch $Name
    [IO.File]::WriteAllText($path, "MAJOR=3`nMINOR=5`nPATCH=$Patch`nPRE_RELEASE_TAG=$PreRelease`nBUILD_METADATA=`nRELEASE_DATE=`"1 Jan 2026`"`nSHLIB_VERSION=3`n")
    return $path
}
Test-Case ($null -eq (Test-OpensslVersion (New-VersionFile 'VERSION-ok.dat' '7') '3.5.7')) 'openssl: the pinned release is accepted'
Test-Case ($null -ne (Test-OpensslVersion (New-VersionFile 'VERSION-old.dat' '6') '3.5.7')) 'openssl: another release is rejected'
Test-Case ($null -ne (Test-OpensslVersion (New-VersionFile 'VERSION-pre.dat' '7' 'alpha1') '3.5.7')) 'openssl: a pre-release is rejected'
Test-Case ($null -ne (Test-OpensslVersion (Join-Path $Scratch 'absent.dat') '3.5.7')) 'openssl: a tree without VERSION.dat is rejected'

$shellPath = (Get-Process -Id $PID).Path
$quick = Invoke-BoundedProcess $shellPath @('-NoProfile', '-NonInteractive', '-Command', '"on stdout"; [Console]::Error.WriteLine("on stderr"); exit 3') 60
Test-Case (-not $quick.TimedOut -and $quick.ExitCode -eq 3 -and ($quick.Lines -contains 'on stdout') -and ($quick.Lines -contains 'on stderr')) 'a bounded program that ends returns its exit code and both output streams'
$slow = Invoke-BoundedProcess $shellPath @('-NoProfile', '-NonInteractive', '-Command', 'Start-Sleep -Seconds 120') 2
Test-Case ($slow.TimedOut -and $null -eq $slow.ExitCode -and $slow.Seconds -lt 30) 'a bounded program that does not end is reported as timed out within its limit'
Test-Case ($null -eq (Get-Process -Id $slow.ProcessId -ErrorAction SilentlyContinue)) 'and the process that timed out is stopped'
$probeText = Get-Content -Raw -LiteralPath (Join-Path $PSScriptRoot '..\..\tools\build-android.ps1')
Test-Case ($probeText.Contains('Invoke-BoundedProcess $clang') -and $probeText.Contains('$FexProbeTimeoutSeconds = 180')) 'the FEX toolchain probes run under the finite limit'
Test-Case ($probeText.Contains("'vulkan-memory-allocator\LICENSE.txt'") -and $probeText.Contains("'VulkanMemoryAllocator\LICENSE'")) 'toolchain licenses: both MSYS2 VulkanMemoryAllocator folders are accepted'

# Each argument reaches the program as written: empty, spaces, quotes, backslashes and shell characters.
$echoScript = Join-Path $Scratch 'echo arguments (1).ps1'
Set-Content -LiteralPath $echoScript -Value '$args | ForEach-Object { "<$_>" }'
$sent = @('plain', '', 'with space', 'say "hi"', 'ends\', 'ends with space\', 'back\"quote', 'C:\dir (x)\[1] & ^ % ; $env ''q''.txt', "tab`there")
$echo = Invoke-BoundedProcess $shellPath (@('-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File', $echoScript) + $sent) 60
$expected = @($sent | ForEach-Object { "<$_>" })
Test-Case ($echo.ExitCode -eq 0 -and ($echo.Lines -join "`n") -ceq ($expected -join "`n")) "bounded process: every argument arrives as written ($($echo.Lines -join ' '))"

# The tree of the timed out program is stopped, and nothing else.
function Start-Sleeper([int]$Seconds) {
    $info = New-Object System.Diagnostics.ProcessStartInfo
    $info.FileName = $shellPath
    $info.Arguments = "-NoProfile -NonInteractive -Command Start-Sleep -Seconds $Seconds"
    $info.UseShellExecute = $false
    $info.CreateNoWindow = $true
    [Diagnostics.Process]::Start($info)
}
$childIdFile = Join-Path $Scratch 'child.id'
$startChild = "`$c = Start-Process -FilePath '$shellPath' -ArgumentList '-NoProfile', '-NonInteractive', '-Command', 'Start-Sleep -Seconds 40' -NoNewWindow -PassThru; Set-Content -LiteralPath '$childIdFile' -Value `$c.Id"
function Get-ChildOfTest {
    if (Test-Path -LiteralPath $childIdFile) { Get-Process -Id ([int](Get-Content -LiteralPath $childIdFile)) -ErrorAction SilentlyContinue }
}
$bystander = Start-Sleeper 60
try {
    $tree = Invoke-BoundedProcess $shellPath @('-NoProfile', '-NonInteractive', '-Command', "$startChild; Start-Sleep -Seconds 40") 12
    Start-Sleep -Milliseconds 500
    Test-Case ($tree.TimedOut -and (Test-Path -LiteralPath $childIdFile) -and $null -eq (Get-ChildOfTest)) 'bounded process: a timeout stops what the program started'
    Test-Case (-not $bystander.HasExited) 'bounded process: an unrelated process is left running'

    Remove-Item -LiteralPath $childIdFile -Force -ErrorAction SilentlyContinue
    $held = Invoke-BoundedProcess $shellPath @('-NoProfile', '-NonInteractive', '-Command', $startChild) 30
    Test-Case (-not $held.TimedOut -and $held.ExitCode -eq 0 -and $held.Seconds -lt 30) 'bounded process: a pipe left open by a child does not outlast the limit'
} finally {
    $left = Get-ChildOfTest
    if ($left) { $left.Kill() }
    if (-not $bystander.HasExited) { $bystander.Kill() }
    $bystander.Dispose()
}

$helper = [regex]::Match((Get-Content -LiteralPath (Join-Path $root 'tools\_android_package.ps1') -Raw), '(?s)function Invoke-BoundedProcess\(.*?\n\}').Value
Test-Case ($helper -and -not $helper.Contains('ArgumentList.Add') -and $helper.Contains('if (-not $process.HasExited)') -and
    $helper.Contains('/PID $processId /T /F') -and $helper -notmatch '/IM |Stop-Process' -and $helper.Contains('$process.Dispose()')) 'bounded process: Windows PowerShell 5.1 compatible, and only its own tree is stopped'


# SoftFloat-3e notices: the terms are the source banners, and the FEX build file beside them is not a source.
$banner = @('/*============================================================================', '',
    'This C source file is part of the SoftFloat IEEE Floating-Point Arithmetic', 'Package, Release 3e, by John R. Hauser.', '',
    'Copyright 2011, 2012, 2013, 2014 The Regents of the University of California.', 'All rights reserved.', '',
    '=============================================================================*/') -join "`n"
$variant = $banner -replace '2011, 2012, 2013, 2014', '2017'
$softFloatFixture = Join-Path $Scratch 'softfloat'
New-Item -ItemType Directory -Path (Join-Path $softFloatFixture 'include'), (Join-Path $softFloatFixture 'src') | Out-Null
[IO.File]::WriteAllText((Join-Path $softFloatFixture 'CMakeLists.txt'), "add_library(softfloat_3e STATIC src/a.c)`n")
[IO.File]::WriteAllText((Join-Path $softFloatFixture 'README.txt'), "no banner`n")
[IO.File]::WriteAllText((Join-Path $softFloatFixture 'include\a.h'), ($banner -replace "`n", "`r`n") + "`r`n")
[IO.File]::WriteAllText((Join-Path $softFloatFixture 'src\a.c'), "$banner`n#include <stdint.h>`n")
[IO.File]::WriteAllText((Join-Path $softFloatFixture 'src\b.c'), "`n$variant`n")
function Get-HeaderFailure([string]$Directory) {
    try { $null = Get-SourceLicenseHeaders $Directory; return '' } catch { return $_.Exception.Message }
}
$collected = @()
try { $collected = @(Get-SourceLicenseHeaders $softFloatFixture) } catch { Write-Output $_.Exception.Message }
Test-Case ($collected.Count -eq 2 -and $collected[0] -ceq $banner -and $collected[1] -ceq $variant) 'FEX notices: SoftFloat-3e terms are the distinct source banners, CRLF or LF, and CMakeLists.txt is not a source'
$windowsPowerShell = Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe'
$helperScript = (Join-Path $root 'tools\_android_package.ps1') -replace "'", "''"
$probe = "`$ErrorActionPreference = 'Stop'; Set-StrictMode -Version Latest; . '$helperScript'; " +
    "@(Get-SourceLicenseHeaders '$($softFloatFixture -replace "'", "''")').Count"
$legacy = Invoke-BoundedProcess $windowsPowerShell @('-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-Command', $probe) 30
Test-Case (-not $legacy.TimedOut -and $legacy.ExitCode -eq 0 -and ($legacy.Lines -join '|') -eq '2') "FEX notices: Windows PowerShell 5.1 collects the same SoftFloat-3e banners ($($legacy.Lines -join ' '))"
$unlicensed = Join-Path $softFloatFixture 'src\c.c'
[IO.File]::WriteAllText($unlicensed, "#include <stdint.h>`n")
$absent = Get-HeaderFailure $softFloatFixture
[IO.File]::WriteAllText($unlicensed, "/*====`n helpers`n====*/`n")
$decorative = Get-HeaderFailure $softFloatFixture
$sourceless = Join-Path $Scratch 'softfloat-sourceless'
New-Item -ItemType Directory -Path $sourceless | Out-Null
Copy-Item -LiteralPath (Join-Path $softFloatFixture 'CMakeLists.txt') -Destination $sourceless
Test-Case ($absent -like 'c.c has no license header*' -and $decorative -like 'c.c has no license header*' -and
    (Get-HeaderFailure $sourceless) -like 'no source files found*') 'FEX notices: a source without license terms, or a tree without sources, still fails'
$buildText = Get-Content -Raw -LiteralPath (Join-Path $root 'tools\build-android.ps1')
$ignoredFilters = @(Get-ChildItem -LiteralPath (Join-Path $root 'tools') -Filter '*.ps1' |
        Where-Object { (Get-Content -Raw -LiteralPath $_.FullName) -match 'Get-ChildItem[^|\r\n]*\s-(Include|Exclude)\s' } | ForEach-Object { $_.Name })
Test-Case ($buildText.Contains("Get-SourceLicenseHeaders (Join-Path `$fexSrc 'External\SoftFloat-3e')") -and
    $buildText.Contains('catch { Stop-Tool "SoftFloat-3e: ') -and $ignoredFilters.Count -eq 0) "FEX notices: the build stops on missing SoftFloat-3e terms, with no filter Windows PowerShell ignores $($ignoredFilters -join ', ')"

# StrictMode: "$x = if (...) { @(...) } else { @() }" unrolls to $null or a scalar, whose .Count throws (build_064:
# a fresh FEX checkout without patches.applied).
function Get-UnrolledCountVariables([string]$Text) {
    @([regex]::Matches($Text, '(?m)^\s*\$(\w+)\s*=\s*if\s*\(.*\{\s*@\(') | ForEach-Object { $_.Groups[1].Value } |
        Sort-Object -Unique | Where-Object { $Text -match ('\$' + $_ + '\.Count\b') })
}
$unrolled = @('build-android.ps1', '_android_package.ps1', '_android_verify.ps1', '_android_logs.ps1', 'android-logs.ps1', 'make-android-icon.ps1',
        '_android_adb.ps1', '_android_signing.ps1', '_android_device.ps1', 'build-android-device.ps1' | ForEach-Object {
        $name = $_
        Get-UnrolledCountVariables (Get-Content -Raw -LiteralPath (Join-Path $root "tools\$name")) | ForEach-Object { "${name}: `$$_" }
    })
Test-Case ($unrolled.Count -eq 0) "StrictMode: no Android script counts an if-assigned array $($unrolled -join ', ')"
$fresh = '    $applied = if (Test-Path -LiteralPath $marker) { @(Get-Content -LiteralPath $marker) } else { @() }' + "`n" + '    if ($applied.Count -gt $stamps.Count) { }'
Test-Case (@(Get-UnrolledCountVariables $fresh).Count -eq 1) 'StrictMode: the build_064 FEX marker form is detected'
$markerScratch = Join-Path $Scratch 'fex-marker'
New-Item -ItemType Directory -Path $markerScratch | Out-Null
$markerBlock = [regex]::Match($probeText, '(?m)^\s*\$applied = @\(\)\r?\n\s*if \(Test-Path -LiteralPath \$marker\).*$').Value
foreach ($lines in @(@(), @('a'), @('a', 'b'))) {
    $marker = Join-Path $markerScratch "patches-$($lines.Count).applied"
    if ($lines.Count) { [IO.File]::WriteAllLines($marker, [string[]]$lines) }
    $applied = $null
    $counted = $null
    try { Invoke-Expression $markerBlock; $counted = $applied.Count } catch { $counted = $null }
    Test-Case ($markerBlock -and $counted -eq $lines.Count) "FEX patch marker with $($lines.Count) line(s) is counted under StrictMode"
}

# -VerifyOnly: the build's own checks on the APK it left, finalizing only after all of them.
$buildOnly = Get-Content -LiteralPath (Join-Path $root 'tools\build-android.ps1') -Raw
$verifySource = Get-Content -LiteralPath (Join-Path $root 'tools\_android_verify.ps1') -Raw
$verifyOnly = [regex]::Match($buildOnly, '(?ms)^if \(\$VerifyOnly\) \{.*?^\}').Value
$sharedCall = ". (Join-Path `$PSScriptRoot '_android_verify.ps1')"
Test-Case ($verifyOnly.Contains($sharedCall) -and $buildOnly.TrimEnd().EndsWith($sharedCall)) 'package: a build and -VerifyOnly run the same checks'
$building = 'Invoke-MsysScript|Install-SdkPackages|Install-MsysPackages|Get-PinnedDownload|Sync-\w|Invoke-Logged \$gradle|Invoke-Logged \(Join-Path \$cmakeDir|ninja'
Test-Case ($verifyOnly -and $verifyOnly -notmatch "$building|Remove-Item|Remove-AndroidOutput" -and $verifySource -notmatch $building) '-VerifyOnly builds, downloads and installs nothing'
$finalize = $verifySource.IndexOf('Move-Item -LiteralPath $apk -Destination $finalApk')
$checks = @('zipalign -P 16 check failed', 'LOAD segments are not 16 KiB-aligned', 'apksigner verify failed', 'JNI symbols',
    'Get-UnpackagedNeededLibraries', '$videoCoreError', '$driverError', '$missingNotices.Count', '$gameData.Count', '$iconError', '$fingerprintError', '$portVersionError')
$late = @($checks | Where-Object { $verifySource.IndexOf($_) -lt 0 -or $verifySource.LastIndexOf($_) -gt $finalize })
Test-Case ($finalize -gt 0 -and [regex]::Matches($verifySource, 'Move-Item ').Count -eq 1 -and $late.Count -eq 0) "package: the APK gets its final name only after every check $($late -join ', ')"
Test-Case ($verifySource -match 'foreach \(\$lib in @\(Get-ChildItem -LiteralPath \$verify -Filter ''\*\.so''\)\) \{\s*\$needed = ') 'package: the NEEDED entries of every packaged library are checked'
$made = Get-FingerprintHeader '20261214-041835-e211a28c+local'
Test-Case ((Get-HeaderFingerprint $made) -ceq '20261214-041835-e211a28c+local') 'fingerprint header: -VerifyOnly reads what the build wrote'
Test-Case ($null -eq (Get-HeaderFingerprint '#define OTHER "x"') -and $null -eq (Get-HeaderFingerprint '#define SOS_BUILD_FINGERPRINT "a b"')) 'fingerprint header: anything else is not a fingerprint'
$ffmpegScript = Get-Content -LiteralPath (Join-Path $root 'tools\build-ffmpeg-android.sh') -Raw
Test-Case ($verifySource.Contains("'assets/licenses/ffmpeg/COPYING.GPLv2'") -and $verifySource.Contains("'assets/licenses/ffmpeg/x264-COPYING.txt'") -and
    $ffmpegScript.Contains('src/COPYING.GPLv2') -and $ffmpegScript.Contains('"$licenses/x264-COPYING.txt"')) 'licenses: the FFmpeg and x264 GPL texts the FFmpeg step writes are required in a -Gpu package'
$manifestText = Get-Content -LiteralPath (Join-Path $root 'android\app\src\main\AndroidManifest.xml') -Raw
Test-Case ($manifestText.Contains('android.permission.INTERNET')) 'Android online: the package may open network sockets'
Test-Case (-not [regex]::IsMatch($manifestText, 'MANAGE_EXTERNAL_STORAGE|READ_EXTERNAL_STORAGE|WRITE_EXTERNAL_STORAGE|requestLegacyExternalStorage')) 'Android storage: no broad storage permission; game files come through the system picker and the app folders'

# Launcher icon: from the preserved original, as adaptive, round and legacy icons in every density.
function Get-PngSize([string]$Path) {
    $bytes = [IO.File]::ReadAllBytes($Path)
    if ($bytes.Length -lt 24 -or [BitConverter]::ToString($bytes, 0, 8) -ne '89-50-4E-47-0D-0A-1A-0A') { return $null }
    @(([int]$bytes[18] * 256 + $bytes[19]), ([int]$bytes[22] * 256 + $bytes[23]))
}
$resDir = Join-Path $root 'android\app\src\main\res'
$iconOriginal = Join-Path $root 'android\app\branding\android-sos-icon-original.png'
Test-Case ((Test-Path -LiteralPath $iconOriginal) -and (Test-Sha256 $iconOriginal 'dbc02c9d16cfcab5ae07c670061101147d32b3a9f415295c288351ec827ed3d0')) 'Android icon: the original artwork is kept unchanged under android\app\branding'
$iconSource = Join-Path $root 'android\app\branding\android-sos-icon.png'
$iconSourceSize = if (Test-Path -LiteralPath $iconSource) { Get-PngSize $iconSource } else { $null }
Test-Case ($iconSourceSize -and $iconSourceSize[0] -eq 460 -and $iconSourceSize[1] -eq 460) 'Android icon: the 460x460 source image is kept under android\app\branding'
Test-Case (-not (Test-Path -LiteralPath (Join-Path $root 'android-sos-icon.png'))) 'Android icon: no copy of the source image stays in the repository root'
$iconDensities = [ordered]@{ mdpi = 1.0; hdpi = 1.5; xhdpi = 2.0; xxhdpi = 3.0; xxxhdpi = 4.0 }
$iconBad = @()
foreach ($density in $iconDensities.Keys) {
    foreach ($entry in @(@('ic_launcher_foreground.png', 108), @('ic_launcher.png', 48), @('ic_launcher_round.png', 48))) {
        $path = Join-Path $resDir "mipmap-$density\$($entry[0])"
        $size = if (Test-Path -LiteralPath $path) { Get-PngSize $path } else { $null }
        $expected = [int]($entry[1] * $iconDensities[$density])
        if (-not $size -or $size[0] -ne $expected -or $size[1] -ne $expected) { $iconBad += "$density/$($entry[0])" }
    }
}
Test-Case ($iconBad.Count -eq 0) "Android icon: foreground (108 dp), legacy and round (48 dp) PNGs exist at every density with the right size $($iconBad -join ', ')"
foreach ($adaptiveName in 'ic_launcher.xml', 'ic_launcher_round.xml') {
    $adaptivePath = Join-Path $resDir "mipmap-anydpi-v26\$adaptiveName"
    $adaptiveText = if (Test-Path -LiteralPath $adaptivePath) { Get-Content -LiteralPath $adaptivePath -Raw } else { '' }
    Test-Case ($adaptiveText.Contains('<adaptive-icon') -and $adaptiveText.Contains('@color/ic_launcher_background') -and
        $adaptiveText.Contains('@mipmap/ic_launcher_foreground')) "Android icon: $adaptiveName is an adaptive icon with a background and a foreground"
}
$backgroundPath = Join-Path $resDir 'values\ic_launcher_background.xml'
Test-Case ((Test-Path -LiteralPath $backgroundPath) -and (Get-Content -LiteralPath $backgroundPath -Raw) -match 'name="ic_launcher_background">#[0-9A-Fa-f]{6}<') 'Android icon: the adaptive background color is defined'
Test-Case ($manifestText.Contains('android:icon="@mipmap/ic_launcher"') -and $manifestText.Contains('android:roundIcon="@mipmap/ic_launcher_round"')) 'Android icon: the manifest names the icon and the round icon'

Add-Type -AssemblyName System.Drawing
function Read-Bitmap([string]$Path) {
    $image = [System.Drawing.Image]::FromFile($Path)
    try { New-Object System.Drawing.Bitmap $image } finally { $image.Dispose() }
}
function Get-Thumbnail($Bitmap, [single]$From, [single]$Size) {
    $small = New-Object System.Drawing.Bitmap 16, 16
    $graphics = [System.Drawing.Graphics]::FromImage($small)
    $graphics.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
    $graphics.PixelOffsetMode = [System.Drawing.Drawing2D.PixelOffsetMode]::HighQuality
    $graphics.DrawImage($Bitmap, (New-Object System.Drawing.RectangleF 0, 0, 16, 16),
        (New-Object System.Drawing.RectangleF $From, $From, $Size, $Size), [System.Drawing.GraphicsUnit]::Pixel)
    $graphics.Dispose()
    $small
}
function Get-MeanDifference($First, $Second) {
    $sum = 0
    foreach ($x in 2..13) {
        foreach ($y in 2..13) {
            $a = $First.GetPixel($x, $y); $b = $Second.GetPixel($x, $y)
            $sum += [math]::Abs($a.R - $b.R) + [math]::Abs($a.G - $b.G) + [math]::Abs($a.B - $b.B)
        }
    }
    $sum / (12 * 12 * 3)
}
if (Test-Path -LiteralPath $iconSource) {
    $art = Read-Bitmap $iconSource
    $fill = $art.GetPixel(0, 0)
    $hex = '#{0:X2}{1:X2}{2:X2}' -f $fill.R, $fill.G, $fill.B
    Test-Case ([math]::Max($fill.R, [math]::Max($fill.G, $fill.B)) -lt 32 -and (Get-Content -LiteralPath $backgroundPath -Raw).Contains(">$hex<")) "Android icon: the adaptive background is the dark fill around the artwork ($hex)"

    # The helmets must stay inside the 66 dp circle (radius 200 of the 76 dp artwork) and not be shrunk far below it.
    function Test-Lit([int]$X, [int]$Y) { $p = $art.GetPixel($X, $Y); [math]::Max($p.R, [math]::Max($p.G, $p.B)) -gt 60 }
    $farthest = 0.0; $left = 460; $right = 0
    for ($y = 3; $y -lt 457; $y += 3) {
        for ($x = 3; $x -lt 457; $x += 3) {
            if ((Test-Lit $x $y) -and (Test-Lit ($x - 3) $y) -and (Test-Lit ($x + 3) $y)) {
                $farthest = [math]::Max($farthest, [math]::Sqrt(($x - 230) * ($x - 230) + ($y - 230) * ($y - 230)))
                $left = [math]::Min($left, $x); $right = [math]::Max($right, $x)
            }
        }
    }
    Test-Case ($farthest -le 201 -and $farthest -ge 180 -and ($right - $left) -ge 320) "Android icon: the subject fills the safe circle without leaving it (radius $([int]$farthest), width $($right - $left))"

    $stale = @(); $opacity = @()
    $whole = Get-Thumbnail $art 0 460
    $cropped = Get-Thumbnail $art 27.6 404.8
    foreach ($density in $iconDensities.Keys) {
        $scale = $iconDensities[$density]
        $foreground = Read-Bitmap (Join-Path $resDir "mipmap-$density\ic_launcher_foreground.png")
        $legacy = Read-Bitmap (Join-Path $resDir "mipmap-$density\ic_launcher.png")
        $round = Read-Bitmap (Join-Path $resDir "mipmap-$density\ic_launcher_round.png")
        $artPx = [int](76 * $scale); $offset = [int](($foreground.Width - $artPx) / 2); $half = [int]($foreground.Width / 2)
        $edge = $legacy.Width - 1; $middle = [int]($legacy.Width / 2)
        if ($foreground.GetPixel(0, 0).A -ne 0 -or $foreground.GetPixel($offset - 2, $half).A -ne 0 -or $foreground.GetPixel($half, $half).A -ne 255 -or
            $legacy.GetPixel(0, 0).A -ne 255 -or $legacy.GetPixel($edge, $edge).A -ne 255 -or
            $round.GetPixel(0, 0).A -ne 0 -or $round.GetPixel($edge, $edge).A -ne 0 -or $round.GetPixel($middle, $middle).A -ne 255) { $opacity += $density }
        $thumbs = @((Get-Thumbnail $foreground $offset $artPx), (Get-Thumbnail $legacy 0 $legacy.Width), (Get-Thumbnail $round 0 $round.Width))
        if ((Get-MeanDifference $thumbs[0] $whole) -gt 6) { $stale += "$density/foreground" }
        if ((Get-MeanDifference $thumbs[1] $cropped) -gt 6) { $stale += "$density/legacy" }
        if ($round.GetPixel($middle, $middle).ToArgb() -ne $legacy.GetPixel($middle, $middle).ToArgb()) { $stale += "$density/round" }
        foreach ($bitmap in @($foreground, $legacy, $round) + $thumbs) { $bitmap.Dispose() }
    }
    Test-Case ($opacity.Count -eq 0) "Android icon: the foreground is transparent around the artwork, the legacy icon opaque and the round icon clear at its corners $($opacity -join ', ')"
    Test-Case ($stale.Count -eq 0) "Android icon: every density shows the current artwork (rerun tools\make-android-icon.ps1) $($stale -join ', ')"
    foreach ($bitmap in $art, $whole, $cropped) { $bitmap.Dispose() }
}

function New-IconDump([string]$Without) {
    $lines = @('    resource 0x7f010000 color/ic_launcher_background', '      () #ff090706')
    foreach ($name in 'ic_launcher', 'ic_launcher_foreground', 'ic_launcher_round') {
        $lines += "    resource 0x7f020000 mipmap/$name"
        $lines += foreach ($density in 'mdpi', 'hdpi', 'xhdpi', 'xxhdpi', 'xxxhdpi') { "      ($density) (file) res/a.png type=PNG" }
        if ($name -ne 'ic_launcher_foreground') { $lines += '      (anydpi) (file) res/b.xml type=XML' }
    }
    ($lines | Where-Object { -not $Without -or $_ -notmatch $Without }) -join "`n"
}
Test-Case ($null -eq (Get-LauncherIconError (New-IconDump ''))) 'Android icon in the APK: a complete resource table passes'
foreach ($missing in 'color/', '\(hdpi\)', '\(xxxhdpi\)', '\(anydpi\)', 'mipmap/ic_launcher_round') {
    Test-Case ([bool](Get-LauncherIconError (New-IconDump $missing))) "Android icon in the APK: a table without $missing is refused"
}

$touchJava = Join-Path $root 'android\app\src\main\java\io\github\sonsofspartapc'
$onScreenGame = Get-Content -LiteralPath (Join-Path $touchJava 'GameActivity.java') -Raw
$onScreenMenu = Get-Content -LiteralPath (Join-Path $touchJava 'TouchMenu.java') -Raw
$padScan = [regex]::Match($onScreenGame, '(?s)private void updatePads\(\) \{.*?\r?\n    \}').Value
Test-Case ($padScan.Contains('nativePadDevices(') -and $padScan -notmatch 'applyTouchSettings|nativePadVirtualEnabled|onScreen' -and
    $onScreenGame.Contains('boolean shown = touchSettings.onScreenController;') -and $onScreenGame.Contains('NativeBridge.nativePadVirtualEnabled(shown);') -and
    $onScreenGame.Contains('if (touchSettings.upgradedFromAuto) {') -and $onScreenMenu.Contains('{t.t("Off"), t.t("On")}') -and
    $onScreenMenu -notmatch '"Auto"') 'Android touch: the on-screen controller follows only the Off | On choice, never the gamepads'
# Show Settings Button hides the menu button and its touch area, whatever the controller, and never the way back.
$onScreenOverlay = Get-Content -LiteralPath (Join-Path $touchJava 'TouchControllerOverlay.java') -Raw
$onScreenLayout = Get-Content -LiteralPath (Join-Path $touchJava 'TouchLayout.java') -Raw
$backScan = [regex]::Match($onScreenGame, '(?s)public void onBackPressed\(\) \{.*?\r?\n    \}').Value
$launcherController = Get-Content -LiteralPath (Join-Path $root 'launcher\on_screen_controller.h') -Raw
Test-Case ($onScreenGame.Contains('touch.apply(shown, touchSettings.settingsButton);') -and $padScan -notmatch 'settingsButton' -and
    $onScreenOverlay.Contains('} else if (layout.menuButtonShown()) {') -and
    $onScreenLayout.Contains('if (menuButton && distance(x, y, menuX(), MENU_Y) < MENU_RADIUS + 10) {') -and
    $onScreenMenu.Contains('t.t("Show Settings Button")') -and $onScreenMenu.Contains('settings.settingsButton = on;')) 'Android touch: the settings button follows its own Off | On choice, drawn and touchable only while On, never the gamepads'
Test-Case ($backScan.Contains('else showMenu();') -and $backScan.Contains('NativeBridge.nativeGameMenuKey(NativeBridge.UI_KEY_BACK)') -and
    $launcherController.Contains('kSettingsButtonName[] = "Show Settings Button"') -and $launcherController.Contains('"settings_button"') -and
    (Get-Content -LiteralPath (Join-Path $root 'launcher\launcher.cpp') -Raw).Contains('SettingsButtonRow(ui, touch);')) 'Android touch: with the settings button Off the menu opens with Android Back, and the launcher turns the button on again'

# The game screen hides the system bars with the platform's insets controller only, again at every event that can bring
# them back, dialogs included, and never touches the safe area, the cutout mode or the insets the overlay reads.
$immersiveSource = Get-Content -LiteralPath (Join-Path $touchJava 'ImmersiveBars.java') -Raw
$focusScan = [regex]::Match($onScreenGame, '(?s)public void onWindowFocusChanged\(boolean focus\) \{.*?\r?\n    \}').Value
Test-Case ($focusScan.Contains('ImmersiveBars.Event.FOCUS_GAINED') -and $focusScan.Contains('ImmersiveBars.Event.FOCUS_LOST') -and
    $onScreenGame.Contains('immersive(ImmersiveBars.Event.CREATE);') -and $onScreenGame.Contains('immersive(ImmersiveBars.Event.RESUME);') -and
    $onScreenGame.Contains('immersive(ImmersiveBars.Event.SURFACE);') -and $onScreenGame.Contains('immersive(ImmersiveBars.Event.ORIENTATION);') -and
    ([regex]::Matches($onScreenGame, 'immersive\(ImmersiveBars\.Event\.CONTROLLER\);')).Count -eq 2 -and
    $onScreenGame.Contains('bars.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);') -and
    $onScreenGame.Contains('bars.hide(WindowInsets.Type.systemBars());') -and $onScreenGame -notmatch 'SYSTEM_UI_FLAG|setSystemUiVisibility|BEHAVIOR_DEFAULT') 'Android immersive: bars hidden by the insets controller at creation, focus, resume, surface, rotation and controller changes, a swipe still reveals them'
Test-Case ($onScreenGame.Contains('handler.removeCallbacks(recheckBars);') -and $onScreenGame.Contains('barState.insets(visible)') -and
    $onScreenGame.Contains('NativeWorkerService.mark(log, "game screen: the system bars stayed visible; hidden again (') -and
    $onScreenGame.Contains('navigation " + navigationMode()') -and $immersiveSource -notmatch 'import android') 'Android immersive: a bar that stays visible is hidden again and logged, with the navigation mode, by a policy free of Android types'
Test-Case ($onScreenGame.Contains('LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES') -and $onScreenGame.Contains('safeArea = safeAreaOf(insets);') -and
    $onScreenGame.Contains('sendSafeArea(view.getWidth(), view.getHeight());') -and $onScreenGame -notmatch 'consumeSystemWindowInsets|setDecorFitsSystemWindows\(true\)' -and
    $onScreenOverlay.Contains('return super.onApplyWindowInsets(insets);') -and
    $onScreenMenu -notmatch '\.show\(\)' -and $onScreenOverlay -notmatch '\.show\(\)' -and $onScreenMenu.Contains('GameActivity.showImmersive(dialog);') -and
    $onScreenGame.Contains('showImmersive(textEntry);')) 'Android immersive: the safe area and cutout mode are unchanged and every game dialog hides the bars of its own window'

# The activity destroys its surface while the game screen is away (realme RMX3630: during the first-run icon preparation).
$vkPlatform = Get-Content -LiteralPath (Join-Path $root 'gpu\shadps4\video_core\renderer_vulkan\vk_platform.cpp') -Raw
$vkSwapchain = Get-Content -LiteralPath (Join-Path $root 'gpu\shadps4\video_core\renderer_vulkan\vk_swapchain.cpp') -Raw
$surfaceWindow = Get-Content -LiteralPath (Join-Path $root 'android\native\gpu_window_android.cpp') -Raw
$androidSurface = [regex]::Match($vkPlatform, '(?s)#if defined\(VK_USE_PLATFORM_ANDROID_KHR\).*?vkCreateAndroidSurfaceKHR').Value
$swapchainCtor = [regex]::Match($vkSwapchain, '(?s)Swapchain::Swapchain\(.*?\r?\n}').Value
Test-Case ($androidSurface.Contains('if (!window_info.render_surface)') -and
    $swapchainCtor -match '(?s)while \(!surface\) \{\s*if \(!window\.WaitForSurface\(\)\)' -and
    $swapchainCtor.IndexOf('WaitForSurface') -lt $swapchainCtor.IndexOf('CreateSurface(') -and
    $surfaceWindow -match '(?s)bool WindowSDL::WaitForSurface\(\) const \{.*dcp_game_surface_wait\(250, nullptr\).*runtime_is_cancelled\(\)') 'Android surface: the first swapchain waits for a published surface and never hands Vulkan a null window'
# nativeGameSurface holds the UI thread until the renderer lets the replaced window go.
$vkPresenter = Get-Content -LiteralPath (Join-Path $root 'gpu\shadps4\video_core\renderer_vulkan\vk_presenter.cpp') -Raw
$videoOutDriver = Get-Content -LiteralPath (Join-Path $root 'gpu\shadps4\core\libraries\videoout\driver.cpp') -Raw
Test-Case ($vkPresenter -match 'bool Presenter::CanPresent\(\) \{\s*ReleaseReplacedSurface\(\);' -and
    $vkPresenter -match 'void Presenter::PresentLoadingFrame\(\) \{\s*ReleaseReplacedSurface\(\);' -and
    $vkPresenter -match '(?s)void Presenter::ReleaseReplacedSurface\(\) \{\s*#ifdef __ANDROID__\s*if \(swapchain\.SurfaceReplaced\(\)\) \{\s*swapchain\.ReleaseSurface\(\);' -and
    $videoOutDriver -match '(?s)Mark\(DcpStartupWatch::Vblank\);\s*#ifdef __ANDROID__.{0,200}?if \(dcp_game_surface_stale\(\)\) \{\s*RunPresenter\(\[\] \{ presenter->ReleaseReplacedSurface\(\); \}, true\);\s*\}\s*#endif\s*if \(DebugState\.IsGuestThreadsPaused\(\)\)' -and
    $vkSwapchain -match '(?s)void Swapchain::ReleaseSurface\(\) \{\s*Destroy\(\);.*?destroySurfaceKHR\(surface\);\s*surface = nullptr;.*?window\.UnbindSurface\(\);') 'Android surface: a replaced or destroyed window is released before each flip and at the next vblank when the game shows no frame'
Test-Case ($vkSwapchain.Contains('return !surface || QuerySurface() != DcpPresent::SurfaceState::NoArea;') -and
    $swapchainCtor -match '(?s)while \(!created && !surface\) \{\s*if \(!window\.WaitForSurface\(\)\)' -and
    $swapchainCtor.IndexOf('while (!created && !surface)') -lt $swapchainCtor.IndexOf('ASSERT_MSG(created')) 'Android surface: a released surface is never queried, and one lost while the first swapchain is created is waited for again'

$pipelineSource = Get-Content -LiteralPath (Join-Path $root 'gpu\shadps4\video_core\renderer_vulkan\vk_graphics_pipeline.cpp') -Raw
$depthStencil = [regex]::Match($pipelineSource, '(?s)\.pDepthStencilState = \((.*?)\)\s*\?').Groups[1].Value
Test-Case ($depthStencil.Contains('!instance.IsExtendedDynamicState3Supported()') -and $depthStencil.Contains('!eds1') -and
    $depthStencil.Contains('!instance.IsDepthBoundsSupported()') -and
    $pipelineSource -match '(?s)DCP_GPU_MILESTONE\("first graphics pipeline sent to the driver"\);\s*pipeline = create\(pipeline_info, ""\);\s*DCP_GPU_MILESTONE\("first graphics pipeline created"\);') 'Mali: pDepthStencilState is NULL only when depth bounds are dynamic too, and the first pipeline creation is a boot milestone'

$fexSource = Get-Content -LiteralPath (Join-Path $root 'src\guest_cpu_fex.cpp') -Raw
$runtimeC = Get-Content -LiteralPath (Join-Path $root 'src\runtime.c') -Raw
$moduleC = [IO.File]::ReadAllText((Join-Path $root 'src\runtime_module.c'))
$signalDescribe = [regex]::Match($runtimeC, '(?s)size_t runtime_signal_describe_guest_address\(.*?\r?\n}').Value
$signalLocate = [regex]::Match($moduleC, '(?s)int runtime_module_signal_locate\(.*?\r?\n}').Value
Test-Case ($fexSource -match '(?s)AppendHex\(out, size, n, guest_rip\);\s*n = runtime_signal_describe_guest_address\(' -and
    $signalDescribe.Contains('runtime_module_signal_locate(') -and $signalDescribe -notmatch 'printf|malloc' -and
    $signalLocate.Contains('pthread_mutex_trylock(&module_lock)') -and $signalLocate -notmatch 'pthread_mutex_lock|printf') 'FEX guest fault: the rip names its module and RVA, without a lock wait or formatting in the signal handler'

$launcherSource = Get-Content -LiteralPath (Join-Path $root 'launcher\launcher.cpp') -Raw
$driverPage = Get-Content -LiteralPath (Join-Path $root 'launcher\android_driver_page.cpp') -Raw
$driverStore = Get-Content -LiteralPath (Join-Path $root 'android\app\src\main\java\io\github\sonsofspartapc\VulkanDriverStore.java') -Raw
$bootSource = Get-Content -LiteralPath (Join-Path $root 'android\native\game_boot.c') -Raw
Test-Case ($driverPage.Contains('Command("rate " + key + (verdict == "bad" ? " clear" : " bad"));') -and
    $driverPage.Contains('catalog.recommended_why') -and $driverPage.Contains('Command("diagnose");') -and
    $driverStore.Contains('case "diagnose":') -and $bootSource.Contains('if (dcp_vulkan_driver_take_diagnostics_request()) {') -and
    ([regex]::Matches($bootSource, 'setenv\("SOS_PIXEL_DIAG"').Count -eq 1)) 'Android GPU driver: the player rates the last picture, sees the device recommendation, and Capture next start reaches the game process once'

# Dragon's Crown Pro 2.1.0: GPU Memory Mode, driver order, Quad Rendering and Android Performance Hints.
$nativeCmake = Get-Content -LiteralPath (Join-Path $root 'android\native\CMakeLists.txt') -Raw
$gameActivity = Get-Content -LiteralPath (Join-Path $root 'android\app\src\main\java\io\github\sonsofspartapc\GameActivity.java') -Raw
$jniBridge = Get-Content -LiteralPath (Join-Path $root 'android\native\jni_bridge.cpp') -Raw
$driverRowsBody = [regex]::Match($driverPage, '(?s)void AndroidDriverPage::Rows\(trg::Ui& ui\) \{.*?\n\}').Value
$selectorBody = [regex]::Match($driverPage, '(?s)void AndroidDriverPage::Selector\(trg::Ui& ui\) \{.*?\n\}').Value
Test-Case ([regex]::IsMatch($driverRowsBody, 'Selector\(ui\);\s+MemoryMode\(ui\);') -and ([regex]::Matches($driverPage, 'MemoryMode\(ui\)')).Count -eq 1) 'Android drivers: GPU Memory Mode sits directly below the driver selection, outside the information dialog'
$driverNames = @(Get-ChildItem -LiteralPath (Join-Path $root 'android\drivers') -Filter '*.txt' |
        ForEach-Object { [regex]::Match((Get-Content -LiteralPath $_.FullName -Raw), '(?m)^name +([^\r\n]+?) *\r?$').Groups[1].Value } | Sort-Object)
Test-Case (($driverNames -join '|') -eq 'PanVK Faux123|PanVK JimVulkan|PanVK Kbase|Stable Turnip v2|Turnip (Mesa)|Turnip Faux123|Turnip Legacy (Mesa)' -and
    $selectorBody.Contains('DriversByName(catalog)') -and $selectorBody.IndexOf('"Automatic (Recommended)"') -lt $selectorBody.IndexOf('DriversByName(catalog)') -and
    $selectorBody.IndexOf('"System Driver"') -lt $selectorBody.IndexOf('DriversByName(catalog)')) 'Android drivers: seven bundled drivers; Automatic and System stay first, the rest are listed by name'
Test-Case ($driverStore.Contains('custom, extra, recommendation, selected.memory)') -and $driverStore.Contains('case "memory":') -and
    $jniBridge.Contains('recommended.c_str(), memory.c_str()}') -and $jniBridge.Contains('static constexpr jsize kFields = 16;')) 'GPU memory mode: the choice reaches the native policy with the 16 driver fields'
$nativeDriverText = Get-Content -LiteralPath (Join-Path $root 'android\native\vulkan_driver.cpp') -Raw
$turnipLoad = [regex]::Match($nativeDriverText, '(?s)void\* LoadPackage\(State& s\) \{.*?\n\}').Value
$loadHeader = Get-Content -Raw -LiteralPath (Join-Path $root 'android\native\vulkan_driver_load.h')
Test-Case ([regex]::Matches($turnipLoad, 'adrenotools_open_libvulkan\(').Count -eq 1 -and $turnipLoad.Contains('LoadWithMemoryMode<void*>(environment, s.memory.mode, announce, open, verify)') -and $turnipLoad.IndexOf('const auto open') -lt $turnipLoad.IndexOf('adrenotools_open_libvulkan(') -and $turnipLoad.IndexOf('adrenotools_open_libvulkan(') -lt $turnipLoad.IndexOf('LoadWithMemoryMode<void*>(')) 'GPU memory mode: the package library opens only inside the load sequence that sets TU_DEBUG first (the order itself is driven by the Android host model tests)'
Test-Case (-not $nativeDriverText.Contains('setenv("TU_DEBUG"') -and [regex]::Matches($nativeDriverText, 'setenv\(name, value\.c_str\(\), 1\)').Count -eq 1 -and -not $loadHeader.Contains('setenv') -and -not $loadHeader.Contains('getenv')) 'GPU memory mode: the load sequence reaches the environment only through the Environment interface a test can replace'
Test-Case ($driverStore.Contains('String autoGpus = pin == null ? "" : pin.autoGpus;') -and [regex]::Matches($driverStore, 'experimentalGpus, autoGpus\}').Count -eq 2 -and $driverStore.Contains('NativeBridge.nativeAdrenoModel(root.getAbsolutePath())), pins)')) 'Adreno auto selection: the driver fields carry auto-gpus and the native Adreno model reaches the recommendation'
Test-Case ($jniBridge.Contains('f[14].c_str(), f[15].c_str()}') -and $jniBridge.Contains('NativeBridge_nativeAdrenoModel(JNIEnv* env, jclass,') -and (Get-Content -Raw -LiteralPath (Join-Path $root 'android\app\src\main\java\io\github\sonsofspartapc\NativeBridge.java')).Contains('static native int nativeAdrenoModel(String healthDir);')) 'Adreno auto selection: the JNI bridge reads 16 package fields and has the Adreno model query'
$adrenoHeader = Get-Content -Raw -LiteralPath (Join-Path $root 'android\native\vulkan_driver.h')
Test-Case ($adrenoHeader.Contains('const char *auto_gpus;') -and $adrenoHeader.Contains('int dcp_vulkan_driver_adreno_model(const char *health_dir);') -and $nativeDriverText.Contains('package.auto_gpus = Text(in.auto_gpus);') -and $nativeDriverText.Contains('extern "C" int dcp_vulkan_driver_adreno_model(const char* health_dir)')) 'Adreno auto selection: the native package carries auto-gpus and exports the Adreno model query'
$adpfSource = Get-Content -LiteralPath (Join-Path $root 'android\native\dcp_adpf_android.cpp') -Raw
$threadSource = Get-Content -LiteralPath (Join-Path $root 'src\runtime_thread.c') -Raw
$hostStart = [regex]::Match($threadSource, '(?s)static void \*host_start\(void \*p\) \{.*?\n\}').Value
$swapSource = Get-Content -LiteralPath (Join-Path $root 'gpu\shadps4\core\libraries\videoout\driver.cpp') -Raw
$frameThreads = 'UnityGfxDeviceWorker', 'Gfx Task Executor'
Test-Case ($nativeCmake.Contains('dcp_adpf_android.cpp') -and $adpfSource.Contains('getenv("SOS_ADPF")') -and -not $adpfSource.Contains('RenderDLThread') -and
    -not @($frameThreads | Where-Object { -not $adpfSource.Contains("`"$_`"") }).Count -and $adpfSource.Contains('dlsym(lib, name)') -and
    $adpfSource.Contains('"APerformanceHint_getPreferredUpdateRateNanos"') -and $adpfSource.Contains('__system_property_get("debug.sos.adpf", property);')) 'Android Performance Hints: built in, looked up at run time, SOS_ADPF and debug.sos.adpf turn them off for diagnosis, frame group = the Unity render threads'
Test-Case (-not [regex]::IsMatch($adpfSource, 'sched_set|setpriority|SustainedPerformance|WakeLock')) 'Android Performance Hints: no clock, affinity or priority is forced, so thermal and battery limits stay Android''s'
Test-Case ($bootSource -match '(?s)dcp_adpf_configure\(\);\s*dcp_adpf_register_current_thread\(DCP_ADPF_TICK\);\s*run_loader\(argc, argv\);\s*dcp_adpf_unregister_current_thread\(\);' -and
    $bootSource.IndexOf('dcp_adpf_shutdown();') -gt $bootSource.IndexOf('drain_guest_threads();') -and [regex]::Matches($bootSource, 'dcp_adpf_describe\(hints, sizeof\(hints\)\);').Count -eq 2 -and $bootSource.Contains('if (beats == 6 || beats % 60 == 0) log_performance_hints();') -and
    $hostStart -match 'release_guest_state\(t\);\s*#ifdef __ANDROID__\s*dcp_adpf_unregister_current_thread\(\);' -and $threadSource.Contains('dcp_adpf_guest_thread_named(name);') -and
    $swapSource.Contains('DcpAdpf::OnFlip();') -and (Get-Content -LiteralPath (Join-Path $root 'android\native\gpu_window_android.cpp') -Raw).Contains('dcp_adpf_set_background(background);')) 'Android Performance Hints: each run configures, registers the game thread, leaves exited guest threads, follows the background, logs its state during the run and at its end, and shuts down'
Test-Case ($bootSource.Contains('setenv("SOS_QUAD_LIST_ROUTE", route, 1);') -and $bootSource.Contains('unsetenv("SOS_QUAD_LIST_ROUTE");') -and
    $bootSource.Contains('strcmp(value, "triangles") == 0 ? "triangles"') -and $launcherSource.Contains('{"triangles", "Indexed Triangles"}')) 'Display: Quad Rendering reaches the video core'
$hintOption = 'Performance ?Hints|android_performance_hints'
$optionSources = @(Get-ChildItem -LiteralPath (Join-Path $root 'launcher') -Recurse -File -Include '*.cpp', '*.h', '*.c', '*.inc' | Where-Object { $_.Name -ne 'bug_report.cpp' }) +
    @(Get-ChildItem -LiteralPath (Join-Path $root 'android\app\src\main') -Recurse -File -Include '*.java', '*.xml')
Test-Case ($optionSources.Count -gt 50 -and -not @($optionSources | Select-String -Pattern $hintOption -List).Count -and
    -not [regex]::IsMatch($bootSource, '"android_performance_hints"')) 'Android Performance Hints: automatic, with no option, text or translation in the launcher or the app, and an old settings line is not read'
Test-Case (([regex]::Matches($gameActivity, 'touch\.prompts\(ControllerPrompts\.of\(getFilesDir\(\)\)\);')).Count -eq 3) 'on-screen controller: the buttons follow Controller prompts at start, at the menu and on resume'

$nativeCmake = Get-Content -LiteralPath (Join-Path $root 'android\native\CMakeLists.txt') -Raw
$installerList = [regex]::Match($nativeCmake, '(?s)set\(installer_sources(.*?)\)').Groups[1].Value
Test-Case ($installerList.Contains('launcher/controller_icons.cpp') -and $installerList.Contains('launcher/icon_bundle.cpp') -and
    $nativeCmake -match '(?s)foreach \(source IN LISTS installer_sources\)\s*set_property\(SOURCE \$\{root\}/\$\{source\} APPEND PROPERTY COMPILE_OPTIONS \$\{SOS_ANDROID_INSTALLER_OPT\}\)') 'Controller icons: the first-run preparation is optimized in the Debug APK like the installer'

$gameActivity = Get-Content -LiteralPath (Join-Path $root 'android\app\src\main\java\io\github\sonsofspartapc\GameActivity.java') -Raw
$jniBridge = Get-Content -LiteralPath (Join-Path $root 'android\native\jni_bridge.cpp') -Raw
$cancelBoot = [regex]::Match($jniBridge, '(?s)nativeCancelGameBoot\(JNIEnv\*, jclass\) \{.*?\r?\n}').Value
Test-Case ($gameActivity.Contains('preparation.update(NativeBridge.nativeGamePreparation(), now)') -and
    $gameActivity.Contains('deadline.firstFrameOverdue(now, preparation.elapsedMs(now), NativeBridge.nativeGameFrames())') -and
    $gameActivity.Contains('handler.post(preparationPoll);') -and $gameActivity -notmatch 'Thread\.sleep' -and
    $cancelBoot.IndexOf('sos_controller_icons_cancel();') -ge 0 -and $cancelBoot.IndexOf('sos_controller_icons_cancel();') -lt $cancelBoot.IndexOf('dcp_game_boot_cancel();') -and
    $launcherSource.Contains('PrepareControllerIcons(media, cache, work, &g_icon_progress)')) 'Controller icons: the game screen shows the measured preparation, Back cancels it, and the first-frame limit leaves it out'

$javaDir = Join-Path $root 'android\app\src\main\java\io\github\sonsofspartapc'
$launcherJava = Get-Content -LiteralPath (Join-Path $javaDir 'LauncherActivity.java') -Raw
$soundHeader = Get-Content -LiteralPath (Join-Path $root 'src\trophies\trophy_sound.h') -Raw
Test-Case ([regex]::IsMatch($soundHeader, '#ifdef __ANDROID__\s+#include "trophies/trophy_sound_android.h"') -and
    [regex]::IsMatch($launcherJava, '(?s)void onStart\(\) \{.*?if \(ready\) NativeBridge\.nativeAudioForeground\(true\);') -and
    [regex]::IsMatch($launcherJava, '(?s)void onStop\(\) \{.*?if \(ready\) NativeBridge\.nativeAudioForeground\(false\);')) 'Android parity: the launcher trophy chime plays through AAudio and pauses with the launcher'
$gameBoot = Get-Content -LiteralPath (Join-Path $root 'android\native\game_boot.c') -Raw
$bootJni = [regex]::Match($jniBridge, '(?s)NativeBridge_nativeGameBoot\(JNIEnv\* env, jclass,.*?\r?\n}').Value
Test-Case ($gameActivity.Contains('boolean bootClean = NativeBridge.nativeGameBootClean();') -and
    $gameActivity.Contains('clean = bootClean;') -and -not $gameActivity.Contains('clean = true;') -and
    $gameBoot.Contains('const int clean = !stuck && !dcp_game_exit_frozen() && (g_boot.stop_kind == STOP_GUEST_EXIT') -and
    $bootJni.Contains('g_game_boot_status.store(result, std::memory_order_release);') -and
    $jniBridge.Contains('return g_game_boot_status.load(std::memory_order_acquire) == 0 ? JNI_TRUE : JNI_FALSE;') -and
    $launcherJava.Contains('SessionOutcome.discardsLog(exit, clean, DiagnosticLog.detailed(new File(gamePath())))')) 'Bug Report: an Exit Game whose shutdown faulted, left guest threads or closed a frozen game keeps its session log with Detailed logging off'
# The two screens keep native state: a recreation ends the running game, or starts a second launcher beside the first.
[xml]$manifest = Get-Content -LiteralPath (Join-Path $root 'android\app\src\main\AndroidManifest.xml') -Raw
$handled = @{}
foreach ($activity in $manifest.manifest.application.activity) {
    $handled[$activity.GetAttribute('name', 'http://schemas.android.com/apk/res/android')] =
        $activity.GetAttribute('configChanges', 'http://schemas.android.com/apk/res/android').Split('|')
}
$screenChanges = 'orientation', 'screenSize', 'smallestScreenSize', 'screenLayout', 'density', 'fontScale', 'fontWeightAdjustment',
    'colorMode', 'touchscreen', 'keyboard', 'keyboardHidden', 'navigation', 'uiMode', 'mcc', 'mnc'
Test-Case (-not @($screenChanges + 'locale' + 'layoutDirection' | Where-Object { $handled['.GameActivity'] -notcontains $_ }).Count) 'Android game screen: no configuration change recreates it, so a language, font or theme change keeps the game running'
Test-Case (-not @($screenChanges | Where-Object { $handled['.LauncherActivity'] -notcontains $_ }).Count -and
    $handled['.LauncherActivity'] -notcontains 'locale' -and
    (Get-Content -LiteralPath (Join-Path $root 'android\native\launcher_host_android.cpp') -Raw) -match
    '(?s)int sos_launcher_android_run\(.*?static std::mutex one_launcher;\s*const std::scoped_lock running\(one_launcher\);.*?setenv\(') 'Android launcher: only a language change recreates it, and the new one starts after the last one closed'
Test-Case ($gameActivity -match 'if \(NativeBridge\.nativeGameStopping\(\) && deadline\.stopping\(now\)\)' -and
    $gameActivity -match '(?s)if \(deadline\.stopOverdue\(now\)\) \{.*?leave\(\);' -and $gameActivity.Contains('deadline.visible(true, ') -and
    $gameActivity.Contains('deadline.visible(false, ') -and $jniBridge.Contains('return dcp_game_boot_stopping() ? JNI_TRUE : JNI_FALSE;')) 'Android game screen: Exit Game and every native stop are bounded, and time in the background is not a missing first frame'
# A guest thread waiting in the runtime leaves only when its wait ends; the game thread is one of them.
$stopThreads = [regex]::Match($gameBoot, '(?s)static void stop_guest_threads\(void\) \{.*?\r?\n\}').Value
$condBlock = [regex]::Match([IO.File]::ReadAllText((Join-Path $root 'src\runtime_mutex.c')), '(?s)static int cond_block\(.*?\r?\n\}').Value
Test-Case ($stopThreads.IndexOf('guest_cpu_halt();') -ge 0 -and $stopThreads.IndexOf('guest_cpu_halt();') -lt $stopThreads.IndexOf('g_cancel_flag = 1;') -and
    $stopThreads.IndexOf('g_cancel_flag = 1;') -lt $stopThreads.IndexOf('runtime_umtx_cancel_all();') -and
    $condBlock -match '(?s)dcp_stopped\(DCP_CANCELLED\)\) \{.*?pthread_mutex_unlock\(&m->native\);\s*return ECANCELED;') 'Android stop: guest code is halted before any wait ends, every umtx wait is woken, and a stopped condition wait leaves its mutex free'
Test-Case ($gameActivity.Contains('.putExtra(EXTRA_PID, Process.myPid())') -and
    $launcherJava -match '(?s)private void startGame\(long deadline\) \{.*?alive\(lastGamePid\)\) \{\s*main\.postDelayed\(\(\) -> startGame\(deadline\), LAST_GAME_POLL_MS\);\s*return;.*?startActivityForResult\(new Intent\(this, GameActivity\.class\)') 'Android launcher: a second game start waits, bounded, until the last game process ended'
# A document provider throws IllegalArgumentException, not IOException, for a document whose storage was removed.
$importerJava = Get-Content -LiteralPath (Join-Path $javaDir 'GameImporter.java') -Raw
$scanFolder = [regex]::Match($importerJava, '(?s)Scanned scanFolder\(.*?\r?\n    \}').Value
$copyScanned = [regex]::Match($importerJava, '(?s)File copyScanned\(.*?\r?\n    \}').Value
$pickedPackage = [regex]::Match($launcherJava, '(?s)void pickedPackage\(.*?\r?\n    \}').Value
$importPackage = [regex]::Match($driverStore, '(?s)Installed importPackage\(.*?\r?\n    \}').Value
Test-Case ([regex]::Matches($scanFolder, 'RuntimeException e').Count -eq 2 -and $scanFolder -notmatch 'SecurityException' -and
    $copyScanned.Contains('catch (IOException | RuntimeException e)') -and $pickedPackage.Contains('catch (IOException | RuntimeException e)') -and
    $importPackage.Contains('catch (IOException | RuntimeException e)')) 'Android launcher: a picked folder, package or driver whose storage was removed is reported and never ends the launcher'
$logCopy =Get-Content -LiteralPath (Join-Path $javaDir 'LogCopy.java') -Raw
$logCopies = Get-Content -LiteralPath (Join-Path $javaDir 'LogCopies.java') -Raw
$service = Get-Content -LiteralPath (Join-Path $javaDir 'NativeWorkerService.java') -Raw
$scrubJni = [regex]::Match($jniBridge, '(?s)NativeBridge_nativeScrubLog\(.*?\r?\n}').Value
# Files.copy keeps the private log's owner-only mode, which adb cannot read.
Test-Case ($logCopy.Contains('file.setReadable(true, false)') -and -not $logCopy.Contains('Files.copy(') -and
    $service.Contains('LogCopies.follow(context, log)') -and $scrubJni.Contains('sos::ScrubText(') -and $scrubJni.Contains('catch (...)') -and
    $logCopies.Contains('"/SonsOfSpartaPC/Logs/"')) 'Android log copies: readable by adb, filtered, followed in every native process'

$needles = @(Get-LocalPathNeedles @('D:\build\repo', 'C:/msys64', '', 'x'))
$latin = [Text.Encoding]::GetEncoding(28591)
Test-Case (@(Get-LocalPathLeaks $latin.GetBytes("a C:/msys64/usr/local/ssl b") $needles) -contains 'C:/msys64') 'local paths: an MSYS2 folder compiled into a library is found'
Test-Case (@(Get-LocalPathLeaks $latin.GetBytes("d:/BUILD/repo/x.cpp") $needles) -contains 'D:/build/repo') 'local paths: a slash and case variant of a build folder is found'
Test-Case (@(Get-LocalPathLeaks ([byte[]](@(0) + [Text.Encoding]::Unicode.GetBytes('C:\Users\someone'))) $needles) -contains 'C:\Users\') 'local paths: UTF-16LE at an odd offset is found'
Test-Case (@(Get-LocalPathLeaks $latin.GetBytes('/nonexistent/openssl DEBUG /usr/local/ssl') $needles).Count -eq 0) 'local paths: neutral folders pass, and empty or short folders add no needle'
Test-Case ($packageSource.Contains('Get-LocalPathNeedles @($root, $sdk, (Get-Msys2Root), $env:USERPROFILE)') -and $packageSource.Contains('Get-LocalPathLeaks (Read-ZipEntryBytes $zip $entry.FullName) $needles')) 'local paths: the release APK validation scans every entry'
Test-Case ($opensslText.Contains('--prefix=/nonexistent/openssl --openssldir=/nonexistent/openssl') -and $opensslText.Contains("MSYS2_ARG_CONV_EXCL='-DOPENSSLDIR=;-DENGINESDIR=;-DMODULESDIR='")) 'openssl build: no build-machine folder is compiled into libcrypto'

if ($script:Failures) {
    Write-Output "FAIL  $($script:Failures) Android package validator check(s) failed"
    exit 1
}
Write-Output 'PASS  Android package validator tests'
exit 0
