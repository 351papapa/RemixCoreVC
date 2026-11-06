# DffCapture：逐网格展示与 Remix Hash 导出

## 使用

进入游戏、站在开阔位置后：

| 按键 | 操作 |
|---|---|
| `[` | 开始遍历；再次按下停止 |
| `]` | 暂停/继续自动切换，暂停时当前网格继续显示 |
| `\` | 手动切换下一网格 |

保持当前摄像机，将当前网格的中心移到玩家前方。每个网格默认展示 0.5 秒。大型网格会放得更远以适应尺寸，不缩放其顶点。屏幕下方显示模型 ID、DFF、网格名称和当前序号。

遍历游戏已经注册的模型 ID，从小到大；同一模型内先处理完全部有顶点、三角形数据的 Atomic，再进入下一个模型。普通模型使用游戏的 Atomic/LOD 槽位顺序，Clump 使用 RW 的 Atomic 列表顺序。没有几何的 Frame/dummy 不进入展示列表。名称来自实际 Atomic 的 Frame；即使名称带 `_dummy`，只要它确实有可绘制几何，仍属于网格。不会仅根据名字删除它。

人物类型通过 Clump/Skin 路径捕捉。`SkipVehicles=1` 默认排除载具；改为 `0` 可纳入。模型仅临时加载、引用，展示结束释放本插件的引用，不保存到存档。

## DffCapture.ini

```ini
[Capture]
ToggleKey=219
PauseKey=221
NextKey=220
DisplayMilliseconds=500
SkipExisting=1
SkipVehicles=1
StartId=0
EndId=1000000
```

按键是十进制 Windows VK 编码，默认为普通键盘的左右方括号和反斜杠。按键设置重启游戏生效；筛选范围、载具开关、间隔在每次开始时重读。

## 输出

`logs\DffDrawCalls\会话编号\模型ID_DFF名称.json`

每个 DFF 一份 JSON，不同遍历会话分目录，避免覆盖之前结果。

- DFF：模型 ID、名称、关联 TXD 槽位与名称、加载/完成状态。
- 网格：名称、序号、顶点数、三角形数。
- 材质：序号、RGBA、贴图名称、实际贴图所在的已加载 TXD。
- Draw call：本帧调用序号、索引/非索引/UP 类型、图元类型、BaseVertex、MinVertex、顶点范围、起始索引或顶点、图元数量、stride、FVF/着色器句柄、缓冲区与贴图地址、混合和深度等状态。
- 稳定皮肤身份：人物 JSON 的每个网格包含 `stable_skin`。其中
  `surfaces[].mesh_hash` 是 WorldMeshVC 使用
  `PrepareSurface/StableKey` 生成的 `characters_replacements.usda`
  替换键，`texture_hash` 是生成该键时使用的第一颜色贴图 Hash。
- 非人物模型的 Draw call 仍记录 Runtime Hash，便于载具和普通 DFF
  按绘制规则匹配。人物模型不再写 `draw_calls[].hashes`，避免把临时预览
  Atomic 的 `remix_mesh_hash` 和 `geometry_hash` 混入人物替换结果。

相同调用在不同帧重复出现时复用记录；不同调用序号、绘制参数或 Hash 变体会保留。仅凭相同缓冲区不足以判定材质：同时核对实例化资源的范围。无法唯一对应材质的调用保存在网格的 `unmatched_draw_calls` 中。

`logs\dff_remix_hashes.csv` 是 Runtime 与 ASI 之间的关联日志，按会话和调用编号连接。每次开始捕捉时记录日志当前 EOF，只读取此后追加的数据；单次最多处理 4 MiB，避免历史日志扩大后阻塞游戏线程。`logs\DffCapture.log` 记录启动、停止、观察接口、稳定皮肤 Hash 和 Hash 扫描字节/耗时。

## 数据含义与验证范围

这是独立 Atomic 的预览绘制数据：使用原始几何和 RW pipeline，但以默认 Atomic 渲染回调运行，避免载具、LOD 等实体回调将脱离实体的网格剔除。它不代表该模型在所有天气、损伤、实体状态下的全部可能绘制变体。

临时预览 Atomic 的 Runtime Mesh Hash 不能用于
`characters_replacements.usda`，因此人物输出只保留稳定皮肤 Hash。人物替换必须使用
`stable_skin.surfaces[].mesh_hash` 和同一项的 `texture_hash`。例如原版
`player9` 的验收值是：

```text
stable_skin mesh_hash    = F77394B7FA334F11
stable_skin texture_hash = A9A805F1FCB99F78
```

`stable_skin` 直接从已加载人物的真实 Clump、RpSkin、HAnim 层级、bind
顶点/UV/索引/骨骼权重和纹理 Hash 计算，不依赖当前动画姿态，也不依赖
临时预览 Atomic 的运行时 mesh ID。

DFF 文件名来自游戏 ModelInfo 名称，并在 JSON 中标记来源；不声称解析了 IMG 中实际的覆盖文件路径。未注册到模型表的磁盘 DFF 不在此遍历范围。TXD 未能解析时保留空名称。

被 Runtime 忽略的调用、尚未反馈的调用、未接通 Runtime 的情况均标记 `not_observed_from_runtime`，不会计算替代值冒充真实 Hash。没有创建顶点/索引二进制转储。

已验证：Release 构建、x86 转换器加载和接口、共享缓冲区的材质判定与歧义处理、Hash 跨会话隔离及重复合并、原 wetness 直通接口。游戏内可见效果与完整遍历仍需实际运行验证。

`merge_hashes.py` 可在停止捕获后手动补合并残留日志：`python merge_hashes.py "游戏目录"`。它是辅助工具，正常运行时由 ASI 自动合并。

## 继续之前的采集
SkipExisting=1 会扫描 logs\DffDrawCalls 下所有历史会话，按模型 ID 与 DFF 名称核对完整 JSON。已完成且收到 Hash 的记录会跳过；中断、加载失败、缺少 Hash 或损坏的文件会重试。SkipExisting=0 可强制重新采集。显示间隔和开关均在每次开始时重读，500 毫秒即 0.5 秒。


## Build

1. Set `PLUGIN_SDK_DIR` to your [plugin-sdk](https://github.com/DK22Pac/plugin-sdk) checkout (MIT).
2. Open `DffCapture.vcxproj` (or the solution in your IDE) and build `Release GTA-VC | Win32`.
3. Output: `DffCapture.asi`.

## License

MIT, see [LICENSE](LICENSE). Third-party components: [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).


## 短按键响应

开始、暂停和下一项使用游戏窗口的按键事件，在下一次游戏处理时消费一次。忽略长按自动重复，失去焦点时清除尚未处理的按键；仍使用 DffCapture.ini 中的原键位。此改动仅适用于 `_rpv2rc2` 副本。

## RemixCoreVC 内置模块

`DFF_CAPTURE_EMBEDDED` 将同一捕捉引擎编译进 RemixCoreVC，不再需要独立的
`DffCapture.asi`。两者不能同时加载。内置模块由设置面板的 **DFF Capture**
大分类控制，关闭旧方括号快捷键，初始化和保存设置都不会开始捕捉。

- 单模型模式：模型 ID 与 DFF 名称双向查询；名称不区分 ASCII 大小写，可省略 `.dff`。
  重名必须使用 ID；人物和载具均可捕捉；未注册、无效 ID 或 ID/名称不一致都会拒绝开始。
- 范围模式：包含两端，必须满足 `0 <= start <= end < model-table limit`，跳过空槽及不支持的模型类型。
- 点击 **Start capture** 才开始一次新会话。手动请求包含载具，且不使用旧
  `SkipExisting`/`SkipVehicles` 设置跳过所选模型；显示时长仍使用 `DisplayMilliseconds`。
- 模型查询和开始/停止命令排队到游戏回调执行。面板仅交换互斥保护的值快照，
  不从 UI 调用模型加载或 RenderWare；渲染、模型名称钩子和观察回调串行保护。
- 输出仍为原来的 JSON/真实 Runtime Hash 路径。界面显示状态、当前模型/网格、
  收到的 Hash 数和输出目录；缺少观察器、加载失败或写入失败会明确反馈。

`tests/CaptureSelectionTests.cpp` 是无需启动游戏的名称/范围边界检查；不替代实机渲染验证。
