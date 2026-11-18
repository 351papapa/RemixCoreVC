#pragma once

// VC 1.0 RenderFadingAtomic preserves its CSimpleModelInfo in ESI across
// both RpGeometryForAllMaterials calls. The full function is checked at init.
// Only the two calls that write and reset distance-fade alpha use this shim.
static void* nativeFadeMaterialVisit = reinterpret_cast<void*>(0x64CC90);
static bool flaggedFadeAlphaInstalled = false;

static __declspec(naked) void visitDistanceFadeMaterials() {
    __asm {
        cmp byte ptr [flaggedFadeAlphaInstalled], 0
        je nativeVisit
        // Native flags at +0x42 differ from IDE flags. ADDITIVE implies
        // DRAW_LAST in this word and cannot prove an explicit IDE 0x04.
        movzx eax, byte ptr [esi + 0x42]
        and eax, 0xE0
        cmp eax, 0x60
        jne nativeVisit
        mov al, byte ptr [esi + 0x19]
        cmp al, 1                       // MITYPE_SIMPLE
        je preserveAlpha
        cmp al, 3                       // MITYPE_TIME
        jne nativeVisit
    preserveAlpha:
        mov eax, dword ptr [esp + 4]    // unchanged RpGeometry*
        ret
    nativeVisit:
        jmp dword ptr [nativeFadeMaterialVisit]
    }
}

static void installFlaggedFadeAlpha() {
    constexpr UINT_PTR applySite = 0x582651;
    constexpr UINT_PTR resetSite = 0x58267C;
    unsigned char nativeFunction[0x145];
    if (!readBytes(0x582560, nativeFunction, sizeof(nativeFunction))) return;
    unsigned hash = 2166136261u;
    for (unsigned char byte : nativeFunction) hash = (hash ^ byte) * 16777619u;
    if (hash != 0x13FD698Au || !expectedCall(applySite, 0x64CC90) ||
        !expectedCall(resetSite, 0x64CC90)) {
        logText("Distance-fade material alpha: unrecognized native function.\r\n");
        return;
    }
    if (!makeBranch(applySite, reinterpret_cast<void*>(visitDistanceFadeMaterials), 0xE8)) return;
    if (!makeBranch(resetSite, reinterpret_cast<void*>(visitDistanceFadeMaterials), 0xE8)) {
        // The disabled shim forwards unchanged even if restoring the call fails.
        makeBranch(applySite, nativeFadeMaterialVisit, 0xE8);
        return;
    }
    flaggedFadeAlphaInstalled = true;
    logText("Distance-fade material alpha: preserving DO_NOT_FADE + DRAW_LAST materials.\r\n");
}
