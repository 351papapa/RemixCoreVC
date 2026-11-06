param(
    [string]$PluginSdkDir = 'I:\plugin-sdk',
    [string]$MSBuild = 'E:\Microsoft Visual Studio\18\Community\MSBuild\Current\Bin\MSBuild.exe',
    [string]$Configuration = 'Release GTA-VC'
)

$ErrorActionPreference = 'Stop'
$project = Join-Path $PSScriptRoot 'RemixCoreVC_rpv2rc2\RemixCoreVC.vcxproj'
$buildRoot = Join-Path $PSScriptRoot 'build'
$binDir = Join-Path $buildRoot 'bin'
$objDir = Join-Path $buildRoot 'obj'

if (!(Test-Path -LiteralPath $MSBuild)) {
    throw "MSBuild not found: $MSBuild"
}
if (!(Test-Path -LiteralPath $PluginSdkDir)) {
    throw "Plugin SDK not found: $PluginSdkDir"
}

New-Item -ItemType Directory -Force -Path $binDir | Out-Null
New-Item -ItemType Directory -Force -Path $objDir | Out-Null

& $MSBuild $project `
    "/p:Configuration=$Configuration" `
    '/p:Platform=Win32' `
    "/p:PLUGIN_SDK_DIR=$PluginSdkDir" `
    "/p:PluginSdkDir=$PluginSdkDir" `
    "/p:OutDir=$binDir\" `
    "/p:IntDir=$objDir\" `
    /p:CL_MPCount=2 `
    /m /nologo /v:minimal

if ($LASTEXITCODE -ne 0) {
    throw "RemixCore build failed: $LASTEXITCODE"
}

Write-Host "RemixCoreVC.asi built at $binDir"
