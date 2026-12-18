#include "engine.hpp"
#include "output_json.hpp"
#include "incidents.hpp"
#include <interfaces/highs_c_api.h>
#include <algorithm>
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
struct Action {std::vector<int> patients;int hospital, out, in;};
struct Vehicle {Point position; Phase phase=Phase::Idle; std::vector<int> patients;int hospital=-1,token=0,inbound=0,trips=0,rescuing=-1,rescueBy=-1; double start=0,end=0,failedUntil=0,fuelUntil=0,transferMinutes=0;Line path;std::vector<double> segmentMinutes;};
struct Event {double time;Kind kind;int id,token=0;double duration=0,injury=0;int immediate=0,delayed=0;double fraction=1;Point position{};};
using Entry=std::tuple<double,int,int,Event>;
struct Later {bool operator()(const Entry&a,const Entry&b)const{return std::tie(std::get<0>(a),std::get<1>(a),std::get<2>(a))>std::tie(std::get<0>(b),std::get<1>(b),std::get<2>(b));}};
struct Arc {Key from;std::optional<Key> to;int group=-1, hospital=-1, out=-1,in=-1,patient=-1;double score=0;int link=-1,site=-1;};
struct Milp {
    std::vector<Arc> arcs;
    std::unordered_map<Key,HighsInt,RowKeyHash> rows;
    std::vector<double> costs,limits,low,high,values;
    std::vector<HighsInt> starts,indices;
    HighsInt row(Key k,double lo,double hi){auto [it,added]=rows.emplace(k,static_cast<HighsInt>(rows.size()));if(added){low.push_back(lo);high.push_back(hi);}return it->second;}
    void add(Arc a,int limit,double cost,std::span<const std::pair<HighsInt,double>> terms){
        if(arcs.size()>=1'000'000)throw std::runtime_error("Rolling MILP exceeds model limit");
        arcs.push_back(a);costs.push_back(cost);limits.push_back(limit);starts.push_back(indices.size());
        for(auto [i,v]:terms){indices.push_back(i);values.push_back(v);}
    }
    std::vector<int> solve() {
        if(arcs.empty())return {};
        const std::unique_ptr<void,decltype(&Highs_destroy)> solver(Highs_create(),Highs_destroy);
        auto* h=solver.get();if(!h)throw std::runtime_error("HiGHS initialization failed");
        Highs_setBoolOptionValue(h,"output_flag",0);Highs_setDoubleOptionValue(h,"time_limit",5);
        Highs_setDoubleOptionValue(h,"mip_rel_gap",0.0);
        std::vector<double> lower(arcs.size()),x(arcs.size());
        std::vector<HighsInt> integ(arcs.size(),kHighsVarTypeInteger);
        if(Highs_passMip(h,arcs.size(),rows.size(),indices.size(),kHighsMatrixFormatColwise,kHighsObjSenseMinimize,0,
            costs.data(),lower.data(),limits.data(),low.data(),high.data(),starts.data(),indices.data(),values.data(),integ.data())==kHighsStatusError||
           Highs_run(h)==kHighsStatusError)throw std::runtime_error("Advanced DCT solve failed");
        HighsInt primal=0;Highs_getIntInfoValue(h,"primal_solution_status",&primal);
        if(primal!=kHighsSolutionStatusFeasible||Highs_getSolution(h,x.data(),nullptr,nullptr,nullptr)==kHighsStatusError)
            throw std::runtime_error("Advanced DCT has no feasible incumbent");
        std::vector<int> selected;std::vector<double> sums(rows.size());
        for(size_t i=0;i<x.size();++i){int n=std::lround(x[i]);if(std::abs(x[i]-n)>1e-5||n<0||n>limits[i])throw std::runtime_error("Invalid solver incumbent");selected.push_back(n);
            auto end=i+1<starts.size()?starts[i+1]:static_cast<HighsInt>(indices.size());
            for(auto j=starts[i];j<end;++j)sums[indices[j]]+=values[j]*n;}
        for(size_t i=0;i<sums.size();++i)if(sums[i]<low[i]-1e-6||sums[i]>high[i]+1e-6)throw std::runtime_error("Infeasible incumbent");
        return selected;
    }
};
// Monte Carlo control over a small set of feasible dispatch heuristics.
// The coarse state summarizes the current fleet/bed/demand context; the
// action selects a ranking rule, never an unconstrained patient assignment.
using RlState=std::array<int,5>; // nearest hospital, time, urgent share, waiting share, bed pressure
struct RlValue {double mean=0;int visits=0;};
struct RlTrace {RlState state;int action;double earned;};
struct TrainingBudget {};
struct DynamicRl {
    int episodes=200,seed=0,completed=0,trainingDecisions=0,unseen=0;
    bool training=false;
    size_t work=0;
    static constexpr size_t workLimit=5'000'000;
    double epsilon=0;
    std::mt19937 rng;
    std::map<RlState,std::array<RlValue,3>> values;
    std::vector<RlTrace> trace;
    std::array<int,3> actions{};
    DynamicRl(int episodes,int seed):episodes(episodes),seed(seed),rng(seed){}
    void spend(size_t n){if(training){work+=n;if(work>workLimit)throw TrainingBudget{};}}
    std::pair<int,bool> select(const RlState& state) {
        int best=0;bool seen=false;double maximum=-inf;
        if(auto it=values.find(state);it!=values.end())for(int a=0;a<3;++a){
            const auto& v=it->second[a];if(v.visits&&v.mean>maximum){best=a;maximum=v.mean;seen=true;}
        }
        if(training&&std::uniform_real_distribution<double>(0,1)(rng)<epsilon)
            best=std::uniform_int_distribution<int>(0,2)(rng);
        return {best,seen};
    }
    void record(const RlState& state,int action,bool seen,double earned){
        if(training)trace.push_back({state,action,earned});
        else {++actions[action];unseen+=!seen;}
    }
    void learn(double total){
        // Every-visit Monte Carlo: realized team reward remaining after
        // each decision, not a proxy prediction or a greedy-label target.
        for(auto& t:trace){auto& v=values[t.state][t.action];v.mean+=(std::max(0.,total-t.earned)-v.mean)/++v.visits;}
        trainingDecisions+=int(trace.size());++completed;
    }
    Json info()const{return Json(Object{{"seed",num(seed)},{"requested_episodes",num(episodes)},{"training_episodes",num(completed)},
        {"training_decisions",num(trainingDecisions)},{"learned_states",num(values.size())},{"budget_limited",Json(work>workLimit)},
        {"unseen_state_dispatches",num(unseen)},{"action_counts",Json(Object{{"Greedy Survival",num(actions[0])},{"Earliest Arrival",num(actions[1])},{"Immediate-first",num(actions[2])}})}});}
};
struct Engine {
    int horizon,curve,capacity;bool advanced,immediate,dirty=true,fallback=false; int replans=0,fallbacks=0,seq=0;
    double time=0,scale;std::vector<Line> segments,open;
    std::vector<int> closed,beds,shutdowns;incidents::Slowdowns slowdowns;std::vector<double> openSpeeds;int communications=0,transfers=0,deteriorations=0;size_t futureFleet=0;std::vector<Point> sites,hospitals;std::vector<Patient> patients;std::vector<Vehicle> vehicles;
    std::vector<std::deque<Action>> plan;
    std::priority_queue<Entry,std::vector<Entry>,Later> queue;
    std::map<std::pair<Point,Point>,std::optional<Route>> cache;
    std::optional<RoadNetwork> network;
    Array log;
    std::optional<DynamicRl> rl;
    double earned=0;
    Engine(const Json&s,bool adv,bool imm=false,bool learn=false):advanced(adv),immediate(imm) {
        if(learn)rl.emplace(s.contains("rl_training_episodes")?integer(required(s,"rl_training_episodes"),1,200):200,
                            s.contains("rl_seed")?integer(required(s,"rl_seed"),0,2147483647):0);
        horizon=s.contains("horizon")?integer(required(s,"horizon"),1,1440):Horizon;
        curve=(s.contains("curve")?integer(required(s,"curve"),1,3):DefaultCurve);
        capacity=s.contains("ambulance_capacity")?integer(required(s,"ambulance_capacity"),1,1000):1;
        const auto&m=required(s,"map");scale=number(required(m,"scale"),1e-6,40);
        std::set<std::pair<Point,Point>> seen;
        for(auto& r:array(required(m,"roads"))){Line line;for(auto&p:array(r))line.push_back(point(p,Width,Height));
            for(size_t i=1;i<line.size();++i){auto a=line[i-1],b=line[i];if(a==b)continue;if(b<a)std::swap(a,b);if(seen.emplace(a,b).second)segments.push_back({a,b});}}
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
    void rebuild(){open.clear();openSpeeds.clear();for(size_t i=0;i<segments.size();++i)if(!closed[i]){
        open.push_back(segments[i]);if(!slowdowns.active.empty())openSpeeds.push_back(Speed*slowdowns.factor(int(i)));
    }cache.clear();network.reset();}
    void discover(int site,int n,int m,double injury){for(int t=0;t<2;++t)for(int i=0;i<(t?m:n);++i){if(patients.size()>=50000)throw std::runtime_error("Too many patients");patients.push_back({site,t,injury});}}
    const std::optional<Route>& route(Point a,Point b) {
        auto key=std::pair{a,b};if(auto it=cache.find(key);it!=cache.end())return it->second;
        if(a==b)return cache.emplace(key,Route{0,{a,b}}).first->second;
        if(!network){if(openSpeeds.empty())network.emplace(open);else network.emplace(open,openSpeeds);}
        auto matrix=network->routes(scale,{b},{a});
        return cache.emplace(key,std::move(matrix[0][0])).first->second;
    }
    double dt(const Route&r){return r.segmentMinutes.empty()?r.km*60/Speed:r.travelMinutes;}
    int leg(Point a,Point b){const auto& r=route(a,b);return r?std::max(1,int(std::ceil(dt(*r)-1e-9))):-1;}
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
                for(int h=0;h<int(hospitals.size());++h)if(!shutdowns[h]&&beds[h]>0){const auto& onward=route(sites[site],hospitals[h]);if(!onward)continue;double at=time+dt(*r)+dt(*onward);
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
            int rule=immediate?2:0;RlState state{};bool seen=false;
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
                    if(!rl)at=time+dt(*outward)+dt(*inward); // preserve original heuristic ties
                    if(rl){
                        // Only admit actions predicted to arrive by the observation horizon.
                        if(at>horizon)continue;
                        rl->spend(1+groups[s].size());
                    }
                    std::priority_queue<Rank,std::vector<Rank>,std::greater<>> order;
                    std::vector<double> scores;
                    for(size_t g=0;g<groups[s].size();++g){
                        auto it=groups[s][g];auto [site,triage,injury]=it->first;
                        double prob=survival(curve,triage,at-injury);scores.push_back(prob);
                        order.emplace(rule==2?double(triage):-prob,it->second.front(),g,0);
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
            v.inbound=a.in;
        }else for(int p:v.patients)if(patients[p].state!=State::Onboard)throw std::runtime_error("Invalid onboard batch");
        drive(i,a.out<0?Phase::Delivery:Phase::Pickup,std::move(*r),a.out<0?a.in:a.out);
    }
    bool availableForPlan(const Vehicle& v)const{return v.phase!=Phase::Failed&&v.phase!=Phase::Rescue&&v.phase!=Phase::Transfer;}
    void replan(){
        dirty=false;++replans;
        try {
            int remain=std::max(0,int(std::floor(horizon-time+1e-9)));
            std::map<Group,std::deque<int>> grouped;
            for(int i=0;i<int(patients.size());++i){auto&p=patients[i];if(p.state==State::Waiting||p.state==State::Reserved)grouped[{p.site,p.triage,p.injury}].push_back(i);}
            std::vector<Group> keys;std::vector<std::deque<int>> ids;for(auto&[k,v]:grouped){keys.push_back(k);ids.push_back(v);}
            auto available=beds;int fleet=0;for(auto&v:vehicles)if(availableForPlan(v)){++fleet;if(v.hospital>=0)available[v.hospital]+=int(v.patients.size());}
            const double bonus=patients.size()+vehicles.size()+1;
            Milp model;std::set<std::pair<int,int>> pending,seen;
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
                        add({source,Key{1,h,at},g,h,out,in,-1,survival(curve,triage,time+at-injury)},std::min({int(ids[g].size()),limit,available[h]}));}}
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
                            double score=survival(curve,triage,time+at-injury);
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
                        double score=0;for(int id:v.patients){const auto& q=patients[id];score+=survival(curve,q.triage,time+in-q.injury);}
                        add({source,Key{1,h,in},-1,h,-1,in,p,score},1,true,false,count);
                    }
                }else trips(source,v.position,0,1);
            }
            while(!pending.empty()){auto[minute,h]=*pending.begin();pending.erase(pending.begin());trips({1,h,minute},hospitals[h],minute,fleet);}
            auto selected=model.solve();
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
                    plans[i].push_back({std::move(batch),a.hospital,a.out,a.in});if(a.to)arrivals[*a.to].push_back(i);
                }
            }
            plan=std::move(plans);
        }catch(const std::exception&e){fallback=true;++fallbacks;log.emplace_back("Advanced DCT fallback: "+std::string(e.what()));for(int i=0;i<int(vehicles.size());++i){auto&v=vehicles[i];if(v.phase==Phase::Pickup)release(v);else if(v.phase==Phase::Delivery||v.phase==Phase::Stranded)delivery(i);}return;}
        fallback=false;log.emplace_back("Advanced DCT replan at "+std::to_string(time));
        for(auto&v:vehicles)if(availableForPlan(v)){
            if(v.hospital>=0)beds[v.hospital]+=int(v.patients.size());v.hospital=-1;
            if(!v.patients.empty()&&patients[v.patients.front()].state!=State::Onboard){for(int p:v.patients)patients[p].state=State::Waiting;v.patients.clear();}
            ++v.token;v.path.clear();v.phase=v.patients.empty()?Phase::Idle:Phase::Stranded;
        }
        for(int i=0;i<int(vehicles.size());++i)if(availableForPlan(vehicles[i]))start(i);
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
                    else{auto r=route(v.position,hospitals[v.hospital]);if(!r)throw std::runtime_error("Delivery route unavailable");drive(i,Phase::Delivery,std::move(*r),v.inbound);}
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
        Object out{{"minute",num(time)},{"slowdowns",slowdowns.json()},{"communication_down",Json(communications>0)},{"transfers",num(transfers)},{"deteriorations",num(deteriorations)},{"admitted",num(admitted)},{"total",num(patients.size())},{"score",num(score)},{"replans",num(replans)},{"fallbacks",num(fallbacks)},{"completed_trips",num(trips)},{"ambulance_capacity",num(capacity)}};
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
        if(rl)result["rl"]=rl->info();
        return output::take(std::move(result));
    }
};
}
Json runDynamic(const Json& s){
    auto policy=string(required(s,"policy"));if(policy!="Greedy Survival"&&policy!="Advanced DCT"&&policy!="Immediate-first"&&policy!="Reinforcement Learning"&&policy!="All")throw std::runtime_error("Unknown dynamic policy");
    const bool frames=policy!="All"&&!(s.contains("summary_only")&&required(s,"summary_only").is<bool>()&&required(s,"summary_only").get<bool>());
    Object results;
    if(policy=="All"||policy=="Greedy Survival"){Engine e(s,false);output::put(results,"Greedy Survival",e.result(frames));}
    if(policy=="All"||policy=="Advanced DCT"){Engine e(s,true);output::put(results,"Advanced DCT",e.result(frames));}
    if(policy=="All"||policy=="Immediate-first"){Engine e(s,false,true);output::put(results,"Immediate-first",e.result(frames));}
    if(policy=="All"||policy=="Reinforcement Learning"){Engine e(s,false,false,true);output::put(results,"Reinforcement Learning",e.result(frames));}
    return output::take(std::move(results));
}
}
