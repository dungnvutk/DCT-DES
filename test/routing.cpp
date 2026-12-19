#include "engine.hpp"

#include <cmath>
#include <iostream>
#include <stdexcept>

using namespace dts;

namespace {
void check(bool condition,const char* detail) {
    if (!condition) throw std::runtime_error(detail);
}

void routeTests() {
    const auto bent=roadRoutes({{{0,0},{0,400},{400,400}}},0.01,{{399,399}},{{1,0}});
    check(bent[0][0].has_value(),"Expected a route around the bend");
    check(std::abs(bent[0][0]->km-8.01)<1e-8,"Road distance dropped the bend");
    check(bent[0][0]->points.size()==5,"The road path lost its geometry");
    const auto junction=roadRoutes({{{0,0},{100,0}},{{25,0},{25,100}},{{75,-100},{75,100}}},
                                   0.01,{{100,0}},{{25,100},{75,100},{130,0}});
    check(junction[0][0].has_value(),"Endpoint T junction did not connect");
    check(!junction[0][1] && !junction[0][2],"Crossing or out-of-range marker was reachable");
    const auto same=roadRoutes({{{0,0},{100,0}}},0.01,{{55,0}},{{45,0}});
    check(std::abs(same[0][0]->km-0.1)<1e-8,"Two markers on one road took an unnecessary detour");
    // A reusable topology must not retain marker splits between queries.
    const std::vector<Line> roads{{{0,0},{0,100}},{{0,50},{100,50}},{{100,50},{100,100}}};
    const RoadNetwork reused(roads);
    const auto first=reused.routes(.01,{{0,10},{100,100}},{{50,50},{0,50},{0,50},{200,200}});
    check(first[0][0]&&std::abs(first[0][0]->km-.9)<1e-10,"Indexed vertical T junction failed");
    check(first[0][1]&&first[0][2]&&first[0][1]->points==first[0][2]->points,"Duplicate target mismatch");
    check(!first[0][3],"Out-of-range target was reachable");
    const auto again=reused.routes(.01,{{0,20}},{{25,50}});
    const auto fresh=roadRoutes(roads,.01,{{0,20}},{{25,50}});
    check(again[0][0]&&fresh[0][0]&&again[0][0]->km==fresh[0][0]->km&&again[0][0]->points==fresh[0][0]->points,"Reusable topology leaked marker splits");
    // The spatial index must resolve equal-distance snaps by original edge ID,
    // even when the equal candidates reside in different BVH leaves.
    std::vector<Line> parallel{{{0,0},{100,0}},{{0,2},{100,2}}};
    for(int i=0;i<24;++i)parallel.push_back({{200.+i*10,0},{200.+i*10,2}});
    const RoadNetwork indexed(parallel);
    auto tie=indexed.routes(.01,{{0,0},{0,2}},{{50,1}});
    check(tie[0][0]&&!tie[1][0],"Equidistant snap did not preserve original road priority");
    // Two distinct new marker nodes on one weighted edge, plus duplicate
    // fractions, must use exact route geometry and segment travel times.
    const RoadNetwork weighted({{{0,0},{100,0}},{{100,0},{100,100}}},{20,40});
    auto weightedSplit=weighted.routes(.01,{{50,1},{75,0}},{{25,0},{25,1},{100,50}});
    const auto& w=weightedSplit[0][0];
    check(w&&std::abs(w->km-.26)<1e-12&&std::abs(w->travelMinutes-(.25*60/20+.01*60/35))<1e-12,"Weighted split time or distance changed");
    check(w->points==Line{{25,0},{50,0},{50,1}}&&w->segmentMinutes.size()==2,"Weighted split geometry changed");
    check(weightedSplit[1][2]&&std::abs(weightedSplit[1][2]->travelMinutes-(.25*60/20+.5*60/40))<1e-12,"Multi-edge overlay lost segment speeds");
    auto noSplits=weighted.routes(.01,{{0,0}},{{100,100}});
    check(noSplits[0][0]&&std::abs(noSplits[0][0]->travelMinutes-4.5)<1e-12,"Query-local overlay leaked into base graph");
    const RoadNetwork oneWay({{{0,0},{100,0}}},{20},{1});
    auto forward=oneWay.routes(.01,{{80,0}},{{20,0}});
    auto reverse=oneWay.routes(.01,{{20,0}},{{80,0}});
    check(forward[0][0]&&std::abs(forward[0][0]->travelMinutes-1.8)<1e-10&&!reverse[0][0],"Directed marker overlay allowed reverse traversal");
    const RoadNetwork opposite({{{0,0},{100,0}},{{100,0},{0,0}}},{20,20},{1,1});
    check(opposite.routes(.01,{{20,0}},{{80,0}})[0][0].has_value(),"Opposite one-way lanes did not combine");
    auto imported=importOsmXml(R"(<osm><node id="1" lat="36" lon="-121"/><node id="2" lat="36.01" lon="-121"/><way id="5"><nd ref="1"/><nd ref="2"/><tag k="highway" v="primary"/><tag k="oneway" v="-1"/></way></osm>)");
    check(array(required(imported,"road_directions"))[0].get<double>()==-1,"OSM reverse direction metadata dropped");
    const auto empty=roadRoutes({},0.01,{{55,0}},{{45,0}});
    check(!empty[0][0],"An empty network produced a route");
}

void scenarioTest() {
    const auto map=importMap(parse(R"({"type":"FeatureCollection","features":[
      {"type":"Feature","properties":{"layer":"road"},"geometry":{"type":"LineString","coordinates":[[0,0],[0,0.03],[0.03,0.03]]}},
      {"type":"Feature","properties":{"layer":"road"},"geometry":{"type":"LineString","coordinates":[[0.05,0],[0.06,0]]}},
      {"type":"Feature","properties":{"waterway":"river"},"geometry":{"type":"LineString","coordinates":[[0,0],[0.03,0.03]]}}
    ]})"));
    const auto& roads=array(required(map,"roads"));
    check(roads.size()==2,"Waterway was included in the routing data");
    const auto task=Json(Object{
        {"map",map},{"curve",Json(1.0)},{"method",Json(std::string("All"))},
        {"ccps",Json(Array{
            Json(Object{{"position",array(roads[0]).front()},{"immediate",Json(1.0)},{"delayed",Json(1.0)}}),
            Json(Object{{"position",array(roads[1]).front()},{"immediate",Json(1.0)},{"delayed",Json(0.0)}})
        })},
        {"hospitals",Json(Array{
            Json(Object{{"position",array(roads[0]).back()},{"ambulances",Json(1.0)},{"capacity",Json(3.0)}})
        })}
    });
    auto directional=parse(R"({"map":{"scale":0.1,"roads":[[[0,0],[10,0]],[[10,0],[10,10],[0,0]]],"road_directions":[1,1]},"horizon":10,"curve":2,"ccps":[{"position":[10,0],"immediate":1,"delayed":0}],"hospitals":[{"position":[0,0],"ambulances":1,"capacity":1}],"method":"All"})");
    auto dr=runScenario(directional);
    check(required(dr,"errors").get<Object>().empty(),"Directed static dispatch failed");
    for(const auto& [method,row]:required(dr,"results").get<Object>()){
        auto& trips=array(required(row,"trips"));check(trips.size()==1,"Directed static dispatch missed patient");
        check(array(trips[0])[4].get<double>()==2&&array(trips[0])[5].get<double>()==7,"Static inbound and outbound travel not separated");
    }
    const auto result=runScenario(parse(task.serialize()));
    check(required(result,"unreachable").get<double>()==1,"Unreachable pair was not reported");
    check(required(result,"errors").get<Object>().empty(),"A method failed");
    const auto& results=required(result,"results");
    auto capacityTask=task;
    capacityTask.get<Object>()["ambulance_capacity"]=Json(3.0);
    capacityTask.get<Object>()["method"]=Json("DCT");
    const auto capacityResult=runScenario(capacityTask);
    check(required(required(required(capacityResult,"results"),"DCT"),"trips")==required(required(results,"DCT"),"trips"),"Saved capacity changed the single-patient DCT schedule");
    for (const auto* method : Methods) {
        const auto& trips=array(required(required(results,method),"trips"));
        check(trips.size()==2,"A method wrongly served the unreachable site");
        for (const auto& trip : trips) check(array(trip)[1].get<double>()==0,"Dispatched to an unreachable site");
    }
}

}

int main() {
    try {
        routeTests();
        scenarioTest();
        bool rejected=false;
        try { parse("{\"broken\":"); }
        catch (const std::runtime_error&) { rejected=true; }
        check(rejected,"Malformed JSON was accepted");
        std::cout<<"Routing, GeoJSON, and all five dispatch methods passed.\n";
    } catch (const std::exception& error) {
        std::cerr<<error.what()<<'\n';
        return 1;
    }
}

