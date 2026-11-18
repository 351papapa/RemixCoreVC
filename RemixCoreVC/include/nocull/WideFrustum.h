#pragma once
namespace widefrustum {
struct HorizontalPlane { float cosine, sine; };
inline HorizontalPlane horizontalPlane(float halfAngleRadians) {
    return {cosf(halfAngleRadians), sinf(halfAngleRadians)};
}
inline bool projectedSphere(float x,float y,float z,float r,
    float topY,float topZ,float bottomY,float bottomZ,HorizontalPlane horizontal) {
    if(fabsf(x)*horizontal.cosine-y*horizontal.sine>r)return false;
    if(y*topY+z*topZ>r || y*bottomY+z*bottomZ>r)return false;
    return true;
}
inline bool sphere(float x,float y,float z,float r,float nearZ,float farZ,
    float topY,float topZ,float bottomY,float bottomZ,HorizontalPlane horizontal) {
    if(y+r<nearZ || y-r>farZ)return false;
    return projectedSphere(x,y,z,r,topY,topZ,bottomY,bottomZ,horizontal);
}
inline bool sphere(float x,float y,float z,float r,float nearZ,float farZ,
    float topY,float topZ,float bottomY,float bottomZ,float halfAngleRadians) {
    if(y+r<nearZ || y-r>farZ)return false;
    return projectedSphere(x,y,z,r,topY,topZ,bottomY,bottomZ,horizontalPlane(halfAngleRadians));
}
}
#ifndef WIDE_FRUSTUM_MATH_ONLY
static float buildingFrustumDegrees=120.0f;
static widefrustum::HorizontalPlane buildingFrustumPlane{};
static bool wideFrustumAvailable=false;
static unsigned wideFrustumAccepted=0;
static void setBuildingFrustumDegrees(float degrees) {
    buildingFrustumDegrees=degrees;
    buildingFrustumPlane=widefrustum::horizontalPlane(degrees*.00872664626f);
}
static bool widerBuildingFrustum(void* ent) {
    if(!wideFrustumAvailable || buildingFrustumDegrees<=0)return false;
    __try {
        unsigned type=*((unsigned char*)ent+0x50)&7;
        if(type!=1 && type!=5)return false; // buildings/dummies only
        unsigned id=*(unsigned short*)((char*)ent+0x5C);
        void** table=*(void***)0x40B824;int count=*(int*)0x40B818;
        if(!table || count<=0 || count>65536 || id>=(unsigned)count)return false;
        char* mi=(char*)table[id];if(!mi)return false;
        char* col=*(char**)(mi+0x1C);if(!col)return false;
        const float* local=(float*)col;float radius=local[3];
        const char* e=(const char*)ent;
        float world[3]={};
        for(int i=0;i<3;++i)world[i]=*(float*)(e+0x34+4*i)
            +local[0]*(*(float*)(e+4+4*i))+local[1]*(*(float*)(e+0x14+4*i))+local[2]*(*(float*)(e+0x24+4*i));
        const float* m=(float*)0x7E4EA8;const float* n=(float*)0x7E4F40;
        float v[3];
        for(int i=0;i<3;++i){
            float len2=m[i]*m[i]+m[4+i]*m[4+i]+m[8+i]*m[8+i];
            if(!_finite(len2)||fabsf(len2-1.f)>.02f)return false;
            v[i]=world[0]*m[i]+world[1]*m[4+i]+world[2]*m[8+i]+m[12+i];
            if(!_finite(v[i]))return false;
        }
        if(!_finite(radius)||radius<0)return false;
        const float nearZ=*(float*)0x978534,farZ=*(float*)0xA10678;
        if(!_finite(nearZ)||!_finite(farZ)||farZ<=nearZ)return false;
        for(int i=2;i<4;++i){float len2=n[i*3+1]*n[i*3+1]+n[i*3+2]*n[i*3+2];
            if(!_finite(len2)||fabsf(len2-1.f)>.02f||n[i*3+1]>=0)return false;}
        const bool result=nocullPerfBaseline
            ? widefrustum::sphere(v[0],v[1],v[2],radius,nearZ,farZ,n[7],n[8],n[10],n[11],buildingFrustumDegrees*.00872664626f)
            : widefrustum::sphere(v[0],v[1],v[2],radius,nearZ,farZ,n[7],n[8],n[10],n[11],buildingFrustumPlane);
        if(result)++wideFrustumAccepted;
        return result;
    } __except(EXCEPTION_EXECUTE_HANDLER){return false;}
}

#endif
