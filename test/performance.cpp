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
Json xy(int x,int y){return Json(Array{num(x),num(y)});}
Json grid(int n,const char* policy,const char* method,int horizon,int patients){
    Array roads,ccps,hospitals;
    for(int x=0;x<n-1;++x)for(int y=0;y<n;++y)
        roads.emplace_back(Array{xy(x*4,y*4),xy((x+1)*4,y*4)});
    for(int x=0;x<n;++x)for(int y=0;y<n-1;++y)
        roads.emplace_back(Array{xy(x*4,y*4),xy(x*4,(y+1)*4)});
    for(int i=0;i<6;++i)ccps.emplace_back(Object{
        {"position",xy((n-3-i*2)*4,(n-3-i)*4)},{"immediate",num(patients/2)},{"delayed",num(patients-patients/2)}});
    for(int i=0;i<5;++i)hospitals.emplace_back(Object{
        {"position",xy(i*8,i*4)},{"ambulances",num(3)},{"capacity",num(patients*6/5+2)}});
    return Json(Object{{"map",Json(Object{{"scale",num(.02)},{"roads",Json(std::move(roads))}})},
        {"curve",num(2)},{"horizon",num(horizon)},{"method",Json(method)},{"policy",Json(policy)},
        {"ccps",Json(std::move(ccps))},{"hospitals",Json(std::move(hospitals))}});
}
void benchmark(const char* name,const Json& input,bool dynamic){
    using Clock=std::chrono::steady_clock;
    std::vector<double> samples;
    double score=0;
    for(int i=0;i<5;++i){
        auto start=Clock::now();
        auto output=dynamic?runDynamic(input):runScenario(input);
        // Include output serialization, as the browser HTTP API does.
        const auto bytes=output.serialize();
        samples.push_back(std::chrono::duration<double>(Clock::now()-start).count());
        if(bytes.empty())throw std::runtime_error("Empty benchmark output");
        if(dynamic)score=required(required(required(output,string(required(input,"policy"))),"final"),"score").get<double>();
        else score=required(required(required(output,"results"),string(required(input,"method"))),"score").get<double>();
    }
    std::sort(samples.begin(),samples.end());
    std::cout<<name<<": "<<std::fixed<<std::setprecision(4)<<samples[2]<<" s median; expected survivors "<<score<<'\n';
}
}
int main(){
    try{
        benchmark("Dynamic Greedy Survival (42x42 grid)",grid(42,"Greedy Survival","DCT",180,24),true);
        benchmark("Dynamic Immediate-first (42x42 grid)",grid(42,"Immediate-first","DCT",180,24),true);
        benchmark("Static RL (15x15 grid)",grid(15,"Greedy Survival","Reinforcement Learning",180,100),false);
        benchmark("Static routing and greedy (85x85 grid)",grid(85,"Greedy Survival","Greedy Survival",240,24),false);
    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
