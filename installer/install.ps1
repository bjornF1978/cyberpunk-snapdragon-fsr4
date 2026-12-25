# Puts this package in the game. The folder "files" is laid out as the game's own folder. The game must be closed.
#   install.ps1 [-Game <the Cyberpunk 2077 folder>]
param([string]$Game = '')
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\find_game.ps1"
$files = "$PSScriptRoot\files"
if (-not (Test-Path $files)) { throw 'The folder "files" is missing: unpack the whole zip first.' }
$Game = Find-Game $Game
if (Get-Process Cyberpunk2077 -ErrorAction SilentlyContinue) { throw 'Close the game first.' }
$x64 = "$Game\bin\x64"
$plugins = "$Game\red4ext\plugins"

$base = Test-Path "$files\bin\x64\libxess.dll"
$faces = Test-Path "$files\bin\x64\npu-fsr4\models\faces"
$effects = Test-Path "$files\red4ext"

if ($base) {
	# Intel's own file is kept beside ours, which hands most calls on to it. After a game update it may be there again.
	$ours = "$x64\libxess.dll"
	$intels = "$x64\libxess_original.dll"
	if ((Test-Path $ours) -and (Get-Item $ours).VersionInfo.CompanyName -match 'Intel') { Move-Item $ours $intels -Force }
	if (-not (Test-Path $intels)) { throw "Intel's libxess.dll is missing. Let Steam (or GOG, Epic) verify the game's files, then try again." }
	$chip = (Get-CimInstance Win32_Processor | Select-Object -First 1).Name
	if ($chip -notmatch 'Snapdragon') { Write-Warning "This needs the NPU of a Snapdragon X computer. This one has: $chip" }
	if (-not (Test-Path "$env:windir\System32\vcruntime140.dll")) { Write-Warning 'Microsoft Visual C++ Redistributable (ARM64) is needed too: https://aka.ms/vs/17/release/vc_redist.arm64.exe' }
}
if ($faces -and -not (Test-Path "$x64\npu-fsr4\npu_helper.exe")) { throw 'Install the base package (npu-fsr4) first.' }

Get-ChildItem $files -Recurse -File | Unblock-File           # Windows marks what was downloaded
Copy-Item "$files\*" $Game -Recurse -Force

if ($effects) {
	# RED4ext comes with this package. One that is already there is left alone, it may be newer.
	if (-not (Test-Path "$Game\red4ext\RED4ext.dll")) {
		if (Test-Path "$x64\winmm.dll") { Write-Warning 'Another mod has its own winmm.dll in bin\x64, so RED4ext was not installed. Install it by hand: https://github.com/wopss/RED4ext/releases' }
		else {
			Get-ChildItem "$PSScriptRoot\RED4ext" -Recurse -File | Unblock-File
			Copy-Item "$PSScriptRoot\RED4ext\*" $Game -Recurse -Force
			'RED4ext was installed too.'
		}
	}
	# REDGraph is not ours to pass on, but its zip is unpacked if it lies beside this script or this folder
	if (-not (Test-Path "$plugins\REDGraph\REDGraph.dll")) {
		$zip = Get-ChildItem $PSScriptRoot, "$PSScriptRoot\.." -Filter 'REDGraph*.zip' -File | Where-Object Name -notmatch 'SDK' | Select-Object -First 1
		if ($zip) {
			$unpacked = Join-Path $env:TEMP "npu-fsr4-$([guid]::NewGuid())"
			Expand-Archive $zip.FullName $unpacked
			if (Test-Path "$unpacked\red4ext\plugins\REDGraph\REDGraph.dll") {
				Get-ChildItem $unpacked -Recurse -File | Unblock-File
				Copy-Item "$unpacked\*" $Game -Recurse -Force
				"REDGraph was installed from $($zip.Name)."
			}
			Remove-Item $unpacked -Recurse -Force
		}
	}
	# REDGraph measures what each step takes on the graphics card only when it is told to; the menu's figures need it
	if (Test-Path "$plugins\REDGraph\REDGraph.dll") {
		$ini = "$plugins\REDGraph\REDGraph.ini"
		$text = if (Test-Path $ini) { [IO.File]::ReadAllText($ini) } else { '' }
		$new = if ($text -match '(?im)^\s*GpuTiming\s*=') { $text -replace '(?im)^(\s*GpuTiming\s*=\s*)\w+', '${1}true' }
			elseif ($text -match '(?im)^\s*\[Diagnostics\]') { $text -replace '(?im)^(\s*\[Diagnostics\][^\r\n]*)', "`$1`r`nGpuTiming = true" }
			else { "$text[Diagnostics]`r`nGpuTiming = true`r`n" }
		if ($new -ne $text) { [IO.File]::WriteAllText($ini, $new) }
	}
	else { Write-Warning 'REDGraph is not installed, and the effects do nothing without it. Put REDGraph-0.7.4.zip beside Install.cmd, then run it again.' }
	if (-not (Test-Path "$x64\npu-fsr4\npu_helper.exe")) { Write-Warning 'The base package (npu-fsr4) is not installed. Its menu is where the effects are chosen.' }
}
"Installed in $Game."
if ($base) { 'Choose XeSS as upscaler in the game: FSR 4 overrides it. The End key opens the menu.' }
elseif ($faces) { 'Turn on Improved NPC faces, or Photo look under General scene effects, in the menu (the End key).' }
else { 'Choose the effects in the menu (the End key): General scene effects, Water puddle effects and Performance tweaks.' }
