#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace waterlab {

enum class WeaponWaterEvent : uint8_t { Bullet, Projectile, Explosion };

struct WeaponSpray {
  float x=0,y=0,z=0;
  float gain=0;
  WeaponWaterEvent kind=WeaponWaterEvent::Bullet;
  uint8_t slot=0;
};

// Six bullet splashes, three entries, and three explosions. Small arms
// cannot overrun the slots reserved for larger effects.
inline constexpr size_t kWeaponSprayCount=12;
size_t takeWeaponSprays(std::array<WeaponSpray,kWeaponSprayCount>& sprays);
bool boatSternWashSurface(float x,float y,float z,float& level);

}
