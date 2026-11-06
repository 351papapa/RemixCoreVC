#include "VegetationControl.h"
#include <cassert>
#include <cstdio>
#include <limits>

int main() {
    using namespace vegetation_ipl::density;
    const auto names = tokens("  PALM ; tree\r\n ;palm, Bush  \n");
    assert(names.size() == 3);
    assert(canonical(" PALM ;tree\nBush,palm ") == "palm,tree,bush");
    assert(exempt("veg_Palm_large", names));
    assert(exempt("SM_TREE_01", names));
    assert(!exempt("grass_01", names));
    assert(!exempt("anything", tokens(",;\n \r")));
    assert(exempt("pine_tree_04", tokens("tree"))); // Substring, not a full-name comparison.
    assert(!visible(false, 1.0f, 0.0f, true));
    assert(visible(true, 0.0f, 0.75f, true));
    assert(!visible(true, 0.0f, 0.0f, false));
    assert(visible(true, 1.0f, 16777215.0f / 16777216.0f, false));
    assert(clamp(-5) == 0 && clamp(5) == 1);
    assert(clamp(std::numeric_limits<float>::quiet_NaN()) == 1);
    assert(clamp(std::numeric_limits<float>::infinity()) == 1);
    unsigned half = 0;
    for (unsigned i = 0; i < 10000; ++i) {
        float transform[] = {static_cast<float>(i), 20.0f, 30.0f, 1, 1, 1, 0, 0, 0, 1, 0};
        const float rank = sample("GRASS_01", transform, 11);
        assert(rank == sample("grass_01", transform, 11));
        assert(rank >= 0 && rank < 1);
        assert(visible(true, 1, rank, false));
        assert(!visible(true, 0, rank, false));
        bool alreadyVisible = false;
        for (unsigned percent = 0; percent <= 100; ++percent) {
            const bool selected = visible(true, percent / 100.0f, rank, false);
            assert(!alreadyVisible || selected); // Raising density never removes existing selections.
            alreadyVisible = selected;
        }
        half += visible(true, .5f, rank, false);
    }
    assert(half > 4600 && half < 5400);
    float zero[] = {0.0f}, negativeZero[] = {-0.0f};
    assert(sample("grass", zero, 1) == sample("grass", negativeZero, 1));
    std::printf("Vegetation density checks passed; 50%% retained %u / 10000 placements.\n", half);
}
