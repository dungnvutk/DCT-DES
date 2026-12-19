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
    for(auto name:{"Greedy Survival","Advanced DCT","Immediate-first","Reinforcement Learning","Adaptive Rollout"}){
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
    for(auto name:{"Greedy Survival","Advanced DCT","Immediate-first","Reinforcement Learning","Adaptive Rollout"})check(required(required(required(shortRun,name),"final"),"admitted").get<double>()==0,"Early horizon includes late admission");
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
    // All five policies must load multiple passengers from one CCP, bounded by seats and beds.
    auto batch=parse(R"({"map":{"scale":0.1,"roads":[[[0,0],[10,0]],[[0,0],[0,10],[10,10],[10,0]]]},"horizon":4,"curve":2,"ccps":[{"position":[10,0],"immediate":2,"delayed":3}],"hospitals":[{"position":[0,0],"ambulances":1,"capacity":5}],"policy":"All"})");
    auto& b=batch.get<Object>();
    for(int cap:{1,2,3,4,6}){
        b["ambulance_capacity"]=Json(double(cap));
        auto all=runDynamic(batch);
        for(auto name:{"Greedy Survival","Advanced DCT","Immediate-first","Reinforcement Learning","Adaptive Rollout"}){
            auto& final=required(required(all,name),"final");
            check(required(final,"admitted").get<double>()==std::min(cap,5),"Batch seats or available beds not respected");
            check(required(final,"completed_trips").get<double>()==1,"Batch should complete exactly one trip");
            check(required(final,"fallbacks").get<double>()==0,"Unexpected batch MILP fallback");
        }
    }
    b["ambulance_capacity"]=Json(3.0);
    b.at("hospitals").get<Array>()[0].get<Object>()["capacity"]=Json(2.0);
    auto partial=runDynamic(batch);
    for(auto name:{"Greedy Survival","Advanced DCT","Immediate-first","Reinforcement Learning","Adaptive Rollout"}){
        check(required(required(required(partial,name),"final"),"admitted").get<double>()==2,"Partial trip did not respect hospital beds");
    }
    b.at("hospitals").get<Array>()[0].get<Object>()["capacity"]=Json(5.0);
    b["horizon"]=Json(30.0);
    b["events"]=parse(R"([{"kind":"failure","time":3,"id":1,"duration":3},{"kind":"close","time":4,"id":1,"duration":5},{"kind":"discover","time":6,"id":1,"injury":5,"immediate":1,"delayed":2}])");
    auto batchAll=runDynamic(batch);
    for(auto name:{"Greedy Survival","Advanced DCT","Immediate-first","Reinforcement Learning","Adaptive Rollout"}){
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
    for(auto name:{"Greedy Survival","Advanced DCT","Immediate-first","Reinforcement Learning","Adaptive Rollout"}){
        auto& f=required(required(fleet,name),"final");
        check(required(f,"admitted").get<double>()==15,"Multiple ambulances failed to use available beds");
        check(required(f,"completed_trips").get<double>()==8,"Fleet did not complete expected full and partial trips");
        check(required(f,"fallbacks").get<double>()==0,"Unexpected multi-vehicle MILP fallback");
    }
    b["horizon"]=Json(4.0);h["ambulances"]=Json(1.0);h["capacity"]=Json(5.0);
    auto experiment=runExperiments(Json(Object{{"project",batch},{"experiment",parse(R"({"mode":"legacy_dynamic","repetitions":1,"capacities":[1,3]})")}}));
    check(required(experiment,"completed").get<double>()==10,"Dynamic capacity sweep did not complete");
    for(auto& row:array(required(experiment,"runs"))){
        check(required(required(row,"metrics"),"arrived").get<double>()==required(row,"capacity").get<double>(),"Dynamic experiment ignored ambulance capacity");
    }
    // RL must learn from completed episodes, not merely alias the greedy rule.
    // A long trip for three delayed casualties is greedily attractive, but
    // three short trips deliver more expected survival within the horizon.
    auto tradeoff=parse(R"({"map":{"scale":0.1,"roads":[[[0,0],[10,0],[30,0]]]},"horizon":12,"curve":2,"ambulance_capacity":3,"ccps":[{"position":[10,0],"immediate":7,"delayed":2},{"position":[30,0],"immediate":0,"delayed":3}],"hospitals":[{"position":[0,0],"ambulances":1,"capacity":12}],"policy":"All"})");
    const char* rlName="Reinforcement Learning";
    auto comparisonRl=runDynamic(tradeoff);auto& rlRow=required(comparisonRl,rlName);auto& info=required(rlRow,"rl");
    check(comparisonRl.get<Object>().size()==5,"Comparison missing a policy");
    check(required(info,"training_episodes").get<double>()==200&&required(info,"learned_states").get<double>()>0&&required(info,"training_decisions").get<double>()>0,"RL did not train");
    const auto& rules=required(info,"action_counts");
    check(required(rules,"Earliest Arrival").get<double>()+required(rules,"Immediate-first").get<double>()>0,"RL did not use learned alternative actions");
    auto score=[](const Json& row){return required(required(row,"final"),"score").get<double>();};
    check(score(rlRow)>score(required(comparisonRl,"Greedy Survival")),"RL failed synthetic long-vs-short tradeoff");
    const auto& rollout=required(comparisonRl,"Adaptive Rollout");const auto& diag=array(required(rollout,"rollout_diagnostics")).front();
    check(score(rollout)>score(required(comparisonRl,"Greedy Survival")),"Rollout failed long-vs-short tradeoff");
    check(score(rollout)+1e-8>=score(required(comparisonRl,"Advanced DCT")),"Rollout failed to match DCT on tradeoff");
    check(required(diag,"projected_score").get<double>()>=required(diag,"baseline_score").get<double>()&&required(diag,"trials_completed").get<double>()==12,"Rollout did not evaluate feasible plans");
    check(!rollout.contains("solver_diagnostics"),"Rollout unexpectedly used MILP");
    auto replayTask=tradeoff;replayTask.get<Object>()["policy"]=Json("Adaptive Rollout");auto replayRollout=runDynamic(replayTask);
    check(required(required(replayRollout,"Adaptive Rollout"),"probabilities")==required(rollout,"probabilities"),"Rollout replay differs from CDF");
    // Future discoveries cannot affect the initial nominal rollout.
    replayTask.get<Object>()["events"]=parse(R"([{"kind":"discover","time":2,"id":2,"injury":1,"immediate":2,"delayed":1}])");
    auto interrupted=runDynamic(replayTask);const auto& first=array(required(required(interrupted,"Adaptive Rollout"),"rollout_diagnostics")).front();
    check(required(first,"projected_score")==required(diag,"projected_score")&&required(first,"selected_trial")==required(diag,"selected_trial"),"Rollout used future incidents");
    replayTask.get<Object>()["events"]=Json(Array{});replayTask.get<Object>()["rollout_trials"]=Json(1.);
    auto baseline=runDynamic(replayTask);check(score(required(baseline,"Adaptive Rollout"))<=score(rollout)+1e-8,"Rollout worsened its nominal seed");
    auto& tr=tradeoff.get<Object>();tr["policy"]=Json(rlName);
    auto repeat=runDynamic(tradeoff);auto repeat2=runDynamic(tradeoff);
    check(repeat==repeat2,"Fixed-seed RL replay not deterministic");
    check(required(required(repeat,rlName),"probabilities")==required(rlRow,"probabilities"),"RL playback and CDF differ");
    check(required(required(repeat,rlName),"rl")==info,"RL decisions differ between playback and comparison");
    tr["events"]=parse(R"([{"kind":"failure","time":2,"id":1,"duration":2},{"kind":"discover","time":3,"id":2,"injury":1,"immediate":2,"delayed":1}])");
    auto eventResult=runDynamic(tradeoff);const auto& eventInfo=required(required(eventResult,rlName),"rl");
    for(auto key:{"training_episodes","training_decisions","learned_states"})
        check(required(eventInfo,key)==required(info,key),"RL training used real future incidents");
    // If no patients are initially present, new discoveries still dispatch
    // using the safe fallback rather than requiring a trained state.
    auto discovery=parse(R"({"map":{"scale":0.1,"roads":[[[0,0],[10,0]]]},"horizon":10,"curve":2,"ambulance_capacity":2,"ccps":[{"position":[10,0],"immediate":0,"delayed":0}],"hospitals":[{"position":[0,0],"ambulances":1,"capacity":2}],"policy":"Reinforcement Learning","events":[{"kind":"discover","time":1,"id":1,"injury":0,"immediate":1,"delayed":1}],"rl_training_episodes":7,"rl_seed":42})");
    auto discovered=runDynamic(discovery);auto& dr=required(discovered,rlName);auto& di=required(dr,"rl");
    check(required(di,"seed").get<double>()==42&&required(di,"requested_episodes").get<double>()==7,"RL settings ignored");
    check(required(di,"learned_states").get<double>()==0&&required(di,"unseen_state_dispatches").get<double>()==1,"Unseen-state fallback missing");
    check(required(required(dr,"final"),"admitted").get<double>()==2,"RL failed to transport discovered casualties");
    // The original review found a sub-minute lattice discrepancy: physical
    // execution must not round 2.1-minute legs to 3 minutes each.
    auto precise=parse(R"({"map":{"scale":0.1225,"roads":[[[0,0],[10,0]]]},"horizon":5,"curve":2,"ccps":[{"position":[10,0],"immediate":1,"delayed":0}],"hospitals":[{"position":[0,0],"ambulances":1,"capacity":1}],"policy":"All"})");
    auto precision=runDynamic(precise);
    for(auto& [name,row]:precision.get<Object>())check(required(required(row,"final"),"admitted").get<double>()==1,"Time lattice excluded a continuously feasible trip");
    check(std::abs(score(required(precision,"Advanced DCT"))-score(required(precision,"Greedy Survival")))<1e-10,"Advanced DCT executed rounded travel");
    check(required(required(required(precision,"Advanced DCT"),"final"),"quality_fallbacks").get<double>()==1,"Continuously feasible greedy safeguard not recorded");
    // The more attractive delayed patient is unreachable by the observation
    // horizon; every policy must prefer the feasible short trip.
    auto deadline=parse(R"({"map":{"scale":0.1,"roads":[[[0,0],[10,0],[30,0]]]},"horizon":5,"curve":2,"ccps":[{"position":[10,0],"immediate":1,"delayed":0},{"position":[30,0],"immediate":0,"delayed":1}],"hospitals":[{"position":[0,0],"ambulances":1,"capacity":2}],"policy":"All"})");
    auto deadlineResults=runDynamic(deadline);
    for(auto& [name,row]:deadlineResults.get<Object>())check(required(required(row,"final"),"admitted").get<double>()==1,"Policy dispatched a trip past the horizon");
    // Force a very short solve budget. A validated warm start or the
    // independently evaluated continuous greedy plan must remain available.
    auto timeout=deadline;auto& to=timeout.get<Object>();to["policy"]=Json("Advanced DCT");to["horizon"]=Json(30.);to["dct_time_limit_seconds"]=Json(.001);
    auto shortSolve=runDynamic(timeout);const auto& advanced=required(shortSolve,"Advanced DCT");
    check(required(required(advanced,"final"),"admitted").get<double>()==2,"Short solve discarded feasible transport plan");
    const auto& diags=array(required(advanced,"solver_diagnostics"));
    check(!diags.empty()&&required(diags[0],"warm_start_accepted").get<bool>()&&diags[0].contains("selected_plan"),"MILP warm start or diagnostics missing");
    // Reproduce the medium-size time-limit failure from the review.
    Array grid,sites,hospitals;auto xy=[](int x,int y){return Json(Array{Json(double(x)),Json(double(y))});};
    for(int x=0;x<41;++x)for(int y=0;y<42;++y)grid.emplace_back(Array{xy(x*4,y*4),xy((x+1)*4,y*4)});
    for(int x=0;x<42;++x)for(int y=0;y<41;++y)grid.emplace_back(Array{xy(x*4,y*4),xy(x*4,(y+1)*4)});
    for(int i=0;i<6;++i)sites.emplace_back(Object{{"position",xy((39-i*2)*4,(39-i)*4)},{"immediate",Json(12.)},{"delayed",Json(12.)}});
    for(int i=0;i<5;++i)hospitals.emplace_back(Object{{"position",xy(i*8,i*4)},{"ambulances",Json(3.)},{"capacity",Json(30.)}});
    Json medium(Object{{"map",Json(Object{{"scale",Json(.02)},{"roads",Json(std::move(grid))}})},{"ccps",Json(std::move(sites))},{"hospitals",Json(std::move(hospitals))},{"horizon",Json(180.)},{"curve",Json(2.)},{"policy",Json("Advanced DCT")},{"summary_only",Json(true)},{"dct_time_limit_seconds",Json(.001)}});
    auto guarded=runDynamic(medium);const auto& guardedRow=required(guarded,"Advanced DCT");
    check(required(required(guardedRow,"final"),"admitted").get<double>()==144,"Medium MILP timeout lost feasible transports");
    medium.get<Object>()["policy"]=Json("Greedy Survival");auto greedyMedium=runDynamic(medium);
    check(score(guardedRow)+1e-8>=score(required(greedyMedium,"Greedy Survival")),"Guard accepted a worse nominal plan than greedy");
    medium.get<Object>()["policy"]=Json("Adaptive Rollout");medium.get<Object>()["rollout_work_budget"]=Json(1000.);
    auto budgetRun=runDynamic(medium);auto& search=required(budgetRun,"Adaptive Rollout");
    check(score(search)+1e-8>=score(required(greedyMedium,"Greedy Survival")),"Budget exhaustion lost the greedy seed");
    check(required(array(required(search,"rollout_diagnostics")).front(),"budget_limited").get<bool>(),"Rollout budget not enforced");
    auto directed=parse(R"({"map":{"scale":0.1,"roads":[[[0,0],[10,0]],[[10,0],[10,10],[0,0]]],"road_directions":[1,1]},"horizon":10,"curve":2,"ccps":[{"position":[10,0],"immediate":1,"delayed":0}],"hospitals":[{"position":[0,0],"ambulances":1,"capacity":1}],"policy":"All"})");
    auto directedRun=runDynamic(directed);
    double arrival=(1+1+std::sqrt(2.))*60/35;
    for(auto& [name,row]:directedRun.get<Object>())check(std::abs(score(row)-survival(2,0,arrival))<1e-8,"Dynamic ignored directed road geometry");
    std::cout<<"OSM XML, dynamic incidents, all five policies, playback, CDF probabilities, horizon, batches, capacity sweeps and RL learning passed.\n";
  }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
