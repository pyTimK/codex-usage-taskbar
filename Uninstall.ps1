[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$appName = 'CodexUsageTaskbar'
$installRoot = Join-Path $env:LOCALAPPDATA 'Programs\CodexUsageTaskbar'
$appSettingsPath = 'HKCU:\Software\CodexUsageTaskbar'
$explorerAdvancedPath = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Explorer\Advanced'
$runPath = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run'
$startupShortcutPath = Join-Path ([Environment]::GetFolderPath('Startup')) 'Codex Usage Taskbar.lnk'
$scheduledTaskName = 'Codex Usage Taskbar'

Stop-ScheduledTask -TaskName $scheduledTaskName -ErrorAction SilentlyContinue
Unregister-ScheduledTask -TaskName $scheduledTaskName -Confirm:$false -ErrorAction SilentlyContinue
Get-Process -Name $appName -ErrorAction SilentlyContinue | Stop-Process -Force
Remove-ItemProperty -Path $runPath -Name $appName -ErrorAction SilentlyContinue
Remove-Item -LiteralPath $startupShortcutPath -Force -ErrorAction SilentlyContinue

$saved = Get-ItemProperty -Path $appSettingsPath -ErrorAction SilentlyContinue
if ($null -ne $saved -and $saved.OriginalTaskbarDaCaptured -eq 1) {
    try {
        if ($saved.HadOriginalTaskbarDa -eq 1) {
            New-ItemProperty -Path $explorerAdvancedPath -Name 'TaskbarDa' -Value ([int]$saved.OriginalTaskbarDa) -PropertyType DWord -Force | Out-Null
        } else {
            Remove-ItemProperty -Path $explorerAdvancedPath -Name 'TaskbarDa' -ErrorAction SilentlyContinue
        }
    } catch [System.UnauthorizedAccessException] {
        Write-Warning 'Windows blocked restoring Widgets automatically. Open Settings > Personalization > Taskbar to restore it manually.'
    }
}

Remove-Item -LiteralPath $appSettingsPath -Recurse -Force -ErrorAction SilentlyContinue
if (Test-Path -LiteralPath $installRoot) {
    Remove-Item -LiteralPath $installRoot -Recurse -Force
}

Get-Process -Name explorer -ErrorAction SilentlyContinue | Stop-Process -Force
Start-Process -FilePath 'explorer.exe'
Write-Host 'Codex Usage Taskbar removed. The original Widgets setting was restored.'
