#include "engine.hpp"
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <chrono>

using namespace dts;
namespace {
void check(bool v,const char* message){if(!v)throw std::runtime_error(message);}
double val(const Json& x,const char* k){return required(x,k).get<double>();}
const Json& metrics(const Json& r){return required(r,"metrics");}
Json n(double x){return Json(x);}
Json base(){return parse(R"({"map":{"scale":0.1,"roads":[[[0,0],[10,0]]],"road_types":["primary"]},"curve":2,"horizon":60,"ambulance_capacity":3,"ccps":[{"position":[10,0],"immediate":4,"delayed":2}],"hospitals":[{"position":[0,0],"ambulances":1,"capacity":2,"medical_teams":1,"operating_rooms":1}],"research":{"hospital_resources":true,"speed_kmh":60,"loading_minutes":0,"unloading_minutes":0,"triage_minutes":0,"treatment_minutes":2,"recovery_minutes":3},"policy":"Greedy Survival","playback":true})");}
Object& cfg(Json& p){return p.get<Object>().at("research").get<Object>();}
Json experiment(const Json& p){return Json(Object{{"project",p},{"experiment",parse(R"({"repetitions":3,"workers":2,"seed":7,"capacities":[1,3],"curves":[2],"policies":["Greedy Survival","Immediate-first"],"trajectory_step":15})")}});}
void routeTest(){
    std::vector<Line> roads{{{0,0},{10,0}},{{0,0},{0,10},{10,10},{10,0}}};
    auto legacy=roadRoutes(roads,.1,{{10,0}},{{0,0}});
    auto weighted=RoadNetwork(roads,{10,120}).routes(.1,{{10,0}},{{0,0}});
    check(legacy[0][0]&&std::abs(legacy[0][0]->km-1)<1e-9,"Legacy shortest-distance route changed");
    auto& r=*weighted[0][0];check(std::abs(r.km-3)<1e-9&&std::abs(r.travelMinutes-1.5)<1e-9,"Fastest route did not use road-class speed");
    check(r.segmentMinutes.size()+1==r.points.size(),"Route travel durations misaligned");
    auto map=importMap(parse(R"({"type":"Feature","properties":{"highway":"primary"},"geometry":{"type":"LineString","coordinates":[[-121,36],[-121.01,36]]}})"));
    check(string(array(required(map,"road_types"))[0])=="primary"&&map.contains("projection"),"Imported road metadata or projection missing");
}
void batchTest(){
    auto p=base();
    for(auto name:{"Greedy Survival","Immediate-first","Earliest Arrival","Batch MILP"}){
        p.get<Object>()["policy"]=Json(name);auto r=runResearch(p);auto& m=metrics(r);
        check(val(m,"arrived")==6&&val(m,"treated")==6,"Hospital beds not reused");
        check(val(m,"trips")==2,"Batch capacity did not reduce trip count");
        check(array(required(r,"frames")).size()==61,"Missing playback");
        for(auto& trip:array(required(r,"trips")))check(array(required(trip,"patients")).size()==3,"Incorrect batch size");
        for(auto& patient:array(required(r,"patients")))check(val(patient,"treatment")>=val(patient,"arrival"),"Treatment precedes arrival");
        if(std::string(name)=="Batch MILP")check(val(m,"solves")>0&&val(m,"fallbacks")==0,"Batch MILP did not solve");
    }
    cfg(p)["hospital_resources"]=Json(false);p.get<Object>()["policy"]=Json("Greedy Survival");
    auto fixed=runResearch(p);check(val(metrics(fixed),"arrived")==2,"Fixed capacity overbooked");
    cfg(p)["hospital_resources"]=Json(true);p.get<Object>()["ambulance_capacity"]=n(1);
    auto single=runResearch(p);check(val(metrics(single),"trips")==6,"Single capacity incorrect");
    cfg(p)["patient_overrides"]=parse(R"([{"id":1,"model":"weibull","eta_case":0,"triage":"Immediate","minutes_before_start":10,"lifetime_multiplier":2}])");
    auto overridden=runResearch(p);auto& patient=array(required(overridden,"patients"))[0];
    check(std::abs(val(patient,"survival")-weibullSurvival(0,0,(val(patient,"treatment")+10)/2))<1e-10,"Patient-specific model not used");
    check(!array(required(patient,"history")).empty(),"Patient timeline missing");
}
void incidentTest(){
    auto p=base();cfg(p)["hospital_resources"]=Json(false);cfg(p)["batch_wait_minutes"]=n(4);
    auto& o=p.get<Object>();o["ambulance_capacity"]=n(2);o["ccps"]=parse(R"([{"position":[10,0],"immediate":1,"delayed":0}])");
    o["events"]=parse(R"([{"kind":"discover","time":2,"id":1,"injury":2,"immediate":0,"delayed":1}])");
    auto r=runResearch(p);check(val(metrics(r),"arrived")==2&&val(metrics(r),"trips")==1,"Waiting did not fill batch");
}
void disturbances(){
    auto p=base();auto& o=p.get<Object>();
    o["map"]=parse(R"({"scale":0.1,"roads":[[[0,0],[10,0]],[[0,0],[0,10],[10,10],[10,0]]]})");
    o["events"]=parse(R"([{"kind":"close","time":0.5,"id":1,"duration":2},{"kind":"failure","time":1,"id":1,"duration":2},{"kind":"capacity","time":0,"id":1,"beds_lost":1,"duration":10},{"kind":"discover","time":3,"id":1,"injury":1,"immediate":1,"delayed":0}])");
    auto r=runResearch(p);check(val(metrics(r),"total")==7&&val(metrics(r),"arrived")>0,"Incident execution failed");
    bool failed=false,closed=false,capacity=false;
    for(auto& f:array(required(r,"frames"))){failed|=string(required(array(required(f,"vehicles"))[0],"phase"))=="failed";closed|=!array(required(f,"closed")).empty();capacity|=val(array(required(f,"hospitals"))[0],"beds")==1;}
    check(failed&&closed&&capacity,"Incident state not visible in playback");
    cfg(p)["speed_cv"]=n(.2);cfg(p)["service_cv"]=n(.2);cfg(p)["patient_cv"]=n(.1);cfg(p)["failures_per_ambulance_hour"]=n(.2);cfg(p)["discoveries_per_hour"]=n(.5);cfg(p)["seed"]=n(12);
    auto a=runResearch(p),b=runResearch(p);check(required(a,"probabilities")==required(b,"probabilities")&&required(a,"frames")==required(b,"frames"),"Seeded run not reproducible");
}
void stochasticPatientTest(){
    auto p=base();auto& o=p.get<Object>();auto& c=cfg(p);
    c["patient_model"]=Json("stochastic");c["stochastic_cv"]=n(.35);c["seed"]=n(42);
    auto r=runResearch(p),repeat=runResearch(p);
    check(required(r,"patients")==required(repeat,"patients")&&required(r,"probabilities")==required(repeat,"probabilities"),"Stochastic patient model not reproducible");
    double score=0;bool varied=false;
    const auto& rows=array(required(r,"patients"));
    for(size_t i=0;i<rows.size();++i){
        const auto& patient=rows[i];double factor=val(patient,"frailty");
        check(string(required(patient,"model"))=="stochastic"&&std::abs(factor-stochasticFrailty(42,int(i),.35))<1e-12,"Patient frailty not fixed by ID and seed");
        double elapsed=(val(patient,"treatment")-val(patient,"injury"))/val(patient,"lifetime_multiplier");
        int t=string(required(patient,"triage"))=="Delayed";
        double expected=stochasticSurvival(int(val(patient,"curve")),t,elapsed,factor);
        check(std::abs(val(patient,"survival")-expected)<1e-10,"Stochastic probability not used in Research scoring");
        score+=val(patient,"survival");varied|=std::abs(factor-1)>1e-4;
    }
    check(varied&&std::abs(val(metrics(r),"score")-score)<1e-10,"Stochastic score does not sum");
    o["policy"]=Json("Immediate-first");auto other=runResearch(p);
    for(size_t i=0;i<rows.size();++i)check(val(rows[i],"frailty")==val(array(required(other,"patients"))[i],"frailty"),"Frailty changed across dispatch policies");
    c["seed"]=n(43);auto different=runResearch(p);
    check(val(array(required(different,"patients"))[0],"frailty")!=val(rows[0],"frailty"),"Changing seed did not change patient frailty");
    c["stochastic_cv"]=n(0);auto zero=runResearch(p);c["patient_model"]=Json("dct");auto baseline=runResearch(p);
    check(required(zero,"probabilities")==required(baseline,"probabilities"),"Zero frailty CV changed DCT scoring");
    c["patient_overrides"]=parse(R"([{"id":1,"model":"stochastic","curve":2}])");c["stochastic_cv"]=n(.35);
    auto mixed=runResearch(p);check(string(required(array(required(mixed,"patients"))[0],"model"))=="stochastic","Stochastic patient override ignored");
    check(string(required(array(required(mixed,"patients"))[1],"model"))=="dct","Non-overridden patient model changed");
}
void researchTools(){
    auto p=base();cfg(p)["speed_cv"]=n(.2);auto spec=experiment(p);
    auto r=runExperiments(spec);check(val(r,"count")==12&&val(r,"failed")==0&&array(required(r,"summary")).size()==4,"Experiment sweep mismatch");
    auto& summaries=array(required(r,"summary"));for(auto& s:summaries){check(array(required(s,"trajectory")).size()==5,"Monte Carlo trajectory missing");check(val(required(required(s,"metrics"),"score"),"n")==3,"Replication summary wrong");}
    auto sequential=spec;sequential.get<Object>().at("experiment").get<Object>()["workers"]=n(1);
    auto one=runExperiments(sequential);auto& a=array(required(r,"runs"));auto& b=array(required(one,"runs"));
    for(size_t i=0;i<a.size();++i)check(val(required(a[i],"metrics"),"score")==val(required(b[i],"metrics"),"score"),"Experiment score changed with worker count");
    auto cancelled=runExperimentsControlled(spec,{},[](){return true;});check(val(cancelled,"completed")==0&&required(cancelled,"cancelled").get<bool>(),"Experiment cancellation failed");
    auto job=startExperiment(spec);Json status;
    for(int i=0;i<100;++i){status=experimentStatus(job);if(!required(status,"running").get<bool>())break;std::this_thread::sleep_for(std::chrono::milliseconds(20));}
    check(!required(status,"running").get<bool>()&&val(required(status,"result"),"completed")==12,"Background experiment failed");
    auto placement=optimizePlacement(Json(Object{{"project",p},{"placement",parse(R"({"kind":"hospitals","id":1,"candidates":[[5,0],[10,0]]})")}}));
    check(array(required(placement,"candidates")).size()==3&&val(placement,"evaluated")==3,"Placement candidate search failed");
    Array traces;for(int i=0;i<6;++i)traces.emplace_back(Object{{"id",Json(std::to_string(i))},{"samples",Json(Array{Json(Object{{"minute",n(0)},{"position",Json(Array{n(0),n(0)})}}),Json(Object{{"minute",n(i==4?4:2)},{"position",Json(Array{n(10),n(0)})}})})}});
    auto gps=validateGps(Json(Object{{"project",p},{"traces",Json(std::move(traces))}}));
    check(std::abs(val(gps,"calibrated_speed_kmh")-30)<1e-9&&val(required(gps,"holdout"),"n")==1,"Calibration leaked holdout data");
    check(std::abs(val(required(gps,"calibrated_holdout"),"mae")-2)<1e-9,"Holdout error wrong");
    check(val(array(required(gps,"rows"))[0],"mean_cross_track_km")==0,"On-route GPS points have nonzero cross-track error");
}
}
int main(){try{routeTest();batchTest();incidentTest();disturbances();stochasticPatientTest();researchTools();std::cout<<"Research batches, queues, incident tracking, stochastic runs, experiments, placement and GPS validation passed.\n";}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
