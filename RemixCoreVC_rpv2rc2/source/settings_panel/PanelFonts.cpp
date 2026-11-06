#include "PanelFonts.h"
#include "VcPluginParameters.h"
#include "imgui.h"
#include <windows.h>
#include <algorithm>
#include <string>

namespace {
bool chineseFont=false;
}
bool VcPluginPanelHasChineseFont() { return chineseFont; }

void ConfigureVcPanelFonts(int clientHeight) {
    auto* atlas=ImGui::GetIO().Fonts;
    // Bake both scripts at their display size. At 1080p a line is 20 pixels.
    const int height=std::clamp(clientHeight,864,2160);
    const float size=static_cast<float>((height+27)/54);
    ImFontConfig latin;
    latin.SizePixels=size;
    latin.OversampleV=2;
    latin.PixelSnapH=true;
    auto* base=atlas->AddFontDefault(&latin);
    ImGui::GetIO().FontDefault=base;
    chineseFont=false;

    ImFontGlyphRangesBuilder builder;
    builder.AddText(VcPluginPanelGlyphs());
    ImVector<ImWchar> needed;
    builder.BuildRanges(&needed);
    static ImVector<ImWchar> ranges; // ImGui keeps the pointer until atlas build.
    ranges.clear();
    for (int i=0;needed[i];i+=2) {
        if (needed[i+1]<=0xff) continue;
        ranges.push_back((std::max)(ImWchar(0x100),needed[i]));
        ranges.push_back(needed[i+1]);
    }
    ranges.push_back(0);

    wchar_t windows[MAX_PATH];
    const UINT length=GetWindowsDirectoryW(windows,MAX_PATH);
    if (!length || length>=MAX_PATH) return;
    for (auto name:{L"simhei.ttf"}) {
        const std::wstring path=std::wstring(windows)+L"\\Fonts\\"+name;
        char utf8[MAX_PATH*4];
        if (GetFileAttributesW(path.c_str())==INVALID_FILE_ATTRIBUTES ||
            !WideCharToMultiByte(CP_UTF8,0,path.c_str(),-1,utf8,sizeof(utf8),nullptr,nullptr)) continue;
        ImFontConfig cfg;
        cfg.MergeMode=true;
        if (atlas->AddFontFromFileTTF(utf8,size,&cfg,ranges.Data)) {
            chineseFont=true;
            return;
        }
    }
}
