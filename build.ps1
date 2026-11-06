param(
    [string]$PluginSdkDir = $env:PLUGIN_SDK_DIR,
    [string]$MSBuild = $env:MSBUILD_EXE,
    [string]$Configuration = 'Release GTA-VC'
)

$ErrorActionPreference = 'Stop'

if ([string]::IsNullOrWhiteSpace($PluginSdkDir)) {
    throw 'Plugin SDK path is not set. Set PLUGIN_SDK_DIR or pass -PluginSdkDir.'
}

if ([string]::IsNullOrWhiteSpace($MSBuild)) {
    $command = Get-Command msbuild.exe -ErrorAction SilentlyContinue
    if ($command) {
        $MSBuild = $command.Source
    } else {
        $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
        if (Test-Path -LiteralPath $vswhere) {
            $MSBuild = & $vswhere -latest -products * -requires Microsoft.Component.MSBuild `
                -find 'MSBuild\**\Bin\MSBuild.exe' | Select-Object -First 1
        }
    }
}

if ([string]::IsNullOrWhiteSpace($MSBuild)) {
    throw 'MSBuild was not found. Install Visual Studio or pass -MSBuild.'
}

$project = Join-Path $PSScriptRoot 'RemixCoreVC\RemixCoreVC.vcxproj'
$buildRoot = Join-Path $PSScriptRoot 'build'
$binDir = Join-Path $buildRoot 'bin'
$objDir = Join-Path $buildRoot 'obj'

if (!(Test-Path -LiteralPath $MSBuild -PathType Leaf)) {
    throw "MSBuild not found: $MSBuild"
}
if (!(Test-Path -LiteralPath $PluginSdkDir -PathType Container)) {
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
