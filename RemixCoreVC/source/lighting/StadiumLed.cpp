// Stadium LED sign module, integrated into RTXLights.
#define LED_STADIUM
#include "StadiumLed.h"
#ifdef STADIUM_LED_HOST
#define LED_TEST_API extern "C" __declspec(dllexport)
#else
#define LED_TEST_API static
#endif

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d9.h>
#include <cstdint>
#include <cstdio>
#include <cstdarg>
#include <cmath>
#include <new>          // std::nothrow
#include "ModuleLogSwitch.h"

// =============================================================================
// 1. 配置
// =============================================================================
namespace cfg {
#ifdef LED_STADIUM
constexpr bool kStadium = true;
constexpr int kQuads = 195;
#else
constexpr bool kStadium = false;
constexpr int kQuads = 2;
#endif
constexpr int kVertices = kQuads * 4;

// ---- 用哪套测试贴图 ----
//  true  : 不对称图案（先用它确认朝向，这是 Codex 要求的做法）
//  false : 真实 LED 两格贴图
constexpr bool kUseOrientedTestTexture = !kStadium;

constexpr const char* kAlbNormal   = "VCRTXRemix\\Textures\\stadium_led_albedo.dds";
constexpr const char* kEmiNormal   = "led_test_emissive_24x64.bgra";
constexpr const char* kAlbOriented = "led_test_oriented_24x64.bgra";
constexpr const char* kEmiOriented = "led_test_oriented_emissive_24x64.bgra";
// 字符串常量不能直接进 constexpr 三元，用函数取：
inline const char* AlbedoPath() { return kUseOrientedTestTexture ? kAlbOriented : kAlbNormal; }
inline const char* EmissivePath(){ return kUseOrientedTestTexture ? kEmiOriented : kEmiNormal; }

constexpr int kTexW  = 24;
constexpr int kTexH  = 64;
constexpr int kCellH = 32;

// ---- 摆位：从视图矩阵反算"相机前方"，因此无需任何游戏地址 ----
constexpr float kDistFromCamera = 2.5f;   // 米
constexpr float kQuadW = 0.5f;            // 世界单位（调大便于肉眼找）
// 贴图格是 24x32（3:4），quad 必须同比例，否则图案被横向拉伸 33%
constexpr float kQuadH = kQuadW * (32.0f / 24.0f);
constexpr float kGap   = 0.06f;           // 两个 quad 之间的间隙
constexpr float kSinkDown = -0.08f;       // 在视线中心稍微下移，避开准星

// ---- 节奏 ----
constexpr float kBlinkPeriodA = 0.5f;
constexpr float kBlinkPeriodB = 0.8f;
constexpr float kColumnsPerSecond = 30.0f;   // 完整招牌用；原型只验证累积逻辑
constexpr float kMaxDtSeconds = 0.1f;        // 异常大步长钳制

// ---- 注入时机 ----
// 方案 A（推荐）：由游戏渲染函数的 hook 调 LedProto_SetInScene(true/false)
// 方案 B（兜底）：BeginScene 之后数到第 N 个 DrawIndexedPrimitive 再注入。
//   VC 的帧序大致是 天空→世界→实体→特效→UI，所以 N 取几十到几百都落在世界段。
constexpr uint32_t kInjectAfterDrawN = 96;
constexpr bool     kUseDrawCountFallback = true;

} // namespace cfg

// =============================================================================
// 2. 日志与路径 —— 看不到游戏画面时，日志是唯一的诊断手段
// =============================================================================
static CRITICAL_SECTION g_logCS;
static bool g_logCSReady = false;
static char g_modDir[MAX_PATH] = { 0 };

// 取本模块所在目录（不依赖当前工作目录）
static void InitModuleDir(HMODULE self)
{
    char p[MAX_PATH] = { 0 };
    if (GetModuleFileNameA(nullptr, p, MAX_PATH)) {
        strcpy_s(g_modDir, p);
        char* slash = strrchr(g_modDir, '\\');
        if (slash) *(slash + 1) = 0;
    }
    if (!g_modDir[0]) strcpy_s(g_modDir, ".\\");
}

// 拼出模块目录下的绝对路径
static const char* ModPath(const char* name, char* out, size_t n)
{
    _snprintf_s(out, n, _TRUNCATE, "%s%s", g_modDir, name);
    return out;
}

static void LogToFile(const char* fmt, ...)
{
    if (!modulelog::enabled<modulelog::RtxLights>()) return;
    if (g_logCSReady) EnterCriticalSection(&g_logCS);

    char path[MAX_PATH];
    ModPath("logs\\StadiumLED.log", path, sizeof(path));
    FILE* f = nullptr;
    if (fopen_s(&f, path, "a") == 0 && f) {
        SYSTEMTIME st; GetLocalTime(&st);
        fprintf(f, "[%02d:%02d:%02d.%03d] ", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
        va_list ap; va_start(ap, fmt); vfprintf(f, fmt, ap); va_end(ap);
        fputc('\n', f);
        fclose(f);
    }
    if (g_logCSReady) LeaveCriticalSection(&g_logCS);
}

#define LOG(...) do { LogToFile(__VA_ARGS__); } while (0)

// =============================================================================
// 3. 全局
// =============================================================================
static IDirect3DDevice9* g_dev = nullptr;
static bool g_ready = false;
static bool g_initFailed = false;

static IDirect3DVertexBuffer9* g_vb = nullptr;
static IDirect3DIndexBuffer9*  g_ib = nullptr;
static IDirect3DVertexDeclaration9* g_decl = nullptr;   // 显式声明，不用 FVF
static IDirect3DTexture9*      g_albedo = nullptr;

// 场景时段 / 注入
static volatile LONG g_inScene = 0;     // 由 LedProto_SetInScene 设置
static uint32_t g_drawCount = 0;
static bool     g_injected = false;
static bool     g_beginScene = false;
static bool     g_placementRequested = false;
static int      g_injectLogCount = 0;
static uint32_t g_totalInjects = 0;

// 灯珠状态
static bool g_on[cfg::kQuads]{};
static bool g_uploadedOn[cfg::kQuads]{};

// 时间
static LARGE_INTEGER g_qpcFreq{}, g_qpcLast{};
static float g_phase = 0.0f, g_colAccum = 0.0f;
static volatile LONG g_paused = 0;      // 由 LedProto_SetPaused 设置
static bool g_isViceCity = false;
static bool g_supportedViceCity = false;

static bool GameAllowsWorldDraw()
{
    if (!g_isViceCity) return true;
    if (!g_supportedViceCity) return false;
    // VC 1.0: Plugin-SDK CMenuManager + CTimer, validated before these reads.
    return !*reinterpret_cast<volatile uint8_t*>(0x869668) &&
        !*reinterpret_cast<volatile uint8_t*>(0xA10B36) &&
        !*reinterpret_cast<volatile uint8_t*>(0xA10B76);
}

// =============================================================================
// 3. 数学：视图矩阵求逆（正交 + 平移，用转置即可）
// =============================================================================
struct M4 { float m[4][4]; };

// 视图矩阵求逆（正交旋转 + 平移）
//
// 约定：行向量，v_view = v_world · R + t，逆矩阵记为 inv，满足 v_world = v_view · inv
//   inv 的 3x3 部分 = Rᵀ   → inv.m[i][j] = V.m[j][i]        (i,j < 3)
//   inv 的平移部分 放在**最后一行** inv.m[3][k]（与 D3D 的 _41.._43 一致），
//     因为 v_world[k] = Σⱼ v_view[j]·inv[j][k]，平移项是 j=3 那一项。
//     inv.m[3][k] = -Σⱼ V.m[k][j] · t[j]，   t = (V._41, V._42, V._43)
//
// ⚠️ 这里踩过两个坑，都因为单位视图矩阵下 R == Rᵀ 而完全看不出来：
//    (1) 逆平移错用了 Rᵀ 的**行**（应展开成 V 的行）
//    (2) 平移量存到了 inv.m[i][3]（列），而乘法规约要求放在 inv.m[3][k]（行）
static void ViewInverse(const D3DMATRIX& v, M4& out)
{
    // 逆旋转 = Rᵀ
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            out.m[i][j] = v.m[j][i];

    // 逆平移 → 最后一行
    const float t[3] = { v.m[3][0], v.m[3][1], v.m[3][2] };
    for (int k = 0; k < 3; ++k)
        out.m[3][k] = -(v.m[k][0]*t[0] + v.m[k][1]*t[1] + v.m[k][2]*t[2]);

    out.m[0][3] = out.m[1][3] = out.m[2][3] = 0.0f;
    out.m[3][3] = 1.0f;
}

// 把视图空间点变换到世界空间
//   v_world = v_view · inv   →   v_world[k] = Σⱼ v_view[j] · inv[j][k]
// ⚠️ 是 inv 的 **列**（固定 k、遍历 j），不是行。
//    写反了的话平移项恰好还对（inv[3][k] 只在 k 方向上取），
//    但方向基向量会整体转置 —— 于是 quad 沿错误轴展开、退化成一条线。
static void ViewToWorld(const M4& inv, float vx, float vy, float vz, float* wx, float* wy, float* wz)
{
    *wx = inv.m[0][0]*vx + inv.m[1][0]*vy + inv.m[2][0]*vz + inv.m[3][0];
    *wy = inv.m[0][1]*vx + inv.m[1][1]*vy + inv.m[2][1]*vz + inv.m[3][1];
    *wz = inv.m[0][2]*vx + inv.m[1][2]*vy + inv.m[2][2]*vz + inv.m[3][2];
}

// =============================================================================
// 4. 顶点 / 索引
// =============================================================================
struct Vtx { float x, y, z; float u, v; };
static Vtx g_fixedVertices[cfg::kVertices]{};
static bool g_positionsReady = false;
static uint32_t g_uploadCount = 0;
static bool g_vbNeedsUpload = true;
static uint16_t kIndices[cfg::kQuads * 6]{};

// 计算 8 个顶点的世界坐标（相机前方左右并排 billboard）
static void BuildPositions(const M4& inv, Vtx v[cfg::kVertices])
{
    if (cfg::kStadium) {
        for (int col = 0; col < 39; ++col) {
            for (int row = 0; row < 5; ++row) {
                const int q = col * 5 + row;
                const float cy = 1320.126f + 0.554325f * (col + 1);
                const float cz = 18.848f + 0.7528f * row;
                // Facing +X: texture left is world -Y; bit zero is the bottom row.
                v[q*4+0] = { -1069.209f, cy-0.2771625f, cz+0.3764f, 0,0 };
                v[q*4+1] = { -1069.209f, cy+0.2771625f, cz+0.3764f, 0,0 };
                v[q*4+2] = { -1069.209f, cy-0.2771625f, cz-0.3764f, 0,0 };
                v[q*4+3] = { -1069.209f, cy+0.2771625f, cz-0.3764f, 0,0 };
            }
        }
        return;
    }
    // ⚠️ 这里**不再手工索引矩阵元素**。
    //    行向量约定下，"相机右方向"是 inv 的第 0 行还是第 0 列极易搞反
    //    （第一版就搞反了，导致 quad 基向量是转置的）。
    //    改为：把视图空间的单位向量用同一个 ViewToWorld 变换过去，再减去平移。
    //    这样与中心点的算法完全一致，不可能不一致。
    float ox, oy, oz;
    ViewToWorld(inv, 0.0f, 0.0f, 0.0f, &ox, &oy, &oz);

    float rx, ry, rz;   ViewToWorld(inv, 1.0f, 0.0f, 0.0f, &rx, &ry, &rz);
    rx -= ox; ry -= oy; rz -= oz;

    float ux, uy, uz;   ViewToWorld(inv, 0.0f, 1.0f, 0.0f, &ux, &uy, &uz);
    ux -= ox; uy -= oy; uz -= oz;

    const float hw = cfg::kQuadW * 0.5f;
    const float hh = cfg::kQuadH * 0.5f;
    const float cx = cfg::kQuadW * 0.5f + cfg::kGap * 0.5f;   // 左右各偏一点

    for (int q = 0; q < cfg::kQuads; ++q) {
        // q=0 → 左侧（视图空间 x = -cx）；q=1 → 右侧。所以是**左右并排**。
        const float vx = (q == 0) ? -cx : cx;
        float wx, wy, wz;
        ViewToWorld(inv, vx, cfg::kSinkDown, cfg::kDistFromCamera, &wx, &wy, &wz);

        const float sgnx[4] = { -hw, +hw, -hw, +hw };
        const float sgny[4] = { +hh, +hh, -hh, -hh };   // 0/1 = 上边，2/3 = 下边
        for (int i = 0; i < 4; ++i) {
            v[q*4+i].x = wx + rx*sgnx[i] + ux*sgny[i];
            v[q*4+i].y = wy + ry*sgnx[i] + uy*sgny[i];
            v[q*4+i].z = wz + rz*sgnx[i] + uz*sgny[i];
            v[q*4+i].u = v[q*4+i].v = 0.0f;           // UV 后面统一写
        }
    }
}

// =============================================================================
// 5. 资源
// =============================================================================
static void ReleaseResources()
{
    if (g_vb)     { g_vb->Release();     g_vb = nullptr; }
    if (g_ib)     { g_ib->Release();     g_ib = nullptr; }
    if (g_decl)   { g_decl->Release();   g_decl = nullptr; }
    if (g_albedo) { g_albedo->Release(); g_albedo = nullptr; }
    g_ready = false;
}

// 显式顶点声明。Remix 的 processVertices() 遍历的是 vertexDecl->GetElements()，
// 所以明确给出 POSITION + TEXCOORD0，避免任何 FVF 推导环节出偏差。
static const D3DVERTEXELEMENT9 kVertexDecl[] = {
    { 0,  0, D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0 },
    { 0, 12, D3DDECLTYPE_FLOAT2, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 0 },
    D3DDECL_END()
};

static IDirect3DTexture9* LoadAtlasTexture(const char* path)
{
    char full[MAX_PATH];
    ModPath(path, full, sizeof(full));   // 用模块目录，不依赖 CWD

    HANDLE h = CreateFileA(full, GENERIC_READ, FILE_SHARE_READ, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        LOG("  贴图打不开: %s (err=%lu)", full, GetLastError());
        return nullptr;
    }

    // The shared DDS is an uncompressed, single-level A8R8G8B8 atlas.
    uint32_t header[32]{};
    DWORD headerBytes = 0;
    if (!ReadFile(h, header, sizeof(header), &headerBytes, nullptr) ||
        headerBytes != sizeof(header) || header[0] != 0x20534444 ||
        header[1] != 124 || header[3] != cfg::kTexH || header[4] != cfg::kTexW ||
        header[5] != cfg::kTexW * 4 || header[7] > 1 || header[19] != 32 ||
        header[20] != 0x41 || header[21] != 0 || header[22] != 32 ||
        header[23] != 0x00ff0000 || header[24] != 0x0000ff00 ||
        header[25] != 0x000000ff || header[26] != 0xff000000 ||
        GetFileSize(h, nullptr) != 128 + cfg::kTexW * cfg::kTexH * 4) {
        LOG("Invalid stadium LED DDS atlas: %s", full);
        CloseHandle(h);
        return nullptr;
    }

    const DWORD need = cfg::kTexW * cfg::kTexH * 4;
    uint8_t* buf = new (std::nothrow) uint8_t[need];
    if (!buf) { CloseHandle(h); return nullptr; }

    DWORD got = 0;
    const BOOL ok = ReadFile(h, buf, need, &got, nullptr);
    CloseHandle(h);
    if (!ok || got != need) {
        LOG("  贴图读失败: %s got=%lu need=%lu", full, (unsigned long)got, (unsigned long)need);
        delete[] buf; return nullptr;
    }

    IDirect3DTexture9* tex = nullptr;
    // MANAGED：Reset 时由运行时自动管理，不需要我们自己重建
    if (FAILED(g_dev->CreateTexture(cfg::kTexW, cfg::kTexH, 1, 0,
                                    D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &tex, nullptr))) {
        delete[] buf; return nullptr;
    }
    D3DLOCKED_RECT lr;
    if (SUCCEEDED(tex->LockRect(0, &lr, nullptr, 0))) {
        for (int y = 0; y < cfg::kTexH; ++y)
            memcpy((uint8_t*)lr.pBits + y*lr.Pitch, buf + y*cfg::kTexW*4, cfg::kTexW*4);
        tex->UnlockRect(0);
    } else {
        tex->Release();
        tex = nullptr;
    }
    delete[] buf;
    return tex;
}

static bool CreateResources()
{
    ReleaseResources();
    g_vbNeedsUpload = true;
    for (int q = 0; q < cfg::kQuads; ++q) {
        const uint16_t base = static_cast<uint16_t>(q*4);
        const uint16_t local[6] = {0,1,2,2,1,3};
        for (int i = 0; i < 6; ++i) kIndices[q*6+i] = base + local[i];
    }

    // MANAGED 池：设备 Reset 后由 D3D 自动恢复内容，不用我们处理
    // ⚠️ 注意：D3D9 里 D3DUSAGE_DYNAMIC 只能配 D3DPOOL_DEFAULT，
    //          与 MANAGED 组合会创建失败。这里故意不加 DYNAMIC。
    if (FAILED(g_dev->CreateVertexBuffer(sizeof(Vtx)*cfg::kVertices, 0,
                                         D3DFVF_XYZ | D3DFVF_TEX1, D3DPOOL_MANAGED,
                                         &g_vb, nullptr))) {
        ReleaseResources(); return false;
    }
    if (FAILED(g_dev->CreateIndexBuffer(sizeof(kIndices), 0, D3DFMT_INDEX16,
                                        D3DPOOL_MANAGED, &g_ib, nullptr))) {
        ReleaseResources(); return false;
    }
    void* p = nullptr;
    if (FAILED(g_ib->Lock(0, 0, &p, 0))) { ReleaseResources(); return false; }
    memcpy(p, kIndices, sizeof(kIndices));
    g_ib->Unlock();

    if (FAILED(g_dev->CreateVertexDeclaration(kVertexDecl, &g_decl))) {
        LOG("!! CreateVertexDeclaration 失败");
        ReleaseResources(); return false;
    }

    g_albedo = LoadAtlasTexture(cfg::AlbedoPath());
    if (!g_albedo) {
        LOG("CreateResources: albedo 加载失败 -> 放弃初始化");
        ReleaseResources(); return false;
    }


    // 立刻写一次 UV（用单位视图矩阵占位；真正的摆位在每次绘制时按当前相机算）
    M4 ident{};
    for (int i = 0; i < 4; ++i) ident.m[i][i] = 1.0f;
    Vtx v[cfg::kVertices]; BuildPositions(ident, v);
    for (int q = 0; q < cfg::kQuads; ++q) {
        const int cell = g_on[q] ? 0 : 1;
        const float u0 =  0.5f/24.0f, u1 = 23.5f/24.0f;
        const float v0 = (cell*32 +  0.5f)/64.0f;
        const float v1 = (cell*32 + 31.5f)/64.0f;
        v[q*4+0].u=u0; v[q*4+0].v=v0;  v[q*4+1].u=u1; v[q*4+1].v=v0;
        v[q*4+2].u=u0; v[q*4+2].v=v1;  v[q*4+3].u=u1; v[q*4+3].v=v1;
        g_uploadedOn[q] = g_on[q];
    }
    if (FAILED(g_vb->Lock(0, 0, &p, 0))) { ReleaseResources(); return false; }
    memcpy(p, v, sizeof(v));
    g_vb->Unlock();

    g_ready = true;
    return true;
}

// =============================================================================
// 6. 状态保存/恢复（Codex 第 2 条：补全遗漏项）
// =============================================================================
static constexpr int kStages = 4;

struct RSave {
    DWORD rs[13];
    DWORD tss[kStages][7];      // COLOROP/COLORARG1/COLORARG2/ALPHAOP/ALPHAARG1/TEXCOORDINDEX/TEXTURETRANSFORMFLAGS
    DWORD smp[kStages][5];      // MIN/MAG/MIP/ADDRESSU/ADDRESSV
    IDirect3DBaseTexture9* tex[kStages];
    D3DMATRIX world;
    IDirect3DVertexShader9* vs;
    IDirect3DPixelShader9*  ps;
    IDirect3DVertexBuffer9* stream;
    UINT stride, offset;
    IDirect3DVertexDeclaration9* decl;
    IDirect3DIndexBuffer9* ib;
    DWORD fvf;

    static const D3DRENDERSTATETYPE kRS[13];
    static const D3DTEXTURESTAGESTATETYPE kTSS[7];
    static const D3DSAMPLERSTATETYPE kSMP[5];

    void Save(IDirect3DDevice9* d) {
        for (int i = 0; i < 13; ++i) d->GetRenderState(kRS[i], &rs[i]);
        for (int s = 0; s < kStages; ++s) {
            for (int i = 0; i < 7; ++i) d->GetTextureStageState(s, kTSS[i], &tss[s][i]);
            for (int i = 0; i < 5; ++i) d->GetSamplerState(s, kSMP[i], &smp[s][i]);
            d->GetTexture(s, &tex[s]);
        }
        d->GetTransform(D3DTS_WORLD, &world);
        d->GetVertexShader(&vs);
        d->GetPixelShader(&ps);
        d->GetStreamSource(0, &stream, &offset, &stride);
        d->GetVertexDeclaration(&decl);
        d->GetIndices(&ib);
        d->GetFVF(&fvf);
    }
    void Restore(IDirect3DDevice9* d) const {
        d->SetTransform(D3DTS_WORLD, &world);
        for (int s = 0; s < kStages; ++s) {
            d->SetTexture(s, tex[s]);
            for (int i = 0; i < 7; ++i) d->SetTextureStageState(s, kTSS[i], tss[s][i]);
            for (int i = 0; i < 5; ++i) d->SetSamplerState(s, kSMP[i], smp[s][i]);
        }
        for (int i = 0; i < 13; ++i) d->SetRenderState(kRS[i], rs[i]);
        d->SetVertexShader(vs);
        d->SetPixelShader(ps);
        d->SetStreamSource(0, stream, offset, stride);
        d->SetVertexDeclaration(decl);
        d->SetIndices(ib);
        d->SetFVF(fvf);
        for (int s = 0; s < kStages; ++s) if (tex[s]) tex[s]->Release();
        if (vs)     vs->Release();
        if (ps)     ps->Release();
        if (stream) stream->Release();
        if (decl)   decl->Release();
        if (ib)     ib->Release();
    }
};
const D3DRENDERSTATETYPE RSave::kRS[13] = {
    D3DRS_ZENABLE, D3DRS_ZWRITEENABLE, D3DRS_ALPHABLENDENABLE, D3DRS_SRCBLEND,
    D3DRS_DESTBLEND, D3DRS_CULLMODE, D3DRS_LIGHTING, D3DRS_FOGENABLE,
    D3DRS_STENCILENABLE, D3DRS_COLORVERTEX, D3DRS_SHADEMODE, D3DRS_ALPHATESTENABLE,
    D3DRS_TEXTUREFACTOR
};
const D3DTEXTURESTAGESTATETYPE RSave::kTSS[7] = {
    D3DTSS_COLOROP, D3DTSS_COLORARG1, D3DTSS_COLORARG2, D3DTSS_ALPHAOP,
    D3DTSS_ALPHAARG1, D3DTSS_TEXCOORDINDEX, D3DTSS_TEXTURETRANSFORMFLAGS
};
const D3DSAMPLERSTATETYPE RSave::kSMP[5] = {
    D3DSAMP_MINFILTER, D3DSAMP_MAGFILTER, D3DSAMP_MIPFILTER,
    D3DSAMP_ADDRESSU, D3DSAMP_ADDRESSV
};

// =============================================================================
// 7. UV 更新 —— 方案 B 两格公式；状态未变则跳过（Codex 认可的两点）
// =============================================================================
// 视图矩阵合理性检查：旋转部分应正交且每行长度为 1
static bool ViewLooksValid(const D3DMATRIX& v)
{
    const float rows[3][3] = {
        { v._11, v._12, v._13 },
        { v._21, v._22, v._23 },
        { v._31, v._32, v._33 },
    };
    for (int i = 0; i < 3; ++i) {
        const float len2 = rows[i][0]*rows[i][0] + rows[i][1]*rows[i][1] + rows[i][2]*rows[i][2];
        if (!(len2 > 0.9f) || !(len2 < 1.1f)) return false;
    }
    return true;
}

// 世界 → 视图（行向量约定）
static void WorldToView(const D3DMATRIX& V, float x, float y, float z,
                        float* ox, float* oy, float* oz)
{
    *ox = x*V._11 + y*V._21 + z*V._31 + V._41;
    *oy = x*V._12 + y*V._22 + z*V._32 + V._42;
    *oz = x*V._13 + y*V._23 + z*V._33 + V._43;
}

static void UpdateUVsIfNeeded()
{
    bool need = g_vbNeedsUpload || !g_positionsReady;
    for (int q = 0; q < cfg::kQuads; ++q) if (g_on[q] != g_uploadedOn[q]) { need = true; break; }
    if (!need) return;

    D3DMATRIX view{};
    if (FAILED(g_dev->GetTransform(D3DTS_VIEW, &view))) {
        LOG("!! GetTransform(D3DTS_VIEW) 失败 —— 面板无法摆位");
        return;
    }

    // 每次摆位变化时记录一次，便于确认面板到底落在哪
    static int loggedCount = 0;
    if (!cfg::kStadium && loggedCount < 3) {
        const bool ok = ViewLooksValid(view);
        float cwx, cwy, cwz, qwx, qwy, qwz;
        M4 tmp; ViewInverse(view, tmp);
        ViewToWorld(tmp, 0.0f, 0.0f, 0.0f, &cwx, &cwy, &cwz);          // 相机世界位置
        ViewToWorld(tmp, 0.0f, cfg::kSinkDown, cfg::kDistFromCamera,
                    &qwx, &qwy, &qwz);                                  // 面板世界位置
        LOG("视图矩阵%s", ok ? "正常" : "**异常**(正交性不满足，游戏可能用着色器)");
        LOG("  相机世界位置 = (%.2f, %.2f, %.2f)", cwx, cwy, cwz);
        LOG("  面板中心世界位置 = (%.2f, %.2f, %.2f)  [距相机 %.2f]",
            qwx, qwy, qwz, cfg::kDistFromCamera);
        ++loggedCount;
    }

    M4 inv; ViewInverse(view, inv);

    Vtx* v = nullptr;
    if (FAILED(g_vb->Lock(0, 0, (void**)&v, 0))) return;
    if (!g_positionsReady) {
        if (!ViewLooksValid(view)) {
            g_vb->Unlock();
            return;
        }
        BuildPositions(inv, g_fixedVertices);
        g_positionsReady = true;
        LOG("World placement frozen; subsequent updates change UVs only");
    }
    memcpy(v, g_fixedVertices, sizeof(g_fixedVertices));

    // ---- 自检：把顶点变回视图空间，应得到 x=±hw±gap, y=sink±hh, z=kDist ----
    static int checkCount = 0;
    if (!cfg::kStadium && checkCount < 2) {
        ++checkCount;
        for (int q = 0; q < cfg::kQuads; ++q) {
            LOG("quad%d 视图空间四角:", q);
            for (int i = 0; i < 4; ++i) {
                float vx, vy, vz;
                WorldToView(view, v[q*4+i].x, v[q*4+i].y, v[q*4+i].z, &vx, &vy, &vz);
                LOG("   v%d = (%7.3f, %7.3f, %7.3f)", i, vx, vy, vz);
            }
        }
        LOG("  期望: x=±%.3f±%.3f  y=%.3f±%.3f  z=%.3f（且 4 点必须共面、非退化）",
            cfg::kQuadW*0.5f, cfg::kGap*0.5f, cfg::kSinkDown, cfg::kQuadH*0.5f,
            cfg::kDistFromCamera);
    }

    for (int q = 0; q < cfg::kQuads; ++q) {
        const int   cell = g_on[q] ? 0 : 1;                 // 只由亮灭决定
        const float u0 =  0.5f / 24.0f;
        const float u1 = 23.5f / 24.0f;
        const float v0 = (cell * 32 +  0.5f) / 64.0f;
        const float v1 = (cell * 32 + 31.5f) / 64.0f;
        v[q*4+0].u=u0; v[q*4+0].v=v0;
        v[q*4+1].u=u1; v[q*4+1].v=v0;
        v[q*4+2].u=u0; v[q*4+2].v=v1;
        v[q*4+3].u=u1; v[q*4+3].v=v1;
        g_uploadedOn[q] = g_on[q];
    }
    g_vb->Unlock();
    g_vbNeedsUpload = false;
    ++g_uploadCount;
}

// =============================================================================
// 8. 时间推进
// =============================================================================
static float GameDeltaSeconds()
{
    // [FILL 可选] 若你能读到游戏时间步长，用它替换下面的 QPC。
    // 下面不是"固定 1/30"，而是真实经过时间 → 不会随帧率加速。
    if (!g_qpcFreq.QuadPart) {                       // 兜底：防止除零
        QueryPerformanceFrequency(&g_qpcFreq);
        QueryPerformanceCounter(&g_qpcLast);
        return 0.0f;
    }
    LARGE_INTEGER now; QueryPerformanceCounter(&now);
    float dt = float(double(now.QuadPart - g_qpcLast.QuadPart) / double(g_qpcFreq.QuadPart));
    g_qpcLast = now;
    if (!(dt > 0.0f)) dt = 0.0f;
    if (dt > cfg::kMaxDtSeconds) dt = cfg::kMaxDtSeconds;
    return dt;
}

static void Tick(float dt)
{
    if (cfg::kStadium) return;
    if (!GameAllowsWorldDraw()) return;
    if (InterlockedCompareExchange(&g_paused, 0, 0) != 0) return;   // 暂停不推进

    g_phase += dt;
    g_on[0] = (fmodf(g_phase, cfg::kBlinkPeriodA) < cfg::kBlinkPeriodA * 0.5f);
    g_on[1] = (fmodf(g_phase, cfg::kBlinkPeriodB) < cfg::kBlinkPeriodB * 0.5f);

    // 固定 30 列/秒的累积逻辑（完整招牌用；这里只验证累积方向正确）
    g_colAccum += dt * cfg::kColumnsPerSecond;
    while (g_colAccum >= 1.0f) { g_colAccum -= 1.0f; /* 完整版：AdvanceOneColumn() */ }
}

// =============================================================================
// 9. 绘制
// =============================================================================
static void SubmitPrototypeDraw()
{
    if (!g_ready || !g_dev || !GameAllowsWorldDraw()) return;

    UpdateUVsIfNeeded();

    RSave sv{}; sv.Save(g_dev);

    // 顶点已是世界空间 → 世界矩阵必须单位阵，否则被游戏残留值二次变换
    D3DMATRIX I{}; I._11 = I._22 = I._33 = I._44 = 1.0f;
    g_dev->SetTransform(D3DTS_WORLD, &I);

    g_dev->SetRenderState(D3DRS_LIGHTING, FALSE);
    g_dev->SetRenderState(D3DRS_FOGENABLE, FALSE);
    g_dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    g_dev->SetRenderState(D3DRS_ZENABLE, TRUE);
    g_dev->SetRenderState(D3DRS_ZWRITEENABLE, TRUE);
    g_dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
    g_dev->SetRenderState(D3DRS_STENCILENABLE, FALSE);
    g_dev->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
    g_dev->SetRenderState(D3DRS_COLORVERTEX, FALSE);

    g_dev->SetVertexShader(nullptr);
    g_dev->SetPixelShader(nullptr);
    g_dev->SetFVF(0);                       // 明确清掉 FVF，只用显式声明
    g_dev->SetVertexDeclaration(g_decl);

    for (int s = 0; s < kStages; ++s) {
        g_dev->SetTexture(s, (s == 0) ? (IDirect3DBaseTexture9*)g_albedo : nullptr);
        g_dev->SetTextureStageState(s, D3DTSS_COLOROP, (s == 0) ? D3DTOP_SELECTARG1 : D3DTOP_DISABLE);
        g_dev->SetTextureStageState(s, D3DTSS_ALPHAOP, (s == 0) ? D3DTOP_SELECTARG1 : D3DTOP_DISABLE);
        if (s == 0) {
            g_dev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
            g_dev->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
        }
        // 关键：不能被上一笔 draw 残留的纹理坐标索引/纹理变换污染
        g_dev->SetTextureStageState(s, D3DTSS_TEXCOORDINDEX, 0);
        g_dev->SetTextureStageState(s, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE);

        g_dev->SetSamplerState(s, D3DSAMP_MINFILTER, D3DTEXF_POINT);
        g_dev->SetSamplerState(s, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
        g_dev->SetSamplerState(s, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
        g_dev->SetSamplerState(s, D3DSAMP_ADDRESSU,  D3DTADDRESS_CLAMP);
        g_dev->SetSamplerState(s, D3DSAMP_ADDRESSV,  D3DTADDRESS_CLAMP);
    }

    g_dev->SetStreamSource(0, g_vb, 0, sizeof(Vtx));
    g_dev->SetIndices(g_ib);
    const HRESULT dhr = g_dev->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 0, cfg::kVertices, 0, cfg::kQuads*2);

    static int dlog = 0;
    if (dlog < 5) {
        ++dlog;
        LOG("提交绘制: hr=0x%08lX  verts=780 tris=390  stride=%u  decl=%p  tex=%p",
            (unsigned long)dhr, (unsigned)sizeof(Vtx), (void*)g_decl, (void*)g_albedo);
    }

    sv.Restore(g_dev);
}

// =============================================================================
// 10. 设备 hook
// =============================================================================
struct ScrollBar {
    uint32_t counter;
    const char* message;
    float position[3];
    uint32_t character, length;
    float spacing[3];
    float intensity;
    uint8_t columns[40];
    uint8_t type, visible, red, green, blue;
    uint8_t padding[3];
    float scale;
};
static_assert(sizeof(ScrollBar) == 96, "VC 1.0 ScrollBar layout");
static_assert(offsetof(ScrollBar, columns) == 44, "VC 1.0 message buffer");
static bool g_stadiumHooksInstalled = false;

static void __fastcall UpdateStadium(ScrollBar* bar, void*)
{
    if (!GameAllowsWorldDraw()) return;
    const uint32_t now = *reinterpret_cast<volatile uint32_t*>(0x974B2C);
    static uint32_t last = 0;
    static float columnsDue = 0;
    static bool wasVisible = false;
    const float dx = *reinterpret_cast<volatile float*>(0x7E46B8) - bar->position[0];
    const float dy = *reinterpret_cast<volatile float*>(0x7E46BC) - bar->position[1];
    const float distance = sqrtf(dx*dx + dy*dy);
    bar->visible = distance <= 100.0f;
    if (!bar->visible || !wasVisible || now < last || now-last > 250) {
        columnsDue = 0;
        last = now;
    }
    wasVisible = bar->visible != 0;
    if (!bar->visible) return;
    columnsDue += float(now-last) * 0.03f;
    last = now;
    while (columnsDue >= 1.0f) {
        reinterpret_cast<void(__thiscall*)(ScrollBar*)>(0x54E7E0)(bar);
        columnsDue -= 1.0f;
    }
    bar->intensity = distance <= 75 ? 1.0f : (100.0f-distance)/25.0f;
}

static void __fastcall RenderStadium(ScrollBar* bar, void*)
{
    if (!GameAllowsWorldDraw()) return;
    if (!g_ready || !g_dev) {
        reinterpret_cast<void(__thiscall*)(ScrollBar*)>(0x54E2B0)(bar);
        return;
    }
    for (int col = 0; col < 39; ++col)
        for (int row = 0; row < 5; ++row)
            g_on[col*5+row] = (bar->columns[col+1] & (1u << row)) != 0;
    g_injected = true;
    ++g_totalInjects;
    SubmitPrototypeDraw();
}

static bool PatchGameCall(uintptr_t address, const void* target)
{
    uint8_t patch[5] = {0xE8};
    const intptr_t displacement = reinterpret_cast<uintptr_t>(target) - (address+5);
    const int32_t relative = static_cast<int32_t>(displacement);
    memcpy(patch+1, &relative, sizeof(relative));
    DWORD old = 0;
    if (!VirtualProtect(reinterpret_cast<void*>(address), 5, PAGE_EXECUTE_READWRITE, &old)) return false;
    memcpy(reinterpret_cast<void*>(address), patch, 5);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(address), 5);
    DWORD ignored;
    VirtualProtect(reinterpret_cast<void*>(address), 5, old, &ignored);
    return true;
}

static void InstallStadiumHooks()
{
    if (!cfg::kStadium || !g_supportedViceCity || g_stadiumHooksInstalled) return;
    const uint8_t updateBytes[5] = {0xE8,0xD3,0xF2,0xFF,0xFF};
    const uint8_t renderBytes[5] = {0xE8,0x3C,0xF0,0xFF,0xFF};
    if (memcmp(reinterpret_cast<void*>(0x54F508), updateBytes, 5) ||
        memcmp(reinterpret_cast<void*>(0x54F26F), renderBytes, 5)) {
        LOG("Stadium hook signature mismatch: preserving original game calls");
        return;
    }
    if (!PatchGameCall(0x54F508, reinterpret_cast<void*>(&UpdateStadium))) return;
    if (!PatchGameCall(0x54F26F, reinterpret_cast<void*>(&RenderStadium))) {
        PatchGameCall(0x54F508, reinterpret_cast<void*>(0x54E7E0));
        return;
    }
    g_stadiumHooksInstalled = true;
    LOG("Stadium hooks installed: original glyphs/messages, 30 columns/sec, 195 quads, one draw");
}

typedef HRESULT(WINAPI* tBeginScene)(IDirect3DDevice9*);
typedef HRESULT(WINAPI* tEndScene)(IDirect3DDevice9*);
typedef HRESULT(WINAPI* tReset)(IDirect3DDevice9*, D3DPRESENT_PARAMETERS*);
typedef HRESULT(WINAPI* tDrawIndexed)(IDirect3DDevice9*, D3DPRIMITIVETYPE, INT, UINT, UINT, UINT, UINT);
typedef HRESULT(WINAPI* tDrawPrimitive)(IDirect3DDevice9*, D3DPRIMITIVETYPE, UINT, UINT);
typedef HRESULT(WINAPI* tDrawPrimitiveUP)(IDirect3DDevice9*, D3DPRIMITIVETYPE, UINT, const void*, UINT);
typedef HRESULT(WINAPI* tPresent)(IDirect3DDevice9*, const RECT*, const RECT*, HWND, const RGNDATA*);

static tBeginScene     oBeginScene = nullptr;
static tEndScene       oEndScene = nullptr;
static tReset          oReset = nullptr;
static tDrawIndexed    oDrawIndexed = nullptr;
static tDrawPrimitive  oDrawPrimitive = nullptr;     // vtable 81
static tDrawPrimitiveUP oDrawPrimitiveUP = nullptr;  // vtable 83
static tPresent        oPresent = nullptr;   // ← 资源初始化挂在它上面，必须接

// 前向声明（定义在后面，但 vtable patch 要用到）
static void EnsureReady(IDirect3DDevice9* d);
static HRESULT WINAPI hkPresent(IDirect3DDevice9*, const RECT*, const RECT*, HWND, const RGNDATA*);

// 注入判定：三种 draw 入口共用。
// ⚠️ 只 hook DrawIndexedPrimitive 是不够的 —— RenderWare/d3d8to9 有大量
//    非索引与 UP 绘制，如果游戏主要走那两条路，注入永远不触发。
static void MaybeInject()
{
    if (cfg::kStadium && g_isViceCity) return;
    if (!g_ready || g_injected || !GameAllowsWorldDraw()) return;

    ++g_drawCount;

    const bool scene = (InterlockedCompareExchange(&g_inScene, 0, 0) != 0);
    const bool fallback = cfg::kUseDrawCountFallback && g_placementRequested && g_beginScene &&
                          g_drawCount >= cfg::kInjectAfterDrawN;
    if (scene || fallback) {
        g_injected = true;
        ++g_totalInjects;
        SubmitPrototypeDraw();
        if (g_injectLogCount < 3) {
            ++g_injectLogCount;
            LOG("已注入 (draw#%u, scene=%d, fallback=%d)", g_drawCount, (int)scene, (int)fallback);
        }
    }
}

static HRESULT WINAPI hkDrawIndexed(IDirect3DDevice9* d, D3DPRIMITIVETYPE t,
                                    INT b, UINT m, UINT n, UINT s, UINT p)
{
    const HRESULT hr = oDrawIndexed(d, t, b, m, n, s, p);
    if (d == g_dev) MaybeInject();
    return hr;
}

static HRESULT WINAPI hkDrawPrimitive(IDirect3DDevice9* d, D3DPRIMITIVETYPE t, UINT start, UINT count)
{
    const HRESULT hr = oDrawPrimitive(d, t, start, count);
    if (d == g_dev) MaybeInject();
    return hr;
}

static HRESULT WINAPI hkDrawPrimitiveUP(IDirect3DDevice9* d, D3DPRIMITIVETYPE t, UINT count,
                                        const void* data, UINT stride)
{
    const HRESULT hr = oDrawPrimitiveUP(d, t, count, data, stride);
    if (d == g_dev) MaybeInject();
    return hr;
}

static HRESULT WINAPI hkBeginScene(IDirect3DDevice9* d)
{
    if (d != g_dev) return oBeginScene(d);
    // Placement is explicit so front-end/menu matrices cannot freeze the test at a wrong location.
    static bool keyWasDown = false;
    D3DDEVICE_CREATION_PARAMETERS params{};
    const bool focused = SUCCEEDED(d->GetCreationParameters(&params)) &&
        GetForegroundWindow() == params.hFocusWindow;
    const bool keyDown = !cfg::kStadium && focused && (GetAsyncKeyState(VK_CONTROL) & 0x8000) &&
        (GetAsyncKeyState(VK_F8) & 0x8000);
    if (keyDown && !keyWasDown && GameAllowsWorldDraw()) {
        g_positionsReady = false;
        g_placementRequested = true;
        LOG("Placement requested (Ctrl+F8)");
    }
    keyWasDown = keyDown;
    g_drawCount = 0; g_injected = false; g_beginScene = true;
    return oBeginScene(d);
}

static HRESULT WINAPI hkEndScene(IDirect3DDevice9* d)
{
    if (d != g_dev) return oEndScene(d);
    Tick(GameDeltaSeconds());
    g_beginScene = false;

    // 心跳：确认注入在游戏跑起来之后仍在持续（之前日志被我限了 3 条，看不到后续）
    static uint32_t fr = 0;
    if (g_ready && (++fr % 600) == 0) {
        LOG("心跳 帧=%u 本帧draw=%u injected=%d 灯=(%d,%d) 累计注入=%u",
            fr, g_drawCount, (int)g_injected, (int)g_on[0], (int)g_on[1], g_totalInjects);
    }
    // ⚠️ 几何不在这里提交（EndScene 可能落在 Remix 场景收集之外）
    return oEndScene(d);
}

static HRESULT WINAPI hkReset(IDirect3DDevice9* d, D3DPRESENT_PARAMETERS* pp)
{
    if (d != g_dev) return oReset(d, pp);
    // 即使全部用 MANAGED，也在这里重建，保证状态干净
    LOG("设备 Reset —— 释放并重建资源");
    ReleaseResources();
    const HRESULT hr = oReset(d, pp);
    if (SUCCEEDED(hr)) CreateResources();
    return hr;
}

static bool PatchDeviceVtable(IDirect3DDevice9* dev)
{
    void** vt = *reinterpret_cast<void***>(dev);
    static void** patchedVtable = nullptr;
    if (vt == patchedVtable) return true;
    // This prototype owns one device implementation; do not overwrite saved originals.
    if (patchedVtable) {
        LOG("Refusing a second device implementation");
        return false;
    }
    DWORD old = 0;
    if (!VirtualProtect(vt, 100 * sizeof(void*), PAGE_EXECUTE_READWRITE, &old)) return false;

    oBeginScene      = reinterpret_cast<tBeginScene>(vt[41]);
    oEndScene        = reinterpret_cast<tEndScene>(vt[42]);
    oReset           = reinterpret_cast<tReset>(vt[16]);
    oDrawIndexed     = reinterpret_cast<tDrawIndexed>(vt[82]);
    oDrawPrimitive   = reinterpret_cast<tDrawPrimitive>(vt[81]);
    oDrawPrimitiveUP = reinterpret_cast<tDrawPrimitiveUP>(vt[83]);
    oPresent         = reinterpret_cast<tPresent>(vt[17]);

    // Only the standalone host uses draw-count injection. The game uses the
    // original stadium render call, so no per-draw interception is needed.
    if (!g_isViceCity) {
        vt[41] = &hkBeginScene;
        vt[42] = &hkEndScene;
        vt[82] = &hkDrawIndexed;
        vt[81] = &hkDrawPrimitive;
        vt[83] = &hkDrawPrimitiveUP;
    }
    vt[16] = &hkReset;
    vt[17] = &hkPresent;
    patchedVtable = vt;

    VirtualProtect(vt, 100 * sizeof(void*), old, &old);
    LOG("Device hooks installed: Reset/Present; host draw hooks=%d", !g_isViceCity);
    return true;
}

// ---- IDirect3D9::CreateDevice 的 hook（vtable 16）----
typedef HRESULT(WINAPI* tCreateDevice)(IDirect3D9*, UINT, D3DDEVTYPE, HWND, DWORD,
                                       D3DPRESENT_PARAMETERS*, IDirect3DDevice9**);
static tCreateDevice oCreateDevice = nullptr;

static HRESULT WINAPI hkCreateDevice(IDirect3D9* self, UINT adapter, D3DDEVTYPE type,
                                     HWND hwnd, DWORD flags, D3DPRESENT_PARAMETERS* pp,
                                     IDirect3DDevice9** out)
{
    const HRESULT hr = oCreateDevice(self, adapter, type, hwnd, flags, pp, out);
    if (SUCCEEDED(hr) && out && *out && !g_dev) {
        g_dev = *out;
        QueryPerformanceFrequency(&g_qpcFreq);
        QueryPerformanceCounter(&g_qpcLast);
        if (PatchDeviceVtable(g_dev)) {
            g_initFailed = false;
            g_ready = false;                       // 资源在 EndScene 首帧创建
            LOG("设备已捕获，vtable 已 patch");
        } else {
            LOG("!! PatchDeviceVtable 失败");
        }
    }
    return hr;
}

static DWORD WINAPI AcquireThread(LPVOID)
{
    InstallStadiumHooks();
    // 等 d3d9.dll 被加载（游戏初始化 D3D 时才会加载，ASI 通常更早）
    HMODULE h = nullptr;
    for (int i = 0; i < 1800 && !h; ++i) {          // 最多等 90 秒
        h = GetModuleHandleA("d3d9.dll");
        if (!h) Sleep(50);
    }
    if (!h) { LOG("!! 等了 90 秒 d3d9.dll 仍未出现"); return 0; }

    // 自己拿一个 IDirect3D9（只创建接口对象，不创建设备，安全），
    // patch 它 vtable 里的 CreateDevice。vtable 是全局共享的，
    // 所以游戏之后拿到的 IDirect3D9 也走我们的 hook。
    typedef IDirect3D9* (WINAPI* tD3DCreate9)(UINT);
    auto pCreate9 = reinterpret_cast<tD3DCreate9>(GetProcAddress(h, "Direct3DCreate9"));
    if (!pCreate9) { LOG("!! Direct3DCreate9 未找到"); return 0; }

    IDirect3D9* d3d = pCreate9(D3D_SDK_VERSION);
    if (!d3d) { LOG("!! 调用 Direct3DCreate9 失败"); return 0; }

    void** vt = *reinterpret_cast<void***>(d3d);
    DWORD old = 0;
    if (VirtualProtect(vt, 32 * sizeof(void*), PAGE_EXECUTE_READWRITE, &old)) {
        oCreateDevice = reinterpret_cast<tCreateDevice>(vt[16]);
        vt[16] = &hkCreateDevice;
        VirtualProtect(vt, 32 * sizeof(void*), old, &old);
        LOG("CreateDevice 已 hook（vtable[16]）");
    } else {
        LOG("!! CreateDevice vtable VirtualProtect 失败");
    }
    d3d->Release();     // vtable 仍然被 patch 着，释放接口对象不影响
    return 0;
}

// =============================================================================
// 11. 对外接口（给游戏侧 hook 调用）
// =============================================================================
LED_TEST_API void LedProto_SetInScene(BOOL inScene)
{
    InterlockedExchange(&g_inScene, inScene ? 1 : 0);
}
LED_TEST_API void LedProto_SetPaused(BOOL paused)
{
    InterlockedExchange(&g_paused, paused ? 1 : 0);
}
LED_TEST_API void LedProto_SetLed(int idx, BOOL on)
{
    if (idx >= 0 && idx < cfg::kQuads) g_on[idx] = (on != FALSE);
}

// 诊断用：把内部状态吐出来，避免只能靠 OutputDebugString
// out[0]=ready out[1]=initFailed out[2]=inScene out[3]=injected
// out[4]=drawCount out[5]=deviceCaptured out[6]=vtablePatched
// out[7]=albedoLoaded out[8]=emissLoaded
LED_TEST_API BOOL LedProto_GetStatus(int* out, int count)
{
    if (!out || count < 9) return FALSE;
    out[0] = g_ready ? 1 : 0;
    out[1] = g_initFailed ? 1 : 0;
    out[2] = (int)InterlockedCompareExchange(&g_inScene, 0, 0);
    out[3] = g_injected ? 1 : 0;
    out[4] = (int)g_drawCount;
    out[5] = g_dev ? 1 : 0;
    out[6] = (oDrawIndexed && oPresent && oEndScene) ? 1 : 0;
    out[7] = g_albedo ? 1 : 0;
    out[8] = 0; // Emission is loaded by Remix from the USD material.
    return TRUE;
}

// =============================================================================
// 12. 首帧初始化（拿不到 CreateDevice 时的兜底）
// =============================================================================
static void EnsureReady(IDirect3DDevice9* d)
{
    if (g_ready || g_initFailed) return;
    g_dev = d;
    if (!g_qpcFreq.QuadPart) { QueryPerformanceFrequency(&g_qpcFreq); QueryPerformanceCounter(&g_qpcLast); }
    if (CreateResources()) {
        LOG("资源就绪：mesh + 贴图 OK");
    } else {
        g_initFailed = true;
        LOG("!! CreateResources 失败");
    }
}

// =============================================================================
// 13. 入口
// =============================================================================
// 兜底 hook：万一设备 vtable 没 patch 上，用 BeginScene 拿到设备
typedef HRESULT(WINAPI* tPresent)(IDirect3DDevice9*, const RECT*, const RECT*, HWND, const RGNDATA*);
static HRESULT WINAPI hkPresent(IDirect3DDevice9* d, const RECT* a, const RECT* b, HWND c, const RGNDATA* e)
{
    if (d == g_dev) EnsureReady(d);
    return oPresent(d, a, b, c, e);
}

// [FILL] 若上面的兜底也没接上，可在你方便的位置调用：
//   LedProto_AttachDevice(IDirect3DDevice9*)   —— 见下方导出

LED_TEST_API BOOL LedProto_AttachDevice(IDirect3DDevice9* dev)
{
    if (!dev) return FALSE;
    if (g_dev && g_dev != dev) return FALSE;
    // 注意：这里设备已被创建，无法再 patch 它的 vtable 前的调用，
    // 但 patch 之后的所有 draw/EndScene 都会走我们的 hook。
    if (!PatchDeviceVtable(dev)) return FALSE;
    EnsureReady(dev);
    return g_ready;
}

LED_TEST_API BOOL LedProto_GetGeometry(float* xyz, int count, unsigned* uploads)
{
    if (!xyz || count < 24 || !g_positionsReady || !g_vb) return FALSE;
    Vtx* vertices = nullptr;
    if (FAILED(g_vb->Lock(0, 0, reinterpret_cast<void**>(&vertices), D3DLOCK_READONLY))) return FALSE;
    for (int i = 0; i < 8; ++i) {
        xyz[i*3] = vertices[i].x;
        xyz[i*3+1] = vertices[i].y;
        xyz[i*3+2] = vertices[i].z;
    }
    g_vb->Unlock();
    if (uploads) *uploads = g_uploadCount;
    return TRUE;
}

void StadiumLed_Initialize()
{
    static bool initialized = false;
    if (initialized) return;
    initialized = true;
    HMODULE self = nullptr;
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        reinterpret_cast<LPCSTR>(&StadiumLed_Initialize), &self);
        InitializeCriticalSection(&g_logCS);
        g_logCSReady = true;
        InitModuleDir(self);
        char executable[MAX_PATH]{};
        GetModuleFileNameA(nullptr, executable, MAX_PATH);
        const char* basename = strrchr(executable, '\\');
        basename = basename ? basename + 1 : executable;
        g_isViceCity = _stricmp(basename, "gta-vc.exe") == 0;
        if (g_isViceCity) {
            MEMORY_BASIC_INFORMATION region{};
            const void* signature = reinterpret_cast<const void*>(0x667BF0);
            g_supportedViceCity = VirtualQuery(signature, &region, sizeof(region)) &&
                region.State == MEM_COMMIT && !(region.Protect & (PAGE_GUARD | PAGE_NOACCESS)) &&
                *reinterpret_cast<const uint32_t*>(signature) == 0x53E58955;
            LOG("Vice City 1.0 menu/pause guard: %s", g_supportedViceCity ? "enabled" : "unsupported executable, rendering disabled");
        }
        QueryPerformanceFrequency(&g_qpcFreq);       // 提前初始化，避免除零
        QueryPerformanceCounter(&g_qpcLast);

        LOG("================ RTXLights Stadium LED initialized ================");
        LOG("模块目录: %s", g_modDir);
        LOG("配置: 贴图=%s 注入阈值=%u 兜底=%d",
            cfg::kUseOrientedTestTexture ? "不对称朝向图" : "LED 两格图",
            (unsigned)cfg::kInjectAfterDrawN, (int)cfg::kUseDrawCountFallback);

        HANDLE t = CreateThread(nullptr, 0, AcquireThread, nullptr, 0, nullptr);
        if (t) CloseHandle(t);
        else LOG("!! CreateThread 失败");
}

#ifdef STADIUM_LED_HOST
BOOL APIENTRY DllMain(HMODULE, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH) StadiumLed_Initialize();
    return TRUE;
}
#endif
