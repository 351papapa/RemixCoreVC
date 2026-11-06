#define NOMINMAX
#include "lighting/LocalStarburst.h"
#include "lighting/LensFlareProfile.h"
#include "rendering/Original2DFXSize.h"
#include <limits>
#include <cassert>
#include <cstdio>

using namespace coronaboard;

static remixapi_LocalStarburstSource bulb(StarKind kind, uint64_t id, float x, float strength) {
    return {{x, 2, 4}, 0.66f, {1, 0.5f, 0.25f}, strength, 1.f, static_cast<uint32_t>(kind), id};
}

int main() {
    const float angular = 0.66f;
    assert(StarScreenFraction(StarKind::StreetSpot, StarDiskRadius(.4f, .4f), angular) == .4f * angular);
    assert(StarScreenFraction(StarKind::Headlight, 0.f, angular) == angular);
    assert(StarScreenFraction(StarKind::TailLight, .05f, angular) == .2f * angular);
    assert(StarScreenFraction(StarKind::TailLight, .10f, angular) == .4f * angular);
    assert(StarScreenFraction(StarKind::TailLight, .25f, angular) == angular);
    assert(StarScreenFraction(StarKind::TailLight, 1e30f, angular) == angular);
    assert(StarScreenFraction(StarKind::TailLight, 0.f, angular) == 0.f);
    assert(StarScreenFraction(StarKind::Point, .05f, angular) == .05f * angular);
    assert(StarScreenFraction(StarKind::Point, 1e30f, angular) == angular);
    assert(!StarScreenFraction(StarKind::Point, std::numeric_limits<float>::infinity(), angular));
    assert(!StarScreenFraction(StarKind::Point, std::numeric_limits<float>::quiet_NaN(), angular));
    assert(!StarDiskRadius(-1.f,-1.f));
    const auto nearEmitter = original2dfx::Convert(2.f, 0.f, .15f, .05f, .02f, 0.f, true, 10.f, 20.f, 2.f);
    const auto farEmitter = original2dfx::Convert(2.f, 0.f, .15f, .05f, .02f, 100.f, true, 10.f, 20.f, 2.f);
    assert(farEmitter.radius == 2.f * nearEmitter.radius && farEmitter.baseRadius == nearEmitter.baseRadius);
    for (auto group : {"lamppost1", "lamppost2", "lamppost3", "mlamppost", "lampost_coast",
                       "STREETLAMP1", "Streetlamp2", "doublestreetlght1"}) {
        assert(StreetLampGroup(group));
        assert(CityStarKind(false, true, StreetLampGroup(group)) == StarKind::StreetSpot);
        assert(CityStarKind(true, true, StreetLampGroup(group)) == StarKind::Rectangle);
    }
    for (auto group : {"", "BillBd1", "sub_floodlite", "hotshad1", "Streetlamp10", "fakeStreetlamp2"}) {
        assert(!StreetLampGroup(group));
        assert(CityStarKind(false, true, StreetLampGroup(group)) == StarKind::OtherSpot);
        assert(CityStarKind(false, false, StreetLampGroup(group)) == StarKind::Point);
        assert(CityStarKind(true, false, StreetLampGroup(group)) == StarKind::Rectangle);
    }
    assert(VehicleFlareSourceOn(VehicleBulbForId(5101), true, false, false, false));
    assert(!VehicleFlareSourceOn(VehicleBulbForId(5101), false, true, true, true));
    assert(VehicleFlareSourceOn(VehicleBulbForId(110000), false, true, false, false));
    assert(VehicleBulbForId(5120) == VehicleBulb::Brake && VehicleBulbForId(130000) == VehicleBulb::Reverse);
    for (unsigned id : {58000u, 59003u, 140000u, 150003u}) {
        assert(VehicleBulbForId(id) == VehicleBulb::FrontIndicator && !VehicleBulbFacesRear(VehicleBulbForId(id)));
        assert(VehicleFlareSourceOn(VehicleBulbForId(id), false, false, false, false));
    }
    for (unsigned id : {60000u, 61003u, 160000u, 170003u}) {
        assert(VehicleBulbForId(id) == VehicleBulb::RearIndicator && VehicleBulbFacesRear(VehicleBulbForId(id)));
    }
    for (unsigned id : {5210u, 5300u, 9009u, 57000u, 62000u, 180000u})
        assert(!VehicleFlareSourceOn(VehicleBulbForId(id), true, true, true, true));
    assert(LensFlareDistanceGain(0.5f, 1, 4, 50, 120) == 0);
    assert(LensFlareDistanceGain(25.f, 1, 4, 50, 120) == 1);
    assert(LensFlareDistanceGain(121.f, 1, 4, 50, 120) == 0);

    StarBatch<3> batch;
    batch.add(bulb(StarKind::StreetSpot, 50, 1, .5f));
    batch.add(bulb(StarKind::StreetSpot, 60, 1.01f, .75f));
    assert(batch.count == 1 && batch.records[0].sourceId == 60);
    batch.add(bulb(StarKind::Headlight, 9, 1, .4f));
    batch.add(bulb(StarKind::Headlight, 10, 1.01f, .3f));
    assert(batch.count == 3 && batch.duplicates == 1);
    batch.add(bulb(StarKind::Headlight, 9, 1.5f, .6f));
    assert(batch.records[1].position[0] == 1.5f);
    batch.add(bulb(StarKind::TailLight, 20, -2, .5f));
    batch.add(bulb(StarKind::Point, 21, -5, .1f));
    assert(batch.duplicates == 2 && batch.overflow == 2 && batch.records[2].sourceId == 20);
    assert(remixapi::starbursts::valid(1, sizeof(batch.records[0]), 3, batch.records));
    assert(remixapi::starbursts::valid(1, sizeof(batch.records[0]), 0, nullptr));
    assert(batch.records[2].color[0] == 1.f && batch.records[2].color[1] == 0.5f);
    std::puts("PASS fixture/point/rect/unknown, vehicle state, fades, per-bulb identity, overlapping sources, capacity and wire validation");
}
