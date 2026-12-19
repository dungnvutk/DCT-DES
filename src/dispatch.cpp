#include "engine.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <deque>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <numeric>
#include <queue>
#include <random>
#include <stdexcept>
#include <tuple>
#include <unordered_map>

#include <interfaces/highs_c_api.h>

namespace dts {
namespace {
using Clock = std::chrono::steady_clock;
double elapsed(Clock::time_point start) { return std::chrono::duration<double>(Clock::now()-start).count(); }
std::vector<int> ambulanceOrigins(const Inputs& in) {
    std::vector<int> result;
    for (int n=0;n<*std::max_element(in.fleet.begin(),in.fleet.end());++n)
        for (int h=0;h<static_cast<int>(in.fleet.size());++h) if (n<in.fleet[h]) result.push_back(h);
    return result;
}

void score(const Inputs& in, Result& result) {
    auto demand=in.demand;
    auto beds=in.beds;
    auto hospital=ambulanceOrigins(in);
    std::vector<int> available(hospital.size());
    for (const auto& t : result.trips) {
        const auto ambulance=t.ambulance-1;
        const int outbound=in.outbound(hospital.at(ambulance),t.site), inbound=in.travel[t.hospital][t.site];
        if (!outbound || !inbound || t.pickup!=available[ambulance]+outbound ||
            t.pickup>in.horizon || t.arrival!=t.pickup+inbound ||
            --demand[t.site][t.triage]<0 || --beds[t.hospital]<0)
            throw std::runtime_error("Solver returned an infeasible trip.");
        hospital[ambulance]=t.hospital;
        available[ambulance]=t.arrival;
        result.score+=survival(in.curve,t.triage,t.arrival);
    }
}

using State=std::array<int,4>;
struct Candidate { Trip trip; double probability; };
using Trace=std::tuple<State,int,double>;
struct SurvivalTable {
    int curve;
    std::vector<std::array<double,2>> probabilities;
    explicit SurvivalTable(const Inputs& in):curve(in.curve),probabilities(2*in.horizon+1){
        for(int t=0;t<int(probabilities.size());++t)for(int c=0;c<2;++c)probabilities[t][c]=survival(curve,c,t);
    }
    double operator()(int triage,int arrival)const{
        return arrival>=0&&arrival<int(probabilities.size())?probabilities[arrival][triage]:survival(curve,triage,arrival);
    }
};

template<typename Choose>
std::vector<Trip> episode(const Inputs& in,const std::vector<int>& origins,const SurvivalTable& probability,Choose choose,bool recordTrips=true) {
    auto demand=in.demand;
    auto beds=in.beds;
    int immediate=0, patients=0;
    for (const auto& row : demand) { immediate+=row[0]; patients+=row[0]+row[1]; }
    const int total=patients;
    int bedsLeft=std::accumulate(beds.begin(),beds.end(),0);
    using Ambulance=std::tuple<int,int,int>;
    std::priority_queue<Ambulance,std::vector<Ambulance>,std::greater<>> queue;
    for (int i=0;i<static_cast<int>(origins.size());++i) queue.emplace(0,i+1,origins[i]);
    std::vector<Trip> trips;
    if(recordTrips)trips.reserve(std::min(patients,bedsLeft));
    std::vector<Candidate> candidates;
    candidates.reserve(in.demand.size()*2*in.beds.size());
    while (!queue.empty() && patients && bedsLeft) {
        const auto [ready,id,origin]=queue.top();
        queue.pop();
        candidates.clear();
        for (int s=0;s<static_cast<int>(demand.size());++s) {
            const int outbound=in.outbound(origin,s), pickup=ready+outbound;
            if (!outbound || pickup>in.horizon) continue;
            for (int t=0;t<2;++t) {
                if (!demand[s][t]) continue;
                for (int h=0;h<static_cast<int>(beds.size());++h) {
                    const int inbound=in.travel[h][s], arrival=pickup+inbound;
                    if (beds[h] && inbound) candidates.push_back({{id,s,t,h,pickup,arrival},probability(t,arrival)});
                }
            }
        }
        if (candidates.empty()) continue;
        const State state{origin,std::min(3,ready*4/in.horizon),std::min(3,immediate*4/patients),
                          std::min(3,patients*4/total)};
        const auto& selected=choose(state,candidates);
        const auto trip=selected.trip;
        if(recordTrips)trips.push_back(trip);
        immediate-=trip.triage==0;
        --patients; --demand[trip.site][trip.triage]; --bedsLeft; --beds[trip.hospital];
        queue.emplace(trip.arrival,id,trip.hospital);
    }
    return trips;
}

const Candidate& select(const std::vector<Candidate>& candidates,int rule) {
    auto key=[rule](const Candidate& c) -> std::tuple<double,double,int> {
        if (rule==1) return {c.trip.arrival,-c.probability,c.trip.pickup};
        if (rule==2) return {c.trip.triage,c.trip.arrival,c.trip.pickup};
        return {-c.probability,c.trip.arrival,c.trip.pickup};
    };
    return *std::min_element(candidates.begin(),candidates.end(),[&](const auto& a,const auto& b){return key(a)<key(b);});
}

enum EventKind { Start, Pickup, Return };
struct Variable { EventKind kind; int hospital, site, minute, triage; };
enum RowKind { StartCount, SiteFlow, HospitalFlow, Demand, Capacity };
struct Model {
    std::vector<Variable> variables;
    std::unordered_map<std::array<int,3>,HighsInt,RowKeyHash> rows;
    std::vector<double> costs, bounds, rowLow, rowHigh, coefficients;
    std::vector<HighsInt> starts, indices;
    HighsInt row(RowKind kind,int a,int b,double low,double high) {
        const auto [at,added]=rows.emplace(std::array<int,3>{kind,a,b},static_cast<HighsInt>(rows.size()));
        if (added) { rowLow.push_back(low); rowHigh.push_back(high); }
        return at->second;
    }
    void add(Variable variable,double limit,double cost,
             std::initializer_list<std::pair<HighsInt,double>> terms) {
        if (variables.size() >= 1'000'000) throw std::runtime_error("The optimization model is too large.");
        variables.push_back(variable);
        bounds.push_back(limit); costs.push_back(cost);
        starts.push_back(static_cast<HighsInt>(indices.size()));
        for (const auto& [row,value] : terms) { indices.push_back(row); coefficients.push_back(value); }
    }
};
}

double survival(int curve,int triage,double arrival) {
    static const double parameters[3][2][3] = {
        {{0.09,17,1.01},{0.57,61,2.03}},
        {{0.24,47,1.3},{0.76,138,2.17}},
        {{0.56,91,1.58},{0.81,160,2.41}}
    };
    const auto& p=parameters[curve-1][triage];
    return p[0]/(1+std::pow(arrival/p[1],p[2]));
}

Result dispatch(const Inputs& in,int method) {
    const auto start=Clock::now();
    const auto origins=ambulanceOrigins(in);
    const SurvivalTable probabilities(in);
    // Each state has a hospital and three four-valued buckets: direct indexing
    // replaces tree lookups on the training hot path.
    std::vector<std::array<std::pair<double,int>,3>> values(in.fleet.size()*64);
    auto stateIndex=[](const State& state){return ((state[0]*4+state[1])*4+state[2])*4+state[3];};
    auto best=[&](const State& state){
        const auto& actions=values[stateIndex(state)];
        double maximum=-1;
        int action=0;
        for (int i=0;i<3;++i) {
            const auto [value,n]=actions[i];
            if (n && value>maximum) { maximum=value; action=i; }
        }
        return action;
    };
    if (method==2) {
        constexpr int trainingEpisodes=200;
        std::mt19937 rng(0);
        std::uniform_real_distribution<double> random(0,1);
        std::uniform_int_distribution<int> action(0,2);
        for (int run=0;run<trainingEpisodes;++run) {
            const auto epsilon=0.05+0.55*(1.0-run/(trainingEpisodes-1.0));
            std::vector<Trace> trace;
            episode(in,origins,probabilities,[&](const State& state,const auto& candidates) -> const Candidate& {
                const int choice=random(rng)<epsilon?action(rng):best(state);
                const auto& trip=select(candidates,choice);
                trace.emplace_back(state,choice,trip.probability);
                return trip;
            },false);
            double future=0;
            for (auto at=trace.rbegin();at!=trace.rend();++at) {
                const auto& [state,choice,reward]=*at;
                future+=reward;
                auto& [value,n]=values[stateIndex(state)][choice];
                value+=(future-value)/++n;
            }
        }
    }
    Result result;
    result.trips=episode(in,origins,probabilities,[&](const State& state,const auto& candidates) -> const Candidate& {
        return select(candidates,method==2?best(state):method==3?1:0);
    });
    std::stable_sort(result.trips.begin(),result.trips.end(),[](const auto& a,const auto& b){return a.pickup<b.pickup;});
    score(in,result);
    result.status=method==2?"Scenario-trained policy":"Dispatch heuristic";
    result.seconds=elapsed(start);
    return result;
}

Result optimize(const Inputs& in,bool immediateFirst) {
    const auto start=Clock::now();
    const int sites=static_cast<int>(in.demand.size()), hospitals=static_cast<int>(in.fleet.size());
    const auto origins=ambulanceOrigins(in);
    const auto fleet=static_cast<int>(origins.size());
    constexpr auto inf=std::numeric_limits<double>::infinity();
    std::vector<std::vector<bool>> reachable(sites, std::vector<bool>(in.horizon+1));
    Model model;
    const SurvivalTable probabilities(in);
    for (int h=0;h<hospitals;++h) {
        if (!in.fleet[h]) continue;
        for (int s=0;s<sites;++s) {
            const auto leg=in.outbound(h,s);
            if (!leg || leg>in.horizon) continue;
            reachable[s][leg]=true;
            model.add({Start,h,s,leg,0},in.fleet[h],0,{
                {model.row(StartCount,h,0,in.fleet[h],in.fleet[h]),1},
                {model.row(SiteFlow,s,leg,-inf,0),-1}
            });
        }
    }
    if (model.variables.empty()) return Result{{},0,elapsed(start),"No reachable pickup"};

    for (int t=0;t<=in.horizon;++t) for (int s=0;s<sites;++s) if (reachable[s][t]) {
        for (int h=0;h<hospitals;++h) {
            const int out=in.outbound(h,s);
            const int leg=in.travel[h][s];
            if (!leg) {
                if(out&&t>=out)model.add({Return,h,s,t,0},fleet,0,{
                    {model.row(HospitalFlow,h,t-out,-inf,0),1},
                    {model.row(SiteFlow,s,t,-inf,0),-1}
                });continue;
            }
            for (int next=0;next<sites;++next) {
                const int onward=in.outbound(h,next);
                if (onward && t+leg+onward<=in.horizon) reachable[next][t+leg+onward]=true;
            }
            const int arrival=t+leg;
            for (int c=0;c<2;++c) {
                const auto objective=probabilities(c,arrival)*(immediateFirst?(c==0?1000.0:0.01):1.0);
                model.add({Pickup,h,s,t,c},std::min(in.demand[s][c],fleet),-objective,{
                    {model.row(SiteFlow,s,t,-inf,0),1},
                    {model.row(HospitalFlow,h,arrival,-inf,0),-1},
                    {model.row(Demand,s,c,-inf,in.demand[s][c]),1},
                    {model.row(Capacity,h,0,-inf,in.beds[h]),1}
                });
            }
            if (out&&t>=out) model.add({Return,h,s,t,0},fleet,0,{
                {model.row(HospitalFlow,h,t-out,-inf,0),1},
                {model.row(SiteFlow,s,t,-inf,0),-1}
            });
        }
    }
    const auto columns=static_cast<HighsInt>(model.variables.size());
    const auto rows=static_cast<HighsInt>(model.rows.size());
    const auto nonzeros=static_cast<HighsInt>(model.indices.size());
    const std::unique_ptr<void,decltype(&Highs_destroy)> solver(Highs_create(),Highs_destroy);
    if (!solver) throw std::runtime_error("Could not initialize HiGHS.");
    auto* handle=solver.get();
    Highs_setBoolOptionValue(handle,"output_flag",0);
    Highs_setDoubleOptionValue(handle,"time_limit",120);
    Highs_setDoubleOptionValue(handle,"mip_rel_gap",0.0);
    std::vector<double> lower(columns), solution(columns);
    std::vector<HighsInt> integrality(columns,kHighsVarTypeInteger);
    if (Highs_passMip(handle,columns,rows,nonzeros,kHighsMatrixFormatColwise,kHighsObjSenseMinimize,
                      0,model.costs.data(),lower.data(),model.bounds.data(),model.rowLow.data(),
                      model.rowHigh.data(),model.starts.data(),model.indices.data(),
                      model.coefficients.data(),integrality.data())==kHighsStatusError ||
        Highs_run(handle)==kHighsStatusError)
        throw std::runtime_error("HiGHS could not solve the model.");
    HighsInt primal=0;
    Highs_getIntInfoValue(handle,"primal_solution_status",&primal);
    if (primal!=kHighsSolutionStatusFeasible ||
        Highs_getSolution(handle,solution.data(),nullptr,nullptr,nullptr)==kHighsStatusError)
        throw std::runtime_error("HiGHS returned no feasible schedule.");

    std::vector<std::deque<int>> unused(hospitals);
    for (int i=0;i<fleet;++i) unused[origins[i]].push_back(i+1);
    std::map<std::pair<int,int>,std::deque<int>> sitesAt,hospitalsAt;
    std::map<int,std::vector<std::pair<Variable,int>>> events;
    auto take=[](std::deque<int>& ids){
        if (ids.empty()) throw std::runtime_error("Could not reconstruct the ambulance schedule.");
        const int id=ids.front(); ids.pop_front(); return id;
    };
    for (int i=0;i<columns;++i) {
        const auto& v=model.variables[i];
        const auto count=static_cast<int>(std::round(solution[i]));
        if (std::abs(solution[i]-count)>1e-5) throw std::runtime_error("Solver returned a fractional schedule.");
        if (!count) continue;
        if (v.kind==Start) {
            for (int n=0;n<count;++n) sitesAt[{v.site,v.minute}].push_back(take(unused[v.hospital]));
        } else {
            const int minute=v.kind==Return?v.minute-in.outbound(v.hospital,v.site):v.minute;
            events[minute].emplace_back(v,count);
        }
    }
    Result result;
    for (const auto& [minute,entries] : events) for (const auto& [v,count] : entries) {
        const int arrival=minute+(v.kind==Return?in.outbound(v.hospital,v.site):in.travel[v.hospital][v.site]);
        for (int n=0;n<count;++n) {
            if (v.kind==Return) sitesAt[{v.site,arrival}].push_back(take(hospitalsAt[{v.hospital,minute}]));
            else {
                const auto id=take(sitesAt[{v.site,minute}]);
                hospitalsAt[{v.hospital,arrival}].push_back(id);
                result.trips.push_back({id,v.site,v.triage,v.hospital,minute,arrival});
            }
        }
    }
    score(in,result);
    result.seconds=elapsed(start);
    result.status=Highs_getModelStatus(handle)==kHighsModelStatusOptimal?"Optimal":"Feasible incumbent";
    return result;
}

void verifyPaper() {
    const std::array<std::vector<std::vector<int>>,2> travel{{
        {{7,5},{11,12},{5,6},{5,6},{4,5},{5,4},{8,9}},
        {{18,25},{21,23},{15,21},{15,22},{15,21},{16,22},{16,17}}
    }};
    const std::array<std::array<double,2>,6> reference{{
        {6.31,3.96},{18.75,18.74},{29.61,29.61},{4.22,1.03},{15.43,13.55},{26.88,26.88}
    }};
    for (int scenario=0;scenario<2;++scenario) for (int c=1;c<=3;++c) {
        const int immediate=20-5*c;
        const Inputs in{travel[scenario],{{immediate,20-immediate},{immediate,20-immediate}},
                        {4,6,3,8,3,8,8},std::vector<int>(7,c),c};
        for (int method=0;method<2;++method) {
            const auto result=optimize(in,method==1);
            const double reported=std::round(result.score*100)/100;
            if (result.status!="Optimal" || result.trips.size()!=40 || reported!=reference[scenario*3+c-1][method])
                throw std::runtime_error("Benchmark mismatch in scenario "+std::to_string(scenario+1));
            std::cout<<"Scenario "<<scenario+1<<", curve "<<c<<", "<<Methods[method]<<": "<<reported<<'\n';
        }
    }
    std::cout<<"All six benchmark cases match Table 4.\n";
}
}

