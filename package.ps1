# Makes the finished packages in .\dist, one zip for each. Run build.ps1 and effects\build.ps1 first.
#   npu-fsr4-<version>-base.zip      FSR 4 on the NPU, the menu, the final scaler, scene colour
#   npu-fsr4-<version>-faces.zip     the networks for faces and the photo look
#   npu-fsr4-<version>-effects.zip   the RED4ext plugin
# "files" in each is laid out as the game's own folder; installer\ holds the scripts they share.
$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$version = [regex]::Match((Get-Content "$root\src\common\version.h" -Raw), 'kVersion\[\] = "([^"]+)"').Groups[1].Value
$dist = "$root\dist"
if (Test-Path $dist) { Remove-Item $dist -Recurse -Force }

function New-Package([string]$name) {
	$folder = "$dist\npu-fsr4-$version-$name"
	New-Item -ItemType Directory -Force "$folder\files" | Out-Null
	Copy-Item "$root\installer\*.ps1", "$root\installer\*.cmd" $folder
	(Get-Content "$root\installer\readme\$name.txt" -Raw).Replace('{VERSION}', $version) | Set-Content "$folder\README.txt" -NoNewline -Encoding ascii
	$folder
}
function New-Folder([string]$path) { (New-Item -ItemType Directory -Force $path).FullName }

$base = New-Package 'base'
$mod = New-Folder "$base\files\bin\x64\npu-fsr4"
Copy-Item "$root\bin\libxess.dll" "$base\files\bin\x64"
Copy-Item "$root\bin\npu-fsr4\npu_helper.exe" $mod
Copy-Item "$root\models\*.onnx" (New-Folder "$mod\models")
Copy-Item "$root\runtime\*" (New-Folder "$mod\runtime")
Copy-Item "$root\licenses\*" (New-Folder "$mod\licenses") -Exclude 'YuNet*', 'HyPER*', 'Real-ESRGAN*'
Copy-Item "$root\LICENSE", "$root\LICENSE-EXCEPTION.md" $base
$text = [IO.File]::ReadAllText("$root\README.md")          # without the pictures, which stay in the repository
[IO.File]::WriteAllText("$base\README.md", ($text -replace '(?s)!\[Playing.*?(?=## Numbers)' -replace '(?s)!\[The park.*?(?=\*\*Which one to take)' -replace '(?s)## The menu in the game.*?(?=## Packages)'))
Copy-Item "$root\tools\make_models.py" (New-Folder "$base\source")

$faces = New-Package 'faces'
$mod = New-Folder "$faces\files\bin\x64\npu-fsr4"
Copy-Item "$root\models\faces\*.onnx" (New-Folder "$mod\models\faces")
Copy-Item "$root\licenses\YuNet*", "$root\licenses\HyPER*", "$root\licenses\Real-ESRGAN*" (New-Folder "$mod\licenses")

$effects = New-Package 'effects'
$plugin = New-Folder "$effects\files\red4ext\plugins\npu-fsr4-effects"
Copy-Item "$root\bin\effects\npu-fsr4-effects.dll" $plugin
Copy-Item "$root\third_party\redgraph\LICENSE" "$plugin\REDGraph-SDK-MIT.txt"
Copy-Item "$root\third_party\RED4ext.SDK\LICENSE.md" "$plugin\RED4ext-SDK-MIT.txt"
Copy-Item "$root\third_party\RED4ext" "$effects\RED4ext" -Recurse      # put in the game only if it is not there

Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
foreach ($folder in $base, $faces, $effects) {
	$zip = [IO.Compression.ZipFile]::Open("$folder.zip", 'Create')
	try {                                                    # by hand: CreateFromDirectory writes the paths with backslashes here
		Get-ChildItem $folder -Recurse -File | ForEach-Object {
			[void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile($zip, $_.FullName, $_.FullName.Substring($dist.Length + 1).Replace('\', '/'), 'Optimal')
		}
	}
	finally { $zip.Dispose() }
	'{0,-40} {1,6:N1} MB' -f (Split-Path "$folder.zip" -Leaf), ((Get-Item "$folder.zip").Length / 1MB)
}
