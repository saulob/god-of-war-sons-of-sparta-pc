# How the test tools run a program: its output is read as it writes, its limit holds whatever keeps the pipes open, and ending it
# ends what it started and removes what it left in its temp folder. Works in Windows PowerShell 5.1 and PowerShell 7.

if (-not (Get-Command New-SosTestDirectory -ErrorAction SilentlyContinue)) { . (Join-Path $PSScriptRoot '_common.ps1') }

# Read without $script: a test script that another one starts sees these functions, but has a script scope of its own.
$SosDrainMilliseconds = 10000
$SosChildTextLimit = 32MB

# The types of TestProcess.cs, TestContent.cs and TestScripts.cs. Every worker and harness needs them, so the compiled assembly is kept with the
# result cache under the content it was built from; a copy that is not whole is built again.
function Import-ProcessTypes {
    if ('SosChildProcess' -as [type]) { return }
    $sources = @('TestProcess.cs', 'TestContent.cs', 'TestScripts.cs' | ForEach-Object { Join-Path $PSScriptRoot $_ })
    $sha = [Security.Cryptography.SHA256]::Create()
    $digest = { param([byte[]]$Bytes) [BitConverter]::ToString($sha.ComputeHash($Bytes)).Replace('-', '').ToLowerInvariant() }
    if ("$env:SOS_TEST_CACHE_MODE".Trim() -eq 'off') { Add-Type -Path $sources; return }
    $cache = Join-Path $(if ($env:SOS_TEST_CACHE) { $env:SOS_TEST_CACHE } else { Join-Path (Split-Path $PSScriptRoot -Parent) 'build\test-cache' }) 'types'
    $key = & $digest ([Text.Encoding]::UTF8.GetBytes(("$($PSVersionTable.PSVersion)|" + (@($sources | ForEach-Object { [IO.File]::ReadAllText($_) }) -join '|'))))
    $file = Join-Path $cache "$key.bin"
    if (Test-Path -LiteralPath $file -PathType Leaf) {
        try {
            $stored = [IO.File]::ReadAllBytes($file)
            $assembly = New-Object byte[] ([Math]::Max(0, $stored.Length - 64))
            [Array]::Copy($stored, 64, $assembly, 0, $assembly.Length)
            if ([Text.Encoding]::ASCII.GetString($stored, 0, 64) -ceq (& $digest $assembly)) { $null = [Reflection.Assembly]::Load($assembly); return }
        } catch { $null = $_ }
    }
    $partial = Join-Path $cache ('{0}.{1}.dll' -f $PID, [guid]::NewGuid().ToString('N').Substring(0, 8))
    try {
        $null = [IO.Directory]::CreateDirectory($cache)
        Add-Type -Path $sources -OutputAssembly $partial -OutputType Library
        $assembly = [IO.File]::ReadAllBytes($partial)
        $null = [Reflection.Assembly]::Load($assembly)
        [IO.File]::WriteAllBytes($partial, ([Text.Encoding]::ASCII.GetBytes((& $digest $assembly)) + $assembly))
        try { [IO.File]::Copy($partial, $file, $true) } catch { $null = $_ }
    } catch { if (-not ('SosChildProcess' -as [type])) { Add-Type -Path $sources } }
    finally { foreach ($left in $partial, [IO.Path]::ChangeExtension($partial, '.pdb')) { if (Test-Path -LiteralPath $left) { [IO.File]::Delete($left) } } }
}

# -KeepDescendants is for programs that may start a server others use (adb): only a stop ends what they started.
function Start-ChildProcess([Diagnostics.ProcessStartInfo]$Info, [switch]$Lines, [switch]$KeepDescendants) {
    Import-ProcessTypes
    $child = New-Object SosChildProcess -ArgumentList $Info, ([bool]$Lines), (-not $KeepDescendants), $SosChildTextLimit
    $child.Process | Add-Member -NotePropertyName SosChild -NotePropertyValue $child
    return $child
}

# '' when the program closed its pipes; else which of the processes it left behind still held them.
function Get-HeldPipeText($Child) {
    if (-not $Child.Held.Count) { return '' }
    $names = @(foreach ($id in $Child.Held) { $found = Get-Process -Id $id -ErrorAction SilentlyContinue; if ($found -and $found.ProcessName -ne 'conhost') { "$($found.ProcessName) (PID $id)" } })
    return "the program ended but left processes that kept its output open: $(if ($names.Count) { $names -join ', ' } else { "PID $($Child.Held -join ', ')" })"
}

# Servers that a program may start for the whole session: another one may already be using them.
$SosSharedServers = 'adb', 'java', 'wsl', 'wslhost', 'wslrelay', 'conhost'

# Ends what a program that ended left running, except the shared servers, and returns their names. They are members of its own
# group, so nothing another program started is among them.
function Stop-LeftProcesses($Child) {
    foreach ($id in $Child.Members) {
        $left = Get-Process -Id $id -ErrorAction SilentlyContinue
        if (-not $left -or $SosSharedServers -contains $left.ProcessName) { continue }
        try { $left.Kill(); $null = $left.WaitForExit(5000); "$($left.ProcessName) (PID $id)" } catch { $null = $_ }
    }
}

# The information to start a program with a temp folder of its own inside the current one.
function New-ProgramStart([string]$File, [string]$Arguments = '') {
    $info = New-Object System.Diagnostics.ProcessStartInfo $File
    $info.Arguments = $Arguments
    $folder = New-SosTestDirectory 'run' -Short
    $info.EnvironmentVariables['TEMP'] = $folder
    $info.EnvironmentVariables['TMP'] = $folder
    return $info
}

# As if the program had written there itself: a name an earlier one left is merged (folder) or replaced (file). A link is never followed.
function Move-LeftEntry([string]$Source, [string]$Target) {
    $folder = [IO.Directory]::Exists($Source)
    if ($folder -and [IO.Directory]::Exists($Target)) {
        foreach ($path in $Source, $Target) { if ([IO.File]::GetAttributes($path) -band [IO.FileAttributes]::ReparsePoint) { throw "a link is left in the temp folder: $path" } }
        foreach ($entry in [IO.Directory]::GetFileSystemEntries($Source)) { Move-LeftEntry $entry (Join-Path $Target (Split-Path $entry -Leaf)) }
        [IO.Directory]::Delete($Source)
        return
    }
    if (-not $folder -and [IO.File]::Exists($Target)) { [IO.File]::Delete($Target) }
    if ($folder) { [IO.Directory]::Move($Source, $Target) } else { [IO.File]::Move($Source, $Target) }
}

# A program that was ended or crashed never cleaned up, so its folder is emptied; what one that ended by itself left goes to the
# temp folder it would have used, where the check of the group finds it.
function Close-ProgramTemp([string]$Folder, [bool]$Abandoned) {
    if ($Abandoned) {
        # The failure is printed by the removal; the program's own result must stay the first one reported.
        try { Remove-SosTestDirectory $Folder -AllowSubdirectories -ClearReadOnly } catch { $null = $_ }
        return
    }
    $parent = Split-Path $Folder -Parent
    foreach ($entry in [IO.Directory]::GetFileSystemEntries($Folder)) {
        Move-LeftEntry $entry (Join-Path $parent (Split-Path $entry -Leaf))
    }
    Remove-SosTestDirectory $Folder
}
