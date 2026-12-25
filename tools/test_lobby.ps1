# The Worker's lobby rules (server\lobby) on Node, without a network or a deployment: the test files no other group runs, and
# mutated copies of the compatibility and invitation rules that their test files must refuse for the expected reason.
[CmdletBinding()]
param([switch]$NoMutations)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot '_common.ps1')
. (Join-Path $PSScriptRoot '_mutation.ps1')
$root = $script:RepoRoot
if (-not (Get-Command node -ErrorAction SilentlyContinue)) { Write-GroupSkipped 'Node.js is not installed; the Worker tests cannot run'; exit 0 }

$lobby = Join-Path $root 'server\lobby'
$own = 'admin_nav', 'cross_version', 'invite_hold', 'legacy_worker', 'lobby', 'lobby_security', 'session_outcome'
$others = @('tools\test_crash_report.ps1', 'tools\test_leaderboards.ps1', 'tools\test_android_bug_report.ps1' | ForEach-Object { [IO.File]::ReadAllText((Join-Path $root $_)) }) -join "`n"
$orphans = @(Get-ChildItem -LiteralPath (Join-Path $lobby 'test') -Filter '*.test.js' | Where-Object {
        $own -notcontains $_.Name.Replace('.test.js', '') -and $others -notmatch ('[\\/]' + [regex]::Escape($_.Name)) } | ForEach-Object Name)
if ($orphans.Count) { throw "no test group runs $($orphans -join ', ')" }

$mutations = @(
    @{ Name = 'the same game version is required again'; File = 'src/lobby/protocol.js'; Expect = 'host 1\.00 and guest 1\.01'
        Old = 'return Boolean(a && b) && a.build === b.build;'; New = 'return Boolean(a && b) && a.image === b.image && a.build === b.build;' }
    @{ Name = 'game versions mix in one direction only'; File = 'src/lobby/protocol.js'; Expect = 'share one compatibility table'
        Old = 'return Boolean(a && b) && a.build === b.build;'; New = 'return Boolean(a && b) && a.image <= b.image && a.build === b.build;' }
    @{ Name = 'only the friend list mixes game versions: entering is refused'; File = 'src/lobby/hub.js'; Expect = 'host 1\.01 and guest 1\.00'
        Old = "if (!compatible(att, room)) fail('version_mismatch');"; New = "if (!compatible(att, room) || att.image !== room.image) fail('version_mismatch');" }
    @{ Name = 'only the friend list mixes game versions: inviting is refused'; File = 'src/lobby/hub.js'; Expect = 'host 1\.00 and guest 1\.01'
        Old = "if (!compatible(recipient.att, room)) fail('version_mismatch');"; New = "if (!compatible(recipient.att, room) || recipient.att.image !== room.image) fail('version_mismatch');" }
    @{ Name = 'open rooms of the other game version are hidden'; File = 'src/lobby/hub.js'; Expect = 'a guest on 1\.01 finds and joins the open room of a friend on 1\.00'
        Old = 'if (!compatible(att, room) || !this.hostConnected(room)) continue;'; New = 'if (!compatible(att, room) || att.image !== room.image || !this.hostConnected(room)) continue;' }
    @{ Name = 'another online protocol is accepted'; File = 'src/lobby/protocol.js'; Expect = 'another online protocol is refused everywhere'
        Old = 'return Boolean(a && b) && a.build === b.build;'; New = 'return Boolean(a && b);' }
    @{ Name = 'an unsupported game version signs in'; File = 'src/lobby/protocol.js'; Expect = 'does not support never signs in'
        Old = "|| !images.includes(message.image)) fail('bad_image'"; New = ") fail('bad_image'" }
    @{ Name = 'the Worker and the port support different game versions'; File = 'src/lobby/protocol.js'; Expect = 'only game versions the Worker accepts'
        Old = "['CUSA57767-1.00', 'CUSA57767-1.01']"; New = "['CUSA57767-1.00']" }
    @{ Name = 'another player can take a held invitation'; Test = 'invite_hold'; File = 'src/lobby/hub.js'; Expect = 'only the invited player'
        Old = "'SELECT * FROM invites WHERE id = ? AND target = ?', id, att.player"; New = "'SELECT * FROM invites WHERE id = ? AND ? IS NOT NULL', id, att.player" }
    @{ Name = 'an expired invitation is still taken'; Test = 'invite_hold'; File = 'src/lobby/hub.js'; Expect = 'with or without the alarm'
        Old = 'if (!invite || inviteDeadline(invite) > this.host.now()) return invite;'; New = 'return invite;' }
    @{ Name = 'a held invitation is dropped with the launcher'; Test = 'invite_hold'; File = 'src/lobby/hub.js'; Expect = 'survives every reconnect'
        Old = 'DELETE FROM invites WHERE target = ? AND held IS NULL'; New = 'DELETE FROM invites WHERE target = ?' }
    @{ Name = 'a held invitation is never offered to the game'; Test = 'invite_hold'; File = 'src/lobby/hub.js'; Expect = 'takes the seat once'
        Old = 'this.later(() => this.offerHeldInvites(conn, hello.player));'; New = 'this.index = null;' }
    @{ Name = 'the host reads the launch as a refusal'; Test = 'invite_hold'; File = 'src/lobby/hub.js'; Expect = 'takes the seat once'
        Old = 'if (!waiting.has(friend)) {'; New = 'if (friend) {' }
    @{ Name = 'asking again extends the hold'; Test = 'invite_hold'; File = 'src/lobby/hub.js'; Expect = 'never extends it'
        Old = 'const expires = invite.held ?? this.host.now() + LIMITS.inviteHoldMs;'; New = 'const expires = this.host.now() + LIMITS.inviteHoldMs;' }
    @{ Name = 'holding a second invitation keeps the first'; Test = 'invite_hold'; File = 'src/lobby/hub.js'; Expect = 'holding another releases it'
        Old = "this.endInvite(other, 'declined');"; New = '' }
    @{ Name = 'a restart of the service drops held invitations'; Test = 'invite_hold'; File = 'src/lobby/hub.js'; Expect = 'outlives a restart'
        Old = "'SELECT * FROM invites WHERE held IS NULL OR held <= ?', this.host.now()"; New = "'SELECT * FROM invites WHERE ? > 0', this.host.now()" }
)

$result = 0
$temp = New-SosTestDirectory 'lobby'
try {
    Push-Location $lobby
    try {
        Invoke-SosScratchTemp $temp { $null | & node --test @($own | ForEach-Object { "test/$_.test.js" }) 2>&1 | ForEach-Object { Write-Host $_ } }
        if ($LASTEXITCODE -ne 0) { $result = 1 }
    } finally { Pop-Location }

    if ($NoMutations -or $env:SOS_TEST_NO_MUTATIONS -eq '1') { $mutations = @() }
    $env:SOS_SOURCE_ROOT = $root.Replace('\', '/')
    $detected = 0
    foreach ($m in $mutations) {
        $work = Join-Path $temp ('m' + [guid]::NewGuid().ToString('N').Substring(0, 8))
        New-Item -ItemType Directory -Path $work | Out-Null
        foreach ($name in 'src', 'local', 'test', 'package.json') { Copy-Item -LiteralPath (Join-Path $lobby $name) -Destination $work -Recurse }
        Edit-WorkspaceText (Join-Path $work $m.File) $m.Old $m.New
        $suite = if ($m.ContainsKey('Test')) { $m.Test } else { 'cross_version' }
        $run = Invoke-TimedProgram (Get-Command node).Source 30 "--test --test-reporter=tap `"$(Join-Path $work "test\$suite.test.js")`"" -ReturnTimeout
        $ran = $run.Text -match '(?m)^# tests (\d+)' -and [int]$Matches[1] -gt 10
        $named = @($run.Text -split "`r?`n" | Where-Object { $_ -match '^\s*not ok ' -and $_ -match $m.Expect }).Count
        if (-not $run.TimedOut -and $run.Code -ne 0 -and $ran -and $named) { $detected++; Write-Host "  mutation detected: $($m.Name)" }
        else { Write-Host "  [fail] mutation '$($m.Name)' was not detected for its reason (exit $($run.Code))"; $result = 1 }
    }
    if ($mutations.Count) { Write-Host "Worker compatibility and invitation mutations: $detected of $($mutations.Count) detected" }
} finally {
    $env:SOS_SOURCE_ROOT = $null
    Remove-SosTestDirectory $temp -AllowSubdirectories -ClearReadOnly
}
if (-not $result) { Write-Host 'lobby: Worker rules, compatibility between game versions, invitation hand-over and mutations passed' }
exit $result
