# NoCull - GTA Vice City culling & streaming fix (MVL-compatible)

《侠盗猎车手：罪恶都市》的剔除/流式修复插件：拦截实体的视锥/遮挡判断，恢复近距 LOD 流式加载，可选平面水面、建筑射线遮挡与宽视锥；与 MVL / MVLFixes 配套。

A culling/streaming fix for GTA: Vice City. It hooks entity visibility checks, restores inner-ring model streaming, and ships optional flat-water, building ray-occlusion and wide-frustum features. Designed to work alongside MVL / MVLFixes.

## Features

- **可见性钩子**：包装 `CEntity::IsVisible` / `GetIsOnScreen` / `GetIsOnScreenComplex` / `IsEntityOccluded`，按半径强制可见（19 处渲染器 CALL 钩子，带签名校验与失败回滚）
- **内环流式恢复**（`DistanceRing`）：256 候选、最近优先、每帧最多 8 个优先级、250ms 重试，异步进行
- **FlatWater360**：近+远水面可见，保留原版 500 单位分段、水面单元掩码与 flat/wavy 选择
- **建筑射线遮挡**（`BuildingRayOcclusion`）：9 探针、300m 近圈保护、原生碰撞扫描代码保真
- **宽视锥**（`WideFrustum`）：水平角度可配（默认 120°），不改相机 FOV
- **FADE guard**：避免缺 LOD atomic 时渐隐渲染崩溃
- 诊断日志 `GTAVC_NoCull_MVL.log`，配置位于 `VCRTXRemix\RemixCore.ini`

## Requirements

- GTA: Vice City 1.0 (EN) + ASI Loader
- （可选）MVL / MVLFixes：MVL 模型流式与 TXD 相关路径
- 构建：Visual Studio 2022/2026、[plugin-sdk](https://github.com/DK22Pac/plugin-sdk)（MIT）

## Build

1. 设置 `PLUGIN_SDK_DIR` 指向 plugin-sdk 根目录
2. 打开 `NoCull.sln`，选择 `Release GTA-VC | Win32`
3. 产物为 `NoCull.asi`（游戏内通常重命名为 `GTAVC_NoCull_MVL.asi`）

## Install

将 `.asi` 放入游戏目录，并在 `VCRTXRemix\RemixCore.ini` 中配置 `[NoCull.Culling]`。旧版 `GTAVC_NoCull_MVL.ini` 会在首次启动时导入，之后读取和保存都以统一文件为准。插件针对已核对的 VC 1.0 + MVL 0.98e 二进制编写，钩子带指令匹配检查，不匹配时拒绝安装并记录日志。

## Config (excerpt)

### v20 cutscene HD radius

`[NoCull.Culling] CutsceneHdRadius=600` extends building HD beyond the normal ring
during outdoor cutscenes. The native camera frustum must intersect the entity's
bounding sphere for the extension to apply. It requires
`DistanceRing`, `StreamingRecovery`, `StreamingRecoveryCutscenes` and the
supplemental scan (`ExtraSectorScan`) for full coverage. Set `0` to disable the
HD extension. Values smaller than `InnerModelRadius` do not shrink the normal
HD radius. Only frustum-qualified HD candidates enter the supplemental sectors
added for the cutscene, and pending HD requests are checked against the current
camera before priority promotion. The paired LOD policy uses the same HD
selection and retains native missing-HD fallback.
Model distances are restored after each visibility query; the normal radius
returns automatically when the cutscene ends. The shared request/visible-list
budgets still apply. Larger HD radii can increase rendering and streaming cost;
the setting does not override camera clipping. `CutsceneLodRadius` only controls
the separate LOD recovery queue and does not make distant objects high detail.

### v19 cutscene LOD requests

`[NoCull.Culling] CutsceneLodRadius=1500` adds native renderer LOD requests within this
horizontal camera radius to the outdoor cutscene recovery queue. Set `0` to
disable this addition. Both streaming recovery options must be enabled.
Only simple/time models marked as big buildings and requested by the native
renderer qualify. HD candidates precede LOD candidates; at most 2 LOD models
are promoted per update, within the shared 8-model limit. TXDs are requested
first, using existing MVL hooks. Native model draw distances, HD/LOD selection,
area/time checks and camera clipping remain authoritative: this is a streaming
recovery radius, not an override of the far clipping plane or model draw range.

### v18 outdoor cutscene recovery

`[NoCull.Culling] StreamingRecoveryCutscenes=1` (default) allows the existing asynchronous
building/TXD recovery during outdoor cutscenes. `StreamingRecovery` must also be
enabled. Setting the new option to `0` restores the previous cutscene exclusion.
Pauses, disabled streaming, interiors and channel errors still block recovery.
Candidates use the camera position; camera jumps over 50 units, area changes and
cutscene transitions clear the previous candidate set. Existing request budgets
and model cooldowns are retained. This change does not fix or modify Remix Bridge
queue synchronization; cutscene reproduction is required for in-game validation.

`Enabled` 是全部 NoCull 运行时功能的总开关，关闭时所有包装器立即走原版路径，且在启动时阻止 `FlatWater360` 机器码补丁安装。其余参数为
`RearRadius` / `ScanRadius` / `NearScanRadius`、`ExtraSectorScan`、`DisableOcclusionInRadius`、`Diagnostics`、`BuildingRayOcclusion`、`BuildingRayBudget(Ms)`、`BuildingNearKeepRadius`、`BuildingFrustumHorizontalDegrees`、`NativeFrontVisibility`、`ReflectionLodRadius`、`DistanceRing`、`InnerModelRadius`、`FlatWater360`、`StreamingRecovery`、`StreamingRecoveryCutscenes`、`CutsceneHdRadius`、`CutsceneLodRadius`、`AnimateOffscreenPeds`、`OffscreenPedAnimRadius`，以及 `[NoCull.GTAVC_NoCull_MVL] EnableLog`。日志总开关位于 `[Logging.GTAVC_NoCull_MVL]`。

## License

MIT，见 [LICENSE](LICENSE)；第三方见 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)。
