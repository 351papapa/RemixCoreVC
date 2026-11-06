# Flare material installation

Copy `assets/rtx-remix/mods/RemixCore_FlareEmissive` into the game's `rtx-remix/mods`.
The source texture is `assets/VCRTXRemix/Textures/lens_flare_identity.dds` (hash
93901F1D3B618BFB). Keep that identity image unchanged; change the USD texture input
to author different artwork without changing the source identity.

The USD supplies diffuse/emissive masks, white emission and intensity 800.
Tune `inputs:emissive_intensity` in `mod.usda` for the final brightness.
`LensFlareBrightness` in RTXLights.ini controls the plugin's per-card alpha.
Normalized RGB carries lamp tint; alpha carries intensity and optical fading.
This works with the standard runtime material replacement path and the original
D3D renderer (SRCALPHA/ONE). No `rtx.fork.lensFlare.*` options are needed.

The plugin continues to own screen-size geometry and the front/rear lamp offset.
No additional runtime subsystem is installed by this material package.
# Native star sizing

The host sends each eligible bulb's resolved world position and apparent mask size. At a fixed output resolution, moving the camera changes its projected center. The mask width stays fixed for that source. In the VC profile a circular street disk with 0.4-unit radius and `LensFlareAngularSize=0.66` spans 0.264 display heights before any runtime art scaling. One world unit reaches the configured reference width. Opacity retains the original direction, distance and screen-edge fades.

City point sources use the light definition before distant radius growth. Street disks use the equal-area radius of their original unscaled axes. Real tail lamps use their sphere radius. The stock distant traffic reader takes the nominal vehicle or boat emitter size before fog and fade. An optional older traffic provider exposes only its attenuated radius; its first valid radius is held for the continuous lifetime of that ID. Real vehicle headlights retain their reference width and directional behavior.
