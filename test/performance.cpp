#include "engine.hpp"
#include <algorithm>
#include <chrono>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

using namespace dts;
namespace {
Json num(double v){return Json(v);}
Json xy(double x,double y){return Json(Array{num(x),num(y)});}
Json grid(int n,const char* policy,const char* method,int horizon,int patients,bool offNode=false,int fleet=3,int capacity=1){
    Array roads,ccps,hospitals;
    for(int x=0;x<n-1;++x)for(int y=0;y<n;++y)
        roads.emplace_back(Array{xy(x*4,y*4),xy((x+1)*4,y*4)});
    for(int x=0;x<n;++x)for(int y=0;y<n-1;++y)
        roads.emplace_back(Array{xy(x*4,y*4),xy(x*4,(y+1)*4)});
    for(int i=0;i<6;++i)ccps.emplace_back(Object{
        {"position",xy((n-3-i*2)*4+(offNode?1.25:0),(n-3-i)*4+(offNode?.3:0))},{"immediate",num(patients/2)},{"delayed",num(patients-patients/2)}});
    for(int i=0;i<5;++i)hospitals.emplace_back(Object{
        {"position",xy(i*8+(offNode?1.5:0),i*4+(offNode?.5:0))},{"ambulances",num(fleet)},{"capacity",num(patients*6/5+2)}});
    return Json(Object{{"map",Json(Object{{"scale",num(.02)},{"roads",Json(std::move(roads))}})},
        {"curve",num(2)},{"horizon",num(horizon)},{"ambulance_capacity",num(capacity)},{"method",Json(method)},{"policy",Json(policy)},
        {"ccps",Json(std::move(ccps))},{"hospitals",Json(std::move(hospitals))}});
}
enum class Mode{Static,Dynamic,Research};
void benchmark(const char* name,const Json& input,Mode mode){
    using Clock=std::chrono::steady_clock;
    std::vector<double> samples;
    double score=0,variables=0,solverSeconds=0;int timeouts=0,qualityFallbacks=0;
    for(int i=0;i<5;++i){
        auto start=Clock::now();
        auto output=mode==Mode::Dynamic?runDynamic(input):mode==Mode::Research?runResearch(input):runScenario(input);
        // Include output serialization, as the browser HTTP API does.
        const auto bytes=output.serialize();
        samples.push_back(std::chrono::duration<double>(Clock::now()-start).count());
        if(bytes.empty())throw std::runtime_error("Empty benchmark output");
        if(mode==Mode::Dynamic){
            auto& row=required(output,string(required(input,"policy")));auto& final=required(row,"final");score=required(final,"score").get<double>();
            qualityFallbacks=int(required(final,"quality_fallbacks").get<double>());
            if(row.contains("solver_diagnostics")){solverSeconds=0;timeouts=0;for(auto& diag:array(required(row,"solver_diagnostics"))){
                if(diag.contains("variables"))variables=std::max(variables,required(diag,"variables").get<double>());
                if(diag.contains("solver_seconds"))solverSeconds+=required(diag,"solver_seconds").get<double>();
                timeouts+=diag.contains("status")&&string(required(diag,"status"))=="time_limit";}}
        }
        else if(mode==Mode::Research)score=required(required(output,"final"),"score").get<double>();
        else score=required(required(required(output,"results"),string(required(input,"method"))),"score").get<double>();
    }
    std::sort(samples.begin(),samples.end());
    std::cout<<name<<": "<<std::fixed<<std::setprecision(4)<<samples[2]<<" s median; expected survivors "<<score;
    if(variables>0)std::cout<<"; peak MILP variables "<<variables<<"; solver seconds "<<solverSeconds<<"; timeouts "<<timeouts<<"; quality safeguards "<<qualityFallbacks;
    std::cout<<'\n';
}
}
int main(){
    try{
        benchmark("Dynamic Greedy Survival (42x42 grid)",grid(42,"Greedy Survival","DCT",180,24),Mode::Dynamic);
        benchmark("Dynamic Immediate-first (42x42 grid)",grid(42,"Immediate-first","DCT",180,24),Mode::Dynamic);
        benchmark("Static RL (15x15 grid)",grid(15,"Greedy Survival","Reinforcement Learning",180,100),Mode::Static);
        benchmark("Static routing and greedy (85x85 grid)",grid(85,"Greedy Survival","Greedy Survival",240,24),Mode::Static);
        for(int count:{12,24,48}){auto task=grid(42,"Advanced DCT","DCT",180,count);task.get<Object>()["summary_only"]=Json(true);task.get<Object>()["dct_time_limit_seconds"]=num(.25);
            std::string label="Advanced DCT scaling ("+std::to_string(count*6)+" patients, 15 ambulances)";benchmark(label.c_str(),task,Mode::Dynamic);}
        auto disruption=grid(85,"Greedy Survival","DCT",180,24,true,3,3);
        disruption.get<Object>()["summary_only"]=Json(true);
        disruption.get<Object>()["events"]=parse(R"([{"kind":"slow","time":3,"id":1,"duration":20,"speed_factor":0.4},{"kind":"close","time":11,"id":6,"duration":20},{"kind":"fuel","time":8,"id":1,"duration":15},{"kind":"shutdown","time":15,"id":1,"duration":10},{"kind":"reinforce","time":18,"id":2,"ambulances":2},{"kind":"communication","time":25,"duration":8}])");
        benchmark("Dynamic disruptions (85x85 grid, off-node markers)",disruption,Mode::Dynamic);
        auto research=grid(42,"Greedy Survival","DCT",180,100,true,5,3);
        research.get<Object>()["research"]=parse(R"({"hospital_resources":false,"loading_minutes":0,"unloading_minutes":0,"triage_minutes":0,"speed_kmh":35})");
        research.get<Object>()["playback"]=Json(true);
        benchmark("Research playback (42x42 grid, 600 patients, 25 ambulances)",research,Mode::Research);
        research.get<Object>()["playback"]=Json(false);research.get<Object>()["details"]=Json(false);
        benchmark("Research summary (42x42 grid, 600 patients, 25 ambulances)",research,Mode::Research);

    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
