# Validates or deploys the Sons of Sparta Worker (server\lobby, Worker "sons-of-sparta-bug-report") with the Wrangler
# already installed and signed in on this PC. It installs nothing, never logs in, stores no token and never touches
# secrets or bindings: server\lobby\wrangler.toml decides where it goes.
#   .\tools\worker.ps1            wrangler deploy
#   .\tools\worker.ps1 -DryRun    wrangler deploy --dry-run (bundles, uploads nothing)
param([switch]$DryRun)

. (Join-Path $PSScriptRoot '_common.ps1')

function Fail([string]$message) {
    [Console]::Error.WriteLine("worker: $message")
    exit 1
}

$workerDir = Join-Path $script:RepoRoot 'server\lobby'
Write-Host "worker: checking $workerDir"

if (-not (Test-Path -LiteralPath $workerDir -PathType Container)) { Fail "missing folder $workerDir" }
$config = Join-Path $workerDir 'wrangler.toml'
if (-not (Test-Path -LiteralPath $config -PathType Leaf)) { Fail "missing $config, the Wrangler configuration" }
$configText = Get-Content -Raw -LiteralPath $config
if ($configText -notmatch '(?m)^\s*name\s*=\s*"sons-of-sparta-bug-report"') {
    Fail "$config does not name the deployed sons-of-sparta-bug-report Worker"
}
if ($configText -notmatch '(?m)^\s*main\s*=\s*"([^"]+)"') { Fail "$config has no main entry point" }
$entry = Join-Path $workerDir $Matches[1]
if (-not (Test-Path -LiteralPath $entry -PathType Leaf)) { Fail "missing $entry, the entry point named by wrangler.toml" }
if ($configText -notmatch 'name = "REPORTS"') { Fail "$config lost the REPORTS Durable Object binding" }
if ($configText -notmatch 'class_name = "ReportObject"') { Fail "$config lost the ReportObject class binding" }
if ($configText -notmatch 'name = "LOBBY"') { Fail "$config has no LOBBY Durable Object binding" }
if ($configText -notmatch 'class_name = "SOSLobby"') { Fail "$config lost the SOSLobby class binding" }
if ($configText -notmatch '(?m)^\[\[migrations\]\]\r?\ntag = "v1"\r?\nnew_sqlite_classes = \["ReportObject"\]\r?$') { Fail "$config lost the v1 report migration" }
if ($configText -notmatch '(?m)^\[\[migrations\]\]\r?\ntag = "v2"\r?\nnew_sqlite_classes = \["SOSLobby"\]\r?$') { Fail "$config has no v2 lobby migration" }
if ($configText -notmatch 'name = "WS_UPGRADE_LIMITER"') { Fail "$config has no edge upgrade limiter" }
if ($configText -notmatch 'namespace_id = "4101"') { Fail "$config changed the edge limiter namespace" }
if ($configText -notmatch 'simple = \{ limit = 30, period = 60 \}') { Fail "$config changed the edge limiter budget" }
Write-Host 'worker: configuration and migrations present'

# Only a Wrangler that is already there: `npx --no-install` refuses to download one.
$wrangler = Get-Command wrangler -ErrorAction SilentlyContinue
if ($wrangler) {
    $command = @($wrangler.Source)
} elseif (Get-Command npx -ErrorAction SilentlyContinue) {
    $command = @('npx', '--no-install', 'wrangler')
} else {
    Fail 'Wrangler was not found. Install it yourself (npm install -g wrangler) and sign in with wrangler login.'
}
$arguments = @('deploy')
$scratch = $null
$workspace = $workerDir
$metrics = $env:WRANGLER_SEND_METRICS
$configHome = $env:XDG_CONFIG_HOME
$logPath = $env:WRANGLER_LOG_PATH
$cachePath = $env:WRANGLER_CACHE_DIR

try {
    if ($DryRun) {
        $scratch = New-SosTestDirectory 'worker'
        $workspace = $scratch
        foreach ($entry in 'src', 'package.json', 'wrangler.toml') {
            Copy-Item -LiteralPath (Join-Path $workerDir $entry) -Destination $scratch -Recurse
        }
        $env:WRANGLER_SEND_METRICS = 'false'
        $env:XDG_CONFIG_HOME = $scratch
        $env:WRANGLER_LOG_PATH = Join-Path $scratch 'wrangler.log'
        $env:WRANGLER_CACHE_DIR = Join-Path $scratch 'cache'
        $arguments += '--dry-run'
    }
    Push-Location -LiteralPath $workspace
    try {
        Write-Host "worker: wrangler $($arguments -join ' ')"
        if ($command.Count -gt 1) {
            & $command[0] @($command[1..($command.Count - 1)] + $arguments)
        } else {
            & $command[0] @arguments
        }
        $code = $LASTEXITCODE
    } finally {
        Pop-Location
    }
} finally {
    if ($scratch) {
        $env:WRANGLER_SEND_METRICS = $metrics
        $env:XDG_CONFIG_HOME = $configHome
        $env:WRANGLER_LOG_PATH = $logPath
        $env:WRANGLER_CACHE_DIR = $cachePath
        Remove-SosTestDirectory $scratch -AllowSubdirectories
    }
}

if ($code -ne 0) {
    [Console]::Error.WriteLine("worker: wrangler exited with code $code")
    exit $code
}
Write-Host ($(if ($DryRun) { 'Worker bundle checked (dry run, nothing uploaded).' } else { 'Worker deployed.' }))
