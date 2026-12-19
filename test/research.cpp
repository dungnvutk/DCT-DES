#include "engine.hpp"
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <chrono>
#include <set>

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
    for(auto name:{"Greedy Survival","Immediate-first","Earliest Arrival","Batch MILP","Advanced DCT (Lookahead)","Reinforcement Learning","Adaptive Rollout"}){
        p.get<Object>()["policy"]=Json(name);auto r=runResearch(p);auto& m=metrics(r);
        check(val(m,"arrived")==6&&val(m,"treated")==6,"Hospital beds not reused");
        check(val(m,"trips")==2,"Batch capacity did not reduce trip count");
        check(array(required(r,"frames")).size()==61,"Missing playback");
        for(auto& trip:array(required(r,"trips")))check(array(required(trip,"patients")).size()==3,"Incorrect batch size");
        for(auto& patient:array(required(r,"patients")))check(val(patient,"treatment")>=val(patient,"arrival"),"Treatment precedes arrival");
        if(std::string(name)=="Batch MILP"||std::string(name)=="Advanced DCT (Lookahead)")check(val(m,"solves")>0&&val(m,"fallbacks")==0,"Batch MILP did not solve");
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
// Cross-engine incident regression: all dispatch policies use the same
// explicit exogenous incident schedule; replay and no-playback must agree.
void extendedIncidents(){
    const auto initial=parse(R"({"map":{"scale":0.1,"roads":[[[0,0],[10,0],[20,0]]]},"horizon":30,"curve":2,"ambulance_capacity":2,"ccps":[{"position":[10,0],"immediate":0,"delayed":2}],"hospitals":[{"position":[0,0],"ambulances":1,"capacity":4}],"research":{"hospital_resources":false,"loading_minutes":0,"unloading_minutes":0,"triage_minutes":0,"speed_kmh":35},"playback":true})");
    auto run=[&](Json p,bool researchMode,const char* name){
        p.get<Object>()["policy"]=Json(name);
        if(researchMode)return runResearch(p);
        auto r=runDynamic(p);return Json(required(r,name));
    };
    auto frame=[](const Json& r,int minute)->const Json&{return array(required(r,"frames"))[minute];};
    auto uniquePatients=[](const Json& r,bool researchMode){
        for(auto& f:array(required(r,"frames"))){
            std::set<double> ids;
            for(auto& v:array(required(f,"vehicles"))){
                auto& ps=array(required(v,researchMode?"patients":"patient_ids"));check(ps.size()<=2,"Incident exceeded vehicle capacity");
                for(auto& id:ps)check(ids.insert(id.get<double>()).second,"Duplicate incident patient assignment");
            }
        }
    };
    for(bool mode:{false,true})for(const char* policy:mode?std::array<const char*,5>{"Greedy Survival","Immediate-first","Earliest Arrival","Batch MILP","Adaptive Rollout"}:std::array<const char*,5>{"Greedy Survival","Immediate-first","Advanced DCT","Reinforcement Learning","Adaptive Rollout"}){
        auto p=initial;auto& o=p.get<Object>();
        o["events"]=parse(R"([{"kind":"failure","id":1,"time":2.5,"duration":20},{"kind":"reinforce","id":1,"time":3,"ambulances":1},{"kind":"transfer","id":1,"rescue_id":2,"time":3.1,"duration":1}])");
        auto rescue=run(p,mode,policy);auto& final=required(rescue,"final");
        check(val(final,"admitted")==2&&val(final,"transfers")==1,"Rescue did not deliver entire onboard batch");
        check(array(required(frame(rescue,2),"vehicles")).size()==1&&array(required(frame(rescue,3),"vehicles")).size()==2,"Reinforcement activated before its incident time");
        uniquePatients(rescue,mode);
        if(mode)for(auto& row:array(required(rescue,"patients")))check(val(row,"ambulance")==2,"Transferred patient not assigned to rescuer");
        o["playback"]=Json(false);o["summary_only"]=Json(true);
        auto noFrames=run(p,mode,policy);check(required(noFrames,"probabilities")==required(rescue,"probabilities"),"Rescue replay and summary differ");
        o["playback"]=Json(true);o["summary_only"]=Json(false);
        // Repair before transfer completes cancels rescue without losing patients.
        o["events"]=parse(R"([{"kind":"failure","id":1,"time":2.5,"duration":2},{"kind":"reinforce","id":1,"time":3,"ambulances":1},{"kind":"transfer","id":1,"rescue_id":2,"time":3.1,"duration":5}])");
        auto repaired=run(p,mode,policy);check(val(required(repaired,"final"),"admitted")==2&&val(required(repaired,"final"),"transfers")==0,"Repair did not safely cancel transfer");uniquePatients(repaired,mode);
        o["hospitals"]=parse(R"([{"position":[0,0],"ambulances":1,"capacity":4},{"position":[20,0],"ambulances":0,"capacity":4}])");
        o["events"]=parse(R"([{"kind":"shutdown","id":1,"time":2.5,"duration":20}])");
        auto shutdown=run(p,mode,policy);check(val(required(shutdown,"final"),"admitted")==2,"Shutdown prevented feasible diversion");
        if(mode){check(required(array(required(frame(shutdown,3),"hospitals"))[0],"shutdown").get<bool>(),"Hospital shutdown not visible");for(auto& row:array(required(shutdown,"patients")))check(val(row,"hospital")==2,"Patient admitted to closed hospital");}
        else check(required(frame(shutdown,3),"closed_hospitals")==parse("[1]"),"Dynamic hospital shutdown not visible");
        uniquePatients(shutdown,mode);
        o["hospitals"]=required(initial,"hospitals");
        o["events"]=parse(R"([{"kind":"shutdown","id":1,"time":2.5,"duration":8},{"kind":"shutdown","id":1,"time":3,"duration":4}])");
        auto hold=run(p,mode,policy);check(val(frame(hold,9),"admitted")==0&&val(required(hold,"final"),"admitted")==2,"Closed hospital admitted early or patients not held until reopening");
        uniquePatients(hold,mode);
        o["events"]=parse(R"([{"kind":"slow","id":1,"time":0,"duration":8,"speed_factor":0.5},{"kind":"slow","id":1,"time":2,"duration":3,"speed_factor":0.3}])");
        auto slow=run(p,mode,policy);
        check(required(frame(slow,1),"slowdowns")==parse("[[1,0.5]]")&&required(frame(slow,3),"slowdowns")==parse("[[1,0.3]]")&&required(frame(slow,5),"slowdowns")==parse("[[1,0.5]]")&&array(required(frame(slow,8),"slowdowns")).empty(),"Overlapping slowdown restore incorrect");
        check(val(frame(slow,4),"admitted")==0&&val(required(slow,"final"),"admitted")==2,"Road speed restriction not applied");uniquePatients(slow,mode);
        o["events"]=parse(R"([{"kind":"communication","time":0,"duration":5},{"kind":"new_ccp","time":2,"position":[20,0],"immediate":0,"delayed":1,"injury":1},{"kind":"reinforce","id":1,"time":3,"ambulances":1},{"kind":"deteriorate","id":3,"time":4},{"kind":"fuel","id":1,"time":4,"duration":5}])");
        auto mixed=run(p,mode,policy);
        check(required(frame(mixed,0),"communication_down").get<bool>()&&!required(frame(mixed,5),"communication_down").get<bool>(),"Communication outage/restoration missing");
        check(array(required(frame(mixed,3),"ccps")).size()==2&&array(required(frame(mixed,3),"vehicles")).size()==2,"New CCP/fleet not added");
        for(auto& v:array(required(frame(mixed,4),"vehicles")))check(string(required(v,"phase"))=="idle"||string(required(v,"phase"))=="refueling","Dispatched during communication outage");
        check(string(required(array(required(frame(mixed,6),"vehicles"))[0],"phase"))=="refueling","Fuel pause not visible");
        check(val(required(mixed,"final"),"admitted")==3&&val(required(mixed,"final"),"deteriorations")==1,"New CCP and deterioration not processed");uniquePatients(mixed,mode);
        if(mode){auto& last=array(required(mixed,"patients"))[2];check(string(required(last,"triage"))=="Immediate","Deterioration not reflected in patient history");}
        if(!mode){o["policy"]=Json("All");auto all=runDynamic(p);check(required(required(all,policy),"probabilities")==required(mixed,"probabilities"),"New incident comparison and playback differ");}
    }
    auto resource=initial;auto& o=resource.get<Object>();auto& c=cfg(resource);c["hospital_resources"]=Json(true);c["treatment_minutes"]=n(2);c["recovery_minutes"]=n(1);
    o["policy"]=Json("Greedy Survival");o["ccps"]=parse(R"([{"position":[10,0],"immediate":2,"delayed":0}])");
    o["hospitals"]=parse(R"([{"position":[0,0],"ambulances":1,"capacity":4,"medical_teams":2,"operating_rooms":2}])");
    o["events"]=parse(R"([{"kind":"resources","id":1,"time":0,"duration":8,"teams_lost":2,"ors_lost":1},{"kind":"resources","id":1,"time":2,"duration":3,"teams_lost":1,"ors_lost":1}])");
    auto shortage=runResearch(resource);
    auto h=[&](int t)->const Json&{return array(required(frame(shortage,t),"hospitals"))[0];};
    check(val(h(3),"teams")==0&&val(h(3),"ors")==0&&val(h(6),"teams")==0&&val(h(6),"ors")==1&&val(h(8),"teams")==2,"Overlapping resource losses not restored");
    check(val(frame(shortage,7),"treated")==0&&val(required(shortage,"final"),"treated")==2,"Medical shortage did not delay treatment");
    // Validate impossible IDs, range and resources-mode restrictions.
    for(const char* events:{R"([{"kind":"slow","id":1,"time":0,"duration":3,"speed_factor":0}])",R"([{"kind":"failure","id":9,"time":1,"duration":2}])",R"([{"kind":"transfer","id":1,"rescue_id":1,"time":1,"duration":2}])"}){
        auto p=initial;p.get<Object>()["events"]=parse(events);
        for(bool mode:{false,true}){bool rejected=false;try{run(p,mode,"Greedy Survival");}catch(...){rejected=true;}check(rejected,"Invalid incident accepted");}
    }
    bool rejected=false;try{run(resource,false,"Greedy Survival");}catch(...){rejected=true;}check(rejected,"Dynamic accepted resource shortage");
}
void newPoliciesAndForecast(){
    auto p=base();auto& o=p.get<Object>();auto& c=cfg(p);
    o["policy"]=Json("Reinforcement Learning");c["rl_training_episodes"]=n(4);c["rl_seed"]=n(83);
    auto first=runResearch(p),second=runResearch(p);
    auto& rl=required(first,"rl");check(val(rl,"training_episodes")==4&&val(rl,"learned_states")>0,"Research RL did not learn");
    check(required(first,"probabilities")==required(second,"probabilities")&&rl==required(second,"rl"),"Research RL not deterministic");
    o["events"]=parse(R"([{"kind":"discover","time":20,"id":1,"injury":20,"immediate":1,"delayed":0}])");
    auto incident=runResearch(p);check(val(required(incident,"rl"),"training_decisions")==val(rl,"training_decisions"),"Research training used future incidents");
    o["policy"]=Json("Advanced DCT (Lookahead)");c["solver_time_limit_seconds"]=n(.001);
    auto opt=runResearch(p);check(val(metrics(opt),"arrived")==7&&array(required(opt,"solver_diagnostics")).size()>0,"Lookahead short-time solution lost feasible demand");
    // On the original patient model, changing hidden frailty must not
    // affect nominal dispatch when the oracle is disabled.
    o["policy"]=Json("Greedy Survival");o["events"]=Json(Array{});c["patient_model"]=Json("stochastic");c["seed"]=n(11);
    auto hiddenA=runResearch(p);c["seed"]=n(12);auto hiddenB=runResearch(p);
    check(required(hiddenA,"trips")==required(hiddenB,"trips"),"Dispatch observed unmeasured patient frailty");
    check(required(hiddenA,"probabilities")!=required(hiddenB,"probabilities"),"Realized frailty did not vary across seeds");
    // A directed loop has a longer return leg than its outbound leg.
    auto directed=parse(R"({"map":{"scale":0.1,"roads":[[[0,0],[10,0]],[[10,0],[10,10],[0,0]]],"road_directions":[1,1]},"horizon":10,"curve":2,"ccps":[{"position":[10,0],"immediate":1,"delayed":0}],"hospitals":[{"position":[0,0],"ambulances":1,"capacity":1}],"research":{"speed_kmh":35,"hospital_resources":false,"loading_minutes":0,"unloading_minutes":0},"policy":"Greedy Survival"})");
    auto dir=runResearch(directed);auto patient=array(required(dir,"patients"))[0];check(std::abs(val(patient,"arrival")-(1+1+std::sqrt(2.))*60/35)<1e-5,"Research ignored directed road geometry");
}

void rolloutTest(){
    auto p=parse(R"({"map":{"scale":0.1,"roads":[[[0,0],[10,0],[30,0]]]},"horizon":12,"curve":2,"ambulance_capacity":3,"ccps":[{"position":[10,0],"immediate":7,"delayed":2},{"position":[30,0],"immediate":0,"delayed":3}],"hospitals":[{"position":[0,0],"ambulances":1,"capacity":12}],"research":{"hospital_resources":false,"speed_kmh":35,"loading_minutes":0,"unloading_minutes":0},"policy":"Greedy Survival"})");
    auto g=runResearch(p);p.get<Object>()["policy"]=Json("Adaptive Rollout");auto r=runResearch(p);auto& m=metrics(r);
    check(val(m,"score")>val(metrics(g),"score")&&val(m,"arrived")==9,"Research Rollout failed tradeoff");
    check(val(m,"solves")==0&&val(m,"rollout_rounds")>0,"Rollout did not use solver-free planning");
    for(auto& d:array(required(r,"rollout_diagnostics")))if(required(d,"projected_score").is<double>())check(val(d,"projected_score")+1e-9>=val(d,"baseline_score"),"Rollout worsened nominal seed");
    auto repeat=runResearch(p);check(required(repeat,"probabilities")==required(r,"probabilities"),"Rollout reproducibility failed");
    auto spec=Json(Object{{"project",p},{"experiment",parse(R"({"repetitions":2,"workers":2,"policies":["Greedy Survival","Adaptive Rollout"]})")}});
    auto batch=runExperiments(spec);check(val(batch,"count")==4&&val(batch,"failed")==0,"Rollout unavailable in Research experiments");
    // Both hard admission capacities and reusable resources remain enforced
    // by the existing DES engine, including during disruptions.
    auto q=base();q.get<Object>()["policy"]=Json("Adaptive Rollout");q.get<Object>()["events"]=parse(R"([{"kind":"failure","time":1,"id":1,"duration":2},{"kind":"discover","time":5,"id":1,"injury":4,"immediate":1,"delayed":0}])");
    auto disruption=runResearch(q);check(val(metrics(disruption),"arrived")==7&&val(metrics(disruption),"treated")==7,"Rollout lost patients after incidents");
    cfg(q)["rollout_work_budget"]=n(1000);cfg(q)["rollout_trials"]=n(48);auto bounded=runResearch(q);
    bool limited=false;for(auto& d:array(required(bounded,"rollout_diagnostics")))limited|=required(d,"budget_limited").get<bool>();
    check(limited,"Research rollout work budget never activated");
}
void comparisonTest(){
    auto p=base();cfg(p)["rl_training_episodes"]=n(4);cfg(p)["seed"]=n(34);
    cfg(p)["speed_cv"]=n(.15);cfg(p)["service_cv"]=n(.1);
    cfg(p)["patient_model"]=Json("stochastic");
    p.get<Object>()["events"]=parse(R"([{"kind":"discover","time":8,"id":1,"injury":3,"immediate":1,"delayed":1}])");
    auto original=p;auto comparison=runResearchComparison(p);
    check(p==original,"Comparison mutated the scenario");
    check(val(comparison,"failed")==0&&val(comparison,"seed")==34&&string(required(comparison,"baseline"))=="Greedy Survival","Research comparison metadata incorrect");
    const auto& rows=array(required(comparison,"results"));check(rows.size()==5,"Comparison missing a default policy");
    std::set<std::string> names;
    for(const auto& row:rows){
        std::string name=string(required(row,"policy"));names.insert(name);const auto& m=metrics(row);
        check(val(m,"total")==8&&val(m,"total_seconds")>=val(m,"training_seconds"),"Comparison seed, patients or timing inconsistent");
        const auto& probs=array(required(row,"probabilities"));double sum=0;for(const auto& v:probs)sum+=v.get<double>();
        check(probs.size()==8&&std::abs(sum-val(m,"score"))<1e-9,"Comparison survival CDF inconsistent");
        check(std::abs(val(row,"score_difference")-(val(m,"score")-val(metrics(rows.front()),"score")))<1e-9,"Comparison paired score incorrect");
        auto direct=p;direct.get<Object>()["policy"]=Json(name);direct.get<Object>()["playback"]=Json(false);
        auto independently=runResearch(direct);check(required(independently,"probabilities")==required(row,"probabilities"),"Comparison did not match independent run");
        if(name=="Reinforcement Learning"){
            check(row.contains("rl")&&val(required(row,"rl"),"training_episodes")==4&&val(required(row,"rl"),"learned_states")>0,"Comparison RL did not train");
            check(val(m,"training_seconds")>0&&val(m,"total_seconds")>=val(m,"seconds"),"Comparison runtime omitted training");
        }else check(val(m,"training_seconds")==0,"Non-RL policy reported training cost");
    }
    check(names.contains("Greedy Survival")&&names.contains("Batch MILP")&&names.contains("Advanced DCT (Lookahead)")&&names.contains("Adaptive Rollout")&&names.contains("Reinforcement Learning"),"Comparison policy set incorrect");
    p.get<Object>()["comparison_policies"]=parse(R"(["Adaptive Rollout","Reinforcement Learning"])");
    auto subset=runResearchComparison(p);check(array(required(subset,"results")).size()==2&&string(required(subset,"baseline"))=="Adaptive Rollout","Custom comparison set failed");
    for(auto invalid:{R"(["Reinforcement Learning"])",R"(["Greedy Survival","Bogus"])",R"(["Greedy Survival","Greedy Survival"])"}) {
        p.get<Object>()["comparison_policies"]=parse(invalid);
        bool rejected=false;try{runResearchComparison(p);}catch(const std::exception&){rejected=true;}check(rejected,"Invalid comparison policies accepted");
    }
    auto defaultExperiment=runExperiments(Json(Object{{"project",original},{"experiment",parse(R"({"repetitions":1,"workers":1,"trajectory_step":0})")}}));
    check(val(defaultExperiment,"count")==5&&val(defaultExperiment,"failed")==0,"Default Research experiment did not run all comparison policies");
    bool rlIncluded=false;for(auto& row:array(required(defaultExperiment,"runs")))if(string(required(row,"policy"))=="Reinforcement Learning"){rlIncluded=true;check(val(metrics(row),"training_episodes")==4,"Experiment lost RL diagnostics");}
    check(rlIncluded,"RL missing from default Research experiments");
}
void researchTools(){
    auto p=base();cfg(p)["speed_cv"]=n(.2);auto spec=experiment(p);
    auto r=runExperiments(spec);check(val(r,"count")==12&&val(r,"failed")==0&&array(required(r,"summary")).size()==4,"Experiment sweep mismatch");
    auto& summaries=array(required(r,"summary"));for(auto& s:summaries){check(array(required(s,"trajectory")).size()==5,"Monte Carlo trajectory missing");check(val(required(required(s,"metrics"),"score"),"n")==3,"Replication summary wrong");}
    auto sequential=spec;sequential.get<Object>().at("experiment").get<Object>()["workers"]=n(1);
    auto one=runExperiments(sequential);auto& a=array(required(r,"runs"));auto& b=array(required(one,"runs"));
    for(size_t i=0;i<a.size();++i)check(val(required(a[i],"metrics"),"score")==val(required(b[i],"metrics"),"score"),"Experiment score changed with worker count");
    // Per-worker project reuse must restore the original 1:2 fleet
    // proportions after sweeping a single vehicle (which goes to H2).
    auto unequal=base();cfg(unequal)["hospital_resources"]=Json(false);
    auto& hs=unequal.get<Object>().at("hospitals").get<Array>();
    hs[0].get<Object>()["capacity"]=n(20);
    hs.push_back(parse(R"({"position":[10,0],"ambulances":2,"capacity":20})"));
    Json fleetSpec(Object{{"project",unequal},{"experiment",parse(R"({"repetitions":2,"workers":1,"seed":9,"fleets":[1,3],"capacities":[1],"policies":["Greedy Survival","Immediate-first"]})")}});
    auto fleetRuns=runExperiments(fleetSpec);
    check(val(fleetRuns,"failed")==0&&val(fleetRuns,"count")==8,"Unequal fleet sweep failed");
    for(const auto& row:array(required(fleetRuns,"runs"))){
        auto direct=unequal;auto& hospitals=direct.get<Object>().at("hospitals").get<Array>();
        const bool single=val(row,"fleet")==1;
        hospitals[0].get<Object>()["ambulances"]=n(single?0:1);hospitals[1].get<Object>()["ambulances"]=n(single?1:2);
        direct.get<Object>()["ambulance_capacity"]=n(1);direct.get<Object>()["policy"]=required(row,"policy");cfg(direct)["seed"]=required(row,"seed");
        auto expected=runResearch(direct);
        check(val(metrics(expected),"score")==val(metrics(row),"score"),"Fleet allocation drifted across reused worker runs");
    }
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
    Array grouped;for(int i=0;i<6;++i){std::string group=i<2?"A":i<4?"B":"C";grouped.emplace_back(Object{{"id",Json(std::to_string(i))},{"group",Json(group)},{"samples",Json(Array{Json(Object{{"minute",n(0)},{"position",Json(Array{n(0),n(0)})}}),Json(Object{{"minute",n(i>=2&&i<4?4:2)},{"position",Json(Array{n(10),n(0)})}})})}});}
    auto groupGps=validateGps(Json(Object{{"project",p},{"traces",Json(grouped)},{"holdout_every",n(2)},{"preserve_road_speeds",Json(true)}}));
    check(val(required(groupGps,"holdout"),"n")==2&&std::abs(val(groupGps,"calibrated_speed_kmh")-30)<1e-9,"Grouped GPS split leaked holdout or calibration failed");
    check(val(groupGps,"calibrated_speed_cv")==0&&required(groupGps,"can_apply").get<bool>(),"Training-only variability calibration wrong");

}
}
int main(){try{routeTest();batchTest();incidentTest();disturbances();stochasticPatientTest();extendedIncidents();newPoliciesAndForecast();rolloutTest();comparisonTest();researchTools();std::cout<<"Research batches, queues, all extended incidents, stochastic runs, experiments, placement and GPS validation passed.\n";}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
