# Takes this package out of the game again. The game must be closed. The base package takes the faces and your settings with it.
#   uninstall.ps1 [-Game <the Cyberpunk 2077 folder>]
param([string]$Game = '')
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\find_game.ps1"
$files = "$PSScriptRoot\files"
$Game = Find-Game $Game
if (Get-Process Cyberpunk2077 -ErrorAction SilentlyContinue) { throw 'Close the game first.' }
$x64 = "$Game\bin\x64"

if (Test-Path "$files\red4ext") { Remove-Item "$Game\red4ext\plugins\npu-fsr4-effects" -Recurse -Force -ErrorAction SilentlyContinue }
if (Test-Path "$files\bin\x64\libxess.dll") {
	$intels = "$x64\libxess_original.dll"
	if (-not (Test-Path $intels)) { throw "npu-fsr4 is not installed in $Game." }
	# After a game update Intel's file is already back, newer than the one that was kept.
	if ((Get-Item "$x64\libxess.dll" -ErrorAction SilentlyContinue).VersionInfo.CompanyName -match 'Intel') { Remove-Item $intels }
	else { Move-Item $intels "$x64\libxess.dll" -Force }
	if (Test-Path "$x64\npu-fsr4\npu_helper.exe") { Remove-Item "$x64\npu-fsr4" -Recurse -Force }
}
elseif (Test-Path "$files\bin\x64\npu-fsr4\models\faces") {
	Get-ChildItem "$files\bin\x64\npu-fsr4\models\faces" -File | ForEach-Object { Remove-Item "$x64\npu-fsr4\models\faces\$($_.Name)" -ErrorAction SilentlyContinue }
}
"Removed from $Game."
