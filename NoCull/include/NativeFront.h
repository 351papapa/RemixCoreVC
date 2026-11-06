#pragma once
static bool nativeFrontEnabled=true;
static unsigned nativeFrontDepth=0;
static unsigned nativeFrontCalls=0;
static int callNativeFront(int (__cdecl* fn)(void*),void* ent) {
    int result=0;
    ++nativeFrontDepth;++nativeFrontCalls;
    __try {result=fn(ent);}
    __finally {--nativeFrontDepth;}
    return result;
}
