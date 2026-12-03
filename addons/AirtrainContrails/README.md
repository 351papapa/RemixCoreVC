# Airtrain Contrails

An optional Vice City 1.0 English ASI for the RemixCoreVC setup. It reads the game's Airtrain trail positions and composites a soft white ribbon after the world pass while a compatible RTX Remix Bridge reports active rendering. The ribbon fades in after 120 world units. World collision checks control its visibility at sampled points, so thin occluders and texture cutouts can differ from the final image depth. RenderWare's native effect remains in use outside Remix.

## Build

Use Visual Studio with the Desktop development with C++ workload and the Plugin SDK's built Win32 library at `output/lib/Plugin_VC.lib`. The script uses the Bridge API headers already shipped in `RemixCoreVC/include/api`.

From this directory in a regular command prompt or an x86 Native Tools command prompt, run

```bat
build.cmd "C:\path\to\plugin-sdk"
```

The script also reads `PLUGIN_SDK_DIR`. When building from a separate source directory, pass the path to the `RemixCoreVC` project directory as the second argument and, optionally, the build output directory as the third. The script runs the geometry tests after building the ASI.

## Install

Copy `build/AirtrainContrails.asi` to the game directory and `AirtrainContrails.ini` to `VCRTXRemix/AirtrainContrails.ini`. The add-on requires an ASI loader and a compatible Remix Bridge that exposes the runtime status. Set `Enabled=0` in the INI to disable it on the next launch. Set `Diagnostics=1` to record trail visibility and submissions in `logs/AirtrainContrails.log`.

The packaged defaults were checked in the Skybox Rasterization profile with RTX particles enabled, approximately 414 and 1,002 world units from an active Airtrain in clear daylight.
