# Finds the newest compilers on this computer. Used by build.ps1 and test.ps1.
# Needs Visual Studio with the C++ tools for x64 and ARM64, and the Windows SDK.
$ErrorActionPreference = 'Stop'
$kits = 'C:\Program Files (x86)\Windows Kits\10'
$sdk = Get-Item "$kits\Include\10.*" -ErrorAction SilentlyContinue | Sort-Object { [version]$_.Name } | Select-Object -Last 1 -ExpandProperty Name
if (-not $sdk) { throw 'The Windows SDK was not found' }
$hostName = if ($env:PROCESSOR_ARCHITECTURE -eq 'ARM64') { 'arm64' } else { 'x64' }
$msvc = Get-Item 'C:\Program Files\Microsoft Visual Studio\*\*\VC\Tools\MSVC\*' -ErrorAction SilentlyContinue |
	Where-Object { (Test-Path "$($_.FullName)\bin\Host$hostName\x64\cl.exe") -and (Test-Path "$($_.FullName)\bin\Host$hostName\arm64\cl.exe") } |
	Sort-Object { [version]$_.Name } | Select-Object -Last 1 -ExpandProperty FullName
if (-not $msvc) { throw 'Visual Studio with the C++ tools for x64 and ARM64 was not found' }
$dxc = "$kits\bin\$sdk\$hostName\dxc.exe"
$env:INCLUDE = "$msvc\include;$kits\Include\$sdk\ucrt;$kits\Include\$sdk\um;$kits\Include\$sdk\shared;$kits\Include\$sdk\winrt"
$pathBefore = $env:PATH
$options = '/nologo', '/MT', '/O2', '/W4', '/WX', '/std:c++20', '/EHsc', '/utf-8', '/DUNICODE', '/DNOMINMAX', '/DWIN32_LEAN_AND_MEAN'

function Set-Target([string]$target) {
	$env:LIB = "$msvc\lib\$target;$kits\Lib\$sdk\ucrt\$target;$kits\Lib\$sdk\um\$target"
	$env:PATH = "$msvc\bin\Host$hostName\$target;$msvc\bin\Host$hostName\$hostName;$pathBefore"
}
function Confirm-Success([string]$what) {
	if ($LASTEXITCODE -ne 0) { throw "$what failed" }
	"ok: $what"
}
