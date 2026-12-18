#include "engine.hpp"
#include <interfaces/highs_c_api.h>
#include <algorithm>
#include <cmath>
#include <deque>
#include <limits>
#include <map>
#include <memory>
#include <numeric>
#include <queue>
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
enum class Phase { Idle, Pickup, Delivery, Failed, Stranded };
enum class Kind { Failure, Close, Discover, Repair, Open, Arrival };
struct Patient {int site, triage; double injury; State state=State::Waiting; double arrival=-1;double probability=0;};
struct Action {int patient, hospital, out, in;};
struct Vehicle {Point position; Phase phase=Phase::Idle; int patient=-1,hospital=-1,token=0,inbound=0; double start=0,end=0,failedUntil=0;Line path;};
struct Event {double time;Kind kind;int id,token=0;double duration=0,injury=0;int immediate=0,delayed=0;};
using Entry=std::tuple<double,int,int,Event>;
struct Later {bool operator()(const Entry&a,const Entry&b)const{return std::tie(std::get<0>(a),std::get<1>(a),std::get<2>(a))>std::tie(std::get<0>(b),std::get<1>(b),std::get<2>(b));}};
struct Arc {Key from;std::optional<Key> to;int group=-1, hospital=-1, out=-1,in=-1,patient=-1;double score=0;};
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
struct Engine {
    int horizon,curve;bool advanced,immediate,dirty=true,fallback=false; int replans=0,fallbacks=0,seq=0;
    double time=0,scale;std::vector<Line> segments,open;
    std::vector<int> closed,beds;std::vector<Point> sites,hospitals;std::vector<Patient> patients;std::vector<Vehicle> vehicles;
    std::vector<std::deque<Action>> plan;
    std::priority_queue<Entry,std::vector<Entry>,Later> queue;
    std::map<std::pair<Point,Point>,std::optional<Route>> cache;
    std::optional<RoadNetwork> network;
    Array log;
    Engine(const Json&s,bool adv,bool imm=false):advanced(adv),immediate(imm) {
        horizon=s.contains("horizon")?integer(required(s,"horizon"),1,1440):Horizon;
        curve=(s.contains("curve")?integer(required(s,"curve"),1,3):DefaultCurve);
        const auto&m=required(s,"map");scale=number(required(m,"scale"),1e-6,40);
        std::set<std::pair<Point,Point>> seen;
        for(auto& r:array(required(m,"roads"))){Line line;for(auto&p:array(r))line.push_back(point(p,Width,Height));
            for(size_t i=1;i<line.size();++i){auto a=line[i-1],b=line[i];if(a==b)continue;if(b<a)std::swap(a,b);if(seen.emplace(a,b).second)segments.push_back({a,b});}}
        if(segments.empty()||segments.size()>250000)throw std::runtime_error("Invalid dynamic road network");
        closed.resize(segments.size());rebuild();
        for(auto& c:array(required(s,"ccps"))){sites.push_back(point(required(c,"position"),Width,Height));discover(sites.size()-1,integer(required(c,"immediate"),0,1000),integer(required(c,"delayed"),0,1000),0);}
        for(auto& h:array(required(s,"hospitals"))){hospitals.push_back(point(required(h,"position"),Width,Height));beds.push_back(integer(required(h,"capacity"),0,1000));int n=integer(required(h,"ambulances"),0,100);while(n--)vehicles.push_back(Vehicle{hospitals.back()});}
        if(sites.empty()||hospitals.empty()||sites.size()>25||hospitals.size()>25)throw std::runtime_error("Place 1–25 CCPs and hospitals");
        plan.resize(vehicles.size());
        if(s.contains("events"))for(auto& e:array(required(s,"events"))){
            Event v{};v.time=number(required(e,"time"),0,horizon);auto kind=string(required(e,"kind"));
            if(kind=="failure"){v.kind=Kind::Failure;v.id=integer(required(e,"id"),1,vehicles.size())-1;}
            else if(kind=="close"){v.kind=Kind::Close;v.id=integer(required(e,"id"),1,segments.size())-1;}
            else if(kind=="discover"){v.kind=Kind::Discover;v.id=integer(required(e,"id"),1,sites.size())-1;v.immediate=integer(required(e,"immediate"),0,1000);v.delayed=integer(required(e,"delayed"),0,1000);v.injury=number(required(e,"injury"),0,v.time);}
            else throw std::runtime_error("Unknown incident type");
            if(v.kind!=Kind::Discover)v.duration=number(required(e,"duration"),1e-6,1e6);schedule(v);
        }
    }
    void schedule(Event e){queue.emplace(e.time,e.kind==Kind::Arrival?1:0,seq++,e);}
    void rebuild(){open.clear();for(size_t i=0;i<segments.size();++i)if(!closed[i])open.push_back(segments[i]);cache.clear();network.reset();}
    void discover(int site,int n,int m,double injury){for(int t=0;t<2;++t)for(int i=0;i<(t?m:n);++i){if(patients.size()>=50000)throw std::runtime_error("Too many patients");patients.push_back({site,t,injury});}}
    const std::optional<Route>& route(Point a,Point b) {
        auto key=std::pair{a,b};if(auto it=cache.find(key);it!=cache.end())return it->second;
        if(a==b)return cache.emplace(key,Route{0,{a,b}}).first->second;
        if(!network)network.emplace(open);
        auto matrix=network->routes(scale,{b},{a});
        return cache.emplace(key,std::move(matrix[0][0])).first->second;
    }
    double dt(const Route&r){return r.km*60/Speed;}
    int leg(Point a,Point b){const auto& r=route(a,b);return r?std::max(1,int(std::ceil(dt(*r)-1e-9))):-1;}
    void release(Vehicle&v){if(v.hospital>=0)++beds[v.hospital];if(v.patient>=0)patients[v.patient].state=State::Waiting;v.patient=v.hospital=-1;v.phase=Phase::Idle;v.path.clear();++v.token;}
    void drive(int i,Phase phase,Route r,double duration){auto&v=vehicles[i];v.phase=phase;v.path=std::move(r.points);v.start=time;v.end=time+std::max(duration,1e-6);schedule({v.end,Kind::Arrival,i,++v.token});}
    void delivery(int i) {
        auto&v=vehicles[i];std::optional<Route> best;int h=-1;
        for(int j=0;j<int(hospitals.size());++j)if(j==v.hospital||beds[j]>0){const auto& r=route(v.position,hospitals[j]);if(r&&(!best||r->km<best->km)){h=j;best=r;}}
        if(!best){v.phase=Phase::Stranded;v.path.clear();++v.token;return;}
        if(h!=v.hospital){if(v.hospital>=0)++beds[v.hospital];--beds[h];v.hospital=h;}
        double duration=dt(*best);drive(i,Phase::Delivery,std::move(*best),duration);
    }
    void greedy(){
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
                for(int h=0;h<int(hospitals.size());++h)if(beds[h]>0){const auto& onward=route(sites[site],hospitals[h]);if(!onward)continue;double at=time+dt(*r)+dt(*onward);
                    auto key=std::tuple{immediate?double(triage):-survival(curve,triage,at-injury),at,p,h};if(key<best){best=key;path=&*r;selected=it;}}}
            if(path){auto[score,at,p,h]=best;patients[p].state=State::Reserved;--beds[h];v.patient=p;v.hospital=h;
                selected->second.pop_front();if(selected->second.empty())waiting.erase(selected);double duration=dt(*path);drive(i,Phase::Pickup,*path,duration);}
        }
    }
    void start(int i) {
        auto&v=vehicles[i];if(plan[i].empty())return;auto a=plan[i].front();plan[i].pop_front();v.patient=a.patient;v.hospital=a.hospital;
        if(a.hospital>=0&&--beds[a.hospital]<0)throw std::runtime_error("Rolling plan exceeds capacity");
        if(a.in<0){v.phase=Phase::Stranded;return;}
        auto destination=a.out<0?hospitals[a.hospital]:sites[patients[a.patient].site];
        auto r=route(v.position,destination);if(!r)throw std::runtime_error("Planned route unavailable");
        if(a.out>=0){if(patients[a.patient].state!=State::Waiting)throw std::runtime_error("Duplicate patient assignment");patients[a.patient].state=State::Reserved;v.inbound=a.in;}
        drive(i,a.out<0?Phase::Delivery:Phase::Pickup,std::move(*r),a.out<0?a.in:a.out);
    }
    void replan(){
        dirty=false;++replans;
        try {
            int remain=std::max(0,int(std::floor(horizon-time+1e-9)));
            std::map<Group,std::deque<int>> grouped;
            for(int i=0;i<int(patients.size());++i){auto&p=patients[i];if(p.state==State::Waiting||p.state==State::Reserved)grouped[{p.site,p.triage,p.injury}].push_back(i);}
            std::vector<Group> keys;std::vector<std::deque<int>> ids;for(auto&[k,v]:grouped){keys.push_back(k);ids.push_back(v);}
            auto available=beds;int fleet=0;for(auto&v:vehicles)if(v.phase!=Phase::Failed){++fleet;if(v.hospital>=0)++available[v.hospital];}
            const double bonus=patients.size()+vehicles.size()+1;
            Milp model;std::set<std::pair<int,int>> pending,seen;
            auto add=[&](Arc a,int limit,bool onboard=false,bool hold=false){
                std::array<std::pair<HighsInt,double>,4> terms{};
                size_t count=0;
                terms[count++]={model.row(a.from,onboard?1:-inf,a.from[0]==0?1:0),1};
                if(a.to){terms[count++]={model.row(*a.to,-inf,0),-1};auto entry=std::pair{(*a.to)[2],(*a.to)[1]};if(seen.insert(entry).second)pending.insert(entry);}
                if(a.group>=0)terms[count++]={model.row({2,a.group,0},-inf,ids[a.group].size()),1};
                if(a.hospital>=0)terms[count++]={model.row({3,a.hospital,0},-inf,available[a.hospital]),1};
                model.add(a,limit,-(a.score+(onboard&&!hold?bonus:0)),std::span(terms).first(count));
            };
            // Travel times depend on positions and the current road topology,
            // not the time-expanded node. Cache lazily within this replan.
            std::map<Point,std::vector<int>> outbound;
            std::vector<std::vector<int>> inbound(sites.size(),std::vector<int>(hospitals.size(),-2));
            auto trips=[&](Key source,Point pos,int ready,int limit){
                auto [entry,added]=outbound.try_emplace(pos,sites.size(),-2);
                auto& legs=entry->second;
                for(int g=0;g<int(keys.size());++g){auto[site,triage,injury]=keys[g];int& out=legs[site];if(out==-2)out=leg(pos,sites[site]);if(out<0||ready+out>=remain)continue;
                    for(int h=0;h<int(hospitals.size());++h)if(available[h]>0){int& in=inbound[site][h];if(in==-2)in=leg(sites[site],hospitals[h]);int at=ready+out+in;if(in<0||at>remain)continue;
                        add({source,Key{1,h,at},g,h,out,in,-1,survival(curve,triage,time+at-injury)},std::min({int(ids[g].size()),limit,available[h]}));}}
            };
            for(int i=0;i<int(vehicles.size());++i){auto&v=vehicles[i];if(v.phase==Phase::Failed)continue;Key source={0,i,0};
                if(v.patient>=0&&patients[v.patient].state==State::Onboard){
                    add({source,std::nullopt,-1,v.hospital,-1,-1,v.patient,0},1,true,true);
                    auto&p=patients[v.patient];for(int h=0;h<int(hospitals.size());++h)if(available[h]>0){int in=leg(v.position,hospitals[h]);if(in>=0&&in<=remain)add({source,Key{1,h,in},-1,h,-1,in,v.patient,survival(curve,p.triage,time+in-p.injury)},1,true);}
                }else trips(source,v.position,0,1);
            }
            while(!pending.empty()){auto[minute,h]=*pending.begin();pending.erase(pending.begin());trips({1,h,minute},hospitals[h],minute,fleet);}
            auto selected=model.solve();
            std::vector<int> indices;for(int i=0;i<int(selected.size());++i)if(selected[i])indices.push_back(i);
            auto order=[&](int i){auto k=model.arcs[i].from;return std::tuple{k[0],k[2],k[1]};};
            std::stable_sort(indices.begin(),indices.end(),[&](int a,int b){return order(a)<order(b);});
            std::map<Key,std::deque<int>> arrivals;std::vector<std::deque<Action>> plans(vehicles.size());
            for(int index:indices){auto&a=model.arcs[index];for(int n=0;n<selected[index];++n){int i=a.from[1];
                if(a.from[0]!=0){auto&q=arrivals[a.from];if(q.empty())throw std::runtime_error("Invalid ambulance flow");i=q.front();q.pop_front();}
                int p=a.patient;if(a.group>=0){auto&q=ids[a.group];if(q.empty())throw std::runtime_error("Invalid patient flow");p=q.front();q.pop_front();}
                plans[i].push_back({p,a.hospital,a.out,a.in});if(a.to)arrivals[*a.to].push_back(i);}}
            plan=std::move(plans);
        }catch(const std::exception&e){fallback=true;++fallbacks;log.emplace_back("Advanced DCT fallback: "+std::string(e.what()));for(int i=0;i<int(vehicles.size());++i){auto&v=vehicles[i];if(v.phase==Phase::Pickup)release(v);else if(v.phase==Phase::Delivery||v.phase==Phase::Stranded)delivery(i);}return;}
        fallback=false;log.emplace_back("Advanced DCT replan at "+std::to_string(time));
        for(auto&v:vehicles)if(v.phase!=Phase::Failed){if(v.hospital>=0)++beds[v.hospital];v.hospital=-1;if(v.patient>=0&&patients[v.patient].state!=State::Onboard){patients[v.patient].state=State::Waiting;v.patient=-1;}++v.token;v.path.clear();v.phase=v.patient>=0?Phase::Stranded:Phase::Idle;}
        for(int i=0;i<int(vehicles.size());++i)if(vehicles[i].phase!=Phase::Failed)start(i);
    }
    void dispatch(){if(advanced){if(dirty)replan();if(!fallback){for(int i=0;i<int(vehicles.size());++i)if(vehicles[i].phase==Phase::Idle)start(i);return;}}greedy();}
    void advance(double t){for(auto&v:vehicles)if((v.phase==Phase::Pickup||v.phase==Phase::Delivery)&&!v.path.empty()){
        auto dist=[](Point a,Point b){return std::hypot(a[0]-b[0],a[1]-b[1]);};double total=0;
        for(size_t j=1;j<v.path.size();++j)total+=dist(v.path[j-1],v.path[j]);
        double remaining=total*std::clamp((t-v.start)/(v.end-v.start),0.,1.);v.position=v.path.back();
        for(size_t j=1;j<v.path.size();++j){auto a=v.path[j-1],b=v.path[j];double d=dist(a,b);if(d>0&&remaining<=d){double f=remaining/d;v.position={a[0]+f*(b[0]-a[0]),a[1]+f*(b[1]-a[1])};break;}remaining-=d;}
    }time=t;}
    void apply(Event e){
        if(e.kind==Kind::Arrival){auto&v=vehicles[e.id];if(v.token!=e.token)return;
            if(v.phase==Phase::Pickup){patients[v.patient].state=State::Onboard;if(advanced&&(!fallback||dirty)){if(dirty){v.phase=Phase::Stranded;v.path.clear();}else{auto r=route(v.position,hospitals[v.hospital]);if(!r)throw std::runtime_error("Delivery route unavailable");drive(e.id,Phase::Delivery,std::move(*r),v.inbound);}}else delivery(e.id);}
            else if(v.phase==Phase::Delivery){auto&p=patients[v.patient];p.state=State::Admitted;p.arrival=time;p.probability=survival(curve,p.triage,time-p.injury);v.patient=v.hospital=-1;v.phase=Phase::Idle;v.path.clear();}return;
        }
        if(advanced)dirty=true;
        if(e.kind==Kind::Discover)discover(e.id,e.immediate,e.delayed,e.injury);
        else if(e.kind==Kind::Failure){auto&v=vehicles[e.id];if(v.phase==Phase::Pickup)release(v);++v.token;v.path.clear();v.phase=Phase::Failed;v.failedUntil=std::max(v.failedUntil,time+e.duration);schedule({v.failedUntil,Kind::Repair,e.id});}
        else if(e.kind==Kind::Repair){auto&v=vehicles[e.id];if(v.phase==Phase::Failed&&time>=v.failedUntil){if(v.patient>=0){if(advanced)v.phase=Phase::Stranded;else delivery(e.id);}else v.phase=Phase::Idle;}}
        else {if(e.kind==Kind::Close){++closed[e.id];schedule({time+e.duration,Kind::Open,e.id});}else closed[e.id]=std::max(0,closed[e.id]-1);rebuild();
            if(!advanced)for(int i=0;i<int(vehicles.size());++i){auto&v=vehicles[i];if(v.phase==Phase::Pickup)release(v);else if(v.phase==Phase::Delivery)delivery(i);}}
        log.emplace_back("Minute "+std::to_string(time)+": "+std::array<const char*,6>{"failure","close","discover","repair","open","arrival"}[static_cast<int>(e.kind)]+" ID "+std::to_string(e.id+1));
    }
    void step(){double t=std::get<0>(queue.top());advance(t);while(!queue.empty()&&std::get<0>(queue.top())==t){auto e=std::get<3>(queue.top());queue.pop();apply(e);}dispatch();}
    void run(double until){if(!queue.empty()&&std::get<0>(queue.top())==time)step();else dispatch();while(!queue.empty()&&std::get<0>(queue.top())<=until)step();advance(until);}
    double probability(const Patient&p)const{return p.probability;}
    Json frame()const{Array positions,blocked;positions.reserve(vehicles.size());int admitted=0;double score=0;
        for(auto&v:vehicles)positions.emplace_back(Object{{"position",xy(v.position)},{"failed",Json(v.phase==Phase::Failed)},
            {"phase",Json(std::array<const char*,5>{"idle","pickup","delivery","failed","stranded"}[static_cast<int>(v.phase)])}});
        for(size_t i=0;i<closed.size();++i)if(closed[i])blocked.emplace_back(num(i+1));
        for(auto&p:patients){admitted+=p.arrival>=0;score+=probability(p);}
        return Json(Object{{"minute",num(time)},{"vehicles",Json(positions)},{"closed",Json(blocked)},{"admitted",num(admitted)},{"total",num(patients.size())},{"score",num(score)},{"replans",num(replans)},{"fallbacks",num(fallbacks)}});
    }
    Json result(bool frames) {
        Array snapshots;
        if(frames)snapshots.reserve(horizon+1);
        if(frames){if(vehicles.size()*static_cast<size_t>(horizon+1)>250000)throw std::runtime_error("Too many playback frames; shorten the horizon");for(int t=0;t<=horizon;++t){run(t);snapshots.push_back(frame());}}
        else run(horizon);
        Array probs,roads;for(auto&p:patients)probs.push_back(num(probability(p)));
        for(auto&s:segments)roads.emplace_back(Array{xy(s[0]),xy(s[1])});
        return Json(Object{{"final",frame()},{"probabilities",Json(probs)},{"frames",Json(snapshots)},{"segments",Json(roads)},{"log",Json(log)}});
    }
};
}
Json runDynamic(const Json& s){
    auto policy=string(required(s,"policy"));if(policy!="Greedy Survival"&&policy!="Advanced DCT"&&policy!="Immediate-first"&&policy!="All")throw std::runtime_error("Unknown dynamic policy");
    const bool frames=policy!="All"&&!(s.contains("summary_only")&&required(s,"summary_only").is<bool>()&&required(s,"summary_only").get<bool>());
    Object results;
    if(policy=="All"||policy=="Greedy Survival"){Engine e(s,false);results.emplace("Greedy Survival",e.result(frames));}
    if(policy=="All"||policy=="Advanced DCT"){Engine e(s,true);results.emplace("Advanced DCT",e.result(frames));}
    if(policy=="All"||policy=="Immediate-first"){Engine e(s,false,true);results.emplace("Immediate-first",e.result(frames));}
    return Json(results);
}
}
