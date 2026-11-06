#include "../GameLogPath.h"
#define WIN32_LEAN_AND_MEAN
#define XXH_STATIC_LINKING_ONLY
#define XXH_IMPLEMENTATION
#include "xxhash.h"

#include <windows.h>
#include <d3d9.h>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <string>
#include <map>
#include <set>
#include <mutex>
#include <fstream>

// ============================================================
// plugin-sdk confirmed addresses (VC 1.0 EN)
// ============================================================
const uintptr_t ADDR_ms_pTxdPool = 0x009B6A4C;
const uintptr_t ADDR_RwRasterLock = 0x00655530;
const uintptr_t ADDR_RwRasterUnlock = 0x00655250;

// _RwD3D8RasterExtOffset 全局变量地址 (VC 1.0 EN)
// 存储从 RwRaster 起始地址到 _rwD3D8RasterExt 扩展结构的字节偏移
const uintptr_t ADDR_RwD3D8RasterExtOffset = 0x00709698;

const int32_t rwRASTERLOCKREAD = 0x02;
const int TXDDEF_SIZE = 0x1C;
const int DICT_SENTINEL_OFF = 0x08;
const int TEX_LINK_OFF = 0x08;

typedef uint8_t* (__cdecl* RwRasterLock_t)(void* raster, uint8_t level, int32_t lockMode);
typedef void* (__cdecl* RwRasterUnlock_t)(void* raster);

// ============================================================
// RwRaster 布局 (GTA VC, plugin-sdk rwcore.h 确认):
//   +0x00: RwRaster*   parent
//   +0x04: RwUInt8*    cpPixels         ← Lock 后填入像素指针
//   +0x08: RwUInt8*    palette
//   +0x0C: RwInt32     width
//   +0x10: RwInt32     height
//   +0x14: RwInt32     depth            (bits per pixel)
//   +0x18: RwInt32     stride           ← Lock 后填入行字节数
//   +0x1C: RwInt16     nOffsetX
//   +0x1E: RwInt16     nOffsetY
//   +0x20: RwUInt8     cType
//   +0x21: RwUInt8     cFlags
//   +0x22: RwUInt8     privateFlags
//   +0x23: RwUInt8     cFormat
//   +0x24: RwUInt8*    originalPixels
//   +0x28: RwInt32     originalWidth
//   +0x2C: RwInt32     originalHeight
//   +0x30: RwInt32     originalStride
//   sizeof(RwRaster) = 0x34
//
// _rwD3D8RasterExt 紧随其后 (通过 _RwD3D8RasterExtOffset 偏移):
//   ext+0x00: LPTEXTURE           texture (IDirect3DTexture8*)
//   ext+0x04: _rwD3D8Palette*     palette
//   ext+0x08: RwUInt8             alpha
//   ext+0x09: RwUInt8             cube
//   ext+0x0A: RwUInt8             face
//   ext+0x0B: RwUInt8             pad
//   ext+0x0C: LPSURFACE           lockedSurface
//   ext+0x10: D3DLOCKED_RECT      lockedRect (Pitch, pBits)
//   ext+0x18: RwUInt32            lockedMipLevel
//   ext+0x1C: RwUInt32            dxtFormat  (0=未压缩, D3DFMT_DXT1等)
//   ext+0x20: HWND                window
//   ext+0x24: LPDIRECT3DSWAPCHAIN8 swapChain
// ============================================================

// ============================================================
// 格式信息 — 对应 dxvk-remix 的 DxvkFormatInfo
// ============================================================
struct FormatInfo {
    uint32_t elementSize;
    uint32_t blockWidth;
    uint32_t blockHeight;
    const char* name;
};

static FormatInfo GetFormatInfoFromD3D(uint32_t d3dFormat) {
    switch ((D3DFORMAT)d3dFormat) {
    case D3DFMT_A8R8G8B8:   return { 4, 1, 1, "A8R8G8B8" };
    case D3DFMT_X8R8G8B8:   return { 4, 1, 1, "X8R8G8B8" };
    case D3DFMT_R5G6B5:     return { 2, 1, 1, "R5G6B5" };
    case D3DFMT_X1R5G5B5:   return { 2, 1, 1, "X1R5G5B5" };
    case D3DFMT_A1R5G5B5:   return { 2, 1, 1, "A1R5G5B5" };
    case D3DFMT_A4R4G4B4:   return { 2, 1, 1, "A4R4G4B4" };
    case D3DFMT_P8:         return { 1, 1, 1, "P8" };
    case D3DFMT_L8:         return { 1, 1, 1, "L8" };
    case D3DFMT_A8:         return { 1, 1, 1, "A8" };
    case D3DFMT_DXT1:       return { 8,  4, 4, "DXT1" };
    case D3DFMT_DXT2:       return { 16, 4, 4, "DXT2" };
    case D3DFMT_DXT3:       return { 16, 4, 4, "DXT3" };
    case D3DFMT_DXT4:       return { 16, 4, 4, "DXT4" };
    case D3DFMT_DXT5:       return { 16, 4, 4, "DXT5" };
    default:                return { 0, 0, 0, "UNKNOWN" };
    }
}

static FormatInfo GetFormatInfoFromDepth(int32_t depth) {
    switch (depth) {
    case 32: return { 4, 1, 1, "32bpp" };
    case 24: return { 4, 1, 1, "24bpp" };
    case 16: return { 2, 1, 1, "16bpp" };
    case 8:  return { 1, 1, 1, "8bpp" };
    default: return { 0, 0, 0, "?bpp" };
    }
}

// ============================================================
// dxvk-remix GetMipSize 公式
// ============================================================
static uint32_t AlignUp(uint32_t value, uint32_t alignment) {
    return (value + alignment - 1) & ~(alignment - 1);
}

static size_t CalcRemixBufferSize(uint32_t width, uint32_t height,
    const FormatInfo& fi) {
    if (fi.elementSize == 0 || fi.blockWidth == 0 || fi.blockHeight == 0)
        return 0;
    uint32_t blockCountW = (width + fi.blockWidth - 1) / fi.blockWidth;
    uint32_t blockCountH = (height + fi.blockHeight - 1) / fi.blockHeight;
    uint32_t rowPitch = AlignUp(fi.elementSize * blockCountW, 4);
    return (size_t)rowPitch * blockCountH;
}

// ============================================================
// 数据结构
// ============================================================
struct TextureRecord {
    char textureName[32];
    char txdName[24];
    char maskName[32];
    char formatName[16];
    uint64_t remixHash;
    int32_t width, height, depth;
    uint32_t dxtFormat;
    size_t remixSize;
};

static std::map<uint64_t, TextureRecord> g_textureMap;
static std::set<uint64_t> g_knownHashes;
static std::mutex g_mutex;
static FILE* g_logFile = nullptr;
static int g_totalCaptured = 0;
static int32_t g_rasterExtOffset = 0;

static const int SCAN_INTERVAL_MS = 5000;

static void LogMsg(const char* fmt, ...) {
    if (!g_logFile) return;
    SYSTEMTIME st; GetLocalTime(&st);
    fprintf(g_logFile, "[%02d:%02d:%02d] ", st.wHour, st.wMinute, st.wSecond);
    va_list a; va_start(a, fmt); vfprintf(g_logFile, fmt, a); va_end(a);
    fprintf(g_logFile, "\n"); fflush(g_logFile);
}

static void HashToHex(uint64_t h, char* out) {
    sprintf(out, "%016llX", (unsigned long long)h);
}

// ============================================================
// Safe memory reads — 全部是无 C++ 析构对象的函数
// ============================================================
static bool SafeReadPtr(uintptr_t a, uintptr_t* o) {
    __try { *o = *(uintptr_t*)a; return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
static bool SafeReadInt(uintptr_t a, int32_t* o) {
    __try { *o = *(int32_t*)a; return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
static bool SafeReadU32(uintptr_t a, uint32_t* o) {
    __try { *o = *(uint32_t*)a; return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
static bool SafeReadByte(uintptr_t a, uint8_t* o) {
    __try { *o = *(uint8_t*)a; return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
static bool SafeReadTexName(uintptr_t a, int off, char* buf, int maxLen) {
    __try {
        memset(buf, 0, maxLen);
        char* s = (char*)(a + off);
        for (int i = 0; i < maxLen - 1; i++) {
            char c = s[i];
            if (c == 0) break;
            if (c < 32 || c > 126) { buf[0] = 0; return false; }
            buf[i] = c;
        }
        return buf[0] != 0;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) { buf[0] = 0; return false; }
}
static uint8_t* SafeLockRaster(uintptr_t r) {
    RwRasterLock_t fn = (RwRasterLock_t)ADDR_RwRasterLock;
    __try { return fn((void*)r, 0, rwRASTERLOCKREAD); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}
static bool SafeUnlockRaster(uintptr_t r) {
    RwRasterUnlock_t fn = (RwRasterUnlock_t)ADDR_RwRasterUnlock;
    __try { fn((void*)r); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// 安全哈希 + 行对齐复制
static uint64_t SafeCopyAndHash(const uint8_t* src, int32_t srcPitch,
    uint32_t dstPitch, uint32_t rows,
    size_t totalSize) {
    __try {
        if (srcPitch == (int32_t)dstPitch) {
            return XXH3_64bits(src, totalSize);
        }
        uint8_t* buf = (uint8_t*)malloc(totalSize);
        if (!buf) return 0;
        memset(buf, 0, totalSize);
        uint32_t copyPerRow = (dstPitch < (uint32_t)srcPitch)
            ? dstPitch : (uint32_t)srcPitch;
        for (uint32_t row = 0; row < rows; row++) {
            memcpy(buf + row * dstPitch, src + row * srcPitch, copyPerRow);
        }
        uint64_t h = XXH3_64bits(buf, totalSize);
        free(buf);
        return h;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

// ============================================================
// File header helper — writes CSV header only when file is new/empty
// ============================================================
static void WriteFileHeaderIfNew() {
    // Check whether the file already has content
    std::ifstream check("texture_map.txt", std::ios::ate);
    bool isEmpty = (!check.is_open() || check.tellg() == 0);
    check.close();

    if (isEmpty) {
        std::ofstream hdr("texture_map.txt", std::ios::app);
        if (hdr.is_open()) {
            hdr << "GTA Vice City Texture <-> RTX Remix Hash\n";
            hdr << "Algorithm: XXH3_64bits (dxvk-remix compatible)\n";
            hdr << "Buffer: align(elementSize * blockCountW, 4) * blockCountH\n";
            hdr << "\n";
            hdr << "hash,texture_name,txd_name,mask_name,format,width,height,depth,dxt_fmt,remix_size\n";
        }
    }
}

// ============================================================
// Load existing hashes from texture_map.txt into g_knownHashes
// ============================================================
static void LoadExistingHashes() {
    std::ifstream in("texture_map.txt");
    if (!in.is_open()) return;
    int loaded = 0;
    std::string line;
    while (std::getline(in, line)) {
        if (line.size() < 16) continue;
        // Data lines start with a 16-char hex hash
        bool isHex = true;
        for (int i = 0; i < 16; i++) {
            char c = line[i];
            if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'F') || (c >= 'a' && c <= 'f'))) {
                isHex = false; break;
            }
        }
        if (isHex) {
            // Parse the first 16 hex characters using strtoull (avoids sscanf format issues)
            std::string hexField = line.substr(0, 16);
            char* endPtr = nullptr;
            uint64_t hash = strtoull(hexField.c_str(), &endPtr, 16);
            if (endPtr == hexField.c_str() + 16 && hash != 0) {
                g_knownHashes.insert(hash);
                loaded++;
            }
        }
    }
    in.close();
    LogMsg("LoadExistingHashes: loaded %d known hashes", loaded);
}

// 不含 __try 的函数，用 mutex
static void RecordTexture(const TextureRecord& rec) {
    std::lock_guard<std::mutex> lk(g_mutex);

    // Skip if already known
    if (g_knownHashes.count(rec.remixHash)) return;

    g_knownHashes.insert(rec.remixHash);
    g_textureMap[rec.remixHash] = rec;
    g_totalCaptured++;

    // Append a single CSV line immediately
    std::ofstream out("texture_map.txt", std::ios::app);
    if (out.is_open()) {
        char h[32]; HashToHex(rec.remixHash, h);
        out << h << "," << rec.textureName << "," << rec.txdName << ","
            << rec.maskName << "," << rec.formatName << ","
            << rec.width << "," << rec.height << "," << rec.depth << ","
            << rec.dxtFormat << "," << rec.remixSize << "\n";
    }
}

// ============================================================
// 获取 _rwD3D8RasterExt 起始地址
// ============================================================
static uintptr_t GetRasterExt(uintptr_t rasterAddr) {
    return rasterAddr + g_rasterExtOffset;
}

// ============================================================
// 处理单个贴图
// ============================================================
static bool ProcessTexture(uintptr_t texAddr, const char* txdName) {
    char texName[32]; memset(texName, 0, 32);
    if (!SafeReadTexName(texAddr, 0x10, texName, 32)) return false;

    uintptr_t rasterAddr = 0;
    if (!SafeReadPtr(texAddr, &rasterAddr) || rasterAddr < 0x10000 || rasterAddr > 0x7FFFFFFF)
        return false;

    // RwRaster 基本字段
    int32_t w = 0, h = 0, depth = 0;
    SafeReadInt(rasterAddr + 0x0C, &w);
    SafeReadInt(rasterAddr + 0x10, &h);
    SafeReadInt(rasterAddr + 0x14, &depth);

    if (w < 1 || w > 4096 || h < 1 || h > 4096) return false;

    // 获取 _rwD3D8RasterExt
    uintptr_t extAddr = GetRasterExt(rasterAddr);

    // 读取 dxtFormat: ext + 0x1C
    uint32_t dxtFormat = 0;
    SafeReadU32(extAddr + 0x1C, &dxtFormat);

    // 确定格式
    FormatInfo fi = { 0, 0, 0, "" };
    if (dxtFormat != 0) {
        fi = GetFormatInfoFromD3D(dxtFormat);
    }
    if (fi.elementSize == 0) {
        fi = GetFormatInfoFromDepth(depth);
    }
    if (fi.elementSize == 0) {
        LogMsg("  X Cannot determine format: %s depth=%d dxt=0x%08X", texName, depth, dxtFormat);
        return false;
    }

    // 计算 Remix buffer 大小
    size_t remixSize = CalcRemixBufferSize(w, h, fi);
    if (remixSize == 0 || remixSize > 64 * 1024 * 1024) {
        LogMsg("  X Bad remix size: %s %dx%d %s remixSize=%zu", texName, w, h, fi.name, remixSize);
        return false;
    }

    // Lock raster — RwRasterLock 会填入 cpPixels 和 stride
    uint8_t* pixels = SafeLockRaster(rasterAddr);
    if (!pixels) {
        LogMsg("  X Lock fail: %s", texName);
        return false;
    }

    // Lock 之后重新读取 stride（RwRasterLock 会设置它）
    int32_t stride = 0;
    SafeReadInt(rasterAddr + 0x18, &stride);

    // 也读 lockedRect.Pitch 作为补充 (ext + 0x10)
    int32_t lockedPitch = 0;
    SafeReadInt(extAddr + 0x10, &lockedPitch);

    // 选择 srcPitch
    int32_t srcPitch = 0;
    if (lockedPitch > 0)
        srcPitch = lockedPitch;
    else if (stride > 0)
        srcPitch = stride;

    uint32_t blockCountW = (w + fi.blockWidth - 1) / fi.blockWidth;
    uint32_t blockCountH = (h + fi.blockHeight - 1) / fi.blockHeight;
    uint32_t remixPitch = AlignUp(fi.elementSize * blockCountW, 4);

    uint64_t hash = 0;
    if (srcPitch <= 0) {
        // 没有 pitch 信息，假设连续数据
        srcPitch = (int32_t)remixPitch;
    }

    hash = SafeCopyAndHash(pixels, srcPitch, remixPitch, blockCountH, remixSize);
    SafeUnlockRaster(rasterAddr);

    if (hash == 0) return false;

    // 已记录的 hash 直接跳过：不再打印日志，也不重复写入 texture_map.txt
    {
        std::lock_guard<std::mutex> lk(g_mutex);
        if (g_knownHashes.count(hash)) return false;
    }

    char maskName[32]; memset(maskName, 0, 32);
    SafeReadTexName(texAddr, 0x30, maskName, 32);

    TextureRecord rec; memset(&rec, 0, sizeof(rec));
    strncpy(rec.textureName, texName, 31);
    strncpy(rec.txdName, txdName, 23);
    strncpy(rec.maskName, maskName, 31);
    strncpy(rec.formatName, fi.name, 15);
    rec.remixHash = hash;
    rec.width = w; rec.height = h; rec.depth = depth;
    rec.dxtFormat = dxtFormat;
    rec.remixSize = remixSize;

    RecordTexture(rec);

    char hs[32]; HashToHex(hash, hs);
    LogMsg("  OK %s | %s | %dx%d | %s | srcPitch=%d remixPitch=%u | size=%zu | %s",
        hs, texName, w, h, fi.name, srcPitch, remixPitch, remixSize, txdName);
    return true;
}

// ============================================================
// Hash RTXLights 导出的爆炸贴图（rtx_grenade/rtx_smoke5 是独立 RwTexture，
// 不在 TXD 池里，TXD 扫描永远扫不到 —— 通过导出函数直接拿 RwRaster*）
// ============================================================
static bool ProcessRawRaster(uintptr_t rasterAddr, const char* texName, const char* txdName) {
    if (rasterAddr < 0x10000 || rasterAddr > 0x7FFFFFFF) return false;

    int32_t w = 0, h = 0, depth = 0;
    SafeReadInt(rasterAddr + 0x0C, &w);
    SafeReadInt(rasterAddr + 0x10, &h);
    SafeReadInt(rasterAddr + 0x14, &depth);
    if (w < 1 || w > 4096 || h < 1 || h > 4096) {
        LogMsg("  X Bad size: %s %dx%d", texName, w, h);
        return false;
    }

    uintptr_t extAddr = GetRasterExt(rasterAddr);
    uint32_t dxtFormat = 0;
    SafeReadU32(extAddr + 0x1C, &dxtFormat);

    FormatInfo fi = { 0, 0, 0, "" };
    if (dxtFormat != 0) fi = GetFormatInfoFromD3D(dxtFormat);
    if (fi.elementSize == 0) fi = GetFormatInfoFromDepth(depth);
    if (fi.elementSize == 0) {
        LogMsg("  X Cannot determine format: %s depth=%d dxt=0x%08X", texName, depth, dxtFormat);
        return false;
    }

    size_t remixSize = CalcRemixBufferSize(w, h, fi);
    if (remixSize == 0 || remixSize > 64 * 1024 * 1024) return false;

    uint8_t* pixels = SafeLockRaster(rasterAddr);
    if (!pixels) {
        LogMsg("  X Lock fail: %s", texName);
        return false;
    }

    int32_t stride = 0;
    SafeReadInt(rasterAddr + 0x18, &stride);
    int32_t lockedPitch = 0;
    SafeReadInt(extAddr + 0x10, &lockedPitch);
    int32_t srcPitch = 0;
    if (lockedPitch > 0) srcPitch = lockedPitch;
    else if (stride > 0) srcPitch = stride;

    uint32_t blockCountW = (w + fi.blockWidth - 1) / fi.blockWidth;
    uint32_t blockCountH = (h + fi.blockHeight - 1) / fi.blockHeight;
    uint32_t remixPitch = AlignUp(fi.elementSize * blockCountW, 4);
    if (srcPitch <= 0) srcPitch = (int32_t)remixPitch;

    uint64_t hash = SafeCopyAndHash(pixels, srcPitch, remixPitch, blockCountH, remixSize);
    SafeUnlockRaster(rasterAddr);
    if (hash == 0) return false;

    {
        std::lock_guard<std::mutex> lk(g_mutex);
        if (g_knownHashes.count(hash)) {
            return false;
        }
    }

    TextureRecord rec; memset(&rec, 0, sizeof(rec));
    strncpy(rec.textureName, texName, 31);
    strncpy(rec.txdName, txdName, 23);
    strncpy(rec.maskName, "none", 31);
    strncpy(rec.formatName, fi.name, 15);
    rec.remixHash = hash;
    rec.width = w; rec.height = h; rec.depth = depth;
    rec.dxtFormat = dxtFormat;
    rec.remixSize = remixSize;
    RecordTexture(rec);

    char hs[32]; HashToHex(hash, hs);
    LogMsg("  OK %s | %s | %dx%d | %s | srcPitch=%d remixPitch=%u | size=%zu | %s",
        hs, texName, w, h, fi.name, srcPitch, remixPitch, remixSize, txdName);
    return true;
}

// RTXLights.asi 导出 RTXLights_GetExplosionRaster(idx): 0=rtx_grenade 1=rtx_smoke5
static void ScanRTXLightsTextures() {
    HMODULE h = GetModuleHandleA("RTXLights.asi");
    if (!h) {
        LogMsg("RTXLights: RTXLights.asi not loaded");
        return;
    }
    typedef void* (__cdecl* GetRas_t)(int);
    GetRas_t fn = (GetRas_t)GetProcAddress(h, "RTXLights_GetExplosionRaster");
    if (!fn) {
        LogMsg("RTXLights: export RTXLights_GetExplosionRaster not found (old build?)");
        return;
    }
    static const char* names[2] = { "rtx_grenade", "rtx_smoke5" };
    for (int i = 0; i < 2; i++) {
        uintptr_t r = (uintptr_t)fn(i);
        if (r < 0x10000) {
            LogMsg("RTXLights: %s raster not ready yet (textures load after first frame)", names[i]);
            continue;
        }
        ProcessRawRaster(r, names[i], "RTXLights");
    }
}

// ============================================================
// Walk TXD
// ============================================================
static int WalkTextures(uintptr_t dictAddr, const char* txdName) {
    uintptr_t sentinel = dictAddr + DICT_SENTINEL_OFF;
    uintptr_t firstLink = 0;
    if (!SafeReadPtr(sentinel, &firstLink) || firstLink == 0 || firstLink == sentinel)
        return 0;
    int count = 0;
    uintptr_t cur = firstLink;
    for (int safe = 0; safe < 5000; safe++) {
        if (cur == sentinel || cur == 0 || cur < 0x10000 || cur > 0x7FFFFFFF) break;
        uintptr_t texAddr = cur - TEX_LINK_OFF;
        ProcessTexture(texAddr, txdName);
        count++;
        uintptr_t nxt = 0;
        if (!SafeReadPtr(cur, &nxt) || nxt == cur) break;
        cur = nxt;
    }
    return count;
}

// ============================================================
// Main scan
// ============================================================
static void ScanAllLoadedTXDs() {

    uintptr_t poolAddr = 0;
    if (!SafeReadPtr(ADDR_ms_pTxdPool, &poolAddr) || poolAddr == 0) {
        LogMsg("X Pool NULL"); return;
    }
    uintptr_t pObjects = 0, pByteMap = 0; int32_t poolSize = 0;
    SafeReadPtr(poolAddr, &pObjects);
    SafeReadPtr(poolAddr + 4, &pByteMap);
    SafeReadInt(poolAddr + 8, &poolSize);
    if (!pObjects || !pByteMap || poolSize <= 0 || poolSize > 100000) {
        LogMsg("X Invalid pool (pObjects=0x%08X pByteMap=0x%08X poolSize=%d)",
            pObjects, pByteMap, poolSize);
        return;
    }


    for (int i = 0; i < poolSize; i++) {
        uint8_t flag = 0;
        if (!SafeReadByte(pByteMap + i, &flag)) continue;
        if (flag & 0x80) continue;

        uintptr_t entryAddr = pObjects + (uintptr_t)i * TXDDEF_SIZE;
        uintptr_t dictAddr = 0;
        if (!SafeReadPtr(entryAddr, &dictAddr) || dictAddr < 0x10000) continue;

        uint8_t t = 0; SafeReadByte(dictAddr, &t);
        if (t != 6) continue;

        char nameBuf[21]; memset(nameBuf, 0, 21);
        SafeReadTexName(entryAddr, 0x08, nameBuf, 21);
        if (nameBuf[0] == 0) sprintf(nameBuf, "txd_%d", i);


        WalkTextures(dictAddr, nameBuf);
    }

    // RTXLights 爆炸贴图（不在 TXD 池，走导出函数取 raster）
    ScanRTXLightsTextures();

}

// ============================================================
// Debug: 验证扩展结构偏移
// ============================================================
static void DebugScanFormats() {
    LogMsg("========== DEBUG (extOffset=%d / 0x%X) ==========",
        g_rasterExtOffset, g_rasterExtOffset);

    uintptr_t poolAddr = 0;
    if (!SafeReadPtr(ADDR_ms_pTxdPool, &poolAddr) || poolAddr == 0) return;
    uintptr_t pObjects = 0, pByteMap = 0; int32_t poolSize = 0;
    SafeReadPtr(poolAddr, &pObjects);
    SafeReadPtr(poolAddr + 4, &pByteMap);
    SafeReadInt(poolAddr + 8, &poolSize);
    if (!pObjects || !pByteMap || poolSize <= 0 || poolSize > 100000) {
        LogMsg("X Invalid pool (pObjects=0x%08X pByteMap=0x%08X poolSize=%d)",
            pObjects, pByteMap, poolSize);
        return;
    }

    int debugCount = 0;
    for (int i = 0; i < poolSize && debugCount < 20; i++) {
        uint8_t flag = 0;
        if (!SafeReadByte(pByteMap + i, &flag)) continue;
        if (flag & 0x80) continue;

        uintptr_t entryAddr = pObjects + (uintptr_t)i * TXDDEF_SIZE;
        uintptr_t dictAddr = 0;
        if (!SafeReadPtr(entryAddr, &dictAddr) || dictAddr < 0x10000) continue;
        uint8_t t = 0; SafeReadByte(dictAddr, &t);
        if (t != 6) continue;

        char txdName[21]; memset(txdName, 0, 21);
        SafeReadTexName(entryAddr, 0x08, txdName, 21);

        uintptr_t sentinel = dictAddr + DICT_SENTINEL_OFF;
        uintptr_t firstLink = 0;
        if (!SafeReadPtr(sentinel, &firstLink) || firstLink == 0 || firstLink == sentinel)
            continue;

        uintptr_t cur = firstLink;
        for (int safe = 0; safe < 5 && debugCount < 20; safe++) {
            if (cur == sentinel || cur == 0 || cur < 0x10000) break;
            uintptr_t texAddr = cur - TEX_LINK_OFF;

            char texName[32]; memset(texName, 0, 32);
            SafeReadTexName(texAddr, 0x10, texName, 32);

            uintptr_t rasterAddr = 0;
            if (SafeReadPtr(texAddr, &rasterAddr) && rasterAddr > 0x10000) {
                int32_t rw = 0, rh = 0, rd = 0, rs = 0;
                SafeReadInt(rasterAddr + 0x0C, &rw);
                SafeReadInt(rasterAddr + 0x10, &rh);
                SafeReadInt(rasterAddr + 0x14, &rd);
                SafeReadInt(rasterAddr + 0x18, &rs);

                uintptr_t ext = GetRasterExt(rasterAddr);

                // _rwD3D8RasterExt 字段
                uintptr_t texPtr = 0;      // ext+0x00: IDirect3DTexture8*
                uintptr_t palPtr = 0;      // ext+0x04: palette
                uint8_t  alpha = 0;        // ext+0x08
                uint8_t  cube = 0;         // ext+0x09
                int32_t  lockedPitch = 0;  // ext+0x10
                uintptr_t lockedBits = 0;  // ext+0x14
                uint32_t dxtFmt = 0;       // ext+0x1C

                SafeReadPtr(ext + 0x00, &texPtr);
                SafeReadPtr(ext + 0x04, &palPtr);
                SafeReadByte(ext + 0x08, &alpha);
                SafeReadByte(ext + 0x09, &cube);
                SafeReadInt(ext + 0x10, &lockedPitch);
                SafeReadPtr(ext + 0x14, &lockedBits);
                SafeReadU32(ext + 0x1C, &dxtFmt);

                FormatInfo fi = { 0,0,0,"" };
                if (dxtFmt != 0) fi = GetFormatInfoFromD3D(dxtFmt);
                const char* dxtName = (fi.elementSize > 0) ? fi.name : "none";

                LogMsg("  [%s/%s] %dx%d d=%d stride=%d ext=0x%08X",
                    txdName, texName, rw, rh, rd, rs, (uint32_t)ext);
                LogMsg("    tex=0x%08X pal=0x%08X alpha=%d cube=%d",
                    (uint32_t)texPtr, (uint32_t)palPtr, alpha, cube);
                LogMsg("    lockedPitch=%d lockedBits=0x%08X dxtFmt=0x%08X(%s)",
                    lockedPitch, (uint32_t)lockedBits, dxtFmt, dxtName);

                // Lock 一下看 stride 和 pitch 变化
                uint8_t* px = SafeLockRaster(rasterAddr);
                if (px) {
                    int32_t newStride = 0, newPitch = 0;
                    uintptr_t newBits = 0;
                    SafeReadInt(rasterAddr + 0x18, &newStride);
                    SafeReadInt(ext + 0x10, &newPitch);
                    SafeReadPtr(ext + 0x14, &newBits);

                    // 检查像素是否全 0
                    int nonZero = 0;
                    for (int b = 0; b < 64 && b < (int)(rw * rd / 8); b++) {
                        if (px[b] != 0) { nonZero = 1; break; }
                    }

                    LogMsg("    LOCKED: pixels=0x%08X stride=%d pitch=%d bits=0x%08X nonZero=%d",
                        (uint32_t)(uintptr_t)px, newStride, newPitch, (uint32_t)newBits, nonZero);
                    SafeUnlockRaster(rasterAddr);
                }
                else {
                    LogMsg("    LOCK FAILED");
                }

                debugCount++;
            }
            uintptr_t nxt = 0;
            if (!SafeReadPtr(cur, &nxt) || nxt == cur) break;
            cur = nxt;
        }
    }
    LogMsg("========== DEBUG END ==========");
}

// ============================================================
// Export (F9 helper — shows current count, does NOT overwrite file)
// ============================================================
static void ShowCurrentStats() {
    std::lock_guard<std::mutex> lk(g_mutex);
    char msg[256];
    sprintf(msg, "Total unique textures collected: %d\nData is continuously appended to texture_map.txt",
        (int)g_knownHashes.size());
    LogMsg("Stats: %d unique hashes collected", (int)g_knownHashes.size());
    MessageBoxA(NULL, msg, "VC Texture Dumper", MB_OK | MB_ICONINFORMATION);
}

// ============================================================
// Main thread
// ============================================================
static DWORD WINAPI MainThread(LPVOID) {
    Sleep(10000);

    // 从游戏内存读取 _RwD3D8RasterExtOffset
    int32_t offset = 0;
    if (SafeReadInt(ADDR_RwD3D8RasterExtOffset, &offset) && offset > 0 && offset < 0x200) {
        g_rasterExtOffset = offset;
        LogMsg("_RwD3D8RasterExtOffset = %d (0x%X) read from 0x%08X",
            offset, offset, ADDR_RwD3D8RasterExtOffset);
    }
    else {
        // 后备: RwRaster 大小是 0x34
        g_rasterExtOffset = 0x34;
        LogMsg("WARNING: Could not read _RwD3D8RasterExtOffset (got %d), using 0x34", offset);
    }

    // Load already-known hashes so we never re-write them
    LoadExistingHashes();

    // Ensure the file header exists before any data is appended
    WriteFileHeaderIfNew();

    LogMsg("Ready. Auto-scan every %dms. F9=Force scan+stats  F10=Debug", SCAN_INTERVAL_MS);

    DWORD lastScan = 0;
    while (true) {
        DWORD now = GetTickCount();

        bool forceF9 = (GetAsyncKeyState(VK_F9) & 1) != 0;

        if (forceF9 || (now - lastScan) >= (DWORD)SCAN_INTERVAL_MS) {
            lastScan = now;  // Update before scan to avoid drift
            int prevCount = (int)g_knownHashes.size();
            ScanAllLoadedTXDs();
            int newCount = (int)g_knownHashes.size() - prevCount;
            if (newCount > 0) LogMsg("Scan complete: %d new textures this cycle, %d total unique",
                newCount, (int)g_knownHashes.size());
            if (newCount > 0 && g_logFile) fflush(g_logFile);

            if (forceF9) {
                ShowCurrentStats();
            }
        }

        if (GetAsyncKeyState(VK_F10) & 1) {
            DebugScanFormats();
        }

        Sleep(100);
    }
    return 0;
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hModule);
        g_logFile = PluginLogFopen(GameLogPath("vc_texture_dumper.log"), "a");
        LogMsg("================ DLL load ================");
        LogMsg("VC Texture Dumper v13.0 (continuous append, auto-scan)");
        LogMsg("RwRaster layout from plugin-sdk rwcore.h: sizeof=0x34");
        LogMsg("_rwD3D8RasterExt at raster + _RwD3D8RasterExtOffset");
        LogMsg("  dxtFormat at ext+0x1C, texture at ext+0x00");
        LogMsg("Auto-scan every %dms. F9=Force scan+stats  F10=Debug", SCAN_INTERVAL_MS);
        CreateThread(NULL, 0, MainThread, NULL, 0, NULL);
    }
    if (reason == DLL_PROCESS_DETACH) {
        if (g_logFile) { fclose(g_logFile); g_logFile = nullptr; }
    }
    return TRUE;
}