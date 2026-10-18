#pragma once
#include <cstdint>

namespace pedfire {
struct Selection { unsigned count; unsigned nodes[12]; };
inline uint32_t next(uint32_t& seed) {
    seed=seed*1664525u+1013904223u;
    return seed;
}
inline Selection select(uint32_t seed) {
    // VC PedNode indices: upper arms, hands, thighs, feet, calves, forearms.
    // Explicit whitelist excludes torso/root, spine, pelvis, head and neck.
    Selection result{4u+(next(seed)>>16)%3u,{3,4,5,6,7,8,9,10,11,12,13,14}};
    for(unsigned i=0;i<result.count;++i) {
        const unsigned j=i+(next(seed)>>8)%(12-i);
        const unsigned tmp=result.nodes[i];result.nodes[i]=result.nodes[j];result.nodes[j]=tmp;
    }
    return result;
}
inline unsigned opposite(unsigned node) {
    // VC pairs: 3/4 arms, 5/6 hands, 7/8 thighs, 9/10 feet,
    // 11/12 calves (right first), 13/14 forearms.
    return (node&1u)?node+1:node-1;
}
inline float size(const Selection& selection,unsigned index) {
    const unsigned node=selection.nodes[index];
    for(unsigned i=0;i<index;++i) {
        if(selection.nodes[i]==opposite(node))
            return (.32f+.035f*float((selection.nodes[i]*7)%5))*.5f;
    }
    return .32f+.035f*float((node*7)%5);
}
}
