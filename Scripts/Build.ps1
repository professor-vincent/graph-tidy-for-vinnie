# Compiles the plugin with RunUAT BuildPlugin and copies the editor DLL into Binaries/Win64 of this repository.
# Run it after changing the source, then commit Binaries/Win64 together with the source change.
#
# usage: powershell -ExecutionPolicy Bypass -File Scripts\Build.ps1 -EnginePath "C:\Program Files\Epic Games\UE_5.8"
param(
	[Parameter(Mandatory = $true)][string]$EnginePath
)
$ErrorActionPreference = "Stop"

$repo = Split-Path $PSScriptRoot -Parent
$name = "GraphTidyForVinnie"
$runUat = Join-Path $EnginePath "Engine\Build\BatchFiles\RunUAT.bat"
if (-not (Test-Path $runUat)) { throw "RunUAT.bat not found under $EnginePath" }

# BuildPlugin copies the plugin into a temporary host project and compiles it there.
$build = Join-Path $repo "Build"
$package = Join-Path $build "Package\$name"
Remove-Item $build -Recurse -Force -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force $build | Out-Null

$log = Join-Path $build "build.log"
& $runUat BuildPlugin "-Plugin=$repo\$name.uplugin" "-Package=$package" -TargetPlatforms=Win64 *> $log
if ($LASTEXITCODE -ne 0) {
	Select-String -Path $log -Pattern "error|Error:" | Select-Object -First 30 | ForEach-Object Line
	throw "BuildPlugin failed ($LASTEXITCODE). Full log: $log"
}

$binaries = Join-Path $repo "Binaries\Win64"
New-Item -ItemType Directory -Force $binaries | Out-Null
Copy-Item "$package\Binaries\Win64\UnrealEditor-$name.dll", "$package\Binaries\Win64\UnrealEditor.modules" $binaries -Force

Remove-Item $build -Recurse -Force
"OK: $binaries"
