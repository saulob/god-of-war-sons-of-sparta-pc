# Headless proof of the guest entry boundary (src\guest_entry.c): a guest entry called from the host sees a zero
# frame pointer, its prologue saves zero, both SysV arguments arrive, a supplied guest stack is used, the entry's
# result is returned and the host RSP/RBP are restored. The loader and guest threads must use it, and a mutation
# that removes the zero frame pointer must fail. Also the guest call marshalling FEX hosts use (tests\guest_call_tests.cpp,
# with a recording guest_call_full), the guest CPUID bits of ARM64 hosts and the GuestThread prefix the guest reads, compiled
# for Windows x86-64 and, with the NDK, Android ARM64 and x86-64. No game, launcher, GPU or window is started.
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
. (Join-Path $PSScriptRoot '_common.ps1')
. (Join-Path $PSScriptRoot '_mutation.ps1')

$temp = New-SosTestDirectory 'guest_entry'
$test = Join-Path $root 'tests\guest_entry_tests.c'
$entry = Join-Path $root 'src\guest_entry.c'

try {
    $tc = Resolve-Toolchain 'auto'
    $env:PATH = "$($tc.Bin);$env:PATH"
    $clang = Join-Path $tc.Bin 'clang.exe'
    $flags = @('--target=x86_64-w64-mingw32', '-std=c11', '-Wall', '-Wextra', '-Werror', '-fno-omit-frame-pointer',
        '-I', (Join-Path $root 'src'))

    $exe = Join-Path $temp 'guest_entry_tests.exe'
    & $clang @flags $test $entry '-o' $exe
    if ($LASTEXITCODE -ne 0) { throw 'could not compile the guest entry test' }
    $run = Invoke-TimedProgram $exe 120
    ($run.Text -split "`r?`n") | Where-Object { $_ -match '^\s+\[(ok|fail)\]|tests:|timed out' } | ForEach-Object { Write-Host $_ }
    $result = $run.Code

    $calls = Join-Path $temp 'guest_call_tests.exe'
    & (Join-Path $tc.Bin 'clang++.exe') '--target=x86_64-w64-mingw32' '-std=c++23' '-Wall' '-Wextra' '-Werror' `
        '-I' (Join-Path $root 'src') (Join-Path $root 'tests\guest_call_tests.cpp') '-o' $calls
    if ($LASTEXITCODE -ne 0) { throw 'could not compile the guest call marshalling test' }
    $marshal = Invoke-TimedProgram $calls 30
    ($marshal.Text -split "`r?`n") | Where-Object { $_ -match '^\s+\[(ok|fail)\]|tests:|timed out' } | ForEach-Object { Write-Host $_ }
    if ($marshal.Code -ne 0) { $result = 1 }
    & $clang @flags '-fsyntax-only' (Join-Path $root 'tests\guest_cpuid_bits_tests.c')
    if ($LASTEXITCODE -eq 0) {
        Write-Host '  [ok]   the guest CPUID bits of ARM64 hosts equal the x86 ones'
    } else {
        Write-Host '  [fail] the guest CPUID bits of ARM64 hosts differ from the x86 ones'
        $result = 1
    }

    $loader = Get-Content -LiteralPath (Join-Path $root 'src\loader.c') -Raw
    $thread = Get-Content -LiteralPath (Join-Path $root 'src\runtime_thread.c') -Raw
    $source = Get-Content -LiteralPath $entry -Raw
    # Entry contract per host: x86-64 hosts run the guest through the SysV trampoline; emulating hosts (ARM64 + FEX) go
    # through the guest CPU, and every callback the guest receives is one it can call.
    $entryContract = {
        param([string]$Loader, [string]$Thread, [string]$Entry)
        ([regex]::Matches($Loader, 'sos_guest_enter\(')).Count -eq 1 -and
        $Loader.Contains('sos_guest_enter((void *)(image + entry), &params, (void *)guest_exit, NULL);') -and
        $Loader.Contains('const uintptr_t exit_callback = (uintptr_t)sos_guest_handler((const void *)guest_exit, "guest exit");') -and
        $Loader.Contains('runtime_thread_enter_on_stack((void *)(image + entry), &params, (void *)exit_callback, stack, MAIN_STACK);') -and
        $Loader -notmatch '\(\(Entry\)' -and
        $Thread -match '(?s)if \(guest_cpu_backend\(\)==GUEST_CPU_NATIVE\) \{\s*result=sos_guest_enter\(entry,arg0,arg1,\(unsigned char \*\)stack\+size-64\);\s*\} else \{.*?result=\(void \*\)\(uintptr_t\)guest_call_on_stack\(\(uintptr_t\)entry,args,2,\(unsigned char \*\)stack\+size-64\);' -and
        $Entry -match '(?s)#if !defined\(__x86_64__\).*?guest_call_on_stack\(\(uintptr_t\)entry, args, 2, stack_top\).*?guest_call\(\(uintptr_t\)entry, args, 2\).*?#else'
    }
    if (& $entryContract $loader $thread $source) {
        Write-Host '  [ok]   the loader enters the guest through the zero-frame trampoline on x86-64 and through the guest CPU elsewhere'
    } else {
        Write-Host '  [fail] the loader still calls the guest entry directly or does not use the trampoline on both targets'
        $result = 1
    }
    $rawExit = $loader.Replace('(void *)exit_callback, stack', '(void *)guest_exit, stack')
    $directEntry = $loader.Replace('GUEST_SECTION(1);', '((Entry)(image + entry))(&params, guest_exit);')
    $noBackendBranch = $thread.Replace('if (guest_cpu_backend()==GUEST_CPU_NATIVE) {', 'if (1) {')
    if ((& $entryContract $loader $thread $source) -and -not (& $entryContract $rawExit $thread $source) -and -not (& $entryContract $directEntry $thread $source) -and
        -not (& $entryContract $loader $noBackendBranch $source)) {
        Write-Host '  [ok]   a raw exit callback, a direct entry call and an unconditional trampoline are refused'
    } else {
        Write-Host '  [fail] the guest entry contract accepts a broken loader or thread layer'
        $result = 1
    }
    if ($thread.Contains('sos_guest_enter((void *)t->entry,t->argument,NULL,NULL)') -and
        -not $thread.Contains('t->entry(t->argument)')) {
        Write-Host '  [ok]   guest threads enter through the same zero-frame trampoline'
    } else {
        Write-Host '  [fail] guest threads still call their entry directly'
        $result = 1
    }
    if ($source.Contains('xorl %ebp, %ebp') -and $source.Contains('sos_guest_enter')) {
        Write-Host '  [ok]   the trampoline clears the guest frame pointer'
    } else {
        Write-Host '  [fail] the trampoline does not clear the guest frame pointer'
        $result = 1
    }

    $line = '"xorl %ebp, %ebp\n"'
    if (-not $source.Contains($line)) { throw 'the zero-frame line is not in the expected form' }
    $mutatedSource = $source -replace ('(?m)^\s*' + [regex]::Escape($line) + '.*\r?\n'), ''
    $mutatedEntry = Join-Path $temp 'guest_entry_mutated.c'
    Set-Content -LiteralPath $mutatedEntry -Value $mutatedSource -NoNewline
    $mutatedExe = Join-Path $temp 'guest_entry_tests_mutated.exe'
    & $clang @flags '-w' $test $mutatedEntry '-o' $mutatedExe
    if ($LASTEXITCODE -ne 0) { throw 'could not compile the mutated guest entry trampoline' }
    $mutated = Invoke-TimedProgram $mutatedExe 120
    if ($mutated.Code -ne 0 -and $mutated.Text -match '\[fail\]' -and $mutated.Text -match 'zero frame pointer') {
        Write-Host '  [ok]   removing the zero frame pointer is detected'
    } else {
        Write-Host "  [fail] removing the zero frame pointer was not detected (exit $($mutated.Code))"
        $result = 1
    }

    # GuestThread is the guest's pthread handle: its static asserts hold the offsets the 1.01 executable reads.
    $layoutBody = [regex]::Match($thread, '(?s)typedef void \*\(ABI \*GuestEntry\)\(void \*\);.*?\} GuestThread;\r?\n(?:_Static_assert\([^\n]*\r?\n)+').Value
    if (-not $layoutBody -or ([regex]::Matches($layoutBody, '_Static_assert\(')).Count -lt 7) { throw 'the GuestThread layout and its asserts are not in the expected form' }
    $layoutHead = "#include <stddef.h>`n#include <stdint.h>`n#include <pthread.h>`n#include <setjmp.h>`n#define ABI`n" +
        "typedef struct { unsigned char opaque[512]; } RuntimeThreadSignals;`ntypedef struct { unsigned char opaque[48]; } GuestCpuActivity;`ntypedef unsigned long long sos_jmp_buf[32];`n"
    $layout = Join-Path $temp 'guest_thread_layout.c'
    $layoutMutated = Join-Path $temp 'guest_thread_layout_mutated.c'
    $hostField = 'int detached, finished, joined, host_owned, dtors_ran;'
    if (-not $layoutBody.Contains($hostField)) { throw 'the GuestThread host fields are not in the expected form' }
    Set-Content -LiteralPath $layout -Value ($layoutHead + $layoutBody) -NoNewline
    Set-Content -LiteralPath $layoutMutated -Value ($layoutHead + $layoutBody.Replace($hostField, "$hostField void *host_only_field;")) -NoNewline
    $layoutTargets = @(@{ Name = 'Windows x86-64'; Clang = $clang; Flags = @('--target=x86_64-w64-mingw32') })
    $sdk = @($env:ANDROID_HOME, $env:ANDROID_SDK_ROOT, $(if ($env:LOCALAPPDATA) { Join-Path $env:LOCALAPPDATA 'Android\Sdk' })) |
        Where-Object { $_ -and (Test-Path -LiteralPath $_) } | Select-Object -First 1
    $ndkLine = Get-Content -LiteralPath (Join-Path $root 'android\gradle.properties') | Where-Object { $_ -match '^\s*sos\.ndkVersion\s*=' } | Select-Object -First 1
    $ndkClang = if ($sdk -and $ndkLine) { Join-Path $sdk "ndk\$(($ndkLine -split '=', 2)[1].Trim())\toolchains\llvm\prebuilt\windows-x86_64\bin\clang.exe" }
    if ($ndkClang -and (Test-Path -LiteralPath $ndkClang)) {
        $layoutTargets += @{ Name = 'Android ARM64'; Clang = $ndkClang; Flags = @('--target=aarch64-linux-android30') }
        $layoutTargets += @{ Name = 'Android x86-64'; Clang = $ndkClang; Flags = @('--target=x86_64-linux-android30') }
    } else {
        Write-Host '  [skip] no Android NDK here: the GuestThread layout of Android hosts is checked by the Android build only'
    }
    foreach ($target in $layoutTargets) {
        & $target.Clang @($target.Flags) '-std=c11' '-fsyntax-only' $layout 2>&1 | Out-Null
        $layoutCode = $LASTEXITCODE
        & $target.Clang @($target.Flags) '-std=c11' '-fsyntax-only' $layoutMutated 2>&1 | Out-Null
        $mutatedCode = $LASTEXITCODE
        if ($layoutCode -eq 0 -and $mutatedCode -ne 0) {
            Write-Host "  [ok]   $($target.Name): the guest pthread fields are at +0xc8..+0xdc and a host field added before them is refused"
        } else {
            Write-Host "  [fail] $($target.Name): GuestThread layout check (layout exit $layoutCode, mutation exit $mutatedCode)"
            $result = 1
        }
    }
} finally {
    Remove-SosTestDirectory $temp -AllowSubdirectories -ClearReadOnly
}
exit $result
