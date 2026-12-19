#pragma once
#include "engine.hpp"
#include "incidents.hpp"
#include <map>
#include <set>
#include <stdexcept>

namespace dts::research {
inline Json num(double n){return Json(n);}
inline Json xy(Point p){return Json(Array{num(p[0]),num(p[1])});}
inline const Json& obj(const Json& v){if(!v.is<Object>())throw std::runtime_error("Expected object");return v;}
inline double real(const Json& v,const char* key,double def,double lo,double hi){return v.contains(key)?number(required(v,key),lo,hi):def;}
inline int whole(const Json& v,const char* key,int def,int lo,int hi){return v.contains(key)?integer(required(v,key),lo,hi):def;}
inline bool flag(const Json& v,const char* key,bool def){if(!v.contains(key))return def;auto& x=required(v,key);if(!x.is<bool>())throw std::runtime_error(std::string(key)+" must be boolean");return x.get<bool>();}
inline std::string str(const Json& v,const char* key,const char* def){return v.contains(key)?string(required(v,key)):def;}
inline Json nullable(double x){return x<0?Json():num(x);}
inline const Json& settings(const Json& v){static const Json empty(Object{});return v.contains("research")?obj(required(v,"research")):empty;}
inline bool validPolicy(const std::string& s){return s=="Greedy Survival"||s=="Immediate-first"||s=="Earliest Arrival"||s=="Batch MILP"||s=="Advanced DCT (Lookahead)"||s=="Reinforcement Learning"||s=="Adaptive Rollout";}
// Shared standard comparison set; alternative policies remain selectable.
inline constexpr const char* comparisonPolicies[]={"Greedy Survival","Batch MILP","Advanced DCT (Lookahead)","Adaptive Rollout","Reinforcement Learning"};
inline constexpr const char* policies[]={"Greedy Survival","Immediate-first","Earliest Arrival","Batch MILP","Advanced DCT (Lookahead)","Reinforcement Learning","Adaptive Rollout"};

struct RoadMap {
    double scale, baseSpeed;
    std::vector<Line> segments;
    std::vector<double> speeds;
    std::vector<int> closed,directions;
    incidents::Slowdowns slowdowns;
    std::optional<RoadNetwork> network;
    std::map<std::pair<Point,Point>,std::optional<Route>> cache;
    RoadMap(const Json& project);
    void change(int id,int delta);
    void changeSpeed(int id,double fraction,bool add);
    const std::optional<Route>& route(Point from,Point to);
};
}
