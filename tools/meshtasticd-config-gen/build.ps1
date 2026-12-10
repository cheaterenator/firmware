# Builds MeshtasticdConfigGen.exe with the C# compiler that ships with .NET Framework 4.x
# (present on every Windows 10/11), so no SDK or Visual Studio is needed.
#
#   powershell -ExecutionPolicy Bypass -File tools\meshtasticd-config-gen\build.ps1
#
# Self-test (writes a config per platform x preset plus report.txt, round-trips bin/config.d):
#   .\MeshtasticdConfigGen.exe --selftest <out-dir> [<bin\config.d>]
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$csc = Join-Path $env:WINDIR 'Microsoft.NET\Framework64\v4.0.30319\csc.exe'
if (-not (Test-Path $csc)) { $csc = Join-Path $env:WINDIR 'Microsoft.NET\Framework\v4.0.30319\csc.exe' }
if (-not (Test-Path $csc)) { throw 'csc.exe from .NET Framework 4.x not found.' }
$out = Join-Path $here 'MeshtasticdConfigGen.exe'
& $csc /nologo /target:winexe /optimize+ /codepage:65001 /platform:anycpu `
    /reference:System.Windows.Forms.dll /reference:System.Drawing.dll /reference:System.Core.dll `
    "/out:$out" (Join-Path $here 'MeshtasticdConfigGen.cs')
if ($LASTEXITCODE -ne 0) { throw "csc failed ($LASTEXITCODE)" }
Write-Host "Built $out"
