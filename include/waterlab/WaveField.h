#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <remixapi/water_gpu_simulation.h>

namespace waterlab {
class WaveField {
public:
  static constexpr int size = 61;
  float spacing = 0.9f;
  float extent = (size - 1) * spacing;
  float center = extent * 0.5f;
  bool circular = false;
  static constexpr int tiles = (size - 1) / 15;
  static constexpr float step = 1.0f / 120.0f;
  static constexpr float speed = 3.0f;
  float propagationSpeed = speed, dampingRate = 0.65f;
  float maxHeight = 0.75f;
  std::array<float, size * size> height{}, velocity{};
  std::array<bool, size * size> wet = [] { std::array<bool,size*size> a; a.fill(true); return a; }();
  std::array<float, size * size> fade{};

  // GPU mode records input events only. Height/velocity remain a reset seed.
  // No per-cell numerical integration or GPU readback occurs in the plugin.
  bool gpuRecording = false;
  uint32_t gpuResetSerial = 0, gpuImpulseCount = 0, gpuSteps = 0;
  float gpuStepSeconds = step;
  std::array<remixapi::water::simulation::Impulse, 512> gpuImpulses{};
  void setGpuRecording(bool enabled) {
    if (gpuRecording == enabled) return;
    gpuRecording = enabled;
    if (!enabled) { reset(); } // No readback: deterministically reset transient ripples.
    else { ++gpuResetSerial; gpuImpulseCount = gpuSteps = 0; }
  }
  void clearGpuEvents() { gpuImpulseCount = gpuSteps = 0; }
  void setRadius(float radius) {
    if (!std::isfinite(radius)) return;
    center = std::clamp(radius, 16.0f, 96.0f);
    extent = center * 2;
    spacing = extent / (size - 1);
    circular = true;
    reset();
    for (int y=0;y<size;++y) for (int x=0;x<size;++x) {
      const float dx=x*spacing-center,dy=y*spacing-center;
      const float distance=std::sqrt(dx*dx+dy*dy);
      const float a=std::clamp((center-distance)/(center/3),0.0f,1.0f);
      fade[y*size+x]=a*a*(3-2*a);
      setWet(x,y,distance<center);
    }
  }
  bool contains(float x,float y) const {
    if (!circular) return x>=0&&y>=0&&x<=extent&&y<=extent;
    const float dx=x-center,dy=y-center;
    return dx*dx+dy*dy<center*center;
  }

  void reset() { height.fill(0); velocity.fill(0); accumulator = 0; ++gpuResetSerial; clearGpuEvents(); }
  float at(int x, int y) const {
    return height[std::clamp(y, 0, size - 1) * size + std::clamp(x, 0, size - 1)];
  }
  void shift(int dx, int dy) {
    // Keep queued events world anchored when a non-blocking IPC publication is deferred.
    for (uint32_t i=0;i<gpuImpulseCount;++i) {
      auto& e=gpuImpulses[i]; e.x-=dx*spacing; e.y-=dy*spacing;
      e.minX=uint32_t(std::clamp(int(e.minX)-dx,1,size-2));
      e.maxX=uint32_t(std::clamp(int(e.maxX)-dx,1,size-2));
      e.minY=uint32_t(std::clamp(int(e.minY)-dy,1,size-2));
      e.maxY=uint32_t(std::clamp(int(e.maxY)-dy,1,size-2));
    }
    if (gpuRecording) return;
    auto oldHeight=height, oldVelocity=velocity;
    height.fill(0);velocity.fill(0);
    for(int y=1;y<size-1;++y)for(int x=1;x<size-1;++x){
      const int ox=x+dx,oy=y+dy;
      if(ox>0&&ox<size-1&&oy>0&&oy<size-1){
        height[y*size+x]=oldHeight[oy*size+ox];
        velocity[y*size+x]=oldVelocity[oy*size+ox];
      }
    }
  }
  void setWet(int x,int y,bool value) {
    const int k=y*size+x;wet[k]=value;
    if(!value){height[k]=0;velocity[k]=0;}
  }
  void impulse(float x, float y, float radius, float strength) {
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(radius) || !std::isfinite(strength)) return;
    const float requestedRadius = std::clamp(radius, 0.01f, 6.0f);
    radius = std::clamp(requestedRadius, spacing, 6.0f);
    strength = std::clamp(strength, -8.0f, 8.0f);
    // A coarse grid broadens the impulse; don't amplify displacement with it.
    strength *= requestedRadius / radius;
    // The Gaussian tail outside four radii is negligible; bound work per contact.
    const int x0=int(std::clamp(std::floor((x-4*radius)/spacing),1.0f,float(size-2)));
    const int x1=int(std::clamp(std::ceil((x+4*radius)/spacing),1.0f,float(size-2)));
    const int y0=int(std::clamp(std::floor((y-4*radius)/spacing),1.0f,float(size-2)));
    const int y1=int(std::clamp(std::ceil((y+4*radius)/spacing),1.0f,float(size-2)));
    if (gpuRecording) {
      if (gpuImpulseCount < gpuImpulses.size())
        gpuImpulses[gpuImpulseCount++] = {x,y,radius,strength,
          uint32_t(x0),uint32_t(y0),uint32_t(x1),uint32_t(y1)};
      return;
    }
    for (int j = y0; j <= y1; ++j) {
      for (int i = x0; i <= x1; ++i) {
        if(!wet[j*size+i])continue;
        const float dx = i * spacing - x, dy = j * spacing - y;
        const float q = (dx * dx + dy * dy) / (radius * radius);
        // A zero-volume radial impulse creates a depression and surrounding ridge.
        velocity[j * size + i] += strength * (1.0f - 0.5f * q) * std::exp(-0.5f * q);
      }
    }
  }
  void advance(float seconds, float solverStep = step) {
    if (!std::isfinite(seconds) || seconds <= 0) return;
    solverStep=std::clamp(solverStep,step,1.0f/30.0f);
    const float waveSpeed=std::clamp(propagationSpeed,1.0f,8.0f);
    accumulator += std::min(seconds, 0.1f);
    int steps = 0;
    while (accumulator + 1e-7f >= solverStep && steps++ < 12) {
      if (gpuRecording) {
        gpuStepSeconds = solverStep;
        gpuSteps = std::min(gpuSteps + 1, 12u);
        accumulator -= solverStep;
        continue;
      }
      for (int y = 1; y < size - 1; ++y) {
        for (int x = 1; x < size - 1; ++x) {
          const int k = y * size + x;
          if(!wet[k])continue;
          const float lap = (height[k - 1] + height[k + 1] + height[k - size] + height[k + size] - 4 * height[k]) / (spacing * spacing);
          const int edge = std::min({x, y, size - 1 - x, size - 1 - y});
          const float edgeLoss = circular ? 1.0f-fade[k] : std::max(0.0f, 1.0f - edge / 5.0f);
          const float damping = std::clamp(dampingRate,0.05f,3.0f) + 6.0f * edgeLoss;
          velocity[k] = (velocity[k] + waveSpeed * waveSpeed * lap * solverStep) * std::exp(-damping * solverStep);
        }
      }
      const float limit = std::isfinite(maxHeight) ? std::clamp(maxHeight, 0.05f, 3.0f) : 0.75f;
      for (int k = 0; k < size * size; ++k) {
        const float next = height[k] + velocity[k] * solverStep;
        height[k] = std::clamp(next, -limit, limit);
        // Dissipate outward motion at the bound instead of storing more energy.
        if ((next >= limit && velocity[k] > 0) || (next <= -limit && velocity[k] < 0)) velocity[k] = 0;
      }
      accumulator -= solverStep;
    }
  }
private:
  float accumulator = 0;
};
}
