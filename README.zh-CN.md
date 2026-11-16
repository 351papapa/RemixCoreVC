# RemixCore VC

[English](README.md) · 简体中文

RemixCoreVC 是 GTA Vice City Remix Plus 的一体化游戏端插件。它负责读取游戏状态、向
Remix 提供灯光和材质数据，并通过 F10 面板提供运行时配置。

## 菜单

- `F10`：打开或关闭 RemixCore 设置。
- `Esc`：关闭设置。
- `F5`：快速开关地图植被。
- 大部分选项会即时预览；需要持久化时使用菜单中的保存功能。
- “重置全部为默认值”会暂存所有默认设置，仍需点击保存才会写入配置文件。

## 功能模块

### 核心运行时

负责插件生命周期、游戏事件注册、Remix API 初始化与失效处理、配置文件路径、日志目录
和跨模块命令分发。它还处理世界切换、室内外状态变化以及游戏重启后的状态恢复。

### 设置面板

提供游戏内 ImGui 菜单，分为场景灯光、灯晕与灯芯、车辆与灯光、水面交互、天空与日月、
天气、粒子特效、渲染方式、视锥与 LOD、Vegetation IPL、DFF Capture 和 Texture Hash
等页面。原生 IPL 和日志也有独立页面。所有页面共享保存、还原和未保存状态提示。

### 灯光系统

接管和扩展城市灯、街灯、交通灯、车辆灯、灯晕、探照灯、体育场灯与窗户灯光。支持灯光
强度、半径、颜色、聚光、体积光、灯芯、灯牌和车辆灯光参数，并提供灯光剔除与射线遮挡
以控制性能。`场景灯光`、`灯晕与灯芯`和`车辆与灯光`页面用于调整对应功能。

灯塔探照灯沿用原版 `od_lightbeam`（模型 3101）的旋转。配套 Runtime 支持灯塔局部体积光时，
RTX 探照灯的默认射程为 450 米，`VolumetricScale` 默认为 192。可在 `RemixCore.ini` 的
`[RTXLights.Lighthouse]` 中设置 `ConeHalfAngle`，默认半角为 6°，全角为 12°。
成功提交 RTX 光源的帧会隐藏原版光束网格，原版灯晕及 IDE/DAT 数据保留。

### 车辆系统

处理车辆灯具节点、贴图切换式车灯、前灯、尾灯、刹车灯、倒车灯、雾灯、转向灯、双闪、
警灯、出租车顶灯、牌照灯和车辆附加物理光源。还处理车灯与损坏部件的绑定、载具拖车和
MVL 自定义模型兼容，以及排气火焰、尾气、胎烟和车辆相关粒子。

### 粒子特效

把游戏原生粒子与自定义特效转换为 Remix 可用的网格、材质和发光数据。模块覆盖火焰、
爆炸、烟雾、火花、血液、水花、尘土、胎烟、排气和枪口特效，并支持全局距离上限以及
逐特效的亮度、透明度、尺寸和可见距离设置。

### 渲染与材质

修正游戏材质在 Remix 中的颜色、粗糙度和后处理状态，处理雨天湿润、室内外材质差异、
色调变化以及 2DFX 尺寸。渲染方式页面用于选择 WorldMesh 的工作模式。

### 天空与日月

同步游戏时间到 Remix 的天空、太阳和月亮，支持天空模式、渐变参数、天空盒、日月强度、
角直径、方位和高度偏移。还包含时间跳变检测和平滑处理，避免过场动画或读档时天空状态
滞后。

### 天气与世界状态

把 Vice City 的天气类型、雨量、室内区域和世界切换同步给 Remix。天气模块负责过渡时间、
雨天湿度、表面粗糙度、积水与湿润标签；世界状态模块在区域变化时通知 Remix 刷新环境。

配套 Runtime 支持时，雨强与绘制状态分开更新，镜头水滴使用无需等待渲染命令流完成的查询。
天气预设、镜头水滴和地面湿润效果继续生效。

### 水面

包含原版水面参数调整和 WaterLab 水体扩展。可调整步行与船只的波浪距离、波高和纹理
流速，也支持海浪、岸边泡沫、船尾浪、脚步水花和 GPU 水面数据。`水面交互`页面集中控制
这些功能。

### Vegetation IPL

读取并管理地图植被的 IPL、模型和纹理，控制植被显示、密度和排除名单。近景与 LOD 会使用
一致的可见性决策，植被关闭时不会继续创建对应实例。该模块拥有独立设置页面，同时支持
`F5` 快速开关。

### 原生 IPL

按 IPL 文件控制原版地图放置项。F10 原生 IPL 页面可检索并切换可管理的条目。
保存后，菜单显示需要重新加载世界或重启游戏的设置。

### WorldMesh

把游戏世界建筑和蒙皮网格提交给 Remix，支持原生/保留实例等渲染模式、材质缓存、绘制
观察和稳定皮肤身份。人物和载具的稳定网格键可供 DFF Capture 输出到替换清单。

### 视锥、LOD 与流式加载

扩展相机前方、后方和侧面的可见范围，保留成对建筑 LOD，恢复远处模型和过场动画资源。
包含宽视锥、内环流式恢复、异步请求、原生遮挡绕过、建筑射线遮挡、离屏人物动画、
360 度水面和距离环等功能。菜单提供总开关和完整参数控制。

### DFF Capture

按单个模型或 ID 范围逐个展示 DFF 网格，并记录材质、绘制调用和运行时 Hash。人物模型
额外输出稳定皮肤 Hash，可直接用于角色替换；支持开始、暂停、继续、下一网格和停止，
结果按会话写入 JSON。

### Texture Hash

通过 Remix 运行时的纹理接口记录 TXD、纹理名称、尺寸和实际 Hash。支持手动请求和自动
扫描，使用有界任务队列避免阻塞游戏线程。记录器按纹理标识检查已有 CSV 并合并重复的成功结果。

### 日志

F10 日志页面集中控制各模块的诊断输出。页面会标出保存后即时读取和重启游戏后生效的设置。

### Remix API 与兼容层

封装 Remix API、Water GPU 扩展和游戏桥接接口，统一处理 API 版本、函数表可用性、
材质状态、实例提交以及不支持版本时的安全降级。

## 构建

需要支持 v145 的 Visual Studio MSVC 工具链、Windows SDK 和已构建 x86 `plugin_vc.lib` 的
Plugin SDK。先设置 Plugin SDK 路径：

```powershell
$env:PLUGIN_SDK_DIR = '<plugin-sdk 完整路径>'
.\build.ps1
```

也可以直接传入：`.\build.ps1 -PluginSdkDir '<plugin-sdk 完整路径>'`。MSBuild 会自动查找，
需要时可通过 `-MSBuild` 指定。

输出：`build\bin\RemixCoreVC.asi`

## 安装

1. 将 `RemixCoreVC.asi` 放入游戏目录。
2. 将 `RemixCoreVC/config/RemixCore.ini` 放到：

```text
<游戏目录>\VCRTXRemix\RemixCore.ini
```

如果该文件已经存在，请保留现有设置并对照模板补充需要的选项。
从旧版独立模块升级时，请把其设置合并到下文对应的统一配置分区。

3. 将仓库中的 `RemixCoreVC/assets/VCRTXRemix/Textures` 内容复制到：

```text
<游戏目录>\VCRTXRemix\Textures
```

粒子贴图、体育馆 LED 的 albedo/emissive 都必须位于这个运行时目录，而不是留在仓库的
`assets` 文件夹里。

体育馆 LED 的 Remix 材质定义需要放到：

```text
<游戏目录>\rtx-remix\mods\RTXLights_StadiumLED
```

使用光晕卡片或拾取物自定义星形的安装还需配套提供 `lens_flare_identity.dds`、
`rtx_pickup_star.txd` 和相关 Remix 材质。插件从游戏的 `VCRTXRemix\Textures` 目录加载这些资源。

源码位于 `RemixCoreVC/source`，头文件位于 `RemixCoreVC/include`，模块说明位于
`RemixCoreVC/docs`。

## 配置

RemixCoreVC 自己管理的灯光、车辆灯、天空亮度、粒子、水体、DFF Capture、
WorldMesh、Vegetation IPL、原生 IPL、NoCull/LOD 和日志设置位于同一份
`VCRTXRemix\RemixCore.ini`。分区名保留原模块前缀，例如：

```ini
[RTXLights.SunMoon]
[RTXLights.Lighthouse]
[VehLightsRTX.RTXLights]
[DffCapture.Capture]
[WorldMeshVC.WorldMesh]
[VegetationIPL.Settings]
[NoIPL.Settings]
[GTAVC_NoCull_MVL.Culling]
[PluginLogging.DffCapture]
```

旧版 `RTXLights.ini`、`VehLightsRTX.ini`、`VehLights.ini`、`SkyBrightness.ini`、
`ParticleEffects.ini`、`ParticleAnchors.ini`、`WaterLab.ini`、
`WaterWaves.ini`、`DffCapture.ini`、`WorldMeshVC.ini`、
`VegetationIPL.ini`、`NoIPL.ini`、`GTAVC_NoCull_MVL.ini` 和 `PluginLogging.ini`
的配置项会补入统一文件。旧版统一文件中的 `NoCull.*` 和 `Logging.*` 也会迁移到
`GTAVC_NoCull_MVL.*` 和 `PluginLogging.*`，已有的新版键优先。独立插件仍可读取自己的配置。

F10 面板的「日志」页可管理各模块诊断。WorldMesh 帧测量由
`[WorldMeshVC.Validation]` 的 `Measure` 控制，最多保留最近三份帧测量 CSV。

`WeatherConfig.ini`、`VCBenchmark.ini`、`StreamingToggle.ini`、代理 INI 和
其他独立插件自己的配置不属于 RemixCoreVC，不会被合并。
