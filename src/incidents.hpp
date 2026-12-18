#pragma once
#include "engine.hpp"
#include <algorithm>
#include <map>
#include <set>
#include <stdexcept>

namespace dts::incidents {
// Sparse active restrictions; overlapping restrictions use the lowest
// speed fraction. Each distinct start has a matching timed restore.
struct Slowdowns {
    std::map<int,std::multiset<double>> active;
    double factor(int id)const{
        auto i=active.find(id);return i==active.end()?1.:*i->second.begin();
    }
    void change(int id,double fraction,bool add){
        if(add)active[id].insert(fraction);
        else if(auto i=active.find(id);i!=active.end()){
            auto at=i->second.find(fraction);if(at!=i->second.end())i->second.erase(at);
            if(i->second.empty())active.erase(i);
        }
    }
    Json json()const{Array out;for(const auto& [id,s]:active)out.emplace_back(Array{Json(double(id+1)),Json(*s.begin())});return Json(std::move(out));}
};
inline int id(const Json& e,const char* key,int max){return integer(required(e,key),1,max)-1;}
inline void requireIndex(int i,size_t size,const char* what){
    if(i<0||size_t(i)>=size)throw std::runtime_error(std::string(what)+" ID must exist at the incident time");
}
inline Point location(const Json& e){return point(required(e,"position"),Width,Height);}
inline double duration(const Json& e,double max=1440){return number(required(e,"duration"),1e-6,max);}
inline bool ambulanceTarget(const std::string& k){return k=="failure"||k=="fuel"||k=="transfer";}
inline bool researchOnly(const std::string& k){return k=="capacity"||k=="resources";}
}
