# 喷火器（Flamethrower）Authorsed Jet 朝向问题 — 交接文档

- 日期：2026-10-19
- 代码：`I:\plugin-sdk\tools\myplugin-gen\generated\RemixCoreVC`
- 相关运行时：`I:\0822\dxvk-remix`（本次**未改** runtime，`d3d9.dll` 保持 2026-10-19 00:48 构建，SHA-256 `F2BEF05E…78CBF`）
- 状态：**未解决**，已建立诊断日志，等待一次带日志的实测数据

---

## 0. TL;DR

喷火器不是原版粒子，而是插件自己的 **authored particle jet**：一张 emitter 板（quad）+ Remix 实例粒子系统。
粒子沿实例的**法线**发射，而法线由 `veh_lights_module.cpp` 每帧用**手骨骨骼矩阵的 `cross(right, up)`** 计算。
这个叉乘在抬头/低头时会退化、翻号、甚至变成水平向量，导致"平视正常、抬头时火焰朝下/朝身后/朝上"的各种错误朝向。

已尝试 4 种方案（手骨基镜像、瞄准方向重建基、抓游戏火焰粒子方向、多源 + 日志），均未完全正确。
**关键新事实（本轮才确认）**：`authoredJet.desc.initialVelocityFromNormal = -2500`，即粒子沿 **−法线（−at）** 发射。
所以几何上只需要 `at = −aim`，发射方向就等于 `aim`；剩下唯一的问题是 **`aim` 从哪里取**。

---

## 1. 问题与验收标准

用户现象（按时间）：

| 版本 | 平视 | 抬头 |
|---|---|---|
| 原始（手骨叉乘） | 正常向前 | 火焰进地面 |
| T1（镜像翻号） | 正常 | 火焰飞向身后 |
| T2（瞄准方向重建基） | 正常 | 永远朝前 |
| T3（抓游戏火球方向） | 正常 | 火焰飞向身后 |
| T4（多源 + 诊断日志） | 正常 | "这次是向上的"（日志未回传） |

验收标准：

1. 平视、抬头、低头喷火时，火焰整体方向跟随准星/枪口指向；
2. 平视外观与基线一致（贴图朝向、速度、长度不变）；
3. 不依赖玩家是否移动、是否面向墙、是否在车内；
4. 不引入每帧分配、日志或崩溃风险。

---

## 2. 代码地图（行号基于 2026-10-19 01:59 的工作副本）

### 2.1 `source/veh_lights_module.cpp`

| 行 | 内容 |
|---|---|
| 1323 | `Flame_GetMuzzle(out, outR, outU, outA)` — 枪口位置 + `BONE_r_hand`(24) 的 right/up/at |
| 1349 | `Flame_GetAimDirection(muzzle, out)` — `TheCamera.Find3rdPersonCamTargetVector(60, muzzle, src, tgt)` 归一化 `tgt-src` |
| 1365 | `Flame_BuildJetBasis(aim, emitSign, upRef, outRight, outUp)` — 由 aim 重建正交基 |
| 1482 | `Flame_UpdatePlateMatrix(pos, w, h)` — DFF 回退板的 frame 矩阵（`at = cross(right,up)`） |
| 2059 | `g_jetAimDir / g_jetAimFrame / g_jetAimValid` — 抓取到的游戏火焰方向 |
| 2066 | `HookedAddParticle(...)` — `CParticle::AddParticle` 钩子（MinHook，地址 `0x563CC0`） |
| 2078 | 抓取块：`type == PARTICLE_FIREBALL(14)` + 玩家用喷火器 + `WEAPONSTATE_FIRING` + 距玩家 < 4m → 记录归一化 `dir` |
| 2282 | `migrationfx::JetOwns()` 时调用 `migrationfx::RenderJet()`（真正画面里的粒子） |
| 2328 | jet 摆放块：`CVector muzzle, mzR, mzU, mzA;` |
| ~2340–2375 | 方向源选择（src 0..3）与相机帧 at 采集 |
| ~2385 | `s_jetEmitSign` 标定（平视时 `sign(dot(cross(mzU,mzR), aim))`） |
| ~2400 | `Flame_BuildJetBasis` 重建 `jetR/jetU` |
| ~2404 | 诊断日志（2 Hz，写 `logs\FlameAim.log`） |
| 2422+ | 写 `RwMatrix world` 调 `migrationfx::ObserveJet(true,&world)`；否则走 DFF 板 |

### 2.2 `include/migrated_effects.h`

| 行 | 内容 |
|---|---|
| 13 | `jetRange = 65` |
| 109 | `ObserveJet(active, world)` — 存 `jetWorld`、`jetObserved` 帧号 |
| 110 | `RenderJet()` — 距离相机 ≤ `jetRange` 时用 `meshes[1]` + `authoredJet.desc` 画一个实例（`doubleSided`，`REMIXAPI_INSTANCE_CATEGORY_BIT_PARTICLE`） |

### 2.3 `include/authored_particle_profiles.h`（`authoredJet.desc`，关键值）

```
sType                             = REMIXAPI_STRUCT_TYPE_INSTANCE_INFO_PARTICLE_SYSTEM_EXT
maxNumParticles                   = 2000
minTimeToLive / maxTimeToLive     = 1.0 / 1.0
initialVelocityFromNormal         = -2500      // ★ 负值：沿 -法线 发射
initialVelocityConeAngleDegrees   = 0
initialVelocityFromMotion         = 0
spawnRatePerSecond                = 100
gravityForce                      = 20
hideEmitter                       = 0
alignParticlesToVelocity          = false
```

### 2.4 资产 / INI

- 材质贴图：`VCRTXRemix\Textures\api_flamethrower.dds`（`Asset(1)`）
- 回退板：`VCRTXRemix\Models\flamethrower_quad.dff`
- 开关：`VCRTXRemix\ParticleAnchors.ini` → `[Migration] Flamethrower=1`；运行时另有 `vehremix::s_flameEnable`

---

## 3. 关键机制（结论性，不必再验证）

1. **Remix 实例粒子系统的发射方向 = 实例法线**。API quad 的顶点 `normal[2]=1`，实例矩阵 `at` 承载局部 +Z，所以世界法线 ∝ `at`。
2. **`initialVelocityFromNormal = -2500` 是负值**，因此实际发射方向 = **−at**。
   - 推论：若要让火焰沿方向 `D` 喷出，必须让 `at = -D`。
   - 这解释了原始代码为什么"平视正常"：`at = cross(handUp, handRight)` 在平视时约等于 **−枪口方向**（即朝后），−at 才是向前。
3. 原版 VC 的火焰方向（`reVC src/weapons/Weapon.cpp:2177 CWeapon::FireAreaEffect`）：
   - 玩家 + `TheCamera.Cams[0].Using3rdPersonMouseCam()`：`Find3rdPersonCamTargetVector(range, fireSource, source, target)`，`dir = (target-source)/range`；
   - 否则：`dir = (-sin(h), cos(h), 0)` —— **纯水平**；
   - 随后 `GenerateFlameThrowerParticles(fireSource, dir)` 连发 5 个 `PARTICLE_FIREBALL`，每个 `dir *= 0.7f`。
4. `Find3rdPersonCamTargetVector` 的竖直分量来自 `Cams[ActiveCam].Up * tan(angleY)`（`m_f3rdPersonCHairMultY`），并不总是能反映玩家的实际抬头；实测（T2）返回接近水平，导致"永远朝前"。
5. 手骨矩阵在抬手姿态下**不可靠**：`cross(up,right)` 会退化到水平面（T1 观察：镜像只能左右反向，无法把水平变成竖直）。

---

## 4. 修改尝试时间线

部署产物：`J:\Unmodded Grand Theft Auto Vice City\RemixCoreVC.asi`，旧版均备份为 `RemixCoreVC.asi.before-*.bak`。

### T0 基线（改动前）

```cpp
world.right = mzU * scale;     // 手骨 up
world.up    = mzR * scale;     // 手骨 right
world.at    = cross(world.right, world.up);
```

- 现象：平视向前正常；抬头 → 火焰进地面。
- 结论：手骨叉乘在抬头时方向错误（不是速度、重力、碰撞问题）。

### T1（01:49:01，2,050,048 B，SHA `E1A5DBA4…`，备份 `before-jetaim-…`）

改动：保留手骨基，用准星射线 `aim` 判号，`dot(at, aim) < 0` 时镜像宽度轴。

- 现象：平视正常；抬头 → 火焰飞向**身后**。
- 结论：抬头时手骨叉乘是**水平向量**，镜像只是把它左右翻转，无法指向天空。方案作废。

### T2（01:52:54，2,051,072 B，SHA `1E6901A1…`，备份 `before-jetbasis-…`）

改动：新增 `Flame_BuildJetBasis`，用 `aim` 重建发射基；`emitSign` 由平视标定（`sign(dot(cross(mzU,mzR), aim))`），`at = emitSign*aim`，`up = 手骨 up 在法平面的投影`，`right = up × at`。数学上平视时与 T0 基等价。

- 现象：**永远朝前**（抬头也不变）。
- 结论：`aim`（相机准星射线）本身是水平的，竖直瞄准信息没有被这个 API 反映出来。

### T3（01:56:05，2,051,584 B，SHA `F6A905EC…`，备份 `before-jetdir-…`）

改动：在既有 `CParticle::AddParticle` 钩子里抓取游戏自己的喷火方向：

```cpp
if (dir && type == PARTICLE_FIREBALL) {
    // 玩家正在用喷火器 && WEAPONSTATE_FIRING && 距玩家 < 4m
    g_jetAimDir = normalize(*dir);
    g_jetAimFrame = CTimer::m_FrameCounter;
    g_jetAimValid = true;
}
```

方向优先级：游戏火球方向(0) → 准星射线(1) → 手骨 at(3)。

- 现象：又变回火焰飞向**身后**。
- 可能原因（未证实）：
  - 抓取根本没触发（`g_jetAimValid == 0`，落到 `mzA` 兜底，而 `mzA` 约等于 −枪口方向 → 身后）；
  - 或抓到的是附近的燃烧/爆炸 `FIREBALL`（4m 过滤太松），方向随机；
  - 或 `AddParticle` 的 `dir` 与"实际喷射方向"符号相反。

### T4（01:59:22，2,052,608 B，SHA `5D56963B…`，备份 `before-flamelog-…`）— 当前部署版本

改动：

1. 增加第 3 个方向源：渲染相机帧 `at`（`RwCameraGetFrame(Scene.m_pCamera)` → `RwFrameGetLTM()->at`），记为 src 2；
2. src 3 仍为手骨 `at`；
3. 加 2 Hz 诊断日志 `logs\FlameAim.log`（只在喷火时写）：

```
src=%d aim=(x y z) cap=%d age=%u capDir=(x y z) camAt=%d (x y z)
mzA=(x y z) mzU=(x y z) mzR=(x y z) sign=%d f=%u
```

- 用户最新反馈："不行，这次是向上的。"（日志尚未回传）
- 说明某个源在抬头时带 +z（可能是 `camAt`，也可能是被污染的火球方向），但平视/低头的对应关系还没验证。

---

## 5. 当前代码状态（T4）

方向源优先级：

| src | 来源 | 备注 |
|---|---|---|
| 0 | `g_jetAimDir`（游戏 `PARTICLE_FIREBALL` 的 `dir`） | 新鲜度 ≤ 8 帧 |
| 1 | `Flame_GetAimDirection`（相机准星射线） | 实测近水平 |
| 2 | 相机帧 `at`（渲染视角） | T4 新增 |
| 3 | 手骨 `at`（`mzA`） | 实测约等于 −枪口方向 |

随后：

- `s_jetEmitSign`：当 `|aim.z| < 0.30 && |dot(cross(mzU,mzR), aim)| > 0.40` 时标定 `sign`；
- `Flame_BuildJetBasis(aim, s_jetEmitSign, mzR, jetR, jetU)`；
- API 路径：`world.right = jetR*scale; world.up = jetU*scale; world.at = cross(right,up)`；
- DFF 回退：`Flame_UpdatePlateMatrix(muzzle, jetR, jetU)`。

注意：由于 `initialVelocityFromNormal = -2500`，**最终发射方向 = −at = aim**（前提是 `s_jetEmitSign` 标定正确或直接取 −1）。

---

## 6. 诊断日志判读

文件：`J:\Unmodded Grand Theft Auto Vice City\logs\FlameAim.log`（游戏 exe 目录下 `logs\`，由 `GameLogPath()` 决定）。

取样方法：进游戏 → 平视喷 2 秒 → 抬头喷 2 秒 → 低头 1 秒 → 退出。

判读：

- 抬头那几行里，逐个看 `capDir` / `camAt` / `mzA` / `cross(mzU,mzR)` 的 **z 分量**；
- 哪个向量 z ≈ +1（且平视时 z ≈ 0、指向准星水平方向），它就是正确的 `aim` 源；
- 同时看 `src`：如果一直是 3，说明前面的源都失效；`cap=0` 说明抓取从未触发；
- `sign` 若在平视后稳定为 −1，表示 `at = −aim`，与 `initialVelocityFromNormal<0` 一致。

---

## 7. 尚未确定的问题

1. 玩家实际抬头时，游戏的**真实瞄准方向**由哪个量承载？
   - 相机 `Front` 是否带 pitch？
   - 是否只由 `m_f3rdPersonCHairMultY`（准星偏移）承载？
   - 玩家是否使用经典（键盘）瞄准，从而落到原版的水平 `else` 分支？
2. `CParticle::AddParticle(PARTICLE_FIREBALL)` 抓到的 `dir` 是否就是喷火方向？是否被地面火焰/爆炸污染？
3. 玩家要的"正确"是"原版火焰方向"还是"枪口/手臂指向"？（两者在经典瞄准下可能不同：原版可能本来就是水平喷射）

---

## 8. 下一步建议（按优先级）

### P0 — 拿到一次日志，确定 aim 源

按第 6 节取 `FlameAim.log`，选出抬头时 z>0 的向量。若 `camAt` 正确，直接改用 src 2 作为首选；若 `capDir` 正确，修抓取；若都接近 0，执行 P1。

### P1 — 手动合成准星方向（不依赖 `Find3rdPersonCamTargetVector`）

plugin-sdk 暴露了 `CCamera::m_f3rdPersonCHairMultX/Y`（静态引用）以及 `CCam` 的 `m_vecSource / m_vecFront / m_vecUp / m_fFOV`，可按 reVC 的公式自行合成（**注意 SDK 里成员名是 `m_asCams[m_nActiveCam]`，不是 `Cams[]`**）：

```cpp
const CCam& cam = TheCamera.m_asCams[TheCamera.m_nActiveCam];
const float aspect = CDraw::ms_fAspectRatio;                       // CDraw.h
const float angleX = DEGTORAD((CCamera::m_f3rdPersonCHairMultX - 0.5f) * 1.8f * 0.5f * cam.m_fFOV * aspect);
const float angleY = DEGTORAD((0.5f - CCamera::m_f3rdPersonCHairMultY) * 1.8f * 0.5f * cam.m_fFOV);
CVector dir = cam.m_vecFront
            + cam.m_vecUp * tanf(angleY)
            + CrossProduct(cam.m_vecFront, cam.m_vecUp) * tanf(angleX);
dir.Normalise();
```

### P2 — 收紧火球抓取

- 增加 `entity == nullptr`（原版喷火器传 `nil`）；
- 距离过滤从 4m 收紧到 **muzzle 附近 1.0–1.5m**：把每帧 `Flame_GetMuzzle` 的结果存到 `g_jetMuzzle`，钩子里比较；
- 记录 `dir` 与 `muzzle→camera` 前向的夹角，超 60° 丢弃。

### P3 — 直接用 `−at` 常量，去掉标定

既然 `initialVelocityFromNormal = -2500` 已确定，`s_jetEmitSign` 可直接固定为 `-1`（`at = -aim`），删除平视标定逻辑，减少状态与不确定性。

### P4 — 可选：hook `CWeapon::FireAreaEffect`

SDK 已声明 `CWeapon::FireAreaEffect(CEntity*, CVector*)`。在入口处记录 `shooter`/`fireSource`，并在函数返回后读取玩家 `CWeapon` 的状态；或在 `GenerateFlameThrowerParticles` 地址上挂钩（需要自行定位 VC 1.0 地址）。这能拿到"游戏认定的火焰方向"，但不能解决"游戏方向本身是水平"的产品问题。

### P5 — 兜底方案：手动方向覆盖（便于验证管线）

`ParticleAnchors.ini` 增加 `[Migration] JetYawOffset / JetPitchOffset`，对 `aim` 做偏航/俯仰偏移。用于排除"是方向源问题还是发射基问题"。

---

## 9. 构建 / 部署 / 回滚

构建（Win32 Release，VS 18）：

```
"E:\Microsoft Visual Studio\18\Community\MSBuild\Current\Bin\MSBuild.exe" ^
  "I:\plugin-sdk\tools\myplugin-gen\generated\RemixCoreVC\RemixCoreVC.vcxproj" ^
  "/p:Configuration=Release GTA-VC" /p:Platform=Win32 ^
  "/p:PLUGIN_SDK_DIR=I:\plugin-sdk" /t:Rebuild /m /v:minimal
```

产物：`...\RemixCoreVC\bin\GTA-VC\Release\RemixCoreVC.asi`

部署（先关游戏）：覆盖 `J:\Unmodded Grand Theft Auto Vice City\RemixCoreVC.asi`，保留 `.bak`。

回滚：把任一 `RemixCoreVC.asi.before-*.bak` 改回 `RemixCoreVC.asi`。

- 本次**不需要**重编 runtime shader / `d3d9.dll`；
- 若改到 `include/remix/*` 或 `include/remixapi/*`，注意与 `I:\0822\dxvk-remix\public\include\remix` 同步（2026-10-19 已同步过，`REMIXAPI_VERSION_PATCH=1`）。

---

## 10. 关键代码片段（T4 现状）

```cpp
// 方向源选择
CVector aim; int aimSrc = -1; bool haveAim = false;
if (g_jetAimValid && (CTimer::m_FrameCounter - g_jetAimFrame) <= 8) { aim = g_jetAimDir; haveAim = true; aimSrc = 0; }
else if (Flame_GetAimDirection(muzzle, aim)) { haveAim = true; aimSrc = 1; }
else if (camAtOk) { aim = camAtDir; haveAim = true; aimSrc = 2; }
else { /* mzA 归一化 */ aimSrc = 3; }

// 标定（平视样本）
static int s_jetEmitSign = 0;
if (haveAim) {
    CVector n = cross(mzU, mzR);
    float d = dot(normalize(n), aim);
    if (fabsf(aim.z) < 0.30f && fabsf(d) > 0.40f) s_jetEmitSign = (d >= 0.0f) ? 1 : -1;
}

// 重建基
CVector jetR = mzU, jetU = mzR;
if (haveAim && s_jetEmitSign != 0) Flame_BuildJetBasis(aim, s_jetEmitSign, mzR, jetR, jetU);
```

```cpp
// 发射基：at = emitSign * aim，up 取 upRef 在法平面的投影，right = up × at
static void Flame_BuildJetBasis(const CVector& aim, int emitSign, const CVector& upRef,
                                CVector& outRight, CVector& outUp);
```

```cpp
// 真正的绘制（migrated_effects.h）
inline void RenderJet() {
    ...
    remixapi_InstanceInfo inst{};
    inst.sType = REMIXAPI_STRUCT_TYPE_INSTANCE_INFO;
    inst.mesh = meshes[1];
    inst.doubleSided = true;
    inst.categoryFlags = REMIXAPI_INSTANCE_CATEGORY_BIT_PARTICLE;
    inst.pNext = &authoredJet.desc;      // initialVelocityFromNormal = -2500 → 沿 -法线
    Transform(inst, jetWorld);
    vehremix::DrawInstance(&inst);
}
```

---

## 11. 交接时的建议第一步

1. 让用户跑一次带日志的版本（当前已部署，SHA `5D56963B…672987`），取 `logs\FlameAim.log`；
2. 按第 6 节判读，确定 `aim` 源；
3. 按 P3 直接把 `s_jetEmitSign` 固定为 `-1`，去掉标定状态；
4. 验证平视/抬头/低头三向，再考虑是否需要"原版水平喷射"与"枪口指向"之间的产品取舍。
