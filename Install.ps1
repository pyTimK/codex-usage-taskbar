[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$appName = 'CodexUsageTaskbar'
$sourceRoot = Join-Path $PSScriptRoot 'native-package'
$installRoot = Join-Path $env:LOCALAPPDATA 'Programs\CodexUsageTaskbar'
$appPath = Join-Path $installRoot 'CodexUsageTaskbar.exe'
$appSettingsPath = 'HKCU:\Software\CodexUsageTaskbar'
$explorerAdvancedPath = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Explorer\Advanced'
$runPath = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run'
$startupFolder = [Environment]::GetFolderPath('Startup')
$startupShortcutPath = Join-Path $startupFolder 'Codex Usage Taskbar.lnk'

if (-not (Test-Path -LiteralPath (Join-Path $sourceRoot 'CodexUsageTaskbar.exe'))) {
    throw 'The native package is missing. Use the packaged output or build the native project first.'
}

$runningApps = @(Get-Process -Name $appName -ErrorAction SilentlyContinue)
if ($runningApps.Count -gt 0) {
    $runningApps | Stop-Process -Force
    $runningApps | Wait-Process -Timeout 10 -ErrorAction SilentlyContinue
}
$expectedInstallRoot = [IO.Path]::GetFullPath((Join-Path $env:LOCALAPPDATA 'Programs\CodexUsageTaskbar'))
$resolvedInstallRoot = [IO.Path]::GetFullPath($installRoot)
if ($resolvedInstallRoot -ne $expectedInstallRoot) {
    throw "Refusing to replace an unexpected install directory: $resolvedInstallRoot"
}
if (Test-Path -LiteralPath $resolvedInstallRoot) {
    Remove-Item -LiteralPath $resolvedInstallRoot -Recurse -Force
}
New-Item -ItemType Directory -Path $resolvedInstallRoot -Force | Out-Null
$copyDeadline = [DateTime]::UtcNow.AddSeconds(10)
while ($true) {
    try {
        Copy-Item -Path (Join-Path $sourceRoot '*') -Destination $installRoot -Recurse -Force
        break
    } catch [System.IO.IOException] {
        if ([DateTime]::UtcNow -ge $copyDeadline) { throw }
        Start-Sleep -Milliseconds 250
    } catch [System.UnauthorizedAccessException] {
        if ([DateTime]::UtcNow -ge $copyDeadline) { throw }
        Start-Sleep -Milliseconds 250
    }
}

New-Item -Path $appSettingsPath -Force | Out-Null
$existingBackup = Get-ItemProperty -Path $appSettingsPath -Name 'OriginalTaskbarDaCaptured' -ErrorAction SilentlyContinue
if ($null -eq $existingBackup) {
    $advancedKey = [Microsoft.Win32.Registry]::CurrentUser.OpenSubKey(
        'Software\Microsoft\Windows\CurrentVersion\Explorer\Advanced')
    $existingValue = $advancedKey.GetValue('TaskbarDa', $null)
    $advancedKey.Close()

    $hadOriginal = if ($null -eq $existingValue) { 0 } else { 1 }
    $originalValue = if ($null -eq $existingValue) { 1 } else { [int]$existingValue }
    New-ItemProperty -Path $appSettingsPath -Name 'OriginalTaskbarDaCaptured' -Value 1 -PropertyType DWord -Force | Out-Null
    New-ItemProperty -Path $appSettingsPath -Name 'HadOriginalTaskbarDa' -Value $hadOriginal -PropertyType DWord -Force | Out-Null
    New-ItemProperty -Path $appSettingsPath -Name 'OriginalTaskbarDa' -Value $originalValue -PropertyType DWord -Force | Out-Null
}

$widgetsChanged = $false
$currentWidgetsValue = (Get-ItemProperty -Path $explorerAdvancedPath -Name 'TaskbarDa' -ErrorAction SilentlyContinue).TaskbarDa
if ($currentWidgetsValue -ne 0) {
    try {
        New-ItemProperty -Path $explorerAdvancedPath -Name 'TaskbarDa' -Value 0 -PropertyType DWord -Force | Out-Null
        $widgetsChanged = $true
    } catch [System.UnauthorizedAccessException] {
        Write-Warning 'Windows blocked the automatic Widgets toggle. Open Settings > Personalization > Taskbar and turn Widgets off.'
    }
}
New-ItemProperty -Path $runPath -Name $appName -Value ('"{0}"' -f $appPath) -PropertyType String -Force | Out-Null

# Some Windows 11 configurations omit newly-created Run values from the shell's
# startup inventory. Keep the documented Run entry and add the per-user Startup
# shortcut as a resilient fallback. The app's mutex makes duplicate launches safe.
$shell = New-Object -ComObject WScript.Shell
try {
    $shortcut = $shell.CreateShortcut($startupShortcutPath)
    try {
        $shortcut.TargetPath = $appPath
        $shortcut.WorkingDirectory = $installRoot
        $shortcut.Description = 'Show remaining Codex usage in the Windows taskbar'
        $shortcut.IconLocation = "$appPath,0"
        $shortcut.Save()
    } finally {
        if ($null -ne $shortcut) {
            [void][Runtime.InteropServices.Marshal]::FinalReleaseComObject($shortcut)
        }
    }
} finally {
    [void][Runtime.InteropServices.Marshal]::FinalReleaseComObject($shell)
}

if ($widgetsChanged) {
    Get-Process -Name explorer -ErrorAction SilentlyContinue | Stop-Process -Force
    Start-Process -FilePath 'explorer.exe'

    $deadline = [DateTime]::UtcNow.AddSeconds(15)
    do {
        Start-Sleep -Milliseconds 250
        $explorerReady = Get-Process -Name explorer -ErrorAction SilentlyContinue
    } while ($null -eq $explorerReady -and [DateTime]::UtcNow -lt $deadline)
}

Start-Process -FilePath $appPath -WindowStyle Hidden
Write-Host 'Codex Usage Taskbar installed and started.'
Write-Host "Installed at: $installRoot"
