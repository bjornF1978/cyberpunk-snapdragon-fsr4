# Finds the game's folder (the one that holds bin and red4ext): the one given, else Steam's libraries, GOG and Epic, else it asks.
function Find-Game([string]$Given) {
	$places = @()
	if ($Given) { $places += $Given }
	else {
		$steam = (Get-ItemProperty 'HKCU:\Software\Valve\Steam' -ErrorAction SilentlyContinue).SteamPath
		if ($steam) {
			$places += "$steam\steamapps\common\Cyberpunk 2077"
			$list = "$steam\steamapps\libraryfolders.vdf"
			if (Test-Path $list) { foreach ($m in [regex]::Matches((Get-Content $list -Raw), '"path"\s+"([^"]+)"')) { $places += $m.Groups[1].Value.Replace('\\', '\') + '\steamapps\common\Cyberpunk 2077' } }
		}
		$places += 'C:\Program Files (x86)\Steam\steamapps\common\Cyberpunk 2077', 'C:\Program Files (x86)\GOG Galaxy\Games\Cyberpunk 2077', 'C:\GOG Games\Cyberpunk 2077', 'C:\Program Files\Epic Games\Cyberpunk2077'
	}
	foreach ($p in $places) { foreach ($f in $p, "$p\..\..") { if (Test-Path "$f\bin\x64\Cyberpunk2077.exe") { return (Resolve-Path $f).Path } } }
	if ($Given) { throw "There is no bin\x64\Cyberpunk2077.exe in $Given." }
	return Find-Game (Read-Host 'The game was not found. Paste the path of the Cyberpunk 2077 folder').Trim().Trim('"')
}
