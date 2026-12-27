# Builds the graphics effects into ..\bin\effects\npu-fsr4-effects.dll, a RED4ext plugin that works through REDGraph.
# Needs the RED4ext SDK beside the other third-party code:
#   git clone --depth 1 https://github.com/wopss/RED4ext.SDK third_party/RED4ext.SDK
param([string]$Source = 'main.cpp', [string]$Name = 'npu-fsr4-effects')
. "$PSScriptRoot\..\compiler.ps1"
$root = (Resolve-Path "$PSScriptRoot\..").Path
$red4ext = "$root\third_party\RED4ext.SDK\include"
if (-not (Test-Path "$red4ext\RED4ext\RED4ext.hpp")) { throw 'The RED4ext SDK is missing: git clone --depth 1 https://github.com/wopss/RED4ext.SDK third_party/RED4ext.SDK' }
$generated = "$root\build\effects"
$out = "$root\bin\effects"
New-Item -ItemType Directory -Force $generated, $out | Out-Null

# file, entry point, kind, the name of the array and of the header it ends up in, more options
$shaders = @(
	('empty', 'nothing', 'cs', 'kNothing', 'empty_nothing'),
	('empty', 'sharpening', 'cs', 'kSharpening', 'empty_sharpening'),
	('puddles', 'main', 'cs', 'kPuddles', 'puddles_cs'),
	('puddles', 'look', 'cs', 'kPud_look', 'pud_look'),
	('puddles', 'floorTrace', 'cs', 'kPud_floorTrace', 'pud_floorTrace'),
	('puddles', 'floorBlend', 'cs', 'kPud_floorBlend', 'pud_floorBlend'),
	('people', 'down', 'cs', 'kPeople_down', 'people_down', '-HV', '2018'),
	('people', 'blur', 'cs', 'kPeople_blur', 'people_blur', '-HV', '2018'),
	('people', 'person', 'cs', 'kPeople_person', 'people_person', '-HV', '2018'),
	('pools', 'roof', 'cs', 'kPoolRoof', 'pool_roof', '-D', 'ROOF'),
	('pools', 'field', 'cs', 'kPool_field', 'pool_field'),
	('pools', 'mask', 'cs', 'kPool_mask', 'pool_mask'),
	('pools', 'vs', 'vs', 'kPool_vs', 'pool_vs'),
	('pools', 'ps', 'ps', 'kPool_ps', 'pool_ps'),
	('vrs_map', 'main', 'cs', 'kVrsMap', 'vrs_map_cs', '-HV', '2021'),
	('light_map', 'bright', 'cs', 'kLight_bright', 'light_bright', '-HV', '2021'),
	('light_map', 'main', 'cs', 'kLight_main', 'light_main', '-HV', '2021'))
foreach ($s in $shaders) {
	$more = @($s | Select-Object -Skip 5)
	& $dxc -nologo -T "$($s[2])_6_0" -E $s[1] -O3 @more -Vn $s[3] -Fh "$generated\$($s[4]).h" "$PSScriptRoot\shaders\$($s[0]).hlsl"
	Confirm-Success "shader $($s[0]) $($s[1])"
}
Set-Target x64
& cl.exe @options /LD "/I$generated" "/I$root\third_party\redgraph" /external:I $red4ext /external:W0 "/Fo$generated\$Name.obj" "$PSScriptRoot\src\$Source" "/Fe:$out\$Name.dll" /link /INCREMENTAL:NO /Brepro "/IMPLIB:$generated\$Name.lib" kernel32.lib user32.lib
Confirm-Success "$Name.dll"
