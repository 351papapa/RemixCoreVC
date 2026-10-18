#pragma once

extern bool g_colored;
extern unsigned char g_R;
extern unsigned char g_G;
extern unsigned char g_B;
extern unsigned char g_A;

void ColorFix_Install();
void ColorFix_SetForcedColor(unsigned char r, unsigned char g, unsigned char b, unsigned char a);