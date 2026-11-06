#pragma once
#include <algorithm>
#include <cmath>
namespace original2dfx {
enum class Kind { None, Corona, Point };
struct Size { Kind kind; float radius; float baseRadius = 0.f; };
inline Size Convert(float corona,float point,float coronaScale,float coronaMin,float pointScale,
    float distance,bool grow,float start,float end,float maximum) {
    Size result{Kind::None,0};
    if(std::isfinite(corona)&&corona>0.01f)
        result={Kind::Corona,std::max(corona*coronaScale,coronaMin)};
    else if(std::isfinite(point)&&point>0)
        result={Kind::Point,std::max(point*pointScale,0.05f)};
    result.baseRadius=result.radius;
    if(grow&&end>start&&maximum>=1&&std::isfinite(distance)){
        auto t=std::max(0.f,std::min(1.f,(distance-start)/(end-start)));
        result.radius*=1.f+t*(maximum-1.f);
    }
    return result;
}
}
