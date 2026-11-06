# RemixCore VC

RemixCore VC is the GTA Vice City Remix Plus host plugin. It combines the
settings UI, world and skinned rendering bridges, weather and sky integration,
vehicle/window lighting, NoCull support, DFF capture, and texture-hash tooling
into one `RemixCoreVC.asi`.

## Repository layout

- `RemixCoreVC` - the single unified plugin project. Module sources live under
  `source/`, and all shared/module headers live under the one `include/` tree.
- `RemixCoreVC/config` - reference INI files.
- `RemixCoreVC/docs` - per-module documentation and retained licenses.

Plugin SDK is intentionally not vendored. Set `PLUGIN_SDK_DIR` to a compatible
checkout containing `Plugin_VC` and its build outputs.

## Build

```powershell
.\build.ps1 -PluginSdkDir I:\plugin-sdk
```

Output:

```text
build\bin\RemixCoreVC.asi
```

The project targets `Release GTA-VC | Win32`. Use a matching x86 plugin SDK and
Visual Studio toolset.

## Install

Back up the installed `RemixCoreVC.asi`, then copy the new build to the game
directory. Configuration and logs use the paths documented by the source
modules and the existing `VCRTXRemix` layout.

Do not install a standalone `DffCapture.asi` while the integrated DFF capture
module is enabled in RemixCore.
