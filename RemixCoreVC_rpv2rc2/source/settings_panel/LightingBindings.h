#pragma once
#include <cstddef>
#include <variant>
namespace vc_lighting {
// The owner TU supplies pointers to the same native state read by its frame
// callback. Only the game-thread pump dereferences these pointers.
struct Control {
    const char* section;
    const char* key;
    const char* zh;
    const char* en;
    float fallback, low, high;
    std::variant<bool*,float*> field;
};
struct List {
    const Control* first;
    size_t count;
    template<size_t N> List(const Control (&items)[N]) : first(items), count(N) {}
};
List world();
List coronas();
List vehicles();
}
