#include "OffscreenSectorFeed.h"
#include <cstdio>
#include <cstdlib>
#include <initializer_list>

namespace {
unsigned checks = 0;

void expect(bool condition, const char* label) {
    ++checks;
    if (!condition) {
        std::fprintf(stderr, "Failed: %s\n", label);
        std::exit(1);
    }
}

struct Entity {
    int object{}, atomic{}, geometry{};
    unsigned model = 42;
    float matrix[16]{};

    void visit(sectorfeed::History& h, unsigned frame, unsigned epoch = 1) const {
        h.visit(&object, &atomic, &geometry, model, matrix, epoch, frame);
    }
};

void testSpatialGroups() {
    using namespace sectorfeed;
    unsigned counts[groupCount]{};
    for (int y = 0; y != 80; ++y) {
        unsigned row = 0;
        for (int x = 0; x != 80; ++x) {
            const unsigned index = group(x, y);
            expect(index < groupCount, "Valid phase for every VC sector");
            ++counts[index];
            row |= 1u << index;
        }
        expect(row == 255, "Each row covers all eight phases");
    }
    for (unsigned count : counts)
        expect(count == 800, "Eight balanced groups across the world grid");
}

void testWarmupAndPeriodicRefresh() {
    using namespace sectorfeed;
    Entity entity;
    History history;
    entity.visit(history, 16);
    history.record(16, false);
    expect(!history.ready(16), "A rejected scan cannot prime retention");
    history.record(16, true);
    entity.visit(history, 16);
    history.record(16, true);
    expect(!history.ready(16), "Two calls on one source frame count once");
    entity.visit(history, 17);
    history.record(17, true);
    expect(history.ready(17), "Two consecutive accepted source frames prime retention");

    const unsigned wanted = group(23, 31);
    unsigned feeds = 0;
    for (unsigned frame = 18; frame < 98; ++frame) {
        entity.visit(history, frame);
        expect(history.ready(frame), "Stable entity stays eligible between refreshes");
        if (frame % groupCount == wanted) {
            ++feeds;
            history.record(frame, true);
        }
    }
    expect(feeds == 10, "Exactly one refresh each eight-frame cycle");
    history.record(97, false);
    expect(!history.ready(97), "Rejected refresh revokes retention");
}

void testIdentityAndViewChanges() {
    using namespace sectorfeed;
    Entity e, replacement;
    History h;
    unsigned frame = 10, epoch = 1;
    auto prime = [&] {
        e.visit(h, ++frame, epoch);
        h.record(frame, true);
        e.visit(h, ++frame, epoch);
        h.record(frame, true);
        expect(h.ready(frame), "Prime the active identity");
    };
    prime();
    e.matrix[0] = 0.6f;
    e.visit(h, ++frame, epoch);
    expect(!h.ready(frame), "Rotating a static invalidates previous geometry");
    prime();
    e.matrix[13] = 5.0f;
    e.visit(h, ++frame, epoch);
    expect(!h.ready(frame), "Repositioning invalidates previous geometry");
    prime();
    h.visit(&e.object, &e.atomic, &replacement.geometry, e.model, e.matrix, epoch, ++frame);
    expect(!h.ready(frame), "Replaced geometry on a reused atomic");
    prime();
    h.visit(&e.object, &replacement.atomic, &e.geometry, e.model, e.matrix, epoch, ++frame);
    expect(!h.ready(frame), "Reinstantiated atomic on the same entity");
    prime();
    h.visit(&replacement.object, &e.atomic, &e.geometry, e.model, e.matrix, epoch, ++frame);
    expect(!h.ready(frame), "Direct-mapped cache collision cannot lend history to another entity");
    prime();
    ++e.model;
    e.visit(h, ++frame, epoch);
    expect(!h.ready(frame), "Recycled pool slot with a different model");
    prime();
    e.visit(h, ++frame, ++epoch);
    expect(!h.ready(frame), "Area, teleport and camera cut reset the view epoch");
    prime();
    frame += 2;
    e.visit(h, frame, epoch);
    expect(!h.ready(frame), "Leaving and re-entering supplemental coverage requires new samples");
}

void testCounterWrapAndExpiry() {
    using namespace sectorfeed;
    History h;
    Entity e;
    e.visit(h, 0xFFFFFFFEu);
    h.record(0xFFFFFFFEu, true);
    e.visit(h, 0xFFFFFFFFu);
    h.record(0xFFFFFFFFu, true);
    e.visit(h, 0);
    expect(h.ready(0), "Stable history survives unsigned source-frame wrap");
    for (unsigned frame = 1; frame <= groupCount; ++frame) e.visit(h, frame);
    expect(!h.ready(groupCount), "More than eight frames without a refresh expires retention");
}

void testNativeModeAndFreshness() {
    using namespace sectorfeed;
    for (char overrideMode : {'0', '1', '2', 'x', '\0'})
        expect(nativeModeFor(0, true, overrideMode) == NativeMode::Off, "Master group switch always wins");
    expect(nativeModeFor(8, true, 0) == NativeMode::Reuse, "Default uses per-entity verified native reuse");
    expect(nativeModeFor(8, false, 0) == NativeMode::Off, "INI can disable native reuse independently");
    expect(nativeModeFor(8, true, '1') == NativeMode::Shadow, "Shadow selection for a diagnostic run");

    Entity e, other;
    History h;
    e.visit(h, 250);
    expect(!h.native.allows(NativeMode::Reuse, 250, 0, 1), "Requires a true native result for this identity");
    h.native.confirm(250);
    expect(!h.native.allows(NativeMode::Shadow, 250, 0, 1), "Shadow never substitutes a native result");
    expect(!h.native.allows(NativeMode::Reuse, 251, 2, 2), "Scheduled group must execute true visibility");
    expect(h.native.allows(NativeMode::Reuse, 257, 0, 1), "Off-phase bounded reuse for seven frames");
    expect(!h.native.allows(NativeMode::Reuse, 258, 0, 1), "Eighth frame cannot use stale proof");
    e.visit(h, 251, 2);
    expect(!h.native.valid, "New camera epoch clears native proof");
    h.native.confirm(251);
    h.visit(&other.object, &e.atomic, &e.geometry, e.model, e.matrix, 2, 252);
    expect(!h.native.valid, "Colliding slot never lends native proof to another entity");
    h.native.confirm(252);
    h.visit(&other.object, &e.atomic, &other.geometry, e.model, e.matrix, 2, 253);
    expect(!h.native.valid, "Changed geometry always requires a real native sample");
    h.native.confirm(253);
    h.record(253, false);
    expect(!h.native.valid, "A rejected native insertion clears earlier proof");
    h.native.confirm(0xFFFFFFFDu);
    expect(h.native.allows(NativeMode::Reuse, 4, 1, 2), "Seven-frame proof works through counter rollover");
    expect(!h.native.allows(NativeMode::Reuse, 5, 1, 2), "Wrapped eighth frame expires");
}

void testNativeScopeAndMeasurements() {
    using namespace sectorfeed;
    int first{}, second{};
    NativeContext outer{&first}, inner{&second};
    NativeScope scope;
    expect(scope.enter(&outer), "Live single-node scope");
    expect(!scope.enter(&inner), "Nested scan cannot replace outer token");
    ++scope.suspended;
    expect(!scope.consume(&first), "Recursive native scan of same owner cannot consume outer proof");
    --scope.suspended;
    expect(!scope.consume(&second), "Different entity never receives another entity's result");
    scope.leave(&inner);
    expect(scope.consume(&first) == &outer, "Exact live owner consumes once");
    expect(!scope.consume(&first), "Second setup cannot reuse the same token");
    scope.leave(&outer);
    expect(!scope.consume(&first), "Token is cleared at scan return");
    expect(scope.enter(&inner), "Following independent scan can enter");
    expect(!registeredOnce(34, 34, 3, 3), "No insertion is a failed prediction");
    expect(!registeredOnce(34, 36, 3, 3), "Two insertions are not one accepted entity");
    expect(!registeredOnce(34, 35, 2, 3), "Native scan-code mismatch is observable");
    expect(!registeredOnce(~0u, 0, 3, 3), "Invalid wrapping list size does not pass");
    expect(registeredOnce(1899, 1900, 3, 3), "Last allowed visible slot is measured normally");
    expect(nativeFlagsMatch(0x04001104u, 0x00001104u), "Only expected bOffscreen bit clears");
    expect(!nativeFlagsMatch(0x04001104u, 0x00001100u), "An unexpected visibility change is caught");
}
}

int main() {
    testSpatialGroups();
    testWarmupAndPeriodicRefresh();
    testIdentityAndViewChanges();
    testCounterWrapAndExpiry();
    testNativeModeAndFreshness();
    testNativeScopeAndMeasurements();
    std::printf("Passed %u offscreen sector feed checks\n", checks);
}
