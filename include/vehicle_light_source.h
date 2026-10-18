#pragma once
namespace vehsource {
// Select one source class per side. Preserve multiple lamps within that class.
// Mesh nodes are always local to their explicit side, never reflected.
template<class List,class Side,class Valid,class Emit>
void ForSide(const List& singles,const List& pairs,const List& meshes,bool right,
    Side side,Valid valid,Emit emit) {
    auto group=[&](const List& nodes,int kind) {
        bool found=false;
        for(unsigned i=0;i<nodes.size();++i) {
            auto f=nodes[i];if(!f)continue;
            bool mirror=kind==2,mesh=kind==3;
            if((kind==1 && side(f)!=right) || (kind==2 && side(f)==right))continue;
            if(!valid(f,mirror,mesh))continue;
            emit(f,mirror,mesh,i);found=true;
        }
        return found;
    };
    if(group(singles,0))return;
    if(group(pairs,1))return;
    if(group(pairs,2))return;
    group(meshes,3);
}
}
