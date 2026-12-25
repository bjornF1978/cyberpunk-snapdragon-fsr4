# Builds everything into .\bin, which then holds exactly what goes into the game's folder:
#   bin\libxess.dll and bin\npu-fsr4\ (the helper, the networks and the NPU's runtime)
# Pass -BlinkWatch to compile in the per-frame diagnostic blink watch counters and shader pass.
param([switch]$BlinkWatch)
. "$PSScriptRoot\compiler.ps1"
$root = $PSScriptRoot
$generated = "$root\build\generated"
$objects = "$root\build\objects"
$package = "$root\bin\npu-fsr4"
New-Item -ItemType Directory -Force $generated, $objects, "$package\models\faces", "$package\runtime" | Out-Null
$watchShader = if ($BlinkWatch) { @('-D', 'BLINK_WATCH') } else { @() }
$dllOptions = if ($BlinkWatch) { $options + '/DBLINK_WATCH' } else { $options }

# the shaders are only built again when one of them, or this script, has changed since they last were
$stamp = "$generated\shaders_done.txt"
$kind = if ($BlinkWatch) { 'with the blink watch' } else { 'usual' }
$newest = (Get-ChildItem "$root\src\shaders\*", "$root\build.ps1" | Measure-Object LastWriteTimeUtc -Maximum).Maximum
if ((Test-Path $stamp) -and (Get-Item $stamp).LastWriteTimeUtc -gt $newest -and (Get-Content $stamp) -eq $kind) { 'ok: the shaders are as they were' }
else {
Remove-Item $stamp -ErrorAction SilentlyContinue
foreach ($name in 'exposure', 'network_input', 'reconstruct', 'reconstruct_ultra', 'motion_depth') {
	& $dxc -nologo -T cs_6_4 -E main -enable-16bit-types -HV 2021 -O3 @watchShader -Vn $name -Fh "$generated\$name.h" "$root\src\shaders\$name.hlsl"
	Confirm-Success "shader $name"
}
& $dxc -nologo -T cs_6_4 -E main -enable-16bit-types -HV 2021 -O3 @watchShader -D SHOW_NOW -Vn network_input_now -Fh "$generated\network_input_now.h" "$root\src\shaders\network_input.hlsl"
Confirm-Success 'shader network_input_now'
foreach ($stage in 'vs', 'ps') {
	& $dxc -nologo -T "${stage}_6_0" -E $stage -O3 -Vn "overlay_$stage" -Fh "$generated\overlay_$stage.h" "$root\src\shaders\overlay.hlsl"
	Confirm-Success "overlay $stage"
}
& $dxc -nologo -T cs_6_2 -enable-16bit-types -HV 2021 -E main -O3 -Vn scene_measure -Fh "$generated\scene_measure.h" "$root\src\shaders\scene_measure.hlsl"
Confirm-Success 'shader scene_measure'
& $dxc -nologo -T cs_6_2 -enable-16bit-types -HV 2021 -E main -O3 @watchShader -Vn sparkle_calm -Fh "$generated\sparkle_calm.h" "$root\src\shaders\sparkle_calm.hlsl"
Confirm-Success 'shader sparkle_calm'
& $dxc -nologo -T cs_6_2 -enable-16bit-types -HV 2021 -E mend -O3 @watchShader -Vn sparkle_mend -Fh "$generated\sparkle_mend.h" "$root\src\shaders\sparkle_calm.hlsl"
Confirm-Success 'shader sparkle_mend'
& $dxc -nologo -T cs_6_2 -enable-16bit-types -HV 2021 -E seam_scan -O3 -Vn sparkle_seam_scan -Fh "$generated\sparkle_seam_scan.h" "$root\src\shaders\sparkle_calm.hlsl"
Confirm-Success 'shader sparkle_seam_scan'
if ($BlinkWatch) {
	foreach ($step in @('input')) {
		& $dxc -nologo -T cs_6_2 -enable-16bit-types -HV 2021 -E $step -O3 -Vn "blink_watch_$step" -Fh "$generated\blink_watch_$step.h" "$root\src\shaders\blink_watch.hlsl"
		Confirm-Success "shader blink_watch $step"
	}
}
foreach ($step in 'keep', 'find', 'gather', 'main') {
	& $dxc -nologo -T cs_6_2 -enable-16bit-types -HV 2021 -E $step -O3 -Vn "frames_$step" -Fh "$generated\frames_$step.h" "$root\src\shaders\frames.hlsl"
	Confirm-Success "shader frames $step"
}
foreach ($step in 'move', 'crop', 'find', 'arrive', 'look', 'sharpen') {
	& $dxc -nologo -T cs_6_2 -enable-16bit-types -HV 2021 -E $step -O3 -Vn "faces_$step" -Fh "$generated\faces_$step.h" "$root\src\shaders\faces.hlsl"
	Confirm-Success "shader faces $step"
}
foreach ($step in 'keep', 'follow') {
	& $dxc -nologo -T cs_6_2 -enable-16bit-types -HV 2021 -E $step -O3 -Vn "vistas_$step" -Fh "$generated\vistas_$step.h" "$root\src\shaders\vistas.hlsl"
	Confirm-Success "shader vistas $step"
}
foreach ($stage in 'vs', 'ps', 'ps_colour', 'ps_only_colour') {
	& $dxc -nologo -T "$($stage.Substring(0, 2))_6_2" -enable-16bit-types -HV 2021 -E $stage -O3 -Vn "final_scaler_$stage" -Fh "$generated\final_scaler_$stage.h" "$root\src\shaders\final_scaler.hlsl"
	Confirm-Success "shader final_scaler $stage"
	if ($stage -eq 'vs') { continue }
	& $dxc -nologo -T ps_6_2 -enable-16bit-types -HV 2021 -E $stage -D NO_FACES -O3 -Vn "final_scaler_$($stage)_plain" -Fh "$generated\final_scaler_$($stage)_plain.h" "$root\src\shaders\final_scaler.hlsl"
	Confirm-Success "shader final_scaler $stage without faces"
}

Set-Content $stamp $kind
}

# the game's side is x64, the helper ARM64
Set-Target x64
& ml64.exe /nologo /c "/Fo$objects\rest_stub.obj" "$root\src\dll\rest_stub.asm" | Out-Null
Confirm-Success 'rest_stub'
& cl.exe @dllOptions /MP /LD "/I$generated" "/Fo$objects\" (Get-ChildItem "$root\src\dll\*.cpp").FullName "$objects\rest_stub.obj" "/Fe:$root\bin\libxess.dll" /link "/IMPLIB:$objects\libxess.lib" kernel32.lib user32.lib gdi32.lib
Confirm-Success 'libxess.dll'
Set-Target arm64
& cl.exe @options "/Fo$objects\" "$root\src\helper\npu_helper.cpp" "/Fe:$package\npu_helper.exe" /link d3d12.lib dxgi.lib kernel32.lib
Confirm-Success 'npu_helper.exe'

Copy-Item "$root\models\*.onnx" "$package\models"
Copy-Item "$root\models\faces\*.onnx" "$package\models\faces" -ErrorAction SilentlyContinue     # a package of its own, see package.ps1
Copy-Item "$root\runtime\*" "$package\runtime"
New-Item -ItemType Directory -Force "$package\licenses" | Out-Null
Copy-Item "$root\licenses\*" "$package\licenses"
"Done: $root\bin"
