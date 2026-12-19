#include "engine.hpp"
#include "output_json.hpp"
#include "incidents.hpp"
#include "policy.hpp"
#include <interfaces/highs_c_api.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <deque>
#include <limits>
#include <map>
#include <memory>
#include <numeric>
#include <queue>
#include <random>
#include <set>
#include <stdexcept>
#include <tuple>
#include <unordered_map>
#include <span>

namespace dts {
namespace {
constexpr double inf=std::numeric_limits<double>::infinity();
using Key=std::array<int,3>;
using Group=std::tuple<int,int,double>;
Json num(double n){return Json(n);}
Json xy(Point p){return Json(Array{num(p[0]),num(p[1])});}
enum class State { Waiting, Reserved, Onboard, Admitted };
enum class Phase { Idle, Pickup, Delivery, Failed, Stranded, Rescue, Transfer };
enum class Kind { Failure, Close, Discover, Repair, Open, Arrival, Shutdown, Reopen, Slow, Fast, Reinforce, Deteriorate, TransferRequest, NewCcp, Communication, Reconnect, Fuel };
struct Patient {int site, triage; double injury; State state=State::Waiting; double arrival=-1;double probability=0;};
struct Action {std::vector<int> patients;int hospital; double out,in;};
struct Vehicle {Point position; Phase phase=Phase::Idle; std::vector<int> patients;int hospital=-1,token=0,trips=0,rescuing=-1,rescueBy=-1; double start=0,end=0,failedUntil=0,fuelUntil=0,transferMinutes=0;Line path;std::vector<double> segmentMinutes;};
struct Event {double time;Kind kind;int id,token=0;double duration=0,injury=0;int immediate=0,delayed=0;double fraction=1;Point position{};};
using Entry=std::tuple<double,int,int,Event>;
struct Later {bool operator()(const Entry&a,const Entry&b)const{return std::tie(std::get<0>(a),std::get<1>(a),std::get<2>(a))>std::tie(std::get<0>(b),std::get<1>(b),std::get<2>(b));}};
struct Arc {Key from;std::optional<Key> to;int group=-1, hospital=-1, out=-1,in=-1,patient=-1;double score=0;int link=-1,site=-1;};
struct Milp {
    std::vector<Arc> arcs;
    std::unordered_map<Key,HighsInt,RowKeyHash> rows;
    std::vector<double> costs,limits,low,high,values;
    std::vector<HighsInt> starts,indices;size_t maxArcs=100000;
    HighsInt row(Key k,double lo,double hi){auto [it,added]=rows.emplace(k,static_cast<HighsInt>(rows.size()));if(added){low.push_back(lo);high.push_back(hi);}return it->second;}
    void add(Arc a,int limit,double cost,std::span<const std::pair<HighsInt,double>> terms){
        if(arcs.size()>=maxArcs)throw std::runtime_error("Rolling MILP exceeds model limit");
        arcs.push_back(a);costs.push_back(cost);limits.push_back(limit);starts.push_back(indices.size());
        for(auto [i,v]:terms){indices.push_back(i);values.push_back(v);}
    }
    // Build a feasible integer flow on the actual time lattice before HiGHS.
    // Mandatory onboard groups are placed first; optional trips follow in
    // chronological order. Batch passenger variables are seeded together
    // with their linked vehicle-flow variables.
    std::vector<int> seed(std::vector<int> demand,std::vector<int> beds,
                          const std::vector<int>& onboard,int capacity) const {
        std::map<Key,std::vector<int>> outgoing;
        std::map<int,std::vector<int>> cargo;
        for(int i=0;i<int(arcs.size());++i){
            auto& a=arcs[i];if(a.link>=0)cargo[a.link].push_back(i);
            else outgoing[a.from].push_back(i);
        }
        std::vector<int> x(arcs.size());
        std::map<std::pair<int,int>,int> ready; // (minute,hospital) -> vehicles
        auto arrive=[&](const Arc& a){if(a.to)++ready[{(*a.to)[2],(*a.to)[1]}];};
        // Reserve all onboard holds first to prevent stealing another
        // ambulance's existing admission reservation.
        for(auto& [key,list]:outgoing)if(key[0]==0&&onboard[key[1]]>0)
            for(int j:list)if(arcs[j].patient>=0&&arcs[j].in<0&&arcs[j].hospital>=0)
                beds[arcs[j].hospital]-=onboard[key[1]];
        for(auto& [key,list]:outgoing)if(key[0]==0&&onboard[key[1]]>0){
            int n=onboard[key[1]],hold=-1,best=-1;
            for(int j:list)if(arcs[j].patient>=0&&arcs[j].in<0)hold=j;
            if(hold<0)throw std::runtime_error("Missing onboard hold");
            if(arcs[hold].hospital>=0)beds[arcs[hold].hospital]+=n;
            for(int j:list){auto& a=arcs[j];if(a.in<0||a.hospital<0||beds[a.hospital]<n)continue;
                if(best<0||std::tie(a.score,arcs[best].in)>std::tie(arcs[best].score,a.in))best=j;}
            if(best<0)best=hold;
            ++x[best];auto& a=arcs[best];if(a.hospital>=0)beds[a.hospital]-=n;arrive(a);
        }
        auto select=[&](Key key){
            auto at=outgoing.find(key);if(at==outgoing.end())return false;
            int best=-1;double bestScore=-1;std::vector<std::pair<int,int>> bestCargo;
            for(int j:at->second){auto& a=arcs[j];if(a.patient>=0||a.hospital<0||beds[a.hospital]<=0||x[j]>=limits[j])continue;
                double score=0;std::vector<std::pair<int,int>> selected;
                if(a.group>=0){if(demand[a.group]<=0)continue;score=a.score;}
                else if(a.site>=0){
                    auto groups=cargo[j];std::sort(groups.begin(),groups.end(),[&](int l,int r){return std::pair{-arcs[l].score,l}<std::pair{-arcs[r].score,r};});
                    int free=std::min(capacity,beds[a.hospital]);
                    for(int k:groups){int n=std::min({free,demand[arcs[k].group],int(limits[k])-x[k]});if(n<=0)continue;free-=n;score+=n*arcs[k].score;selected.emplace_back(k,n);}
                    if(selected.empty())continue;
                }else continue;
                if(best<0||std::tuple{-score,(*a.to)[2],j}<std::tuple{-bestScore,(*arcs[best].to)[2],best}){best=j;bestScore=score;bestCargo=std::move(selected);}
            }
            if(best<0)return false;
            auto& a=arcs[best];++x[best];
            if(a.group>=0){--demand[a.group];--beds[a.hospital];}
            else for(auto[k,n]:bestCargo){x[k]+=n;demand[arcs[k].group]-=n;beds[a.hospital]-=n;}
            arrive(a);return true;
        };
        for(auto& [key,list]:outgoing)if(key[0]==0&&onboard[key[1]]==0)select(key);
        while(!ready.empty()){auto [key,n]=*ready.begin();ready.erase(ready.begin());while(n--&&select({1,key.second,key.first})){}}
        return x;
    }
    double objective(const std::vector<int>& x)const{
        double result=0;for(size_t i=0;i<x.size();++i)result+=costs[i]*x[i];return result;
    }
    bool feasible(const std::vector<int>& x)const{
        if(x.size()!=arcs.size())return false;
        std::vector<double> sums(rows.size());
        for(size_t i=0;i<x.size();++i){int n=x[i];if(n<0||n>limits[i])return false;
            auto end=i+1<starts.size()?starts[i+1]:static_cast<HighsInt>(indices.size());
            for(auto j=starts[i];j<end;++j)sums[indices[j]]+=values[j]*n;}
        for(size_t i=0;i<sums.size();++i)if(sums[i]<low[i]-1e-6||sums[i]>high[i]+1e-6)return false;
        return true;
    }
    std::vector<int> solve(const std::vector<int>& warm,double limit,double gap,Object& diagnostic) {
        diagnostic["variables"]=num(arcs.size());diagnostic["constraints"]=num(rows.size());
        diagnostic["nonzeros"]=num(indices.size());diagnostic["time_limit_seconds"]=num(limit);
        diagnostic["target_gap"]=num(gap);diagnostic["warm_start_objective"]=num(-objective(warm));
        if(!feasible(warm))throw std::runtime_error("Invalid greedy MILP warm start");
        if(arcs.empty()){diagnostic["status"]=Json("empty");return warm;}
        auto start=std::chrono::steady_clock::now();
        const std::unique_ptr<void,decltype(&Highs_destroy)> solver(Highs_create(),Highs_destroy);
        auto* h=solver.get();if(!h)throw std::runtime_error("HiGHS initialization failed");
        Highs_setBoolOptionValue(h,"output_flag",0);Highs_setDoubleOptionValue(h,"time_limit",limit);
        Highs_setDoubleOptionValue(h,"mip_rel_gap",gap);
        std::vector<double> lower(arcs.size()),x(warm.begin(),warm.end());
        std::vector<HighsInt> integ(arcs.size(),kHighsVarTypeInteger);
        if(Highs_passMip(h,arcs.size(),rows.size(),indices.size(),kHighsMatrixFormatColwise,kHighsObjSenseMinimize,0,
            costs.data(),lower.data(),limits.data(),low.data(),high.data(),starts.data(),indices.data(),values.data(),integ.data())==kHighsStatusError)
            throw std::runtime_error("Advanced DCT model construction failed");
        diagnostic["warm_start_accepted"]=Json(Highs_setSolution(h,x.data(),nullptr,nullptr,nullptr)!=kHighsStatusError);
        auto solveStart=std::chrono::steady_clock::now();
        diagnostic["solver_setup_seconds"]=num(std::chrono::duration<double>(solveStart-start).count());
        auto run=Highs_run(h);auto status=Highs_getModelStatus(h);
        diagnostic["solver_seconds"]=num(std::chrono::duration<double>(std::chrono::steady_clock::now()-solveStart).count());
        diagnostic["status_code"]=num(status);diagnostic["status"]=Json(status==kHighsModelStatusOptimal?"optimal":status==kHighsModelStatusTimeLimit?"time_limit":"other");
        double value=0;
        if(Highs_getDoubleInfoValue(h,"mip_gap",&value)!=kHighsStatusError&&std::isfinite(value))diagnostic["mip_gap"]=num(value);
        if(Highs_getDoubleInfoValue(h,"mip_dual_bound",&value)!=kHighsStatusError&&std::isfinite(value))diagnostic["objective_bound"]=num(-value);
        HighsInt primal=0;Highs_getIntInfoValue(h,"primal_solution_status",&primal);
        std::vector<int> selected;bool valid=run!=kHighsStatusError&&primal==kHighsSolutionStatusFeasible&&Highs_getSolution(h,x.data(),nullptr,nullptr,nullptr)!=kHighsStatusError;
        if(valid){for(double v:x){if(!std::isfinite(v)||v<-.00001||v>1e9||std::abs(v-std::round(v))>1e-5){valid=false;break;}selected.push_back(int(std::lround(v)));}}
        valid=valid&&feasible(selected);
        if(valid)diagnostic["incumbent_objective"]=num(-objective(selected));
        if(!valid||objective(selected)>objective(warm)+1e-8){diagnostic["used_warm_start"]=Json(true);return warm;}
        diagnostic["used_warm_start"]=Json(false);return selected;
    }
};
using policy::RuleLearner;using policy::TrainingBudget;using policy::RlState;
struct Engine {
    int horizon,curve,capacity,planningWindow,modelBudget;double solverLimit,solverGap,planningStep,baseStep;bool adaptiveStep;bool advanced,immediate,rollout,dirty=true,fallback=false; int replans=0,fallbacks=0,seq=0;
    double time=0,scale;std::vector<Line> segments,open;
    std::vector<int> closed,beds,shutdowns,directions,openDirections;incidents::Slowdowns slowdowns;std::vector<double> openSpeeds;int communications=0,transfers=0,deteriorations=0;size_t futureFleet=0;std::vector<Point> sites,hospitals;std::vector<Patient> patients;std::vector<Vehicle> vehicles;
    std::vector<std::deque<Action>> plan;
    std::priority_queue<Entry,std::vector<Entry>,Later> queue;
    std::map<std::pair<Point,Point>,std::optional<Route>> cache;
    std::optional<RoadNetwork> network;
    Array log,solverDiagnostics;int qualityFallbacks=0;
    Array rolloutDiagnostics;int rolloutTrials,rolloutBudget;
    std::optional<RuleLearner> rl;
    double earned=0;
    Engine(const Json&s,bool adv,bool imm=false,bool learn=false,bool search=false):advanced(adv||search),immediate(imm),rollout(search) {
        rolloutTrials=s.contains("rollout_trials")?integer(required(s,"rollout_trials"),1,48):12;
        rolloutBudget=s.contains("rollout_work_budget")?integer(required(s,"rollout_work_budget"),1000,10000000):300000;
        if(learn)rl.emplace(s.contains("rl_training_episodes")?integer(required(s,"rl_training_episodes"),1,200):200,
                            s.contains("rl_seed")?integer(required(s,"rl_seed"),0,2147483647):0);
        horizon=s.contains("horizon")?integer(required(s,"horizon"),1,1440):Horizon;
        curve=(s.contains("curve")?integer(required(s,"curve"),1,3):DefaultCurve);
        capacity=s.contains("ambulance_capacity")?integer(required(s,"ambulance_capacity"),1,1000):1;
        solverLimit=s.contains("dct_time_limit_seconds")?number(required(s,"dct_time_limit_seconds"),.001,120):5;
        solverGap=s.contains("dct_mip_gap")?number(required(s,"dct_mip_gap"),0,1):.01;
        baseStep=planningStep=s.contains("dct_time_step_minutes")?number(required(s,"dct_time_step_minutes"),.25,10):1;
        if(s.contains("dct_adaptive_step")&&!required(s,"dct_adaptive_step").is<bool>())throw std::runtime_error("dct_adaptive_step must be boolean");
        adaptiveStep=!s.contains("dct_adaptive_step")||required(s,"dct_adaptive_step").get<bool>();
        modelBudget=s.contains("dct_model_variable_budget")?integer(required(s,"dct_model_variable_budget"),1000,1000000):100000;
        planningWindow=s.contains("dct_planning_window_minutes")?integer(required(s,"dct_planning_window_minutes"),1,1440):horizon;
        const auto&m=required(s,"map");scale=number(required(m,"scale"),1e-6,40);
        std::map<std::pair<Point,Point>,size_t> seen;
        auto& roads=array(required(m,"roads"));auto dirs=roadDirections(m,roads.size());
        for(size_t j=0;j<roads.size();++j){auto& r=roads[j];Line line;for(auto&p:array(r))line.push_back(point(p,Width,Height));
            for(size_t i=1;i<line.size();++i){auto a=line[i-1],b=line[i];if(a==b)continue;int dir=dirs[j];if(b<a){std::swap(a,b);dir=-dir;}auto [it,added]=seen.emplace(std::pair{a,b},segments.size());if(added){segments.push_back({a,b});directions.push_back(dir);}else if(directions[it->second]!=dir)directions[it->second]=0;}}
        if(segments.empty()||segments.size()>250000)throw std::runtime_error("Invalid dynamic road network");
        closed.resize(segments.size());rebuild();
        for(auto& c:array(required(s,"ccps"))){sites.push_back(point(required(c,"position"),Width,Height));discover(sites.size()-1,integer(required(c,"immediate"),0,1000),integer(required(c,"delayed"),0,1000),0);}
        for(auto& h:array(required(s,"hospitals"))){hospitals.push_back(point(required(h,"position"),Width,Height));beds.push_back(integer(required(h,"capacity"),0,1000));int n=integer(required(h,"ambulances"),0,100);while(n--)vehicles.push_back(Vehicle{hospitals.back()});}
        if(sites.empty()||hospitals.empty()||sites.size()>25||hospitals.size()>25)throw std::runtime_error("Place 1–25 CCPs and hospitals");
        plan.resize(vehicles.size());shutdowns.resize(hospitals.size());futureFleet=vehicles.size();size_t futureSites=sites.size();
        if(s.contains("events"))for(auto& e:array(required(s,"events"))){
            Event v{};v.time=number(required(e,"time"),0,horizon);auto kind=string(required(e,"kind"));
            if(kind=="failure"||kind=="fuel"||kind=="transfer"){
                v.kind=kind=="failure"?Kind::Failure:kind=="fuel"?Kind::Fuel:Kind::TransferRequest;
                v.id=incidents::id(e,"id",2500);
                if(kind=="transfer"){v.immediate=incidents::id(e,"rescue_id",2500);if(v.immediate==v.id)throw std::runtime_error("Rescue ambulance must differ from disabled ambulance");}
            }else if(kind=="close"||kind=="slow"){
                v.kind=kind=="close"?Kind::Close:Kind::Slow;v.id=incidents::id(e,"id",int(segments.size()));
                if(kind=="slow")v.fraction=number(required(e,"speed_factor"),.05,.99);
            }else if(kind=="discover"||kind=="new_ccp"){
                v.kind=kind=="discover"?Kind::Discover:Kind::NewCcp;
                if(kind=="discover")v.id=incidents::id(e,"id",25);else{v.position=incidents::location(e);++futureSites;}
                v.immediate=integer(required(e,"immediate"),0,1000);v.delayed=integer(required(e,"delayed"),0,1000);v.injury=number(required(e,"injury"),0,v.time);
            }else if(kind=="shutdown"||kind=="reinforce"){
                v.id=incidents::id(e,"id",int(hospitals.size()));
                if(kind=="shutdown")v.kind=Kind::Shutdown;else{v.kind=Kind::Reinforce;v.immediate=integer(required(e,"ambulances"),1,100);futureFleet+=v.immediate;}
            }else if(kind=="deteriorate"){v.kind=Kind::Deteriorate;v.id=incidents::id(e,"id",50000);}
            else if(kind=="communication")v.kind=Kind::Communication;
            else throw std::runtime_error("Unsupported Dynamic incident: "+kind+" (capacity and resources are Research-only)");
            if(v.kind!=Kind::Discover&&v.kind!=Kind::NewCcp&&v.kind!=Kind::Reinforce&&v.kind!=Kind::Deteriorate)v.duration=incidents::duration(e,1e6);
            schedule(v);
        }
        if(futureFleet>2500||futureSites>25)throw std::runtime_error("Dynamic supports up to 2500 ambulances and 25 CCPs including scheduled additions");
    }
    void schedule(Event e){queue.emplace(e.time,e.kind==Kind::Arrival?1:0,seq++,e);}
    void rebuild(){open.clear();openSpeeds.clear();openDirections.clear();for(size_t i=0;i<segments.size();++i)if(!closed[i]){
        open.push_back(segments[i]);openDirections.push_back(directions[i]);if(!slowdowns.active.empty())openSpeeds.push_back(Speed*slowdowns.factor(int(i)));
    }cache.clear();network.reset();}
    void discover(int site,int n,int m,double injury){for(int t=0;t<2;++t)for(int i=0;i<(t?m:n);++i){if(patients.size()>=50000)throw std::runtime_error("Too many patients");patients.push_back({site,t,injury});}}
    const std::optional<Route>& route(Point a,Point b) {
        auto key=std::pair{a,b};if(auto it=cache.find(key);it!=cache.end())return it->second;
        if(a==b)return cache.emplace(key,Route{0,{a,b}}).first->second;
        if(!network)network.emplace(open,openSpeeds,openDirections);
        auto matrix=network->routes(scale,{b},{a});
        return cache.emplace(key,std::move(matrix[0][0])).first->second;
    }
    double dt(const Route&r){return r.segmentMinutes.empty()?r.km*60/Speed:r.travelMinutes;}
    int leg(Point a,Point b){const auto& r=route(a,b);return r?std::max(1,int(std::ceil(dt(*r)/planningStep-1e-9))):-1;}
    void release(Vehicle&v){
        if(v.hospital>=0)beds[v.hospital]+=int(v.patients.size());
        for(int p:v.patients)patients[p].state=State::Waiting;
        v.patients.clear();v.hospital=-1;v.phase=Phase::Idle;v.path.clear();++v.token;
    }
    void drive(int i,Phase phase,Route r,double duration){auto&v=vehicles[i];v.phase=phase;v.path=std::move(r.points);v.segmentMinutes=std::move(r.segmentMinutes);v.start=time;v.end=time+std::max(duration,1e-6);schedule({v.end,Kind::Arrival,i,++v.token});}
    void delivery(int i) {
        auto&v=vehicles[i];std::optional<Route> best;int h=-1;
        for(int j=0;j<int(hospitals.size());++j)if(!shutdowns[j]&&(j==v.hospital||beds[j]>=int(v.patients.size()))){const auto& r=route(v.position,hospitals[j]);if(r&&(!best||(slowdowns.active.empty()?r->km<best->km:dt(*r)<dt(*best)))){h=j;best=r;}}
        if(!best){v.phase=Phase::Stranded;v.path.clear();++v.token;return;}
        if(h!=v.hospital){if(v.hospital>=0)beds[v.hospital]+=int(v.patients.size());beds[h]-=int(v.patients.size());v.hospital=h;}
        double duration=dt(*best);drive(i,Phase::Delivery,std::move(*best),duration);
    }
    void greedySingle(){
        // Patients sharing site, triage and injury time have identical scores.
        // Only consider the lowest ID in each group, preserving the old tie break.
        std::map<Group,std::deque<int>> waiting;
        bool grouped=false;
        for(int i=0;i<int(vehicles.size());++i){auto&v=vehicles[i];if(v.phase==Phase::Stranded)delivery(i);if(v.phase!=Phase::Idle)continue;
            if(!grouped){for(int p=0;p<int(patients.size());++p){const auto&patient=patients[p];if(patient.state==State::Waiting)waiting[{patient.site,patient.triage,patient.injury}].push_back(p);}grouped=true;}
            if(waiting.empty())continue;
            std::tuple<double,double,int,int> best={inf,inf,-1,-1};const Route* path=nullptr;
            auto selected=waiting.end();
            for(auto it=waiting.begin();it!=waiting.end();++it){const auto [site,triage,injury]=it->first;int p=it->second.front();
                const auto& r=route(v.position,sites[site]);if(!r)continue;
                for(int h=0;h<int(hospitals.size());++h)if(!shutdowns[h]&&beds[h]>0){const auto& onward=route(sites[site],hospitals[h]);if(!onward)continue;double at=time+std::max(dt(*r),1e-6)+std::max(dt(*onward),1e-6);if(at>horizon+1e-9)continue;
                    auto key=std::tuple{immediate?double(triage):-survival(curve,triage,at-injury),at,p,h};if(key<best){best=key;path=&*r;selected=it;}}}
            if(path){auto[score,at,p,h]=best;patients[p].state=State::Reserved;--beds[h];v.patients={p};v.hospital=h;
                selected->second.pop_front();if(selected->second.empty())waiting.erase(selected);double duration=dt(*path);drive(i,Phase::Pickup,*path,duration);}
        }
    }
    void greedyBatch(){
        // A batch consists of waiting patients at one CCP, all delivered to
        // one hospital. Grouped queues avoid enumerating patient combinations.
        std::map<Group,std::deque<int>> waiting;
        bool grouped=false;
        for(int i=0;i<int(vehicles.size());++i){
            auto& v=vehicles[i];
            if(v.phase==Phase::Stranded)delivery(i);
            if(v.phase!=Phase::Idle)continue;
            if(!grouped){
                if(rl)rl->spend(patients.size()+vehicles.size());
                for(int p=0;p<int(patients.size());++p)if(patients[p].state==State::Waiting){
                    const auto& q=patients[p];waiting[{q.site,q.triage,q.injury}].push_back(p);
                }
                grouped=true;
            }
            if(waiting.empty())continue;
            std::vector<std::vector<decltype(waiting.begin())>> groups(sites.size());
            int count=0,urgentCount=0;
            for(auto it=waiting.begin();it!=waiting.end();++it){
                groups[std::get<0>(it->first)].push_back(it);
                if(rl){count+=int(it->second.size());if(std::get<1>(it->first)==0)urgentCount+=int(it->second.size());}
            }
            int rule=policy::ruleFor(immediate?"Immediate-first":"Greedy Survival");RlState state{};bool seen=false;
            if(rl){
                int origin=0;double nearest=inf;
                for(int h=0;h<int(hospitals.size());++h){
                    double d=std::hypot(v.position[0]-hospitals[h][0],v.position[1]-hospitals[h][1]);
                    if(d<nearest){nearest=d;origin=h;}
                }
                int freeBeds=std::accumulate(beds.begin(),beds.end(),0);
                state={origin,std::min(3,int(time*4/horizon)),std::min(3,urgentCount*4/count),
                    std::min(3,count*4/int(patients.size())),std::min(3,freeBeds*4/count)};
                std::tie(rule,seen)=rl->select(state);
            }
            using Rank=std::tuple<double,int,size_t,size_t>;
            using Choice=std::tuple<double,double,int,std::vector<int>,int>;
            std::optional<Choice> best;const Route* bestPath=nullptr;
            for(int s=0;s<int(sites.size());++s){
                if(groups[s].empty())continue;
                const auto& outward=route(v.position,sites[s]);if(!outward)continue;
                for(int h=0;h<int(hospitals.size());++h){
                    int limit=std::min(capacity,beds[h]);if(shutdowns[h]||limit<=0)continue;
                    const auto& inward=route(sites[s],hospitals[h]);if(!inward)continue;
                    double at=time+std::max(dt(*outward),1e-6)+std::max(dt(*inward),1e-6);
                    if(at>horizon+1e-9)continue;
                    if(rl){
                        rl->spend(1+groups[s].size());
                    }
                    std::priority_queue<Rank,std::vector<Rank>,std::greater<>> order;
                    std::vector<double> scores;
                    for(size_t g=0;g<groups[s].size();++g){
                        auto it=groups[s][g];auto [site,triage,injury]=it->first;
                        double prob=survival(curve,triage,at-injury);scores.push_back(prob);
                        order.emplace(policy::patientRank(rule,triage,prob),it->second.front(),g,0);
                    }
                    std::vector<int> batch;double total=0;int urgent=0;
                    while(!order.empty()&&int(batch.size())<limit){
                        if(rl)rl->spend(1);
                        auto [rank,p,g,index]=order.top();order.pop();batch.push_back(p);total+=scores[g];urgent+=patients[p].triage==0;
                        const auto& ids=groups[s][g]->second;
                        if(index+1<ids.size())order.emplace(rank,ids[index+1],g,index+1);
                    }
                    if(batch.empty())continue;
                    Choice choice{rule==1?at:rule==2?-double(urgent):-total,rule==1?-total:at,-int(batch.size()),std::move(batch),h};
                    if(!best||choice<*best){best=std::move(choice);bestPath=&*outward;}
                }
            }
            if(best){
                if(rl)rl->record(state,rule,seen,earned);
                auto& batch=std::get<3>(*best);int h=std::get<4>(*best);
                for(int p:batch){auto& q=patients[p];q.state=State::Reserved;
                    auto it=waiting.find({q.site,q.triage,q.injury});it->second.pop_front();if(it->second.empty())waiting.erase(it);}
                beds[h]-=int(batch.size());v.patients=std::move(batch);v.hospital=h;
                drive(i,Phase::Pickup,*bestPath,dt(*bestPath));
            }
        }
    }
    void greedy(){if(capacity==1&&!rl)greedySingle();else greedyBatch();}
    void start(int i) {
        auto&v=vehicles[i];if(plan[i].empty())return;auto a=std::move(plan[i].front());plan[i].pop_front();
        if(a.patients.empty()||a.patients.size()>size_t(capacity))throw std::runtime_error("Invalid rolling batch");
        v.patients=std::move(a.patients);v.hospital=a.hospital;
        if(a.hospital>=0&&(beds[a.hospital]-=int(v.patients.size()))<0)throw std::runtime_error("Rolling plan exceeds capacity");
        if(a.in<0){v.phase=Phase::Stranded;return;}
        auto destination=a.out<0?hospitals[a.hospital]:sites[patients[v.patients.front()].site];
        auto r=route(v.position,destination);if(!r)throw std::runtime_error("Planned route unavailable");
        if(a.out>=0){
            int site=patients[v.patients.front()].site;
            for(int p:v.patients){if(patients[p].state!=State::Waiting||patients[p].site!=site)throw std::runtime_error("Invalid patient batch");patients[p].state=State::Reserved;}
        }else for(int p:v.patients)if(patients[p].state!=State::Onboard)throw std::runtime_error("Invalid onboard batch");
        double duration=dt(*r);drive(i,a.out<0?Phase::Delivery:Phase::Pickup,*r,duration);
    }
    bool availableForPlan(const Vehicle& v)const{return v.phase!=Phase::Failed&&v.phase!=Phase::Rescue&&v.phase!=Phase::Transfer;}
    using Plans=std::vector<std::deque<Action>>;
    using Quality=std::pair<int,double>; // delivered onboard first, then predicted survival
    Quality evaluatePlan(const Plans& plans){
        Quality quality{};
        for(int i=0;i<int(plans.size());++i){Point pos=vehicles[i].position;double ready=time;
            for(const auto& a:plans[i]){
                if(a.in<0)break;
                if(a.out>=0){const auto& r=route(pos,sites[patients[a.patients.front()].site]);if(!r)break;
                    ready+=std::max(dt(*r),1e-6);pos=sites[patients[a.patients.front()].site];}
                const auto& r=route(pos,hospitals[a.hospital]);if(!r)break;ready+=std::max(dt(*r),1e-6);pos=hospitals[a.hospital];
                if(ready>horizon+1e-9)break;
                if(a.out<0)quality.first+=a.patients.size();
                for(int id:a.patients){const auto& p=patients[id];quality.second+=survival(curve,p.triage,ready-p.injury);}
            }
        }return quality;
    }
    Plans continuousGreedyPlan(int trial=0,policy::RolloutWork* work=nullptr){
        size_t decision=0;
        auto spend=[&](size_t count=1){if(work)work->spend(count);};
        spend(patients.size()+vehicles.size());
        Plans plans(vehicles.size());auto available=beds;
        std::map<Group,std::deque<int>> waiting;
        for(int p=0;p<int(patients.size());++p){auto& q=patients[p];if(q.state==State::Waiting||q.state==State::Reserved)waiting[{q.site,q.triage,q.injury}].push_back(p);}
        // Existing onboard beds remain reserved until their own delivery is selected.
        for(auto& v:vehicles)if(availableForPlan(v)&&v.hospital>=0&&!onboard(v))available[v.hospital]+=int(v.patients.size());
        using Ready=std::tuple<double,int,Point>;
        std::priority_queue<Ready,std::vector<Ready>,std::greater<>> ready;
        for(int i=0;i<int(vehicles.size());++i){auto& v=vehicles[i];if(!availableForPlan(v))continue;
            if(!onboard(v)){ready.emplace(time,i,v.position);continue;}
            int n=int(v.patients.size());if(v.hospital>=0)available[v.hospital]+=n;
            int h=-1;double in=inf;
            for(int j=0;j<int(hospitals.size());++j)if(!shutdowns[j]&&available[j]>=n){const auto& r=route(v.position,hospitals[j]);if(r&&dt(*r)<in&&time+std::max(dt(*r),1e-6)<=horizon+1e-9){h=j;in=dt(*r);}}
            if(h<0){h=v.hospital;if(h>=0)available[h]-=n;plans[i].push_back({v.patients,h,-1,-1});}
            else{available[h]-=n;plans[i].push_back({v.patients,h,-1,in});ready.emplace(time+std::max(in,1e-6),i,hospitals[h]);}
        }
        while(!ready.empty()&&!waiting.empty()){
            auto [t,i,pos]=ready.top();ready.pop();
            double best=-1,arrival=inf,out=0,in=0;int hospital=-1;std::vector<int> batch;
            ++decision;
            // One candidate per site/hospital; identical patients are ranked
            // by group rather than enumerating combinations.
            for(int site=0;site<int(sites.size());++site){
                spend();auto low=waiting.lower_bound({site,0,-inf});if(low==waiting.end()||std::get<0>(low->first)!=site)continue;
                const auto& outward=route(pos,sites[site]);if(!outward)continue;
                for(int h=0;h<int(hospitals.size());++h){spend();int free=std::min(capacity,available[h]);if(shutdowns[h]||free<=0)continue;
                    const auto& inward=route(sites[site],hospitals[h]);if(!inward)continue;
                    double at=t+std::max(dt(*outward),1e-6)+std::max(dt(*inward),1e-6);if(at>horizon+1e-9)continue;
                    std::vector<std::pair<double,Group>> rank;
                    for(auto it=low;it!=waiting.end()&&std::get<0>(it->first)==site;++it){spend();auto[s,z,injury]=it->first;double p=survival(curve,z,at-injury);double later=trial?survival(curve,z,at-injury+std::max(1.,at-t)):p;rank.emplace_back(-policy::rolloutPatient(trial,z,p,later),it->first);}
                    std::sort(rank.begin(),rank.end());std::vector<int> ids;double score=0,loss=0;int urgent=0;
                    for(auto& [rankValue,g]:rank){auto& q=waiting.at(g);auto [_,z,injury]=g;double p=survival(curve,z,at-injury);
                        double later=trial?survival(curve,z,at-injury+std::max(1.,at-t)):p;
                        for(int id:q){if(int(ids.size())>=free)break;spend();ids.push_back(id);score+=p;loss+=p-later;urgent+=z==0;}if(int(ids.size())>=free)break;}
                    double merit=policy::rolloutTrip(trial,score,loss,urgent,int(ids.size()),at-t,i,site,h,decision);
                    if(!ids.empty()&&std::tuple{-merit,at,ids,h}<std::tuple{-best,arrival,batch,hospital}){best=merit;arrival=at;batch=std::move(ids);hospital=h;out=dt(*outward);in=dt(*inward);}
                }
            }
            if(hospital<0)continue;
            for(int id:batch){auto& q=patients[id];auto it=waiting.find({q.site,q.triage,q.injury});it->second.pop_front();if(it->second.empty())waiting.erase(it);}
            available[hospital]-=int(batch.size());plans[i].push_back({std::move(batch),hospital,out,in});ready.emplace(arrival,i,hospitals[hospital]);
        }return plans;
    }
    void installPlan(){
        fallback=false;
        for(auto&v:vehicles)if(availableForPlan(v)){
            if(v.hospital>=0)beds[v.hospital]+=int(v.patients.size());v.hospital=-1;
            if(!v.patients.empty()&&patients[v.patients.front()].state!=State::Onboard){for(int p:v.patients)patients[p].state=State::Waiting;v.patients.clear();}
            ++v.token;v.path.clear();v.phase=v.patients.empty()?Phase::Idle:Phase::Stranded;
        }
        for(int i=0;i<int(vehicles.size());++i)if(availableForPlan(vehicles[i]))start(i);
    }
    // Refine the best constructive schedule using deterministic trip swaps.
    // Whole batches (including hospital assignment) move together, keeping
    // patients unique and preserving bed usage. Only legal full routes that
    // fit the remaining horizon may replace the current schedule.
    std::optional<double> scoreItinerary(int i,const std::deque<Action>& trips,policy::RolloutWork& work){
        Point pos=vehicles[i].position;double at=time,score=0;
        for(auto& a:trips){
            work.spend(1+a.patients.size());
            if(a.in<0){if(trips.size()!=1||a.out>=0)return {};break;}
            if(a.out>=0){Point site=sites[patients[a.patients.front()].site];auto& r=route(pos,site);if(!r)return {};at+=std::max(dt(*r),1e-6);pos=site;}
            const auto& r=route(pos,hospitals[a.hospital]);if(!r)return {};at+=std::max(dt(*r),1e-6);pos=hospitals[a.hospital];
            if(at>horizon+1e-9)return {};
            for(int p:a.patients)score+=survival(curve,patients[p].triage,at-patients[p].injury);
        }
        return score;
    }
    int refineRollout(Plans& plans,policy::RolloutWork& work,bool& limited){
        std::vector<std::pair<int,size_t>> movable;std::vector<double> scores(plans.size());
        int accepted=0;
        try{
            for(int i=0;i<int(plans.size());++i){
                if(plans[i].empty())continue;
                auto score=scoreItinerary(i,plans[i],work);if(!score)return accepted;scores[i]=*score;
                for(size_t j=0;j<plans[i].size();++j)if(plans[i][j].out>=0)movable.emplace_back(i,j);
            }
            if(movable.size()<2)return accepted;
            size_t attempts=std::min<size_t>(512,8*movable.size());
            for(size_t k=0;k<attempts;++k){
                work.spend();auto [i,j]=movable[policy::rolloutHash(2*k)%movable.size()];auto [a,b]=movable[policy::rolloutHash(2*k+1)%movable.size()];
                if(i==a&&j==b)continue;
                // Work is charged before copying; interrupted refinement
                // never mutates the incumbent schedule.
                size_t copyCost=0;for(auto& t:plans[i])copyCost+=1+t.patients.size();
                if(i!=a)for(auto& t:plans[a])copyCost+=1+t.patients.size();work.spend(copyCost);
                auto x=plans[i];auto y=i==a?std::deque<Action>{}:plans[a];
                if(i==a)std::swap(x[j],x[b]);else std::swap(x[j],y[b]);
                auto left=scoreItinerary(i,x,work);if(!left)continue;
                auto right=i==a?std::optional<double>{0}:scoreItinerary(a,y,work);if(!right)continue;
                if(*left+*right>scores[i]+(i==a?0:scores[a])+1e-9){
                    plans[i]=std::move(x);scores[i]=*left;if(i!=a){plans[a]=std::move(y);scores[a]=*right;}++accepted;
                }
            }
        }catch(const policy::RolloutLimit&){limited=true;}
        return accepted;
    }
    void replanRollout(){
        dirty=false;++replans;
        auto started=std::chrono::steady_clock::now();
        auto best=continuousGreedyPlan();const auto baseline=evaluatePlan(best);auto quality=baseline;
        policy::RolloutWork work(rolloutBudget);int completed=1,selected=0;bool limited=false;
        for(int trial=1;trial<rolloutTrials;++trial){
            try{
                auto candidate=continuousGreedyPlan(trial,&work);
                auto q=evaluatePlan(candidate);++completed;
                if(q.first>quality.first||(q.first==quality.first&&q.second>quality.second+1e-9)){
                    quality=q;selected=trial;best=std::move(candidate);
                }
            }catch(const policy::RolloutLimit&){limited=true;break;}
        }
        int swaps=0;if(!limited&&rolloutTrials>1){swaps=refineRollout(best,work,limited);quality=evaluatePlan(best);}
        rolloutDiagnostics.emplace_back(Object{{"minute",num(time)},{"improving_swaps",num(swaps)},{"baseline_score",num(baseline.second)},{"projected_score",num(quality.second)},{"onboard_delivered",num(quality.first)},{"trials_completed",num(completed)},{"selected_trial",num(selected)},{"work",num(work.used)},{"budget_limited",Json(limited)},{"seconds",num(std::chrono::duration<double>(std::chrono::steady_clock::now()-started).count())}});
        plan=std::move(best);log.emplace_back("Adaptive Rollout replan at "+std::to_string(time)+": selected trial "+std::to_string(selected)+" of "+std::to_string(completed));
        installPlan();
    }
    void replan(){
        if(rollout){replanRollout();return;}
        dirty=false;++replans;
        auto baseline=continuousGreedyPlan();auto baseQuality=evaluatePlan(baseline);
        Object diagnostic{{"minute",num(time)},{"greedy_projected_score",num(baseQuality.second)},{"greedy_onboard_delivered",num(baseQuality.first)}};
        auto modelStart=std::chrono::steady_clock::now();
        try {
            std::map<Group,std::deque<int>> grouped;
            for(int i=0;i<int(patients.size());++i){auto&p=patients[i];if(p.state==State::Waiting||p.state==State::Reserved)grouped[{p.site,p.triage,p.injury}].push_back(i);}
            std::vector<Group> keys;std::vector<std::deque<int>> ids;for(auto&[k,v]:grouped){keys.push_back(k);ids.push_back(v);}
            auto available=beds;int fleet=0;for(auto&v:vehicles)if(availableForPlan(v)){++fleet;if(v.hospital>=0)available[v.hospital]+=int(v.patients.size());}
            const double bonus=patients.size()+vehicles.size()+1;
            planningStep=baseStep;
            if(adaptiveStep){double perTick=double(hospitals.size())*hospitals.size()*(keys.size()+(capacity>1?sites.size():0));
                double projected=perTick*std::min(double(planningWindow),horizon-time)/planningStep;
                if(projected>modelBudget*.8)planningStep=std::min(10.,std::max(baseStep,std::ceil(planningStep*projected/(modelBudget*.8)*4)/4));}
            int remain=std::max(0,int(std::floor(std::min(double(planningWindow),horizon-time)/planningStep+1e-9)));
            diagnostic["planning_step_minutes"]=num(planningStep);diagnostic["planning_window_minutes"]=num(remain*planningStep);diagnostic["variable_budget"]=num(modelBudget);
            Milp model;model.maxArcs=modelBudget;std::set<std::pair<int,int>> pending,seen;
            auto add=[&](Arc a,int limit,bool onboard=false,bool hold=false,int passengerCount=1){
                std::array<std::pair<HighsInt,double>,4> terms{};
                size_t count=0;
                terms[count++]={model.row(a.from,onboard?1:-inf,a.from[0]==0?1:0),1};
                if(a.to){terms[count++]={model.row(*a.to,-inf,0),-1};auto entry=std::pair{(*a.to)[2],(*a.to)[1]};if(seen.insert(entry).second)pending.insert(entry);}
                if(a.group>=0)terms[count++]={model.row({2,a.group,0},-inf,ids[a.group].size()),1};
                if(a.hospital>=0)terms[count++]={model.row({3,a.hospital,0},-inf,available[a.hospital]),double(passengerCount)};
                model.add(a,limit,-(a.score+(onboard&&!hold?bonus*passengerCount:0)),std::span(terms).first(count));
            };
            // Travel times depend on positions and the current road topology,
            // not the time-expanded node. Cache lazily within this replan.
            std::map<Point,std::vector<int>> outbound;
            std::vector<std::vector<int>> inbound(sites.size(),std::vector<int>(hospitals.size(),-2));
            auto singleTrips=[&](Key source,Point pos,int ready,int limit){
                auto [entry,added]=outbound.try_emplace(pos,sites.size(),-2);
                auto& legs=entry->second;
                for(int g=0;g<int(keys.size());++g){auto[site,triage,injury]=keys[g];int& out=legs[site];if(out==-2)out=leg(pos,sites[site]);if(out<0||ready+out>=remain)continue;
                    for(int h=0;h<int(hospitals.size());++h)if(!shutdowns[h]&&available[h]>0){int& in=inbound[site][h];if(in==-2)in=leg(sites[site],hospitals[h]);int at=ready+out+in;if(in<0||at>remain)continue;
                        add({source,Key{1,h,at},g,h,out,in,-1,survival(curve,triage,time+at*planningStep-injury)},std::min({int(ids[g].size()),limit,available[h]}));}}
            };
            // Multi-patient rolling MILP. One integer vehicle-flow column x
            // per feasible trip; integer passenger-flow columns y per group.
            // x <= sum(y) <= capacity*x. Patient demand and hospital bed
            // constraints apply to passengers, not vehicle trips.
            std::vector<std::vector<int>> bySite(sites.size());
            std::vector<int> siteDemand(sites.size());
            for(int g=0;g<int(keys.size());++g){int s=std::get<0>(keys[g]);bySite[s].push_back(g);siteDemand[s]+=int(ids[g].size());}
            auto batchTrips=[&](Key source,Point pos,int ready,int limit){
                auto [entry,added]=outbound.try_emplace(pos,sites.size(),-2);
                auto& legs=entry->second;
                for(int s=0;s<int(sites.size());++s){
                    if(!siteDemand[s])continue;
                    int& out=legs[s];if(out==-2)out=leg(pos,sites[s]);if(out<0||ready+out>=remain)continue;
                    for(int h=0;h<int(hospitals.size());++h){
                        if(shutdowns[h]||available[h]<=0)continue;
                        int& in=inbound[s][h];if(in==-2)in=leg(sites[s],hospitals[h]);int at=ready+out+in;
                        if(in<0||at>remain)continue;
                        int limitX=std::min({limit,available[h],siteDemand[s]});
                        Key target{1,h,at};int link=int(model.arcs.size());
                        auto up=model.row({4,link,0},-inf,0),down=model.row({5,link,0},0,inf);
                        std::array<std::pair<HighsInt,double>,4> tripTerms{{
                            {model.row(source,-inf,source[0]==0?1:0),1},
                            {model.row(target,-inf,0),-1},{up,-double(capacity)},{down,-1}}};
                        Arc trip{source,target,-1,h,out,in,-1,0};trip.site=s;
                        model.add(trip,limitX,0,tripTerms);
                        auto entry=std::pair{at,h};if(seen.insert(entry).second)pending.insert(entry);
                        for(int g:bySite[s]){
                            auto[site,triage,injury]=keys[g];
                            double score=survival(curve,triage,time+at*planningStep-injury);
                            std::array<std::pair<HighsInt,double>,4> passengerTerms{{
                                {model.row({2,g,0},-inf,ids[g].size()),1},
                                {model.row({3,h,0},-inf,available[h]),1},{up,1},{down,1}}};
                            Arc passenger{source,std::nullopt,g,h,out,in,-1,score};passenger.link=link;
                            model.add(passenger,std::min({int(ids[g].size()),available[h],capacity*limitX}),-score,passengerTerms);
                        }
                    }
                }
            };
            auto trips=[&](Key source,Point pos,int ready,int limit){
                if(capacity==1)singleTrips(source,pos,ready,limit);else batchTrips(source,pos,ready,limit);
            };
            for(int i=0;i<int(vehicles.size());++i){auto&v=vehicles[i];if(!availableForPlan(v))continue;Key source={0,i,0};
                if(!v.patients.empty()&&patients[v.patients.front()].state==State::Onboard){
                    int p=v.patients.front(),count=int(v.patients.size());
                    add({source,std::nullopt,-1,v.hospital,-1,-1,p,0},1,true,true,count);
                    for(int h=0;h<int(hospitals.size());++h)if(!shutdowns[h]&&available[h]>=count){
                        int in=leg(v.position,hospitals[h]);if(in<0||in>remain)continue;
                        double score=0;for(int id:v.patients){const auto& q=patients[id];score+=survival(curve,q.triage,time+in*planningStep-q.injury);}
                        add({source,Key{1,h,in},-1,h,-1,in,p,score},1,true,false,count);
                    }
                }else trips(source,v.position,0,1);
            }
            while(!pending.empty()){auto[minute,h]=*pending.begin();pending.erase(pending.begin());trips({1,h,minute},hospitals[h],minute,fleet);}
            std::vector<int> counts,carried(vehicles.size());for(auto& q:ids)counts.push_back(q.size());
            for(int i=0;i<int(vehicles.size());++i)if(availableForPlan(vehicles[i])&&onboard(vehicles[i]))carried[i]=vehicles[i].patients.size();
            diagnostic["model_seconds"]=num(std::chrono::duration<double>(std::chrono::steady_clock::now()-modelStart).count());
            auto warm=model.seed(counts,available,carried,capacity);
            auto selected=model.solve(warm,solverLimit,solverGap,diagnostic);
            std::vector<int> indices;std::map<int,std::vector<std::pair<int,int>>> cargo;
            for(int i=0;i<int(selected.size());++i)if(selected[i]){
                auto& a=model.arcs[i];
                if(a.link>=0)cargo[a.link].emplace_back(a.group,selected[i]);else indices.push_back(i);
            }
            auto order=[&](int i){auto k=model.arcs[i].from;return std::tuple{k[0],k[2],k[1]};};
            std::stable_sort(indices.begin(),indices.end(),[&](int a,int b){return order(a)<order(b);});
            std::map<Key,std::deque<int>> arrivals;std::vector<std::deque<Action>> plans(vehicles.size());
            auto takePatient=[&](int g){auto& q=ids[g];if(q.empty())throw std::runtime_error("Invalid patient flow");int p=q.front();q.pop_front();return p;};
            for(int index:indices){
                auto& a=model.arcs[index];std::vector<int> pooled;size_t offset=0;
                if(a.site>=0){
                    for(auto [g,n]:cargo[index])for(int k=0;k<n;++k)pooled.push_back(takePatient(g));
                    if(pooled.size()<size_t(selected[index])||pooled.size()>size_t(capacity)*selected[index])throw std::runtime_error("Invalid passenger flow");
                }
                for(int n=0;n<selected[index];++n){int i=a.from[1];
                    if(a.from[0]!=0){auto&q=arrivals[a.from];if(q.empty())throw std::runtime_error("Invalid ambulance flow");i=q.front();q.pop_front();}
                    std::vector<int> batch;
                    if(a.site>=0){
                        size_t size=std::min(size_t(capacity),pooled.size()-offset-size_t(selected[index]-n-1));
                        batch.assign(pooled.begin()+offset,pooled.begin()+offset+size);offset+=size;
                    }else if(a.group>=0)batch.push_back(takePatient(a.group));
                    else if(a.patient>=0)batch=vehicles[a.from[1]].patients;
                    if(batch.empty())throw std::runtime_error("Empty rolling batch");
                    plans[i].push_back({std::move(batch),a.hospital,double(a.out),double(a.in)});if(a.to)arrivals[*a.to].push_back(i);
                }
            }
            auto quality=evaluatePlan(plans);
            diagnostic["milp_projected_score"]=num(quality.second);diagnostic["milp_onboard_delivered"]=num(quality.first);
            if(quality.first<baseQuality.first||(quality.first==baseQuality.first&&quality.second+1e-8<baseQuality.second)){
                ++qualityFallbacks;diagnostic["selected_plan"]=Json("continuous_greedy");plan=std::move(baseline);
            }else{diagnostic["selected_plan"]=Json("milp");plan=std::move(plans);}
        }catch(const std::exception&e){++fallbacks;diagnostic["error"]=Json(e.what());diagnostic["selected_plan"]=Json("continuous_greedy");plan=std::move(baseline);log.emplace_back("Advanced DCT fallback: "+std::string(e.what()));}
        solverDiagnostics.emplace_back(std::move(diagnostic));
        log.emplace_back("Advanced DCT replan at "+std::to_string(time));installPlan();
    }
    void dispatch(){if(communications){for(int i=0;i<int(vehicles.size());++i)if(vehicles[i].phase==Phase::Stranded&&!vehicles[i].patients.empty())delivery(i);return;}if(advanced){if(dirty)replan();if(!fallback){for(int i=0;i<int(vehicles.size());++i)if(vehicles[i].phase==Phase::Idle)start(i);return;}}greedy();}
    void advance(double t){for(auto&v:vehicles)if((v.phase==Phase::Pickup||v.phase==Phase::Delivery||v.phase==Phase::Rescue)&&!v.path.empty()){
        auto dist=[](Point a,Point b){return std::hypot(a[0]-b[0],a[1]-b[1]);};double total=0;
        auto weight=[&](size_t j){return v.segmentMinutes.size()+1==v.path.size()?v.segmentMinutes[j-1]:dist(v.path[j-1],v.path[j]);};
        for(size_t j=1;j<v.path.size();++j)total+=weight(j);
        double remaining=total*std::clamp((t-v.start)/(v.end-v.start),0.,1.);v.position=v.path.back();
        for(size_t j=1;j<v.path.size();++j){auto a=v.path[j-1],b=v.path[j];double d=weight(j);if(d>0&&remaining<=d){double f=remaining/d;v.position={a[0]+f*(b[0]-a[0]),a[1]+f*(b[1]-a[1])};break;}remaining-=d;}
    }time=t;}
    bool onboard(const Vehicle& v)const{return !v.patients.empty()&&patients[v.patients.front()].state==State::Onboard;}
    void cancelRescue(int i){
        auto& v=vehicles[i];if(v.rescuing<0)return;
        auto& source=vehicles[v.rescuing];if(source.rescueBy==i)source.rescueBy=-1;
        v.rescuing=-1;v.path.clear();++v.token;if(v.phase!=Phase::Failed)v.phase=Phase::Idle;
        log.emplace_back("Rescue cancelled for A"+std::to_string(i+1));
    }
    void routeRescue(int i){
        auto& v=vehicles[i];if(v.rescuing<0)return;
        const auto& source=vehicles[v.rescuing];
        if(source.phase!=Phase::Failed||time>=source.failedUntil||!onboard(source)){cancelRescue(i);return;}
        const auto& r=route(v.position,source.position);
        if(!r){v.phase=Phase::Rescue;v.path.clear();++v.token;return;}
        drive(i,Phase::Rescue,*r,dt(*r));
    }
    void requestTransfer(int source,int rescuer,double duration){
        incidents::requireIndex(source,vehicles.size(),"Disabled ambulance");incidents::requireIndex(rescuer,vehicles.size(),"Rescue ambulance");
        auto& a=vehicles[source];auto& b=vehicles[rescuer];
        if(communications||a.phase!=Phase::Failed||time>=a.failedUntil||!onboard(a)||a.rescueBy>=0||b.phase!=Phase::Idle||int(a.patients.size())>capacity||!route(b.position,a.position)){
            log.emplace_back("Transfer skipped: source not failed with onboard patients, rescuer unavailable, route blocked, or dispatch offline");return;
        }
        a.rescueBy=rescuer;b.rescuing=source;b.transferMinutes=duration;plan[rescuer].clear();routeRescue(rescuer);
        log.emplace_back("Rescue launched A"+std::to_string(rescuer+1)+" for A"+std::to_string(source+1));
    }
    void topologyChanged(){
        rebuild();
        for(int i=0;i<int(vehicles.size());++i){auto& v=vehicles[i];
            if(v.phase==Phase::Rescue)routeRescue(i);
            else if(!advanced||communications){if(v.phase==Phase::Pickup)release(v);else if(v.phase==Phase::Delivery)delivery(i);}
        }
    }
    void apply(Event e){
        int i=e.id;
        if(e.kind==Kind::Arrival){auto&v=vehicles[i];if(v.token!=e.token)return;
            if(v.phase==Phase::Rescue){
                if(v.rescuing<0)return;
                auto& source=vehicles[v.rescuing];
                if(source.phase!=Phase::Failed||time>=source.failedUntil||!onboard(source)){cancelRescue(i);if(advanced)dirty=true;return;}
                v.position=source.position;v.phase=Phase::Transfer;v.path.clear();schedule({time+v.transferMinutes,Kind::Arrival,i,++v.token});return;
            }
            if(v.phase==Phase::Transfer){
                if(v.rescuing<0)return;auto& source=vehicles[v.rescuing];
                if(source.phase!=Phase::Failed||time>=source.failedUntil||!onboard(source)){cancelRescue(i);if(advanced)dirty=true;return;}
                v.patients=std::move(source.patients);v.hospital=source.hospital;source.hospital=-1;source.rescueBy=-1;source.patients.clear();v.rescuing=-1;++transfers;
                if(advanced&&!communications){v.phase=Phase::Stranded;dirty=true;}else delivery(i);
                log.emplace_back("Patient batch transferred to A"+std::to_string(i+1));return;
            }
            if(v.phase==Phase::Pickup){
                for(int p:v.patients)patients[p].state=State::Onboard;
                if(advanced&&!communications&&(!fallback||dirty)){
                    if(dirty){v.phase=Phase::Stranded;v.path.clear();}
                    else{auto r=route(v.position,hospitals[v.hospital]);if(!r)throw std::runtime_error("Delivery route unavailable");double duration=dt(*r);drive(i,Phase::Delivery,*r,duration);}
                }else delivery(i);
            }else if(v.phase==Phase::Delivery){
                if(shutdowns[v.hospital]){delivery(i);return;}
                for(int id:v.patients){auto&p=patients[id];p.state=State::Admitted;p.arrival=time;p.probability=survival(curve,p.triage,time-p.injury);if(rl)earned+=p.probability;}
                ++v.trips;v.patients.clear();v.hospital=-1;v.phase=Phase::Idle;v.path.clear();
            }return;
        }
        if(advanced)dirty=true;
        if(e.kind==Kind::Discover){incidents::requireIndex(i,sites.size(),"CCP");discover(i,e.immediate,e.delayed,e.injury);}
        else if(e.kind==Kind::NewCcp){sites.push_back(e.position);discover(int(sites.size())-1,e.immediate,e.delayed,e.injury);}
        else if(e.kind==Kind::Reinforce){for(int n=0;n<e.immediate;++n)vehicles.push_back(Vehicle{hospitals[i]});plan.resize(vehicles.size());}
        else if(e.kind==Kind::Deteriorate){incidents::requireIndex(i,patients.size(),"Patient");auto& p=patients[i];if(p.triage==1&&p.state!=State::Admitted){p.triage=0;++deteriorations;}else log.emplace_back("Deterioration skipped: patient already immediate or admitted");}
        else if(e.kind==Kind::Communication){++communications;schedule({time+e.duration,Kind::Reconnect,0});}
        else if(e.kind==Kind::Reconnect)communications=std::max(0,communications-1);
        else if(e.kind==Kind::TransferRequest)requestTransfer(i,e.immediate,e.duration);
        else if(e.kind==Kind::Failure||e.kind==Kind::Fuel){
            incidents::requireIndex(i,vehicles.size(),"Ambulance");auto& v=vehicles[i];
            if(v.rescuing>=0)cancelRescue(i);
            if(v.phase==Phase::Pickup)release(v);
            ++v.token;v.path.clear();v.phase=Phase::Failed;
            if(e.kind==Kind::Failure)v.failedUntil=std::max(v.failedUntil,time+e.duration);else v.fuelUntil=std::max(v.fuelUntil,time+e.duration);
            schedule({std::max(v.failedUntil,v.fuelUntil),Kind::Repair,i});
        }else if(e.kind==Kind::Repair){
            auto& v=vehicles[i];if(v.phase==Phase::Failed&&time>=std::max(v.failedUntil,v.fuelUntil)){
                if(v.rescueBy>=0)cancelRescue(v.rescueBy);
                if(!v.patients.empty()){if(advanced&&!communications)v.phase=Phase::Stranded;else delivery(i);}else v.phase=Phase::Idle;
            }
        }else if(e.kind==Kind::Shutdown||e.kind==Kind::Reopen){
            if(e.kind==Kind::Shutdown){
                ++shutdowns[i];schedule({time+e.duration,Kind::Reopen,i});
                if(!advanced||communications)for(int a=0;a<int(vehicles.size());++a){auto& v=vehicles[a];if(v.hospital!=i)continue;if(v.phase==Phase::Pickup)release(v);else if(v.phase==Phase::Delivery||v.phase==Phase::Stranded)delivery(a);}
            }else shutdowns[i]=std::max(0,shutdowns[i]-1);
        }else if(e.kind==Kind::Slow||e.kind==Kind::Fast){
            slowdowns.change(i,e.fraction,e.kind==Kind::Slow);
            if(e.kind==Kind::Slow){auto end=e;end.time=time+e.duration;end.kind=Kind::Fast;schedule(end);}
            topologyChanged();
        }else if(e.kind==Kind::Close||e.kind==Kind::Open){
            if(e.kind==Kind::Close){++closed[i];schedule({time+e.duration,Kind::Open,i});}else closed[i]=std::max(0,closed[i]-1);
            topologyChanged();
        }
        const std::array<const char*,17> names{"failure","close","discover","repair","open","arrival","shutdown","reopen","slow","fast","reinforce","deteriorate","transfer","new_ccp","communication","reconnect","fuel"};
        log.emplace_back("Minute "+std::to_string(time)+": "+names[static_cast<int>(e.kind)]+" ID "+std::to_string(i+1));
    }
    void step(){double t=std::get<0>(queue.top());advance(t);while(!queue.empty()&&std::get<0>(queue.top())==t){auto e=std::get<3>(queue.top());queue.pop();apply(e);}dispatch();}
    void run(double until){if(!queue.empty()&&std::get<0>(queue.top())==time)step();else dispatch();while(!queue.empty()&&std::get<0>(queue.top())<=until)step();advance(until);}
    void trainRl(){
        // Train on the initial conditions only. Save the real incident
        // queue and restore it untouched before evaluation. Reuse the same
        // routing cache across nominal episodes instead of rebuilding maps.
        if(!rl)return;
        auto initialPatients=patients;auto initialVehicles=vehicles;auto initialBeds=beds;
        auto realEvents=std::move(queue);const int initialSeq=seq;
        auto reset=[&](){patients=initialPatients;vehicles=initialVehicles;beds=initialBeds;queue={};time=0;earned=0;seq=0;};
        rl->training=true;
        for(int episode=0;episode<rl->episodes;++episode){
            reset();rl->trace.clear();
            rl->epsilon=0.05+0.55*(1.-double(episode)/std::max(1,rl->episodes-1));
            try {
                rl->spend(patients.size()+vehicles.size());
                run(horizon);
            }catch(const TrainingBudget&){break;}
            rl->learn(earned);
            if(rl->trace.empty())break; // no feasible nominal decision
        }
        rl->trace.clear();rl->training=false;reset();queue=std::move(realEvents);seq=initialSeq;
        log.emplace_back("RL training: "+std::to_string(rl->completed)+" episodes, "+std::to_string(rl->values.size())+" learned states; future incidents excluded");
    }
    double probability(const Patient&p)const{return p.probability;}
    Json frame()const{Array positions,blocked,ccps,closedHospitals;for(auto p:sites)ccps.push_back(xy(p));for(size_t h=0;h<shutdowns.size();++h)if(shutdowns[h])closedHospitals.push_back(num(h+1));positions.reserve(vehicles.size());int admitted=0;double score=0;
        int trips=0;
        for(auto&v:vehicles){
            int load=0;Array ids;
            for(int p:v.patients){ids.push_back(num(p+1));load+=patients[p].state==State::Onboard;}
            trips+=v.trips;
            positions.emplace_back(Object{{"position",xy(v.position)},{"failed",Json(v.phase==Phase::Failed)},
                {"phase",Json(v.phase==Phase::Rescue&&v.path.empty()?"stranded":v.phase==Phase::Failed&&time>=v.failedUntil&&time<v.fuelUntil?"refueling":std::array<const char*,7>{"idle","pickup","delivery","failed","stranded","rescue","transfer"}[static_cast<int>(v.phase)])},
                {"rescue_target",num(v.rescuing+1)},{"load",num(load)},{"assigned",num(v.patients.size())},{"capacity",num(capacity)},{"patient_ids",Json(std::move(ids))}});
        }
        for(size_t i=0;i<closed.size();++i)if(closed[i])blocked.emplace_back(num(i+1));
        for(auto&p:patients){admitted+=p.arrival>=0;score+=probability(p);}
        Object out{{"minute",num(time)},{"slowdowns",slowdowns.json()},{"communication_down",Json(communications>0)},{"transfers",num(transfers)},{"deteriorations",num(deteriorations)},{"admitted",num(admitted)},{"total",num(patients.size())},{"score",num(score)},{"replans",num(replans)},{"fallbacks",num(fallbacks)},{"quality_fallbacks",num(qualityFallbacks)},{"completed_trips",num(trips)},{"ambulance_capacity",num(capacity)}};
        output::put(out,"vehicles",output::take(std::move(positions)));output::put(out,"closed",output::take(std::move(blocked)));
        output::put(out,"ccps",output::take(std::move(ccps)));output::put(out,"closed_hospitals",output::take(std::move(closedHospitals)));
        return output::take(std::move(out));
    }
    Json result(bool frames) {
        trainRl();
        Array snapshots;
        if(frames)snapshots.reserve(horizon+1);
        if(frames){if(futureFleet*static_cast<size_t>(horizon+1)>250000)throw std::runtime_error("Too many playback frames; shorten the horizon");for(int t=0;t<=horizon;++t){run(t);output::append(snapshots,frame());}}
        else run(horizon);
        Array probs,roads;probs.reserve(patients.size());roads.reserve(segments.size());for(auto&p:patients)probs.push_back(num(probability(p)));
        for(auto&s:segments)roads.emplace_back(Array{xy(s[0]),xy(s[1])});
        Object result;
        output::put(result,"final",frame());output::put(result,"probabilities",output::take(std::move(probs)));
        output::put(result,"frames",output::take(std::move(snapshots)));output::put(result,"segments",output::take(std::move(roads)));
        output::put(result,"log",output::take(std::move(log)));
        if(rl)result["rl"]=rl->info();if(rollout)output::put(result,"rollout_diagnostics",output::take(std::move(rolloutDiagnostics)));else if(advanced)output::put(result,"solver_diagnostics",output::take(std::move(solverDiagnostics)));
        return output::take(std::move(result));
    }
};
}
Json runDynamic(const Json& s){
    auto policy=string(required(s,"policy"));if(policy!="Greedy Survival"&&policy!="Advanced DCT"&&policy!="Immediate-first"&&policy!="Reinforcement Learning"&&policy!=dts::policy::RolloutName&&policy!="All")throw std::runtime_error("Unknown dynamic policy");
    const bool frames=policy!="All"&&!(s.contains("summary_only")&&required(s,"summary_only").is<bool>()&&required(s,"summary_only").get<bool>());
    Object results;
    if(policy=="All"||policy=="Greedy Survival"){Engine e(s,false);output::put(results,"Greedy Survival",e.result(frames));}
    if(policy=="All"||policy=="Advanced DCT"){Engine e(s,true);output::put(results,"Advanced DCT",e.result(frames));}
    if(policy=="All"||policy=="Immediate-first"){Engine e(s,false,true);output::put(results,"Immediate-first",e.result(frames));}
    if(policy=="All"||policy=="Reinforcement Learning"){Engine e(s,false,false,true);output::put(results,"Reinforcement Learning",e.result(frames));}
    if(policy=="All"||policy==dts::policy::RolloutName){Engine e(s,false,false,false,true);output::put(results,dts::policy::RolloutName,e.result(frames));}
    return output::take(std::move(results));
}
}
