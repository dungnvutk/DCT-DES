#include "engine.hpp"
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <set>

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
    check(pf[0].get<double>()>0 && pf[1].get<double>()==0,"Immediate-first did not prioritize immediate patient when only one bed was available");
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
    // All three policies must load multiple passengers from one CCP, bounded by seats and beds.
    auto batch=parse(R"({"map":{"scale":0.1,"roads":[[[0,0],[10,0]],[[0,0],[0,10],[10,10],[10,0]]]},"horizon":4,"curve":2,"ccps":[{"position":[10,0],"immediate":2,"delayed":3}],"hospitals":[{"position":[0,0],"ambulances":1,"capacity":5}],"policy":"All"})");
    auto& b=batch.get<Object>();
    for(int cap:{1,2,3,4,6}){
        b["ambulance_capacity"]=Json(double(cap));
        auto all=runDynamic(batch);
        for(auto name:{"Greedy Survival","Advanced DCT","Immediate-first"}){
            auto& final=required(required(all,name),"final");
            check(required(final,"admitted").get<double>()==std::min(cap,5),"Batch seats or available beds not respected");
            check(required(final,"completed_trips").get<double>()==1,"Batch should complete exactly one trip");
            check(required(final,"fallbacks").get<double>()==0,"Unexpected batch MILP fallback");
        }
    }
    b["ambulance_capacity"]=Json(3.0);
    b.at("hospitals").get<Array>()[0].get<Object>()["capacity"]=Json(2.0);
    auto partial=runDynamic(batch);
    for(auto name:{"Greedy Survival","Advanced DCT","Immediate-first"}){
        check(required(required(required(partial,name),"final"),"admitted").get<double>()==2,"Partial trip did not respect hospital beds");
    }
    b.at("hospitals").get<Array>()[0].get<Object>()["capacity"]=Json(5.0);
    b["horizon"]=Json(30.0);
    b["events"]=parse(R"([{"kind":"failure","time":3,"id":1,"duration":3},{"kind":"close","time":4,"id":1,"duration":5},{"kind":"discover","time":6,"id":1,"injury":5,"immediate":1,"delayed":2}])");
    auto batchAll=runDynamic(batch);
    for(auto name:{"Greedy Survival","Advanced DCT","Immediate-first"}){
        b["policy"]=Json(name);auto single=runDynamic(batch);auto& row=required(single,name);
        auto& f=array(required(row,"frames"));
        auto& vehicle=array(required(f[3],"vehicles"))[0];
        check(required(vehicle,"failed").get<bool>()&&required(vehicle,"load").get<double>()==3,"Failed vehicle lost onboard patients");
        check(required(required(row,"final"),"admitted").get<double>()==5,"Batch not delivered after repair/closure");
        check(required(required(row,"final"),"fallbacks").get<double>()==0,"Unexpected incident replan fallback");
        check(required(row,"probabilities")==required(required(batchAll,name),"probabilities"),"Batch playback/CDF mismatch");
        for(auto& frame:f){
            std::set<double> ids;
            for(auto& v:array(required(frame,"vehicles"))){
                check(required(v,"load").get<double>()<=required(v,"assigned").get<double>()&&required(v,"assigned").get<double>()<=required(v,"capacity").get<double>(),"Vehicle exceeds seats");
                for(auto& id:array(required(v,"patient_ids")))check(ids.insert(id.get<double>()).second,"Patient assigned to multiple vehicles");
            }
        }
    }
    b["policy"]=Json("All");b["events"]=Json(Array{});b["horizon"]=Json(12.0);b["ambulance_capacity"]=Json(2.0);
    auto& h=b.at("hospitals").get<Array>()[0].get<Object>();h["ambulances"]=Json(4.0);h["capacity"]=Json(15.0);
    auto& c=b.at("ccps").get<Array>()[0].get<Object>();c["immediate"]=Json(10.0);c["delayed"]=Json(10.0);
    auto fleet=runDynamic(batch);
    for(auto name:{"Greedy Survival","Advanced DCT","Immediate-first"}){
        auto& f=required(required(fleet,name),"final");
        check(required(f,"admitted").get<double>()==15,"Multiple ambulances failed to use available beds");
        check(required(f,"completed_trips").get<double>()==8,"Fleet did not complete expected full and partial trips");
        check(required(f,"fallbacks").get<double>()==0,"Unexpected multi-vehicle MILP fallback");
    }
    b["horizon"]=Json(4.0);h["ambulances"]=Json(1.0);h["capacity"]=Json(5.0);
    auto experiment=runExperiments(Json(Object{{"project",batch},{"experiment",parse(R"({"mode":"legacy_dynamic","repetitions":1,"capacities":[1,3]})")}}));
    check(required(experiment,"completed").get<double>()==6,"Dynamic capacity sweep did not complete");
    for(auto& row:array(required(experiment,"runs"))){
        check(required(required(row,"metrics"),"arrived").get<double>()==required(row,"capacity").get<double>(),"Dynamic experiment ignored ambulance capacity");
    }
    std::cout<<"OSM XML, dynamic incidents, all three policies, playback, CDF probabilities, horizon, batches and capacity sweeps passed.\n";
  }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
