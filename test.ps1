# Builds and runs the tests, without the game. Run build.ps1 first, and close the game: they use the same NPU and card.
#   test.ps1                     the hidden maximum, FSR 4 itself, the FPS meter, and the menu
#   test.ps1 scene               scene colour, in a window over the screen for a minute
#   test.ps1 faces -Picture x    lifelike faces; x is a picture (png, jpg) of the game with a near face
#                                -Only 1 without our final scaler, 2 with it, 5 with pictures in between (half a minute), else 1 and 2 (four minutes each)
#   test.ps1 faces -Far -Picture x   sharper faces far away; the picture's face between 6 and 12 % of its height
#   test.ps1 vistas -Picture x   the photo look, about two minutes; -Only 1 without our final scaler, 2 with it, 3 only pictures of a face to look at, else 1 and 2
#   test.ps1 people -Picture x -Depth d   people in scene colour, the photo and the record key; d is the picture's depth, 16-bit numbers (.npy)
#   test.ps1 delay -Scene f      no picture delay with real pictures: f holds back.rgba and front.rgba, 2560x1440; -Only 0 to 3 one speed, 9 the cost
#   test.ps1 queue               the delay line in the log, against a little game of our own; about a minute, nothing is shown; -Only 1 or 2 the shorter queue, a game in one thread or two
#   test.ps1 rest                the game's waiting threads, against a copy of its way of handing out jobs; half a minute, nothing is shown
#   test.ps1 between             the pictures in between, ours and AMD's, against the true ones; a few seconds, nothing is shown
#   test.ps1 window, frames      only the ones named. "window" and "frames" cover the screen and move the mouse for a minute.
param([ValidateSet('resolution', 'upscaler', 'scene', 'window', 'frames', 'faces', 'vistas', 'people', 'meter', 'menu', 'delay', 'queue', 'events', 'between', 'rest', 'roof')][string[]]$Tests = @('resolution', 'upscaler', 'meter', 'menu'),
	[string]$Picture, [string]$Depth, [string]$Scene, [int]$Only = -1, [switch]$NoDelay, [switch]$Far, [switch]$EdgeOnly, [double]$Milliseconds = 22,
	[string]$Game = 'C:\Program Files (x86)\Steam\steamapps\common\Cyberpunk 2077\bin\x64')
. "$PSScriptRoot\compiler.ps1"
$root = $PSScriptRoot
$folder = "$root\build\tests"
if (Get-Process Cyberpunk2077 -ErrorAction SilentlyContinue) { throw 'Close the game first.' }
if (-not (Test-Path "$root\bin\libxess.dll")) { throw 'Nothing to test yet, run build.ps1 first.' }

# a small game folder of our own: the mod, and what the tests need of the real one
New-Item -ItemType Directory -Force "$folder\settings", "$folder\npu-fsr4" | Out-Null
Copy-Item "$root\bin\libxess.dll" $folder -Force
Copy-Item "$root\bin\npu-fsr4\*" "$folder\npu-fsr4" -Recurse -Force
$original = if (Test-Path "$Game\libxess_original.dll") { "$Game\libxess_original.dll" } else { "$Game\libxess.dll" }
Copy-Item $original "$folder\libxess_original.dll" -Force
if ($Tests -contains 'frames' -or $Tests -contains 'between') { Copy-Item "$Game\amd_fidelityfx_framegeneration_dx12.dll", "$Game\amd_fidelityfx_loader_dx12.dll" $folder -Force }

$arguments = @()
if ($Tests -contains 'faces' -or $Tests -contains 'vistas' -or $Tests -contains 'people') {     # plain numbers instead of a picture file
	if (-not $Picture) { throw 'The faces, vistas and people tests need -Picture, a picture of the game.' }
	Add-Type -AssemblyName System.Drawing
	$bitmap = [Drawing.Bitmap]::new((Resolve-Path $Picture).Path)
	$data = $bitmap.LockBits([Drawing.Rectangle]::new(0, 0, $bitmap.Width, $bitmap.Height), 'ReadOnly', 'Format32bppArgb')
	$bytes = [byte[]]::new($data.Stride * $bitmap.Height)
	[Runtime.InteropServices.Marshal]::Copy($data.Scan0, $bytes, 0, $bytes.Length)
	$bitmap.UnlockBits($data)
	Add-Type 'public static class Swap { public static void RedAndBlue(byte[] b) { for (int i = 0; i < b.Length; i += 4) { byte t = b[i]; b[i] = b[i + 2]; b[i + 2] = t; b[i + 3] = 255; } } }'
	[Swap]::RedAndBlue($bytes)
	[IO.File]::WriteAllBytes("$folder\picture.rgba", $bytes)
	$arguments = "$folder\picture.rgba", $bitmap.Width, $bitmap.Height, $Milliseconds, $folder
	if ($Depth) { $peopleArguments = "$folder\picture.rgba", $bitmap.Width, $bitmap.Height, (Resolve-Path $Depth).Path, $folder }
	$bitmap.Dispose()
}

$env:NPU_FSR4_TEST = "$folder\settings"
# each picture is judged as FSR 4 made it, not moved to now; the tests of that turn it on themselves
[IO.File]::WriteAllText("$folder\settings\settings.ini", "[npu-fsr4]`r`npicture_delay=1`r`n")
$env:NPU_FSR4_SHORT = if ($Tests -contains 'queue' -and $Only -gt 0) { "$Only" } else { $null }
$env:NPU_FSR4_BETWEEN = if ($Tests -contains 'faces' -and $Only -eq 5) { '1' } else { $null }
$env:NPU_FSR4_NO_DELAY = if ($NoDelay -or $env:NPU_FSR4_BETWEEN) { '1' } else { $null }
Set-Target x64
Push-Location $folder
try {
	foreach ($test in $Tests) {
		$sources = @("$root\tests\$(if ($test -eq 'vistas') { 'faces' } else { $test })_test.cpp")
		if ($test -eq 'rest') { $sources += "$root\src\dll\rest.cpp" }
		if ($test -eq 'resolution') { $sources += "$root\src\dll\resolution.cpp" }
		$more = @()
		if ($test -in 'between', 'frames') {                   # linked to AMD's library by name, as the game is
			Set-Content "$folder\amd.def" "LIBRARY amd_fidelityfx_loader_dx12.dll`nEXPORTS`nffxCreateContext`nffxDestroyContext`nffxConfigure`nffxDispatch`nffxQuery" -Encoding ascii
			& lib.exe /nologo "/def:$folder\amd.def" /machine:x64 "/out:$folder\amd.lib" | Out-Null
			Confirm-Success 'the way to AMD'
			$more = "$folder\amd.lib"
		}
		& cl.exe @options "/Fo$folder\" $sources "/Fe:$folder\${test}_test.exe" /link /INCREMENTAL:NO $more d3d12.lib dxgi.lib user32.lib kernel32.lib
		Confirm-Success "${test}_test.exe"
		$fake = "$folder\npu-fsr4-effects.dll"       # only the queue test has one: the others are to run without the effects
		Remove-Item $fake -ErrorAction SilentlyContinue
		if ($test -eq 'queue') {
			& cl.exe @options /LD /DFAKE_EFFECTS "/Fo$folder\fake_" $sources "/Fe:$fake" /link /INCREMENTAL:NO kernel32.lib
			Confirm-Success 'the made-up effects'
		}
		if ($test -eq 'faces') {
			$env:NPU_FSR4_FAR = if ($Far) { '1' } else { $null }
			if ($Only -notin 2, 5) { & "$folder\faces_test.exe" @arguments 0; Confirm-Success 'the faces test without our final scaler' }
			if (-not $Far -and $Only -ne 1) { & "$folder\faces_test.exe" @arguments 1 }
		}
		elseif ($test -eq 'vistas') {
			$env:NPU_FSR4_VISTAS = '1'
			$env:NPU_FSR4_VISTAS_SHOW = if ($Only -eq 3) { '1' } else { $null }
			if ($Only -notin 2, 3) { & "$folder\vistas_test.exe" @arguments 0; Confirm-Success 'the photo look without our final scaler' }
			if ($Only -ne 1) { & "$folder\vistas_test.exe" @arguments 1 }
			$env:NPU_FSR4_VISTAS = $null
		}
		elseif ($test -eq 'delay') { & "$folder\delay_test.exe" (Resolve-Path $Scene).Path $Only }
		elseif ($test -eq 'people') { & "$folder\people_test.exe" @peopleArguments }
		elseif ($test -eq 'upscaler' -and $EdgeOnly) { & "$folder\upscaler_test.exe" edge }
		else { & "$folder\${test}_test.exe" }
		Confirm-Success "the $test test"
	}
}
finally { Pop-Location }
