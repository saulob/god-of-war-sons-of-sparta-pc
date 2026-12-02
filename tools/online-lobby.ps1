# Starts the development Worker/lobby over node:http and node:sqlite. This is a foreground server; Ctrl+C stops it.
# Nothing is deployed, no production database is touched and the main user folder is not used.
#   .\tools\online-lobby.ps1
#   .\tools\online-lobby.ps1 -Port 8790 -LobbyDb E:\ClaudeTemp\opencode\lobby.db
param(
    [int]$Port = 8790,
    [string]$ReportDb = ':memory:',
    [string]$LobbyDb = ':memory:',
    [string]$DashboardToken = 'local-dev-dashboard-token-012345'
)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$env:PORT = [string]$Port
$env:SOS_BUG_REPORT_DB = $ReportDb
$env:SOS_LOBBY_DB = $LobbyDb
$env:SOS_DASHBOARD_TOKEN = $DashboardToken
Push-Location (Join-Path $root 'server\lobby')
try {
    node local/server.js
} finally {
    Pop-Location
}