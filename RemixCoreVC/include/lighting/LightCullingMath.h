#pragma once
#include <cmath>
#include <cstdint>

namespace citycull {
struct Vec { float x, y, z; };
inline float dot(Vec a, Vec b) { return a.x*b.x + a.y*b.y + a.z*b.z; }
inline Vec cross(Vec a, Vec b) { return {a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x}; }
struct Camera {
    Vec origin;
    float matrix[16];
    Vec normals[4];
};
inline bool invertAffine(const float* in, float* out) {
    const Vec a={in[0],in[1],in[2]},b={in[4],in[5],in[6]},c={in[8],in[9],in[10]};
    const Vec x=cross(b,c),y=cross(c,a),z=cross(a,b);
    const float det=dot(a,x);
    if (!std::isfinite(det) || std::fabs(det)<1.e-6f) return false;
    for (int i=0;i<16;++i) out[i]=0;
    out[0]=x.x/det; out[1]=y.x/det; out[2]=z.x/det;
    out[4]=x.y/det; out[5]=y.y/det; out[6]=z.y/det;
    out[8]=x.z/det; out[9]=y.z/det; out[10]=z.z/det;
    for (int i=0;i<3;++i) out[12+i]=-(in[12]*out[i]+in[13]*out[4+i]+in[14]*out[8+i]);
    return true;
}
// VC's RenderWare view matrix maps camera X/Y into raster coordinates:
// (0.5 * depth - x / (2 * viewWindow.x),
//  0.5 * depth - z / (2 * viewWindow.y), depth).
// Undo that mapping before using GTA's forward-Y frustum planes.
inline void decodeRenderWareView(const float* in,float wx,float wy,float* out) {
    for (int row=0;row<4;++row) {
        const float x=in[row*4],y=in[row*4+1],depth=in[row*4+2];
        out[row*4]=(depth-2.f*x)*wx;
        out[row*4+1]=depth;
        out[row*4+2]=(depth-2.f*y)*wy;
        out[row*4+3]=row==3 ? 1.f : 0.f;
    }
}
inline bool resolveOrigin(Camera& cam) {
    const float* m=cam.matrix;
    const Vec a={m[0],m[1],m[2]},b={m[4],m[5],m[6]},c={m[8],m[9],m[10]};
    const Vec bc=cross(b,c), ca=cross(c,a), ab=cross(a,b);
    const float det=dot(a,bc);
    if (!std::isfinite(det) || std::fabs(det)<1.e-6f) return false;
    const Vec t={-m[12],-m[13],-m[14]};
    cam.origin={dot(t,bc)/det,dot(t,ca)/det,dot(t,ab)/det};
    return std::isfinite(cam.origin.x) && std::isfinite(cam.origin.y) && std::isfinite(cam.origin.z);
}
struct Settings {
    bool enabled = true;
    bool diagnostics = true;
    float nearRadius = 300.f;
    float exitRadius = 350.f;
    float marginDegrees = 12.f;
    float exitMargin = 20.f;
    float sphereInfluence = 60.f;
    float diskInfluence = 100.f;
    float rectInfluence = 150.f;
    uint32_t graceMs = 250;
};
struct State {
    bool active = false;
    uint32_t lastInside = 0;
    uint32_t lastSeen = 0;
    bool occlusionPending = false;
    uint32_t firstBlocked = 0;
};
inline bool confirmedOcclusion(const State& s,uint32_t now,uint32_t holdMs) {
    return s.occlusionPending && uint32_t(now-s.firstBlocked)>=holdMs;
}
inline bool heldOcclusion(State& s, bool blocked, uint32_t now, uint32_t holdMs) {
    if (!blocked) { s.occlusionPending=false; return false; }
    if (!s.occlusionPending) { s.occlusionPending=true; s.firstBlocked=now; }
    return uint32_t(now-s.firstBlocked)>=holdMs;
}
enum class Decision { Near, Frustum, Grace, Rejected };

struct PreparedCamera {
    float forwardScale = 1.f;
    float invForwardScale = 1.f;
    float tanMargin = 0.f;
    float normalScale[4] = {1.f, 1.f, 1.f, 1.f};
};

inline PreparedCamera prepare(const Camera& cam, const Settings& cfg) {
    PreparedCamera p{};
    const float* m = cam.matrix;
    p.forwardScale = std::sqrt(m[1]*m[1]+m[5]*m[5]+m[9]*m[9]);
    p.invForwardScale = p.forwardScale > 0.f ? (1.f / p.forwardScale) : 0.f;
    p.tanMargin = std::tan(cfg.marginDegrees * 0.01745329252f);
    for (int i = 0; i < 4; ++i) {
        const Vec n = cam.normals[i];
        const Vec wn = {m[0]*n.x+m[1]*n.y+m[2]*n.z,
            m[4]*n.x+m[5]*n.y+m[6]*n.z,m[8]*n.x+m[9]*n.y+m[10]*n.z};
        p.normalScale[i] = std::sqrt(dot(wn, wn));
    }
    return p;
}

inline Decision selectPrepared(const Camera& cam, const PreparedCamera& prep, Vec p, float radius,
    const Settings& cfg, uint32_t now, State& state) {
    state.lastSeen = now;
    const float dx = p.x-cam.origin.x, dy = p.y-cam.origin.y;
    const float nearLimit = (state.active ? cfg.exitRadius : cfg.nearRadius) + radius;
    if (dx*dx + dy*dy <= nearLimit*nearLimit) {
        state.active = true; state.lastInside = now;
        return Decision::Near;
    }
    const float* m = cam.matrix;
    const float vy = p.x*m[1]+p.y*m[5]+p.z*m[9]+m[13];
    const float pad = state.active ? cfg.exitMargin : 0.f;
    bool inside = vy + (radius + pad)*prep.forwardScale >= 0.f;
    if (inside) {
        const Vec v = {p.x*m[0]+p.y*m[4]+p.z*m[8]+m[12], vy,
            p.x*m[2]+p.y*m[6]+p.z*m[10]+m[14]};
        const float forward = vy > 0.f ? vy*prep.invForwardScale : 0.f;
        const float extent = radius + pad + forward * prep.tanMargin;
        for (int i=0; inside && i<4; ++i) {
            inside = dot(cam.normals[i],v) <= extent * prep.normalScale[i];
        }
    }
    if (inside) {
        state.active = true; state.lastInside = now;
        return Decision::Frustum;
    }
    if (state.active && uint32_t(now-state.lastInside) <= cfg.graceMs)
        return Decision::Grace;
    state.active = false;
    return Decision::Rejected;
}

inline Decision select(const Camera& cam, Vec p, float radius, const Settings& cfg,
    uint32_t now, State& state) {
    return selectPrepared(cam, prepare(cam, cfg), p, radius, cfg, now, state);
}
}
