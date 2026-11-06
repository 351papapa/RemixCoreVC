param(
    [string]$PluginSdkDir = 'I:\plugin-sdk',
    [string]$MSBuild = 'E:\Microsoft Visual Studio\18\Community\MSBuild\Current\Bin\MSBuild.exe'
)
$ErrorActionPreference = 'Stop'
$project = Join-Path $PSScriptRoot 'RemixCoreVC.vcxproj'
if (!(Test-Path -LiteralPath $MSBuild)) { throw "MSBuild not found: $MSBuild" }
if (!(Test-Path -LiteralPath $PluginSdkDir)) { throw "Plugin SDK not found: $PluginSdkDir" }
& $MSBuild $project '/p:Configuration=Release GTA-VC' '/p:Platform=Win32' "/p:PLUGIN_SDK_DIR=$PluginSdkDir" "/p:PluginSdkDir=$PluginSdkDir" /m:2 /nologo /v:minimal
if ($LASTEXITCODE -ne 0) { throw "Build failed: $LASTEXITCODE" }
Write-Host 'RC2 plugin built. This script does not install or launch the game.'
