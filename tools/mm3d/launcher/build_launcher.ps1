# Builds DekuiLauncher.exe with the C# compiler of the .NET Framework 4 (in every Windows 10/11).
# Usage: powershell -ExecutionPolicy Bypass -File tools/mm3d/launcher/build_launcher.ps1 [-Output path\DekuiLauncher.exe]
param([string]$Output = "$PSScriptRoot\..\..\..\build-windows\DekuiLauncher.exe")
$ErrorActionPreference = 'Stop'
$csc = Join-Path $env:WINDIR 'Microsoft.NET\Framework64\v4.0.30319\csc.exe'
if (-not (Test-Path $csc)) { $csc = Join-Path $env:WINDIR 'Microsoft.NET\Framework\v4.0.30319\csc.exe' }
$dir = Split-Path -Parent $Output
if ($dir) { New-Item -ItemType Directory -Force $dir | Out-Null }
$icon = Join-Path $PSScriptRoot '..\..\..\dist\azahar.ico'
$iconArg = @()
if (Test-Path $icon) { $iconArg = @("/win32icon:$((Resolve-Path $icon).Path)") }
& $csc /nologo /target:winexe /optimize+ /platform:anycpu "/out:$Output" @iconArg `
    /reference:System.Windows.Forms.dll /reference:System.Drawing.dll /reference:System.IO.Compression.dll `
    /reference:System.IO.Compression.FileSystem.dll /reference:System.Web.Extensions.dll `
    "$PSScriptRoot\DekuiLauncher.cs"
if ($LASTEXITCODE -ne 0) { throw "csc failed ($LASTEXITCODE)" }
Write-Host "Built $Output"
