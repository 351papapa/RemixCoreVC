#pragma once
#include <algorithm>
#include <cstdint>
#include <vector>
namespace headlightmerge {
struct Candidate {
    uint64_t vehicle;
    unsigned id;
    bool right, eligible;
    float x,y,z;
};
inline std::vector<bool> Select(const std::vector<Candidate>& lights,float distance) {
    std::vector<bool> keep(lights.size(),false);
    std::vector<size_t> order;
    for(size_t i=0;i<lights.size();++i)if(lights[i].eligible)order.push_back(i);
    std::stable_sort(order.begin(),order.end(),[&](size_t a,size_t b){return lights[a].id<lights[b].id;});
    std::vector<size_t> selected;
    for(auto i:order){
        const auto& a=lights[i];bool overlap=false;
        for(auto j:selected){
            const auto& b=lights[j];
            if(a.vehicle!=b.vehicle || a.right!=b.right)continue;
            float x=a.x-b.x,y=a.y-b.y,z=a.z-b.z;
            if(distance>0 && x*x+y*y+z*z<=distance*distance){overlap=true;break;}
        }
        if(!overlap){keep[i]=true;selected.push_back(i);}
    }
    return keep;
}
}
