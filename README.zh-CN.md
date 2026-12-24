# RemixCore VC

[English](README.md) · 简体中文

RemixCoreVC 是 GTA Vice City Remix Plus 的一体化游戏端插件。它负责读取游戏状态、向
Remix 提供灯光和材质数据，并通过 F10 面板实时配置各项功能。

配套 Runtime 仓库：[351papapa/dxvk-remix](https://github.com/351papapa/dxvk-remix) · 增量更新清单：[351papapa/VCRTXRemix-Updates](https://github.com/351papapa/VCRTXRemix-Updates) · 载具兼容修复：[351papapa/MVLFixes](https://github.com/351papapa/MVLFixes)

## 菜单

- `F10`：打开或关闭 RemixCore 设置。
- `Esc`：关闭设置。
- `F5`：快速开关地图植被。
- 大部分选项会即时预览；需要持久化时使用菜单中的保存功能。
- “重置全部为默认值”会暂存所有默认设置，仍需点击保存才会写入配置文件。

## 功能模块

### 核心 Runtime

负责插件生命周期、游戏事件注册、Remix API 初始化与失效处理、配置文件路径、日志目录
和跨模块命令分发。它还处理世界切换、室内外状态变化以及游戏重启后的状态恢复。

### 设置面板

游戏内 ImGui 菜单，分为场景灯光、灯晕与灯芯、车辆与灯光、水面交互、天空与日月、
天气、粒子特效、渲染方式、视锥与 LOD、Vegetation IPL、DFF Capture 和 Texture Hash
等页面。原生 IPL 和日志也有独立页面。所有页面共享保存、还原和未保存状态提示。

### 灯光系统

接管和扩展城市灯、街灯、交通灯、车辆灯、灯晕、探照灯、体育场灯与实验性窗户灯光。支持灯光
强度、半径、颜色、聚光、体积光、灯芯、灯牌和车辆灯光参数，并提供灯光剔除与射线遮挡
以控制性能。`场景灯光`、`灯晕与灯芯`和`车辆与灯光`页面用于调整对应功能。

原生球形灯和远处车流的灯光在位置、颜色或半径变化时可复用已显示的灯光句柄。

### 车辆系统

处理车辆灯具节点、贴图切换式车灯、前灯（含 Gobo 投影与方向修正）、尾灯、刹车灯、倒车灯、雾灯、转向灯、双闪、
警灯、出租车顶灯、牌照灯和车辆附加物理光源。还处理车灯与损坏部件的绑定、载具拖车和
MVL 自定义模型兼容，并处理排气火焰、尾气、胎烟和车辆相关粒子。

### 粒子特效

把游戏原生粒子与自定义游戏端特效转换为 Remix 可用的网格、材质和发光数据。模块覆盖火焰、
多层次爆炸、重制燃烧瓶贴地汽油水坑与燃烧火焰、自发光曳光弹道、三层消防栓喷水/水花/水雾、
烟雾、火花、血液、水花、尘土、胎烟、排气和枪口特效，并支持全局距离上限以及
逐特效的亮度、透明度、尺寸和可见距离设置。

### 渲染与材质

修正游戏端材质颜色、Alpha/剔除状态、室内外差异与 2DFX 尺寸；包含过场动画补光与摄影控制（过场动画补光思路源自 [Gamination](https://github.com/Gamination) 的罪恶都市 RTX Remix 项目），并向 Runtime 上报过场状态。渲染方式页面用于选择 WorldMesh 的工作模式。

### 天空与日月

读取并同步罪恶都市的游戏时间、日月方向、天空状态以及时间跳变（过场动画或读档）到配套 Runtime，并在 F10 面板提供天空与日月参数控制。

### 天气与世界状态

读取罪恶都市的天气类型、雨量、原版闪电/雷声、彩虹状态、室内与防雨区（含 `VCRTXRemix\ExtraNoRainZones.txt` 外部补充防雨区）以及读档/世界切换事件，并将其同步给配套 Runtime（实际湿润、降雨、闪电与彩虹渲染由配套 Runtime 完成）。

### 水面

提供原版罪恶都市水面参数调整（波高、波距、纹理流速及步行/船只交互），向配套 Runtime 传递游戏端船只与角色涉水交互数据，并在 `水面交互` 页面提供统一控制。

### Vegetation IPL

读取并管理地图植被的 IPL、模型和纹理，控制植被显示、密度和排除名单。近景与 LOD 会使用
一致的可见性决策，植被关闭时不会继续创建对应实例。该模块拥有独立设置页面，同时支持
`F5` 快速开关。

### 原生 IPL

按 IPL 文件控制原版地图放置项。F10 原生 IPL 页面可检索并切换可管理的条目。
保存后，菜单显示需要重新加载世界或重启游戏的设置。

### WorldMesh

把游戏世界建筑和蒙皮网格提交给 Remix，支持原生/保留实例等渲染模式、批处理保留绘制、跨读档缓存、多表面成对 GPU 蒙皮、材质缓存、绘制
观察和稳定皮肤身份。人物和载具的稳定网格键可供 DFF Capture 输出到替换清单。

### 视锥、LOD 与流式加载

扩展相机前方、后方和侧面的可见范围，保留成对建筑 LOD，恢复远处模型和过场动画资源。
包含宽视锥、内环流式恢复、异步请求、原生遮挡绕过、建筑射线遮挡、离屏人物动画、
360 度水面和距离环等功能。菜单提供总开关和参数控制。

### DFF Capture

按单个模型或 ID 范围逐个展示 DFF 网格，并记录材质、绘制调用和 Runtime Hash。人物模型
额外输出稳定皮肤 Hash，可直接用于角色替换；支持开始、暂停、继续、下一网格和停止，
结果按会话写入 JSON。

### Texture Hash

通过 Remix Runtime 的纹理接口记录 TXD、纹理名称、尺寸和实际 Hash。支持手动请求和自动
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
升级时，请在启动游戏前将需要保留的设置合并到对应分区。

3. 将仓库中的 `RemixCoreVC/assets/VCRTXRemix/Textures` 内容复制到：

```text
<游戏目录>\VCRTXRemix\Textures
```

4. 使用夜店聚光灯与补充防雨区时，将 `RemixCoreVC/assets/VCRTXRemix/ClubSpotlights.csv` 与 `ExtraNoRainZones.txt` 复制到 `<游戏目录>\VCRTXRemix`。

粒子贴图、体育馆 LED 的 albedo/emissive 需放置在上述游戏目录中，而不是留在仓库的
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

RemixCoreVC 的设置统一保存在 `VCRTXRemix\RemixCore.ini`，可直接在游戏内 F10 面板中实时调整。配置迁移会补充缺少的设置并保留已有值。

F10 面板的「日志」页可管理各模块诊断。其他独立插件的配置保留在各自文件中。

## 致谢

- [NVIDIA RTX Remix](https://github.com/NVIDIAGameWorks/rtx-remix) 与 [Remix Plus](https://github.com/RemixProjGroup/dxvk-remix)（[Kim2091 / Sparkles](https://github.com/Kim2091) 及社区贡献者）
- [xoxor4d (`gta4-rtx`)](https://github.com/xoxor4d/gta4-rtx) — GTA RTX 插件与天气/世界桥接思路参考
- [Gamination](https://github.com/Gamination) — 过场动画补光思路与罪恶都市 RTX Remix 参考
- [RenderHook (`petrgeorgievsky/gtarenderhook`)](https://github.com/petrgeorgievsky/gtarenderhook) — RenderWare / GTA 渲染挂钩参考
- [Plugin SDK](https://github.com/dk22pac/plugin-sdk)、[Dear ImGui](https://github.com/ocornut/imgui)、[MinHook](https://github.com/TsudaKageyu/minhook)

完整许可与署名声明请参阅 [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md)。
