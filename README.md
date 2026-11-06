# RemixCore VC

GTA Vice City Remix Plus host plugin.

## Build

Requires a matching x86 Visual Studio toolset and Plugin SDK checkout.

```powershell
.\build.ps1 -PluginSdkDir I:\plugin-sdk
```

Output: `build\bin\RemixCoreVC.asi`

## Install

Copy `RemixCoreVC.asi` to the game directory and keep the existing
`VCRTXRemix` configuration.

## Settings

Press `F10` in game to open the RemixCore menu.

Source code is under `RemixCoreVC/source`; headers are under
`RemixCoreVC/include`.
