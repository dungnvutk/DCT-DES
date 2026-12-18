#include "engine.hpp"
#include <cmath>
#include <iostream>
#include <stdexcept>

using namespace dts;
void check(bool value,const char* error){if(!value)throw std::runtime_error(error);}
int main(){
  try{
    const auto xml=importOsmXml(R"(<osm><node id="1" lat="36" lon="-121"/><node id="2" lat="36.01" lon="-121"/><way id="10"><nd ref="1"/><nd ref="2"/><tag k="highway" v="primary"/></way><way id="11"><nd ref="1"/><nd ref="2"/><tag k="highway" v="footway"/></way></osm>)");
    check(array(required(xml,"roads")).size()==1,"XML includes non-drivable way");
    const auto inlineXml=importOsmXml(R"(<osm><way id="1"><nd ref="10" lon="-121" lat="36"/><nd ref="11" lon="-121" lat="36.01"/><tag k="highway" v="primary"/></way></osm>)");
    check(required(xml,"roads")==required(inlineXml,"roads"),"Inline geometry differs");
    bool rejected=false;try{importOsmXml("<osm><way><nd ref='4'/><tag k='highway' v='primary'/></way></osm>");}catch(...){rejected=true;}
    check(rejected,"Missing node accepted");
    const char* data=R"({"map":{"scale":0.1,"roads":[[[0,0],[10,0]],[[0,0],[0,10],[10,10],[10,0]]]},"horizon":30,"curve":3,"ccps":[{"position":[10,0],"immediate":1,"delayed":1}],"hospitals":[{"position":[0,0],"ambulances":1,"capacity":3}],"policy":"All","events":[{"kind":"close","time":0,"id":1,"duration":3},{"kind":"discover","time":2,"id":1,"injury":1,"immediate":1,"delayed":1},{"kind":"failure","time":4,"id":1,"duration":2}]})";
    auto scenario=parse(data);auto results=runDynamic(scenario);
    for(auto name:{"Greedy Survival","Advanced DCT","Immediate-first"}){
        const auto& row=required(results,name);const auto& final=required(row,"final");
        const auto& probabilities=array(required(row,"probabilities"));
        check(probabilities.size()==4,"Discovered patients missing");
        check(required(final,"admitted").get<double>()==3,"Unexpected admission count");
        double sum=0;int zero=0;for(auto& p:probabilities){sum+=p.get<double>();zero+=p.get<double>()==0;}
        check(zero==1,"Unadmitted patient not included at zero");
        check(std::abs(sum-required(final,"score").get<double>())<1e-9,"CDF values do not sum to survival score");
        scenario.get<Object>()["policy"]=Json(name);
        auto playback=runDynamic(scenario);
        check(array(required(required(playback,name),"frames")).size()==31,"Playback did not span horizon");
        check(required(required(playback,name),"probabilities")==required(row,"probabilities"),"Playback and comparison differ");
    }
    scenario.get<Object>()["horizon"]=Json(1.0);scenario.get<Object>()["events"]=Json(Array{});
    scenario.get<Object>()["policy"]=Json("All");
    auto shortRun=runDynamic(scenario);
    for(auto name:{"Greedy Survival","Advanced DCT","Immediate-first"})check(required(required(required(shortRun,name),"final"),"admitted").get<double>()==0,"Early horizon includes late admission");
    auto priority=parse(R"({"map":{"scale":0.1,"roads":[[[0,0],[10,0]]]},"horizon":4,"ccps":[{"position":[10,0],"immediate":1,"delayed":1}],"hospitals":[{"position":[0,0],"ambulances":1,"capacity":1}],"policy":"All","ambulance_capacity":3})");
    auto comparison=runDynamic(priority);
    const auto& pf=array(required(required(comparison,"Immediate-first"),"probabilities"));
    check(pf[0].get<double>()>0 && pf[1].get<double>()==0,"Immediate-first did not prioritize immediate patient or capacity affected trips");
    priority.get<Object>()["policy"]=Json("Immediate-first");
    auto playback=runDynamic(priority);
    const auto& frames=array(required(required(playback,"Immediate-first"),"frames"));
    check(string(required(array(required(frames[1],"vehicles"))[0],"phase"))=="pickup","Pickup phase missing");
    check(string(required(array(required(frames[2],"vehicles"))[0],"phase"))=="delivery","Delivery phase missing");
    check(string(required(array(required(frames[4],"vehicles"))[0],"phase"))=="idle","Idle phase missing");
    // Same-site/triage/injury grouping must retain the smallest patient ID.
    auto grouped=parse(R"({"map":{"scale":0.1,"roads":[[[0,0],[10,0]]]},"horizon":4,"curve":2,"ccps":[{"position":[10,0],"immediate":4,"delayed":0}],"hospitals":[{"position":[0,0],"ambulances":1,"capacity":1}],"policy":"All","events":[{"kind":"discover","time":0,"id":1,"injury":0,"immediate":2,"delayed":0}]})");
    auto groups=runDynamic(grouped);
    for(auto name:{"Greedy Survival","Immediate-first"}){
        const auto& ps=array(required(required(groups,name),"probabilities"));
        check(ps.size()==6&&ps[0].get<double>()>0,"Grouped dispatch did not preserve patient ID tie-break");
        for(size_t i=1;i<ps.size();++i)check(ps[i].get<double>()==0,"Grouped dispatch exceeded hospital capacity");
    }
    std::cout<<"OSM XML, dynamic incidents, all three policies, playback, CDF probabilities and horizon passed.\n";
  }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
