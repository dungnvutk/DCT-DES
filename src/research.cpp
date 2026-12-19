#include "research.hpp"
#include "output_json.hpp"
#include "policy.hpp"
#include <interfaces/highs_c_api.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <deque>
#include <limits>
#include <mutex>
#include <numeric>
#include <queue>
#include <random>
#include <tuple>

namespace dts::research {
RoadMap::RoadMap(const Json& project){
    const auto& map=obj(required(project,"map"));const auto& cfg=settings(project);
    if(flag(map,"paper",false))throw std::runtime_error("Research mode requires a routable map, not the paper image");
    scale=number(required(map,"scale"),1e-6,40);
    baseSpeed=real(cfg,"speed_kmh",35,1,200);
    const auto& roads=array(required(map,"roads"));
    const Array* types=map.contains("road_types")?&array(required(map,"road_types")):nullptr;
    if(types&&types->size()!=roads.size())throw std::runtime_error("road_types must match roads");
    const Json* overrides=cfg.contains("road_speeds")?&obj(required(cfg,"road_speeds")):nullptr;
    if(overrides)for(auto& [key,value]:overrides->get<Object>())number(value,1,200);
    std::map<std::pair<Point,Point>,size_t> seen;auto dirs=roadDirections(map,roads.size());
    for(size_t i=0;i<roads.size();++i){
        auto type=types?string((*types)[i]):"unknown";double speed=baseSpeed;
        if(overrides&&overrides->contains(type))speed=number(required(*overrides,type),1,200);
        const auto& line=array(roads[i]);if(line.size()<2)throw std::runtime_error("Road needs two points");
        Point a=point(line[0],Width,Height);
        for(size_t j=1;j<line.size();++j){Point b=point(line[j],Width,Height),first=a,last=b;a=b;
            if(first==last)continue;
            int dir=dirs[i];if(last<first){std::swap(first,last);dir=-dir;}
            auto [it,added]=seen.emplace(std::pair{first,last},segments.size());if(added){segments.push_back({first,last});speeds.push_back(speed);directions.push_back(dir);}else if(directions[it->second]!=dir)directions[it->second]=0;
        }
    }
    if(segments.empty()||segments.size()>250000)throw std::runtime_error("Research mode requires 1–250,000 road segments");
    closed.resize(segments.size());
}
void RoadMap::change(int id,int delta){closed.at(id)=std::max(0,closed.at(id)+delta);network.reset();cache.clear();}
void RoadMap::changeSpeed(int id,double fraction,bool add){slowdowns.change(id,fraction,add);network.reset();cache.clear();}
const std::optional<Route>& RoadMap::route(Point from,Point to){
    auto key=std::pair{from,to};auto at=cache.find(key);if(at!=cache.end())return at->second;
    if(from==to)return cache.emplace(key,Route{0,{from,to},0,{0}}).first->second;
    if(!network){std::vector<Line> open;std::vector<double> rates;std::vector<int> dirs;
        for(size_t i=0;i<segments.size();++i)if(!closed[i]){open.push_back(segments[i]);rates.push_back(speeds[i]*slowdowns.factor(int(i)));dirs.push_back(directions[i]);}
        network.emplace(open,rates,dirs);}
    auto matrix=network->routes(scale,{to},{from});
    return cache.emplace(key,std::move(matrix[0][0])).first->second;
}
}
namespace dts {
namespace {
using namespace research;
using Clock=std::chrono::steady_clock;
constexpr double inf=std::numeric_limits<double>::infinity();
constexpr double tiny=1e-6;
enum class PState{Waiting,Reserved,Onboard,Arrived,Queued,Treating,Recovery,Discharged};
constexpr const char* patientStates[]={"Waiting","Reserved","Onboard","Arrived","Queued","Treating","Recovery","Discharged"};
enum class Phase{Idle,Pickup,Loading,Delivery,Unloading,Failed,Blocked,Rescue,Transfer};
constexpr const char* phases[]={"idle","pickup","loading","delivery","unloading","failed","stranded","rescue","transfer"};
enum class Kind{Reinforce,NewCcp,Close,Open,Failure,Repair,Discover,Capacity,Restore,Shutdown,Reopen,Slow,Fast,Resources,RestoreResources,Deteriorate,Communication,Reconnect,Fuel,TransferRequest,Pickup,Board,Loaded,Arrival,Unload,Triage,Complete,Discharge,RescueArrival,TransferComplete};
struct Event {double time;Kind kind;int id,token=0;double duration=0,injury=0;int n=0,m=0;double fraction=1;Point position{};};
struct Entry{Event e;size_t order;bool operator>(const Entry& b)const{return std::tie(e.time,e.kind,order)>std::tie(b.e.time,b.e.kind,b.order);}};
struct Patient{
    int site,triage,curve,rpm,eta;std::string model;double injury,life,service,recovery,frailty=1,observedLife=1;
    PState state=PState::Waiting;int ambulance=-1,hospital=-1;
    double assigned=-1,pickup=-1,arrival=-1,treated=-1,recovered=-1,discharged=-1,prob=0;
    Array history;
};
struct Hospital {
    Point position;int beds,teams,ors,ambulances;int reduction=0,shutdowns=0,teamReduction=0,orReduction=0,occupied=0,active=0,activeImmediate=0,reserved=0,arrived=0,started=0;
    double occupiedMinutes=0,capacityMinutes=0;
    std::vector<int> queue;
    int capacity()const{return shutdowns?0:std::max(0,beds-reduction);}
    int teamCapacity()const{return shutdowns?0:std::max(0,teams-teamReduction);}
    int orCapacity()const{return shutdowns?0:std::max(0,ors-orReduction);}
};
struct Vehicle {
    Point position;Phase phase=Phase::Idle,paused=Phase::Idle;int hospital=-1,site=-1,token=0,rescuing=-1,rescueBy=-1;Kind nextKind=Kind::Pickup;
    std::vector<int> patients;Route path;Point destination{};
    double birth=0,start=0,end=0,remaining=0,failedUntil=0,fuelUntil=0,transferMinutes=0,distance=0,empty=0,busy=0,travelled=0;
    double tripStart=0,tripPickup=-1,tripArrival=-1;int trips=0;
    bool hospitalHold=false;std::array<uint64_t,5> randomCounts{};
    bool moving()const{return phase==Phase::Pickup||phase==Phase::Delivery||phase==Phase::Rescue;}
};
struct Candidate{int vehicle,site,hospital;std::vector<int> ids;double score=0,arrival=0;int immediate=0;};
struct Itinerary{std::vector<Candidate> trips;double score=0;};
std::mutex milpMutex; // HiGHS sessions from experiments are serialized; heuristic runs remain parallel.
struct Engine {
    const Json& cfg;RoadMap map;int horizon,curve,capacity,seed,seriesStep;
    bool resources,frames,details,useLatent;std::string policy,defaultModel;
    double speedCv,serviceCv,patientCv,stochasticCv,loading,unloading,batchWait,triage,service,recovery,failureRate,repair,discoveryRate,now=0;
    int defaultRpm,defaultEta,discoverImmediate,discoverDelayed,lookaheadMinutes,lookaheadTrips,lookaheadChoices;double solverLimit,solverGap;
    std::mt19937_64 patientRng,incidentRng;dts::policy::RuleLearner* learner=nullptr;int currentRule=dts::policy::Survival;double earned=0;
    std::vector<Point> sites;
    std::vector<Hospital> hospitals;
    std::vector<Vehicle> vehicles;
    std::vector<Patient> patients;
    std::map<int,Json> overrides;
    std::priority_queue<Entry,std::vector<Entry>,std::greater<Entry>> queue;
    size_t order=0;size_t processed=0;
    int rolloutTrials,rolloutBudget,rolloutRounds=0,rolloutFallbacks=0;double rolloutSeconds=0;
    dts::policy::RolloutWork* rolloutWork=nullptr;
    int dispatchRounds=0,solves=0,fallbacks=0,communications=0,transfers=0,deteriorations=0;double solverSeconds=0;
    Array snapshots,logs,tripLog,trajectory,solverDiagnostics,rolloutDiagnostics;
    Engine(const Json& task,bool playback,bool detail,dts::policy::RuleLearner* rl=nullptr):cfg(settings(task)),map(task),frames(playback),details(detail),
      patientRng(0),incidentRng(0),learner(rl){
        horizon=whole(task,"horizon",240,1,1440);seriesStep=whole(task,"series_step",0,0,1440);curve=whole(task,"curve",DefaultCurve,1,3);
        capacity=whole(task,"ambulance_capacity",1,1,1000);
        seed=whole(cfg,"seed",1,0,2147483647);patientRng.seed(seed);incidentRng.seed(uint64_t(seed)+0x9e3779b9u);
        policy=str(task,"policy",str(task,"research_policy","Greedy Survival").c_str());if(!validPolicy(policy))throw std::runtime_error("Unknown research policy");currentRule=dts::policy::ruleFor(policy);
        rolloutTrials=whole(cfg,"rollout_trials",8,1,48);rolloutBudget=whole(cfg,"rollout_work_budget",200000,1000,10000000);
        resources=flag(cfg,"hospital_resources",true);useLatent=flag(cfg,"use_latent_patient_state_for_dispatch",false);
        solverLimit=real(cfg,"solver_time_limit_seconds",2,.001,120);solverGap=real(cfg,"solver_mip_gap",.01,0,1);
        lookaheadMinutes=whole(cfg,"lookahead_minutes",60,1,1440);lookaheadTrips=whole(cfg,"lookahead_trips",4,1,12);lookaheadChoices=whole(cfg,"lookahead_choices_per_vehicle",4,1,16);
        defaultModel=str(cfg,"patient_model","dct");defaultRpm=whole(cfg,"rpm",8,0,12);defaultEta=whole(cfg,"weibull_eta_case",0,0,1);
        speedCv=real(cfg,"speed_cv",0,0,1);serviceCv=real(cfg,"service_cv",0,0,2);patientCv=real(cfg,"patient_cv",0,0,1);stochasticCv=real(cfg,"stochastic_cv",.35,0,1);
        loading=real(cfg,"loading_minutes",2,0,120);unloading=real(cfg,"unloading_minutes",2,0,120);batchWait=real(cfg,"batch_wait_minutes",0,0,120);
        triage=real(cfg,"triage_minutes",2,0,120);service=real(cfg,"treatment_minutes",30,0.01,1440);recovery=real(cfg,"recovery_minutes",60,0,1440);
        failureRate=real(cfg,"failures_per_ambulance_hour",0,0,2);repair=real(cfg,"repair_minutes",20,.01,1440);
        discoveryRate=real(cfg,"discoveries_per_hour",0,0,10);
        discoverImmediate=whole(cfg,"discovery_immediate",1,0,1000);discoverDelayed=whole(cfg,"discovery_delayed",1,0,1000);
        auto& ccpData=array(required(task,"ccps"));auto& hospitalData=array(required(task,"hospitals"));
        if(ccpData.empty()||ccpData.size()>25||hospitalData.empty()||hospitalData.size()>25)throw std::runtime_error("Place 1–25 CCPs and hospitals");
        if(cfg.contains("patient_overrides"))for(auto& o:array(required(cfg,"patient_overrides"))){
            int id=integer(required(o,"id"),1,50000);
            if(!overrides.emplace(id-1,o).second)throw std::runtime_error("Duplicate patient override ID");
        }
        checkModel(defaultModel,defaultRpm,defaultEta,0,patientCv?0.25:1);
        for(const auto& c:ccpData){sites.push_back(point(required(c,"position"),Width,Height));
            discover(int(sites.size())-1,integer(required(c,"immediate"),0,1000),integer(required(c,"delayed"),0,1000),0);}
        for(auto&[id,o]:overrides)if(id>=int(patients.size()))throw std::runtime_error("Patient overrides refer to initial patient IDs only");
        for(const auto& h:hospitalData){Hospital z{};z.position=point(required(h,"position"),Width,Height);z.beds=integer(required(h,"capacity"),0,1000);
            z.ambulances=integer(required(h,"ambulances"),0,100);z.teams=whole(h,"medical_teams",std::max(1,z.beds),0,1000);
            z.ors=whole(h,"operating_rooms",z.teams,0,1000);hospitals.push_back(z);
            for(int i=0;i<z.ambulances;++i){Vehicle v{};v.position=z.position;vehicles.push_back(std::move(v));}}
        if(frames&&vehicles.size()*size_t(horizon+1)>250000)throw std::runtime_error("Playback too large; reduce horizon or fleet");
        int futureFleet=int(vehicles.size()),futureSites=int(sites.size());
        if(task.contains("events")||task.contains("research_events"))for(const auto& e:array(required(task,task.contains("events")?"events":"research_events"))){
            Event v{};v.time=number(required(e,"time"),0,horizon);auto kind=string(required(e,"kind"));
            if(kind=="close"||kind=="slow"){
                v.kind=kind=="close"?Kind::Close:Kind::Slow;v.id=incidents::id(e,"id",int(map.segments.size()));
                if(kind=="slow")v.fraction=number(required(e,"speed_factor"),.05,.99);
            }else if(kind=="failure"||kind=="fuel"||kind=="transfer"){
                v.kind=kind=="failure"?Kind::Failure:kind=="fuel"?Kind::Fuel:Kind::TransferRequest;
                v.id=incidents::id(e,"id",2500);
                if(kind=="transfer"){v.n=incidents::id(e,"rescue_id",2500);if(v.n==v.id)throw std::runtime_error("Rescue ambulance must differ from disabled ambulance");}
            }else if(kind=="discover"||kind=="new_ccp"){
                v.kind=kind=="discover"?Kind::Discover:Kind::NewCcp;
                if(kind=="discover")v.id=incidents::id(e,"id",25);else{v.position=incidents::location(e);++futureSites;}
                v.n=integer(required(e,"immediate"),0,1000);v.m=integer(required(e,"delayed"),0,1000);v.injury=number(required(e,"injury"),0,v.time);
            }else if(kind=="capacity"||kind=="shutdown"||kind=="reinforce"||kind=="resources"){
                v.id=incidents::id(e,"id",int(hospitals.size()));
                if(kind=="capacity"){v.kind=Kind::Capacity;v.n=integer(required(e,"beds_lost"),1,1000);}
                else if(kind=="shutdown")v.kind=Kind::Shutdown;
                else if(kind=="reinforce"){v.kind=Kind::Reinforce;v.n=integer(required(e,"ambulances"),1,100);futureFleet+=v.n;}
                else {if(!resources)throw std::runtime_error("Medical resource shortages require hospital resources enabled");
                    v.kind=Kind::Resources;v.n=integer(required(e,"teams_lost"),0,1000);v.m=integer(required(e,"ors_lost"),0,1000);
                    if(!v.n&&!v.m)throw std::runtime_error("Resource shortage must remove at least one team or OR");}
            }else if(kind=="deteriorate"){v.kind=Kind::Deteriorate;v.id=incidents::id(e,"id",50000);}
            else if(kind=="communication")v.kind=Kind::Communication;
            else throw std::runtime_error("Unknown research incident: "+kind);
            if(v.kind!=Kind::Discover&&v.kind!=Kind::NewCcp&&v.kind!=Kind::Reinforce&&v.kind!=Kind::Deteriorate)v.duration=incidents::duration(e);
            schedule(v);
        }
        if(!futureFleet||futureFleet>2500||futureSites>25)throw std::runtime_error("Research supports 1–2500 ambulances and up to 25 CCPs including scheduled additions");
        if(frames&&size_t(futureFleet)*(horizon+1)>250000)throw std::runtime_error("Playback too large; reduce horizon or fleet including reinforcements");
        // Exogenous incident streams are generated before any policy decision.
        if(failureRate>0)for(int i=0;i<int(vehicles.size());++i)randomFailures(i,0);
        if(discoveryRate>0){std::exponential_distribution<double> interval(discoveryRate/60);std::uniform_int_distribution<int> site(0,int(sites.size())-1);
            for(double t=interval(incidentRng);t<=horizon;t+=interval(incidentRng))schedule({t,Kind::Discover,site(incidentRng),0,0,t,discoverImmediate,discoverDelayed});}
    }
    void randomFailures(int i,double start){
        if(failureRate<=0)return;
        std::exponential_distribution<double> interval(failureRate/60);
        std::seed_seq stream{seed,i,193771};std::mt19937_64 rng(stream);
        for(double t=start+interval(rng);t<=horizon;t+=interval(rng))schedule({t,Kind::Failure,i,0,repair});
    }
    static double draw(std::mt19937_64& rng,double mean,double cv){
        if(!mean||!cv)return mean;
        double sigma=std::sqrt(std::log1p(cv*cv));
        return std::clamp(std::lognormal_distribution<double>(std::log(mean)-sigma*sigma/2,sigma)(rng),mean*.25,mean*4);
    }
    // Independent indexed stochastic streams per vehicle and operation.
    // Different dispatch ordering no longer consumes another vehicle's draw.
    double drawOperation(int i,int kind,double mean,double cv){
        if(!mean||!cv)return mean;
        auto mix=[](uint64_t z){z+=UINT64_C(0x9e3779b97f4a7c15);z=(z^(z>>30))*UINT64_C(0xbf58476d1ce4e5b9);z=(z^(z>>27))*UINT64_C(0x94d049bb133111eb);return z^(z>>31);};
        uint64_t count=vehicles[i].randomCounts[kind]++;
        uint64_t key=mix(seed)^mix(uint64_t(i)+0x123456u)^mix(uint64_t(kind)+0xabcdefu)^mix(count+0x1234abcd);
        auto u=[&](uint64_t n){return (double(mix(key+n)>>12)+.5)/4503599627370496.;};
        double normal=std::sqrt(-2*std::log(u(0)))*std::cos(6.283185307179586*u(1));
        double sigma2=std::log1p(cv*cv);
        return std::clamp(mean*std::exp(std::sqrt(sigma2)*normal-sigma2/2),mean*.25,mean*4);
    }
    void checkModel(const std::string& model,int rpm,int eta,double injury,double life){
        if(model!="dct"&&model!="weibull"&&model!="sacco"&&model!="stochastic")throw std::runtime_error("Unknown patient model");
        if(model=="sacco"&&(horizon-injury)/life>360)throw std::runtime_error("Sacco data cover only 0–360 adjusted minutes; shorten horizon or use another model");
        if(rpm<0||rpm>12||eta<0||eta>1)throw std::runtime_error("Invalid model parameter");
    }
    double probability(const Patient& p,double at)const{
        double elapsed=std::max(0.,at-p.injury)/p.life;
        if(p.model=="weibull")return weibullSurvival(p.eta,p.triage,elapsed);
        if(p.model=="sacco")return rpmSurvival(p.rpm,elapsed);
        if(p.model=="stochastic")return stochasticSurvival(p.curve,p.triage,elapsed,p.frailty);
        return survival(p.curve,p.triage,elapsed);
    }
    double predictedProbability(const Patient& p,double at)const{
        if(useLatent)return probability(p,at);
        double elapsed=std::max(0.,at-p.injury)/p.observedLife;
        if(p.model=="weibull")return weibullSurvival(p.eta,p.triage,elapsed);
        if(p.model=="sacco")return rpmSurvival(p.rpm,elapsed);
        return survival(p.curve,p.triage,elapsed); // nominal frailty=1; realized scoring still uses sampled frailty
    }
    void history(Patient& p,const char* state){if(details)p.history.emplace_back(Object{{"minute",num(now)},{"state",Json(state)},{"ambulance",num(p.ambulance+1)},{"hospital",num(p.hospital+1)}});}
    void discover(int site,int n,int m,double injury){
        for(int t=0;t<2;++t)for(int j=0;j<(t?m:n);++j){
            if(patients.size()>=50000)throw std::runtime_error("Research mode supports up to 50,000 patients");
            Patient p{};p.site=site;p.triage=t;p.curve=curve;p.rpm=defaultRpm;p.eta=defaultEta;p.model=defaultModel;p.injury=injury;
            p.life=draw(patientRng,1,patientCv);p.service=draw(patientRng,service,serviceCv);p.recovery=draw(patientRng,recovery,serviceCv);
            if(auto at=overrides.find(int(patients.size()));at!=overrides.end()){
                auto& o=at->second;p.model=str(o,"model",p.model.c_str());p.curve=whole(o,"curve",p.curve,1,3);p.rpm=whole(o,"rpm",p.rpm,0,12);p.eta=whole(o,"eta_case",p.eta,0,1);
                if(o.contains("triage")){auto tr=string(required(o,"triage"));if(tr!="Immediate"&&tr!="Delayed")throw std::runtime_error("Invalid patient triage override");p.triage=tr=="Delayed";}
                p.service=real(o,"treatment_minutes",p.service,.01,1440);p.recovery=real(o,"recovery_minutes",p.recovery,0,1440);
                p.life=real(o,"lifetime_multiplier",p.life,.25,4);if(o.contains("lifetime_multiplier"))p.observedLife=p.life;p.injury=-real(o,"minutes_before_start",-p.injury,0,1440);
            }
            if(p.model=="stochastic")p.frailty=stochasticFrailty(seed,int(patients.size()),stochasticCv);
            checkModel(p.model,p.rpm,p.eta,p.injury,p.life);history(p,"Waiting");patients.push_back(std::move(p));
        }
    }
    void schedule(Event e){if(queue.size()>2000000)throw std::runtime_error("Too many research events");queue.push({e,order++});}
    void log(const std::string& s){if(details)logs.emplace_back(Object{{"minute",num(now)},{"event",Json(s)}});}
    void finishAt(int i,Kind kind,double duration,Phase phase){auto& v=vehicles[i];v.phase=phase;v.nextKind=kind;v.start=now;v.end=now+std::max(tiny,duration);schedule({v.end,kind,i,++v.token});}
    void drive(int i,Phase phase,Point destination,bool sample=true){
        auto& v=vehicles[i];v.destination=destination;v.paused=phase;const auto& r=map.route(v.position,destination);
        if(!r){v.phase=Phase::Blocked;v.path={};++v.token;return;}
        v.path=*r;v.travelled=0;
        double duration=sample?drawOperation(i,phase==Phase::Pickup?0:phase==Phase::Delivery?1:2,r->travelMinutes,speedCv):r->travelMinutes;
        finishAt(i,phase==Phase::Pickup?Kind::Pickup:phase==Phase::Rescue?Kind::RescueArrival:Kind::Arrival,duration,phase);
    }
    void advance(double t){
        double dt=t-now;
        for(auto& h:hospitals){h.occupiedMinutes+=h.occupied*dt;h.capacityMinutes+=h.capacity()*dt;}
        for(auto& v:vehicles){
            if(v.phase!=Phase::Idle&&v.phase!=Phase::Failed&&v.phase!=Phase::Blocked)v.busy+=dt;
            if(!v.moving()||v.path.points.empty())continue;
            const double fraction=std::clamp((t-v.start)/(v.end-v.start),0.,1.);
            double remaining=v.path.travelMinutes*fraction,dist=0;v.position=v.path.points.back();
            for(size_t j=1;j<v.path.points.size();++j){
                auto a=v.path.points[j-1],b=v.path.points[j];double km=std::hypot(b[0]-a[0],b[1]-a[1])*map.scale;
                double seg=v.path.segmentMinutes[j-1];
                if(seg>0&&remaining<=seg){double f=remaining/seg;v.position={a[0]+f*(b[0]-a[0]),a[1]+f*(b[1]-a[1])};dist+=km*f;break;}
                dist+=km;remaining-=seg;
            }
            if(fraction>=1){v.position=v.path.points.back();dist=v.path.km;}
            double increment=std::max(0.,dist-v.travelled);v.distance+=increment;if(v.phase==Phase::Pickup||v.phase==Phase::Rescue)v.empty+=increment;v.travelled=dist;
        }
        now=t;
    }
    void beginTreatments(){
        invalidateForecast();if(!resources)return;
        for(int h=0;h<int(hospitals.size());++h){auto& z=hospitals[h];
            std::sort(z.queue.begin(),z.queue.end(),[&](int a,int b){auto& p=patients[a];auto& q=patients[b];return std::tie(p.triage,p.arrival,a)<std::tie(q.triage,q.arrival,b);});
            while(z.active<z.teamCapacity()&&z.occupied<z.capacity()&&!z.queue.empty()){
                auto at=std::find_if(z.queue.begin(),z.queue.end(),[&](int i){return patients[i].triage==1||z.activeImmediate<z.orCapacity();});
                if(at==z.queue.end())break;
                int id=*at;z.queue.erase(at);auto& p=patients[id];
                ++z.active;++z.occupied;++z.started;if(p.triage==0)++z.activeImmediate;
                p.treated=now;p.prob=probability(p,now);earned+=p.prob;p.state=PState::Treating;history(p,"Treating");
                schedule({now+p.service,Kind::Complete,id});
            }
        }
    }
    struct ForecastArrival{double ready;int triage,id;};
    struct Forecast{
        std::vector<double> beds,teams,ors;std::vector<ForecastArrival> demand;
    };
    std::map<int,Forecast> forecasts;
    std::map<std::tuple<int,int,double>,double> forecastCache;
    void invalidateForecast(){forecasts.clear();forecastCache.clear();}
    Forecast buildForecast(int h){
        Forecast f;const auto& z=hospitals[h];
        for(int id=0;id<int(patients.size());++id){const auto& p=patients[id];if(p.hospital!=h)continue;
            if(p.state==PState::Treating){double end=std::max(now,p.treated+service);f.teams.push_back(end);if(p.triage==0)f.ors.push_back(end);f.beds.push_back(end+recovery);}
            else if(p.state==PState::Recovery)f.beds.push_back(std::max(now,p.recovered+recovery));
            else if(p.state==PState::Queued||p.state==PState::Arrived)f.demand.push_back({p.state==PState::Queued?now:std::max(now,p.arrival+triage),p.triage,id});
            else if(p.state==PState::Reserved||p.state==PState::Onboard){
                double eta=inf;if(p.ambulance>=0&&p.ambulance<int(vehicles.size())){
                    auto& v=vehicles[p.ambulance];double ready=now;auto pos=v.position;
                    if(v.phase==Phase::Failed)ready=std::max({now,v.failedUntil,v.fuelUntil});
                    if(p.state==PState::Reserved){const auto& a=map.route(pos,sites[p.site]);if(!a)continue;ready+=a->travelMinutes+loading;pos=sites[p.site];}
                    const auto& b=map.route(pos,z.position);if(b)eta=ready+b->travelMinutes+unloading+triage;
                }
                if(std::isfinite(eta)&&eta<=horizon)f.demand.push_back({eta,p.triage,id});
            }
        }
        auto normalize=[&](std::vector<double>& slots,int count){std::sort(slots.begin(),slots.end());if(int(slots.size())>count)slots.erase(slots.begin(),slots.end()-count);while(int(slots.size())<count)slots.push_back(now);};
        normalize(f.beds,z.capacity());normalize(f.teams,z.teamCapacity());normalize(f.ors,z.orCapacity());
        return f;
    }
    // Same nominal resource calendar for individual dispatch predictions
    // and joint rollout evaluation. Callback returning true stops early.
    template<class Visit> void walkForecast(Forecast f,Visit visit){
        if(f.beds.empty()||f.teams.empty())return;
        if(rolloutWork)rolloutWork->spend(f.demand.size()+f.beds.size()+f.teams.size()+f.ors.size());
        std::sort(f.demand.begin(),f.demand.end(),[](auto& a,auto& b){return std::tie(a.ready,a.triage,a.id)<std::tie(b.ready,b.triage,b.id);});
        std::multiset<double> beds(f.beds.begin(),f.beds.end()),teams(f.teams.begin(),f.teams.end()),ors(f.ors.begin(),f.ors.end());
        using Rank=std::pair<double,int>;std::array<std::priority_queue<Rank,std::vector<Rank>,std::greater<>>,2> waiting;
        size_t next=0;double clock=now;
        auto freeAt=[&](int kind){return std::max({*beds.begin(),*teams.begin(),kind==0?(ors.empty()?inf:*ors.begin()):now});};
        auto occupy=[](std::multiset<double>& slots,double until){slots.erase(slots.begin());slots.insert(until);};
        while(clock<=horizon){
            if(rolloutWork)rolloutWork->spend();
            while(next<f.demand.size()&&f.demand[next].ready<=clock+tiny){auto& p=f.demand[next++];waiting[p.triage].emplace(p.ready,p.id);}
            int chosen=-1;for(int kind=0;kind<2;++kind)if(!waiting[kind].empty()&&freeAt(kind)<=clock+tiny){chosen=kind;break;}
            if(chosen>=0){auto [ready,id]=waiting[chosen].top();waiting[chosen].pop();
                if(visit(id,clock))return;
                occupy(teams,clock+service);occupy(beds,clock+service+recovery);if(chosen==0)occupy(ors,clock+service);continue;
            }
            double jump=next<f.demand.size()?f.demand[next].ready:inf;
            for(int kind=0;kind<2;++kind)if(!waiting[kind].empty())jump=std::min(jump,freeAt(kind));
            if(!std::isfinite(jump))break;clock=std::max(clock+tiny,jump);
        }
    }
    double estimatedStart(int h,int t,double arrival){
        const auto& z=hospitals[h];if(z.shutdowns)return inf;if(!resources)return arrival;
        if(z.capacity()==0||z.teamCapacity()==0||(t==0&&z.orCapacity()==0))return inf;
        auto key=std::tuple{h,t,arrival};if(auto at=forecastCache.find(key);at!=forecastCache.end())return at->second;
        auto at=forecasts.find(h);if(at==forecasts.end())at=forecasts.emplace(h,buildForecast(h)).first;
        auto f=at->second;const int target=int(patients.size());f.demand.push_back({arrival+triage,t,target});
        double result=inf;walkForecast(std::move(f),[&](int id,double clock){if(id==target){result=clock;return true;}return false;});
        forecastCache.emplace(key,result);return result;
    }
    bool lookahead()const{return policy=="Advanced DCT (Lookahead)";}
    bool optimizing()const{return policy=="Batch MILP"||lookahead();}
    std::vector<Candidate> candidates(int i,const std::vector<std::vector<int>>& waiting){
        std::vector<Candidate> out;auto& v=vehicles[i];
        for(int s=0;s<int(sites.size());++s){if(waiting[s].empty())continue;const auto& a=map.route(v.position,sites[s]);if(!a)continue;
            for(int h=0;h<int(hospitals.size());++h){auto& z=hospitals[h];
                if(z.shutdowns)continue;
                int limit=resources?capacity:std::min(capacity,z.capacity()-z.reserved-z.arrived);
                if(limit<=0)continue;
                const auto& b=map.route(sites[s],z.position);if(!b)continue;
                double arrival=now+a->travelMinutes+loading+b->travelMinutes+unloading+(std::min(limit,int(waiting[s].size()))<capacity?batchWait:0);
                if(arrival>horizon)continue;
                std::vector<std::tuple<double,double,int>> rank;rank.reserve(waiting[s].size());
                const std::array<double,2> evaluation{estimatedStart(h,0,arrival),estimatedStart(h,1,arrival)};
                if(learner)learner->spend(waiting[s].size());
                for(int p:waiting[s]){auto& q=patients[p];double eval=evaluation[q.triage];
                    if(!std::isfinite(eval)||eval>horizon)continue;
                    double prob=predictedProbability(q,eval);rank.emplace_back(dts::policy::patientRank(currentRule,q.triage,prob),-prob,p);}
                if(rank.empty())continue;
                if(optimizing()||rank.size()<=size_t(limit))std::sort(rank.begin(),rank.end());
                else std::partial_sort(rank.begin(),rank.begin()+limit,rank.end());
                // Candidate batches include disjoint chunks so the matching optimizer can assign several vehicles.
                int chunks=optimizing()?std::min<int>(lookahead()?lookaheadChoices:int(vehicles.size()),(rank.size()+limit-1)/limit):1;
                for(int k=0;k<chunks;++k){Candidate c{i,s,h,{},0,arrival,0};
                    for(int j=k*limit;j<std::min<int>(rank.size(),(k+1)*limit);++j){int p=std::get<2>(rank[j]);c.ids.push_back(p);c.score-=std::get<1>(rank[j]);c.immediate+=patients[p].triage==0;}
                    if(!c.ids.empty())out.push_back(std::move(c));
                    if(out.size()>=10000)return out;
                }
            }
        }
        return out;
    }
    bool better(const Candidate& a,const Candidate& b)const{
        if(currentRule==dts::policy::Immediate&&a.immediate!=b.immediate)return a.immediate>b.immediate;
        if(currentRule==dts::policy::Earliest&&a.arrival!=b.arrival)return a.arrival<b.arrival;
        if(a.score!=b.score)return a.score>b.score;
        return std::tie(a.arrival,a.vehicle,a.site,a.hospital,a.ids)<std::tie(b.arrival,b.vehicle,b.site,b.hospital,b.ids);
    }
    void launch(const Candidate& c){
        invalidateForecast();
        auto& v=vehicles[c.vehicle];v.hospital=c.hospital;v.site=c.site;v.patients=c.ids;v.tripStart=now;v.tripPickup=v.tripArrival=-1;
        hospitals[c.hospital].reserved+=int(c.ids.size());
        for(int id:c.ids){auto& p=patients[id];p.state=PState::Reserved;p.ambulance=c.vehicle;p.hospital=c.hospital;p.assigned=now;history(p,"Reserved");}
        drive(c.vehicle,Phase::Pickup,sites[c.site]);
    }
    // Research lookahead uses bounded feasible itinerary columns. All
    // columns include the first dispatch and nominal subsequent trips. The
    // event engine executes first trips only, then replans from actual state.
    Itinerary extend(Candidate first,const std::vector<std::vector<int>>& waiting){
        Itinerary plan{{first},first.score};std::set<int> used(first.ids.begin(),first.ids.end());
        std::vector<int> predicted(hospitals.size());predicted[first.hospital]=first.ids.size();
        double ready=first.arrival;Point origin=hospitals[first.hospital].position;
        const double limitTime=std::min(double(horizon),now+lookaheadMinutes);
        while(int(plan.trips.size())<lookaheadTrips&&ready<limitTime){
            std::optional<Candidate> best;
            for(int site=0;site<int(sites.size());++site){if(waiting[site].empty())continue;
                auto& a=map.route(origin,sites[site]);if(!a)continue;
                for(int h=0;h<int(hospitals.size());++h){auto& z=hospitals[h];if(z.shutdowns)continue;
                    int limit=resources?capacity:std::min(capacity,z.capacity()-z.reserved-z.arrived-predicted[h]);if(limit<=0)continue;
                    auto& b=map.route(sites[site],z.position);if(!b)continue;
                    int remaining=0;for(int p:waiting[site])remaining+=!used.contains(p);if(!remaining)continue;
                    double arrival=ready+a->travelMinutes+loading+b->travelMinutes+unloading+(std::min(remaining,limit)<capacity?batchWait:0);
                    if(arrival>limitTime)continue;
                    std::array<double,2> eta{estimatedStart(h,0,arrival),estimatedStart(h,1,arrival)};
                    // Current resource calendar plus a conservative allowance
                    // for earlier hypothetical batches in this itinerary.
                    if(resources){double delay=double(predicted[h])*service/std::max(1,std::min(z.capacity(),z.teamCapacity()));for(auto& t:eta)t+=delay;}
                    std::vector<std::pair<double,int>> rank;
                    for(int p:waiting[site])if(!used.contains(p)&&eta[patients[p].triage]<=limitTime)rank.emplace_back(-predictedProbability(patients[p],eta[patients[p].triage]),p);
                    if(rank.empty())continue;
                    int n=std::min<int>(rank.size(),limit);std::partial_sort(rank.begin(),rank.begin()+n,rank.end());
                    Candidate c{first.vehicle,site,h,{},0,arrival,0};
                    for(int j=0;j<n;++j){c.ids.push_back(rank[j].second);c.score-=rank[j].first;c.immediate+=patients[rank[j].second].triage==0;}
                    if(!best||better(c,*best))best=std::move(c);
                }
            }
            if(!best)break;
            for(int id:best->ids)used.insert(id);
            predicted[best->hospital]+=best->ids.size();ready=best->arrival;origin=hospitals[best->hospital].position;plan.score+=best->score;plan.trips.push_back(std::move(*best));
        }
        return plan;
    }
    std::vector<Itinerary> itineraries(const std::vector<Candidate>& all,const std::vector<std::vector<int>>& waiting){
        std::vector<Itinerary> choices;
        std::map<int,std::vector<int>> byVehicle;for(int j=0;j<int(all.size());++j)byVehicle[all[j].vehicle].push_back(j);
        // Round-robin construction preserves representation of different vehicles
        // before applying the bounded global lookahead column budget.
        for(auto& [vehicle,ids]:byVehicle)std::sort(ids.begin(),ids.end(),[&](int a,int b){return better(all[a],all[b]);});
        for(int k=0;k<(lookahead()?lookaheadChoices:10000)&&choices.size()<10000;++k){
            bool added=false;for(auto& [vehicle,ids]:byVehicle)if(k<int(ids.size())&&choices.size()<10000){
                auto& c=all[ids[k]];choices.push_back(lookahead()?extend(c,waiting):Itinerary{{c},c.score});added=true;
                // A first-trip-only column ensures the optimizer can always
                // use a useful first action even if later planned trips conflict.
                if(lookahead()&&choices.back().trips.size()>1&&choices.size()<10000)choices.push_back({{c},c.score});
            }if(!added)break;
        }return choices;
    }
    std::vector<Candidate> solve(const std::vector<Itinerary>& choices){
        if(choices.empty())return {};
        ++solves;auto start=Clock::now();std::lock_guard<std::mutex> guard(milpMutex);
        const size_t rows=vehicles.size()+patients.size()+hospitals.size(),n=choices.size();
        std::vector<double> cost(n),lo(n),hi(n,1),rowLo(rows,0),rowHi(rows,1),vals,x(n);
        std::vector<HighsInt> integrality(n,kHighsVarTypeInteger),starts,indices;
        std::vector<std::map<int,int>> coefficients(n);
        for(size_t h=0;h<hospitals.size();++h){auto& z=hospitals[h];rowHi[vehicles.size()+patients.size()+h]=resources?patients.size():std::max(0,z.capacity()-z.reserved-z.arrived);}
        for(size_t j=0;j<n;++j){auto& plan=choices[j];starts.push_back(indices.size());cost[j]=-plan.score;
            auto& col=coefficients[j];col[plan.trips.front().vehicle]=1;
            for(auto& c:plan.trips){for(int p:c.ids)++col[vehicles.size()+p];col[vehicles.size()+patients.size()+c.hospital]+=c.ids.size();}
            for(auto [index,amount]:col){indices.push_back(index);vals.push_back(amount);}
        }
        std::vector<int> order(n);std::iota(order.begin(),order.end(),0);
        std::sort(order.begin(),order.end(),[&](int a,int b){return std::pair{cost[a],a}<std::pair{cost[b],b};});
        std::vector<double> used(rows),warm(n);double warmScore=0;
        for(int j:order){auto& col=coefficients[j];bool feasible=true;for(auto [r,v]:col)if(used[r]+v>rowHi[r]){feasible=false;break;}
            if(feasible){warm[j]=1;warmScore-=cost[j];for(auto [r,v]:col)used[r]+=v;}
        }
        Object diagnostic{{"minute",num(now)},{"variables",num(n)},{"constraints",num(rows)},{"warm_start_objective",num(warmScore)},{"policy",Json(policy)}};
        auto solver=std::unique_ptr<void,decltype(&Highs_destroy)>(Highs_create(),Highs_destroy);if(!solver)throw std::runtime_error("HiGHS initialization failed");
        Highs_setBoolOptionValue(solver.get(),"output_flag",0);Highs_setDoubleOptionValue(solver.get(),"time_limit",solverLimit);Highs_setDoubleOptionValue(solver.get(),"mip_rel_gap",solverGap);
        bool valid=Highs_passMip(solver.get(),n,rows,indices.size(),kHighsMatrixFormatColwise,kHighsObjSenseMinimize,0,cost.data(),lo.data(),hi.data(),rowLo.data(),rowHi.data(),starts.data(),indices.data(),vals.data(),integrality.data())!=kHighsStatusError;
        if(valid){diagnostic["warm_start_accepted"]=Json(Highs_setSolution(solver.get(),warm.data(),nullptr,nullptr,nullptr)!=kHighsStatusError);valid=Highs_run(solver.get())!=kHighsStatusError;}
        auto status=Highs_getModelStatus(solver.get());diagnostic["status_code"]=num(status);diagnostic["status"]=Json(status==kHighsModelStatusOptimal?"optimal":status==kHighsModelStatusTimeLimit?"time_limit":"other");
        double info=0;if(Highs_getDoubleInfoValue(solver.get(),"mip_gap",&info)!=kHighsStatusError&&std::isfinite(info))diagnostic["mip_gap"]=num(info);
        if(Highs_getDoubleInfoValue(solver.get(),"mip_dual_bound",&info)!=kHighsStatusError&&std::isfinite(info))diagnostic["objective_bound"]=num(-info);
        HighsInt primal=0;Highs_getIntInfoValue(solver.get(),"primal_solution_status",&primal);
        valid=valid&&primal==kHighsSolutionStatusFeasible&&Highs_getSolution(solver.get(),x.data(),nullptr,nullptr,nullptr)!=kHighsStatusError;
        std::fill(used.begin(),used.end(),0);double score=0;
        if(valid)for(size_t j=0;j<n;++j){if(!std::isfinite(x[j])||std::abs(x[j]-std::round(x[j]))>1e-5||x[j]<-1e-5||x[j]>1+1e-5){valid=false;break;}if(x[j]<.5)continue;
            score-=cost[j];for(auto[r,v]:coefficients[j])if((used[r]+=v)>rowHi[r])valid=false;
        }
        if(valid)diagnostic["incumbent_objective"]=num(score);
        if(!valid||score+1e-8<warmScore){x=std::move(warm);++fallbacks;diagnostic["selected_plan"]=Json("greedy_warm_start");}else diagnostic["selected_plan"]=Json("milp");
        std::vector<Candidate> selected;for(size_t j=0;j<n;++j)if(x[j]>.5)selected.push_back(choices[j].trips.front());
        double seconds=std::chrono::duration<double>(Clock::now()-start).count();solverSeconds+=seconds;diagnostic["solver_seconds"]=num(seconds);solverDiagnostics.emplace_back(std::move(diagnostic));return selected;
    }
    bool rollingSearch()const{return policy==dts::policy::RolloutName;}
    struct RolloutPlan {std::vector<Candidate> first;double score=0;};
    // Construct a complete nominal schedule for vehicles currently idle.
    // Other vehicles' committed patients enter the shared resource calendar;
    // their later trips are reconsidered once those vehicles become idle.
    RolloutPlan rolloutPlan(int trial,const std::vector<std::vector<int>>& waiting,
                            const std::map<int,Forecast>& initial,dts::policy::RolloutWork& work){
        RolloutPlan plan;forecasts=initial;forecastCache.clear();
        work.spend(patients.size()+vehicles.size());std::vector<bool> used(patients.size());
        std::vector<int> remaining(hospitals.size());
        for(int h=0;h<int(hospitals.size());++h)remaining[h]=std::max(0,hospitals[h].capacity()-hospitals[h].reserved-hospitals[h].arrived);
        using Ready=std::tuple<double,int,Point>;
        std::priority_queue<Ready,std::vector<Ready>,std::greater<>> ready;
        std::vector<bool> first(vehicles.size(),true);
        for(int i=0;i<int(vehicles.size());++i)if(vehicles[i].phase==Phase::Idle)ready.emplace(now,i,vehicles[i].position);
        size_t decision=0;size_t left=0;for(auto& w:waiting)left+=w.size();
        while(!ready.empty()&&left){
            auto [t,i,pos]=ready.top();ready.pop();++decision;
            std::optional<Candidate> chosen;double best=-1;
            for(int site=0;site<int(sites.size());++site){
                work.spend(1+waiting[site].size());
                int count=0;for(int p:waiting[site])count+=!used[p];if(!count)continue;
                const auto& a=map.route(pos,sites[site]);if(!a)continue;
                for(int h=0;h<int(hospitals.size());++h){
                    work.spend();auto& z=hospitals[h];if(z.shutdowns)continue;
                    int limit=resources?capacity:std::min(capacity,remaining[h]);if(limit<=0)continue;
                    const auto& b=map.route(sites[site],z.position);if(!b)continue;
                    double arrival=t+std::max(tiny,a->travelMinutes)+std::max(tiny,loading)+std::max(tiny,b->travelMinutes)+std::max(tiny,unloading)
                        +(std::min(count,limit)<capacity?batchWait:0);
                    if(arrival>horizon)continue;
                    std::array<double,2> eta{estimatedStart(h,0,arrival),estimatedStart(h,1,arrival)};
                    std::vector<std::tuple<double,int,double,double>> rank;
                    work.spend(waiting[site].size());
                    for(int p:waiting[site])if(!used[p]){
                        auto& q=patients[p];double at=eta[q.triage];if(at>horizon||!std::isfinite(at))continue;
                        double pr=predictedProbability(q,at),later=trial?predictedProbability(q,std::min(double(horizon),at+std::max(1.,arrival-t))):pr;
                        rank.emplace_back(-dts::policy::rolloutPatient(trial,q.triage,pr,later),p,pr,pr-later);
                    }
                    if(rank.empty())continue;
                    int n=std::min<int>(rank.size(),limit);std::partial_sort(rank.begin(),rank.begin()+n,rank.end());
                    Candidate c{i,site,h,{},0,arrival,0};double loss=0;
                    for(int j=0;j<n;++j){auto [key,p,pr,l]=rank[j];c.ids.push_back(p);c.score+=pr;loss+=l;c.immediate+=patients[p].triage==0;}
                    double merit=dts::policy::rolloutTrip(trial,c.score,loss,c.immediate,n,arrival-t,i,site,h,decision);
                    if(!chosen||merit>best||(merit==best&&std::tie(c.arrival,c.site,c.hospital,c.ids)<std::tie(chosen->arrival,chosen->site,chosen->hospital,chosen->ids))){best=merit;chosen=std::move(c);}
                }
            }
            if(!chosen)continue;
            auto& c=*chosen;for(int id:c.ids){used[id]=true;--left;
                if(resources)forecasts[c.hospital].demand.push_back({c.arrival+triage,patients[id].triage,id});
            }
            if(resources)forecastCache.clear();else{remaining[c.hospital]-=int(c.ids.size());plan.score+=c.score;}
            if(first[i]){plan.first.push_back(c);first[i]=false;}
            ready.emplace(c.arrival,i,hospitals[c.hospital].position);
        }
        // Joint resource-calendar evaluation includes previously committed
        // patients, not just the new patients whose trips were constructed.
        // This detects congestion and competition for treatment resources.
        if(resources)for(auto& [h,f]:forecasts)walkForecast(f,[&](int id,double when){plan.score+=predictedProbability(patients[id],when);return false;});
        return plan;
    }
    std::vector<Candidate> selectRollout(const std::vector<std::vector<int>>& waiting){
        auto started=Clock::now();++rolloutRounds;
        dts::policy::RolloutWork work(rolloutBudget);std::optional<RolloutPlan> best;
        double baseline=0;int completed=0,selected=-1;bool limited=false;
        invalidateForecast();rolloutWork=&work;
        try{
            std::map<int,Forecast> initial;
            if(resources)for(int h=0;h<int(hospitals.size());++h){work.spend(patients.size());if(!hospitals[h].shutdowns)initial.emplace(h,buildForecast(h));}
            for(int trial=0;trial<rolloutTrials;++trial){
                auto p=rolloutPlan(trial,waiting,initial,work);++completed;
                if(trial==0)baseline=p.score;
                if(!best||p.score>best->score+1e-9||(std::abs(p.score-best->score)<=1e-9&&p.first.size()>best->first.size())){best=std::move(p);selected=trial;}
            }
        }catch(const dts::policy::RolloutLimit&){limited=true;}
        rolloutWork=nullptr;invalidateForecast();
        bool fallback=!best||best->first.empty();if(fallback)++rolloutFallbacks;
        double seconds=std::chrono::duration<double>(Clock::now()-started).count();rolloutSeconds+=seconds;
        if(details||frames)rolloutDiagnostics.emplace_back(Object{{"minute",num(now)},{"baseline_score",completed?num(baseline):Json()},{"projected_score",best?num(best->score):Json()},{"trials_completed",num(completed)},{"selected_trial",num(selected)},{"work",num(work.used)},{"budget_limited",Json(limited)},{"fallback",Json(fallback)},{"seconds",num(seconds)}});
        return fallback?std::vector<Candidate>{}:std::move(best->first);
    }
    void dispatch(){
        // Local safety diversions may continue during a communications outage,
        // but no new centrally dispatched trips are launched.
        for(int i=0;i<int(vehicles.size());++i)if(vehicles[i].hospitalHold&&vehicles[i].phase!=Phase::Failed)divert(i);
        if(communications)return;
        if(std::none_of(vehicles.begin(),vehicles.end(),[](const Vehicle& v){return v.phase==Phase::Idle;}))return;
        std::vector<std::vector<int>> waiting(sites.size());
        for(int p=0;p<int(patients.size());++p)if(patients[p].state==PState::Waiting)waiting[patients[p].site].push_back(p);
        if(std::all_of(waiting.begin(),waiting.end(),[](auto& v){return v.empty();}))return;
        auto collect=[&](){std::vector<Candidate> all;
            // Waiting patients, queue estimates and hospital reservations are
            // invariant within a collect pass. Co-located idle vehicles have
            // identical candidates apart from their ID. Rebuild after launch.
            std::map<Point,std::vector<Candidate>> byOrigin;
            for(int i=0;i<int(vehicles.size());++i)if(vehicles[i].phase==Phase::Idle){
                auto [it,inserted]=byOrigin.try_emplace(vehicles[i].position);
                if(inserted)it->second=candidates(i,waiting);
                if(learner)learner->spend(it->second.size());
                if(it->second.empty())continue;
                if(!optimizing()){
                    auto best=std::min_element(it->second.begin(),it->second.end(),[&](auto& a,auto& b){return better(a,b);});auto c=*best;c.vehicle=i;
                    if(all.empty()||better(c,all.front())){all.clear();all.push_back(std::move(c));}
                }else{
                    auto choices=it->second;
                    std::sort(choices.begin(),choices.end(),[&](auto& a,auto& b){return better(a,b);});
                    size_t max=lookahead()?size_t(lookaheadChoices):std::max<size_t>(1,10000/vehicles.size());
                    for(size_t k=0;k<std::min(max,choices.size());++k){all.push_back(std::move(choices[k]));all.back().vehicle=i;}
                }
            }
            return all;};
        bool launched=false;invalidateForecast();
        while(true){
            dts::policy::RlState state{};int rule=currentRule;bool seen=false;
            if(learner){
                int n=0,urgent=0,idle=0,origin=0,beds=0;double nearest=inf;
                for(auto& w:waiting)for(int p:w){++n;urgent+=patients[p].triage==0;}
                if(!n)break;
                for(auto& v:vehicles)if(v.phase==Phase::Idle){++idle;if(idle==1)for(int h=0;h<int(hospitals.size());++h){double d=std::hypot(v.position[0]-hospitals[h].position[0],v.position[1]-hospitals[h].position[1]);if(d<nearest){nearest=d;origin=h;}}}
                if(!idle)break;
                for(auto& h:hospitals)beds+=std::max(0,h.capacity()-h.reserved-(resources?h.occupied:h.arrived));
                state={origin,std::min(3,int(now*4/horizon)),std::min(3,urgent*4/n),std::min(3,n*4/int(patients.size())),std::min(3,beds*4/n)};
                std::tie(rule,seen)=learner->select(state);currentRule=rule;
                learner->spend(size_t(n)+vehicles.size());
            }
            std::vector<Candidate> selected;
            if(rollingSearch()){
                if(std::none_of(vehicles.begin(),vehicles.end(),[](const Vehicle& v){return v.phase==Phase::Idle;})||
                    std::all_of(waiting.begin(),waiting.end(),[](const auto& w){return w.empty();}))break;
                selected=selectRollout(waiting);
            }
            auto all=selected.empty()?collect():std::vector<Candidate>{};if(all.empty()&&selected.empty())break;
            if(optimizing())try{selected=solve(itineraries(all,waiting));}catch(const std::exception& e){++fallbacks;log(e.what());}
            if(selected.empty()){
                auto best=std::min_element(all.begin(),all.end(),[&](auto& a,auto& b){return better(a,b);});selected.push_back(*best);}
            if(learner)learner->record(state,rule,seen,earned);
            for(auto& c:selected){launch(c);launched=true;
                auto& w=waiting[c.site];w.erase(std::remove_if(w.begin(),w.end(),[&](int p){return patients[p].state!=PState::Waiting;}),w.end());}
        }
        if(launched)++dispatchRounds;
    }
    bool onboard(const Vehicle& v)const{return !v.patients.empty()&&patients[v.patients.front()].state==PState::Onboard;}
    void cancelRescue(int i){
        auto& v=vehicles[i];if(v.rescuing<0)return;
        auto& source=vehicles[v.rescuing];if(source.rescueBy==i)source.rescueBy=-1;
        v.rescuing=-1;++v.token;v.path={};v.paused=Phase::Idle;
        if(v.phase!=Phase::Failed)v.phase=Phase::Idle;
        log("Rescue cancelled for A"+std::to_string(i+1));
    }
    void releasePickup(int i){
        auto& v=vehicles[i];
        if(v.hospital>=0)hospitals[v.hospital].reserved-=int(v.patients.size());
        for(int id:v.patients){auto& p=patients[id];p.state=PState::Waiting;p.ambulance=p.hospital=-1;p.assigned=-1;history(p,"Released");}
        v.patients.clear();v.hospital=v.site=-1;v.hospitalHold=false;v.paused=Phase::Idle;v.path={};++v.token;
        if(v.phase!=Phase::Failed)v.phase=Phase::Idle;
    }
    void divert(int i){
        auto& v=vehicles[i];if(!onboard(v))return;
        int best=-1;double minutes=inf;
        for(int h=0;h<int(hospitals.size());++h){
            auto& z=hospitals[h];if(z.shutdowns||z.capacity()==0)continue;
            if(!resources&&z.capacity()-z.arrived-z.reserved+(h==v.hospital?int(v.patients.size()):0)<int(v.patients.size()))continue;
            const auto& r=map.route(v.position,z.position);if(r&&r->travelMinutes<minutes){minutes=r->travelMinutes;best=h;}
        }
        if(best<0){v.hospitalHold=true;v.phase=Phase::Blocked;v.paused=Phase::Delivery;v.path={};++v.token;return;}
        if(best!=v.hospital){
            if(v.hospital>=0)hospitals[v.hospital].reserved-=int(v.patients.size());
            hospitals[best].reserved+=int(v.patients.size());v.hospital=best;
            for(int id:v.patients){patients[id].hospital=best;history(patients[id],"Diverted");}
            log("Ambulance A"+std::to_string(i+1)+" diverted to H"+std::to_string(best+1));
        }
        v.hospitalHold=false;drive(i,Phase::Delivery,hospitals[v.hospital].position,false);
    }
    void closeHospital(int h){
        for(int i=0;i<int(vehicles.size());++i){auto& v=vehicles[i];if(v.hospital!=h||v.patients.empty())continue;
            if(!onboard(v))releasePickup(i);
            else if(v.phase==Phase::Failed)v.hospitalHold=true;
            else divert(i);
        }
    }
    void reroute(){for(int i=0;i<int(vehicles.size());++i){auto& v=vehicles[i];
        if(v.phase==Phase::Failed)continue;
        if(v.hospitalHold){divert(i);continue;}
        if(v.moving())drive(i,v.phase,v.destination,false);
        else if(v.phase==Phase::Blocked)drive(i,v.paused,v.destination,false);
    }}
    void requestTransfer(int source,int rescuer,double duration){
        incidents::requireIndex(source,vehicles.size(),"Disabled ambulance");incidents::requireIndex(rescuer,vehicles.size(),"Rescue ambulance");
        auto& a=vehicles[source];auto& b=vehicles[rescuer];
        if(communications||a.phase!=Phase::Failed||now>=a.failedUntil||!onboard(a)||a.rescueBy>=0||b.phase!=Phase::Idle||int(a.patients.size())>capacity||!map.route(b.position,a.position)){
            log("Transfer skipped: source not failed with onboard patients, rescuer unavailable, route blocked, or dispatch offline");return;}
        a.rescueBy=rescuer;b.rescuing=source;b.transferMinutes=duration;b.tripStart=now;b.tripPickup=-1;b.tripArrival=-1;
        drive(rescuer,Phase::Rescue,a.position);log("Rescue launched A"+std::to_string(rescuer+1)+" for A"+std::to_string(source+1));
    }
    void apply(const Event& e){
        invalidateForecast();int i=e.id;
        if(e.kind==Kind::Reinforce){for(int j=0;j<e.n;++j){Vehicle v{};v.position=hospitals[i].position;v.birth=now;vehicles.push_back(std::move(v));randomFailures(int(vehicles.size())-1,now);}log("Ambulance reinforcement: "+std::to_string(e.n)+" at H"+std::to_string(i+1));return;}
        if(e.kind==Kind::NewCcp){sites.push_back(e.position);discover(int(sites.size())-1,e.n,e.m,e.injury);log("New casualty collection point C"+std::to_string(sites.size()));return;}
        if(e.kind==Kind::Close||e.kind==Kind::Open){map.change(i,e.kind==Kind::Close?1:-1);if(e.kind==Kind::Close)schedule({now+e.duration,Kind::Open,i});reroute();log(e.kind==Kind::Close?"Road closed":"Road reopened");return;}
        if(e.kind==Kind::Slow||e.kind==Kind::Fast){map.changeSpeed(i,e.fraction,e.kind==Kind::Slow);if(e.kind==Kind::Slow){auto end=e;end.time=now+e.duration;end.kind=Kind::Fast;schedule(end);}reroute();log(e.kind==Kind::Slow?"Road speed reduced":"Road speed restriction ended");return;}
        if(e.kind==Kind::Shutdown||e.kind==Kind::Reopen){auto& h=hospitals[i];if(e.kind==Kind::Shutdown){++h.shutdowns;schedule({now+e.duration,Kind::Reopen,i});closeHospital(i);}else h.shutdowns=std::max(0,h.shutdowns-1);log(e.kind==Kind::Shutdown?"Hospital shut down":"Hospital shutdown ended");return;}
        if(e.kind==Kind::Capacity||e.kind==Kind::Restore){auto& h=hospitals[i];h.reduction=std::max(0,h.reduction+(e.kind==Kind::Capacity?e.n:-e.n));if(e.kind==Kind::Capacity)schedule({now+e.duration,Kind::Restore,i,0,0,0,e.n});log("Hospital capacity changed");return;}
        if(e.kind==Kind::Resources||e.kind==Kind::RestoreResources){auto& h=hospitals[i];int sign=e.kind==Kind::Resources?1:-1;
            h.teamReduction=std::max(0,h.teamReduction+sign*e.n);h.orReduction=std::max(0,h.orReduction+sign*e.m);
            if(sign==1){auto end=e;end.time=now+e.duration;end.kind=Kind::RestoreResources;schedule(end);}log("Hospital medical resources changed");return;}
        if(e.kind==Kind::Communication||e.kind==Kind::Reconnect){if(e.kind==Kind::Communication){++communications;schedule({now+e.duration,Kind::Reconnect,0});}else communications=std::max(0,communications-1);log(e.kind==Kind::Communication?"Dispatch communications down":"Communication restriction ended");return;}
        if(e.kind==Kind::Discover){incidents::requireIndex(i,sites.size(),"CCP");discover(i,e.n,e.m,e.injury);log("Patients discovered");return;}
        if(e.kind==Kind::Deteriorate){incidents::requireIndex(i,patients.size(),"Patient");auto& p=patients[i];
            if(p.triage==1&&p.treated<0){p.triage=0;++deteriorations;history(p,"Deteriorated to Immediate");log("Patient P"+std::to_string(i+1)+" deteriorated to Immediate");}else log("Deterioration skipped: patient already immediate or treated");return;}
        if(e.kind==Kind::TransferRequest){requestTransfer(i,e.n,e.duration);return;}
        if(e.kind==Kind::Failure||e.kind==Kind::Fuel){incidents::requireIndex(i,vehicles.size(),"Ambulance");auto& v=vehicles[i];
            if(v.rescuing>=0)cancelRescue(i);
            if(v.phase!=Phase::Failed){if(v.phase!=Phase::Blocked)v.paused=v.phase;v.remaining=std::max(0.,v.end-now);v.phase=Phase::Failed;++v.token;}
            if(e.kind==Kind::Failure)v.failedUntil=std::max(v.failedUntil,now+e.duration);else v.fuelUntil=std::max(v.fuelUntil,now+e.duration);
            schedule({std::max(v.failedUntil,v.fuelUntil),Kind::Repair,i});log(e.kind==Kind::Failure?"Ambulance failed":"Ambulance refueling");return;}
        if(e.kind==Kind::Repair){auto& v=vehicles[i];if(v.phase!=Phase::Failed||now<std::max(v.failedUntil,v.fuelUntil))return;
            if(v.rescueBy>=0)cancelRescue(v.rescueBy);
            if(v.hospitalHold||(onboard(v)&&hospitals[v.hospital].shutdowns))divert(i);
            else if(v.paused==Phase::Pickup||v.paused==Phase::Delivery)drive(i,v.paused,v.destination,false);
            else if(v.paused==Phase::Loading||v.paused==Phase::Unloading)finishAt(i,v.nextKind,v.remaining,v.paused);
            else v.phase=Phase::Idle;
            log("Ambulance returned to service");return;}
        if(e.kind==Kind::Triage){auto& p=patients[i];p.state=PState::Queued;history(p,"Queued");hospitals[p.hospital].queue.push_back(i);return;}
        if(e.kind==Kind::Complete){auto& p=patients[i];auto& h=hospitals[p.hospital];--h.active;if(p.triage==0)--h.activeImmediate;p.state=PState::Recovery;p.recovered=now;history(p,"Recovery");schedule({now+p.recovery,Kind::Discharge,i});return;}
        if(e.kind==Kind::Discharge){auto& p=patients[i];--hospitals[p.hospital].occupied;p.state=PState::Discharged;p.discharged=now;history(p,"Discharged");return;}
        auto& v=vehicles[i];if(v.token!=e.token)return;
        if(e.kind==Kind::RescueArrival){
            if(v.rescuing<0)return;auto& source=vehicles[v.rescuing];
            if(source.phase!=Phase::Failed||now>=source.failedUntil||!onboard(source)){cancelRescue(i);return;}
            v.position=source.position;finishAt(i,Kind::TransferComplete,v.transferMinutes,Phase::Transfer);return;
        }
        if(e.kind==Kind::TransferComplete){
            if(v.rescuing<0)return;auto& source=vehicles[v.rescuing];
            if(source.phase!=Phase::Failed||now>=source.failedUntil||!onboard(source)){cancelRescue(i);return;}
            v.patients=std::move(source.patients);v.hospital=source.hospital;v.site=source.site;v.tripPickup=source.tripPickup;
            source.patients.clear();source.hospital=source.site=-1;source.paused=Phase::Idle;source.hospitalHold=false;source.rescueBy=-1;v.rescuing=-1;++transfers;
            for(int id:v.patients){patients[id].ambulance=i;history(patients[id],"Transferred");}
            if(hospitals[v.hospital].shutdowns)divert(i);else drive(i,Phase::Delivery,hospitals[v.hospital].position,false);
            log("Patient batch transferred to A"+std::to_string(i+1));return;
        }
        if(e.kind==Kind::Pickup){v.position=sites[v.site];v.tripPickup=now;
            if(batchWait>0&&int(v.patients.size())<capacity)finishAt(i,Kind::Board,batchWait,Phase::Loading);
            else finishAt(i,Kind::Loaded,drawOperation(i,3,loading,serviceCv),Phase::Loading);}
        else if(e.kind==Kind::Board){
            auto& h=hospitals[v.hospital];int free=capacity-int(v.patients.size());
            if(!resources)free=std::min(free,std::max(0,h.capacity()-h.arrived-h.reserved));
            const auto& r=map.route(v.position,h.position);
            if(r&&free>0){
                std::vector<std::tuple<double,double,int>> rank;
                for(int p=0;p<int(patients.size());++p){auto& q=patients[p];if(q.site!=v.site||q.state!=PState::Waiting)continue;
                    double at=estimatedStart(v.hospital,q.triage,now+loading+r->travelMinutes+unloading);if(at>horizon)continue;
                    double pr=predictedProbability(q,at);rank.emplace_back(dts::policy::patientRank(currentRule,q.triage,pr),-pr,p);}
                std::sort(rank.begin(),rank.end());for(int j=0;j<std::min<int>(rank.size(),free);++j){int id=std::get<2>(rank[j]);v.patients.push_back(id);++h.reserved;auto& p=patients[id];p.state=PState::Reserved;p.ambulance=i;p.hospital=v.hospital;p.assigned=now;history(p,"Reserved");}
            }
            finishAt(i,Kind::Loaded,drawOperation(i,3,loading,serviceCv),Phase::Loading);
        }
        else if(e.kind==Kind::Loaded){for(int p:v.patients){auto& q=patients[p];q.pickup=now;q.state=PState::Onboard;history(q,"Onboard");}drive(i,Phase::Delivery,hospitals[v.hospital].position);}
        else if(e.kind==Kind::Arrival){if(hospitals[v.hospital].shutdowns){divert(i);return;}v.position=hospitals[v.hospital].position;finishAt(i,Kind::Unload,drawOperation(i,4,unloading,serviceCv),Phase::Unloading);}
        else if(e.kind==Kind::Unload){if(hospitals[v.hospital].shutdowns){divert(i);return;}auto& h=hospitals[v.hospital];v.tripArrival=now;++v.trips;
            h.reserved-=v.patients.size();h.arrived+=v.patients.size();Array ids;
            for(int id:v.patients){auto& p=patients[id];p.arrival=now;p.state=PState::Arrived;history(p,"Arrived");ids.push_back(num(id+1));
                if(resources)schedule({now+triage,Kind::Triage,id});else{p.treated=now;p.prob=probability(p,now);earned+=p.prob;++h.started;}}
            if(details)tripLog.emplace_back(Object{{"ambulance",num(i+1)},{"ccp",num(v.site+1)},{"hospital",num(v.hospital+1)},{"patients",Json(std::move(ids))},{"dispatch",num(v.tripStart)},{"pickup",num(v.tripPickup)},{"arrival",num(now)}});
            v.patients.clear();v.phase=Phase::Idle;v.hospital=v.site=-1;
        }
    }
    Json frame()const{
        Array a,h,blocked,ccps;for(auto p:sites)ccps.push_back(xy(p));int treated=0,arrived=0;double score=0;
        for(const auto& v:vehicles){Array ids;for(int p:v.patients)ids.push_back(num(p+1));
            a.emplace_back(Object{{"position",xy(v.position)},{"phase",Json(v.phase==Phase::Failed&&now>=v.failedUntil&&now<v.fuelUntil?"refueling":phases[int(v.phase)])},{"patients",Json(std::move(ids))},{"failed",Json(v.phase==Phase::Failed)}});}
        for(const auto& z:hospitals){treated+=z.started;arrived+=z.arrived;h.emplace_back(Object{{"beds",num(z.capacity())},{"shutdown",Json(z.shutdowns>0)},{"teams",num(z.teamCapacity())},{"ors",num(z.orCapacity())},{"occupied",num(z.occupied)},{"active",num(z.active)},{"queued",num(z.queue.size())},{"arrived",num(z.arrived)},{"treated",num(z.started)}});}
        for(size_t i=0;i<map.closed.size();++i)if(map.closed[i])blocked.push_back(num(i+1));
        for(const auto& p:patients)score+=p.prob;
        Object out{{"minute",num(now)},{"slowdowns",map.slowdowns.json()},{"communication_down",Json(communications>0)},{"transfers",num(transfers)},{"deteriorations",num(deteriorations)},{"admitted",num(arrived)},{"treated",num(treated)},{"total",num(patients.size())},{"score",num(score)},{"replans",num(solves)},{"fallbacks",num(fallbacks)}};
        output::put(out,"vehicles",output::take(std::move(a)));output::put(out,"hospitals",output::take(std::move(h)));
        output::put(out,"closed",output::take(std::move(blocked)));output::put(out,"ccps",output::take(std::move(ccps)));
        return output::take(std::move(out));
    }
    void until(double limit){
        while(!queue.empty()&&queue.top().e.time<=limit){double t=queue.top().e.time;advance(t);
            do{auto e=queue.top().e;queue.pop();apply(e);if(++processed>2000000)throw std::runtime_error("Research event limit reached");}while(!queue.empty()&&queue.top().e.time==now);
            beginTreatments();dispatch();
        }advance(limit);
    }
    double trainEpisode(){if(queue.empty()||queue.top().e.time>0){beginTreatments();dispatch();}until(horizon);return earned;}
    Json run(){
        auto start=Clock::now();if(queue.empty()||queue.top().e.time>0){beginTreatments();dispatch();}
        auto observe=[&](){double score=0;int arrived=0,treated=0;for(const auto& p:patients){score+=p.prob;arrived+=p.arrival>=0;treated+=p.treated>=0;}
            trajectory.emplace_back(Array{num(now),num(score),num(arrived),num(treated),num(patients.size())});};
        if(frames){snapshots.reserve(horizon+1);for(int t=0;t<=horizon;++t){until(t);output::append(snapshots,frame());if(seriesStep&&(t%seriesStep==0||t==horizon))observe();}}
        else if(seriesStep){for(int t=0;t<horizon;t+=seriesStep){until(t);observe();}until(horizon);observe();}
        else until(horizon);
        Array probs,patientRows,vehicleRows,segmentRows;double availableMinutes=0,score=0,immediateScore=0,delayedScore=0,evac=0,maxEvac=0,wait=0,treatWait=0,dist=0,empty=0,busy=0,occup=0,capMinutes=0;int arrived=0,treated=0,picked=0,trips=0,immediate=0,delayed=0;
        for(size_t i=0;i<patients.size();++i){auto& p=patients[i];score+=p.prob;(p.triage?delayedScore:immediateScore)+=p.prob;(p.triage?delayed:immediate)++;
            if(p.pickup>=0){++picked;wait+=p.pickup-p.injury;}if(p.arrival>=0){++arrived;evac+=p.arrival-p.injury;maxEvac=std::max(maxEvac,p.arrival-p.injury);}
            if(p.treated>=0){++treated;treatWait+=p.treated-p.arrival;}probs.push_back(num(p.prob));
            if(details)patientRows.emplace_back(Object{{"id",num(i+1)},{"ccp",num(p.site+1)},{"triage",Json(p.triage?"Delayed":"Immediate")},{"model",Json(p.model)},{"curve",num(p.curve)},{"rpm",num(p.rpm)},{"eta_case",num(p.eta)},{"lifetime_multiplier",num(p.life)},{"frailty",num(p.frailty)},
                {"injury",num(p.injury)},{"status",Json(patientStates[int(p.state)])},{"ambulance",num(p.ambulance+1)},{"hospital",num(p.hospital+1)},{"assigned",nullable(p.assigned)},{"pickup",nullable(p.pickup)},{"arrival",nullable(p.arrival)},{"treatment",nullable(p.treated)},{"recovery",nullable(p.recovered)},{"discharged",nullable(p.discharged)},{"survival",num(p.prob)},{"history",Json(std::move(p.history))}});
        }
        for(size_t i=0;i<vehicles.size();++i){auto& v=vehicles[i];dist+=v.distance;empty+=v.empty;busy+=v.busy;trips+=v.trips;availableMinutes+=horizon-v.birth;
            if(details)vehicleRows.emplace_back(Object{{"id",num(i+1)},{"distance_km",num(v.distance)},{"empty_km",num(v.empty)},{"activation_minute",num(v.birth)},{"utilization",num(horizon>v.birth?v.busy/(horizon-v.birth):0)},{"trips",num(v.trips)}});}
        for(auto& h:hospitals){occup+=h.occupiedMinutes;capMinutes+=h.capacityMinutes;}
        if(frames)for(auto& s:map.segments)segmentRows.emplace_back(Array{xy(s[0]),xy(s[1])});
        Json metrics(Object{{"score",num(score)},{"immediate_score",num(immediateScore)},{"delayed_score",num(delayedScore)},{"immediate_total",num(immediate)},{"delayed_total",num(delayed)},{"total",num(patients.size())},{"arrived",num(arrived)},{"treated",num(treated)},{"mean_evacuation",arrived?num(evac/arrived):Json()},{"max_evacuation",arrived?num(maxEvac):Json()},{"mean_pickup_wait",picked?num(wait/picked):Json()},{"mean_treatment_wait",treated?num(treatWait/treated):Json()},
            {"vehicle_utilization",num(availableMinutes>0?busy/availableMinutes:0)},{"transfers",num(transfers)},{"deteriorations",num(deteriorations)},{"ambulances",num(vehicles.size())},{"ccps",num(sites.size())},{"hospital_utilization",resources&&capMinutes>0?num(occup/capMinutes):Json()},{"distance_km",num(dist)},{"empty_km",num(empty)},{"trips",num(trips)},{"dispatch_rounds",num(dispatchRounds)},{"solves",num(solves)},{"fallbacks",num(fallbacks)},{"solver_seconds",num(solverSeconds)},{"rollout_rounds",num(rolloutRounds)},{"rollout_fallbacks",num(rolloutFallbacks)},{"rollout_seconds",num(rolloutSeconds)},{"seconds",num(std::chrono::duration<double>(Clock::now()-start).count())}});
        Object out{{"policy",Json(policy)},{"seed",num(seed)},{"scoring",Json(resources?"treatment initiation":"hospital handover")},{"dispatch_uses_latent_patient_state",Json(useLatent)}};
        out["metrics"].swap(metrics);output::put(out,"final",frame());
        output::put(out,"probabilities",output::take(std::move(probs)));output::put(out,"frames",output::take(std::move(snapshots)));
        output::put(out,"trajectory",output::take(std::move(trajectory)));output::put(out,"patients",output::take(std::move(patientRows)));
        output::put(out,"ambulances",output::take(std::move(vehicleRows)));output::put(out,"trips",output::take(std::move(tripLog)));
        if(learner)out["rl"]=learner->info();
        if(optimizing())output::put(out,"solver_diagnostics",output::take(std::move(solverDiagnostics)));
        if(rollingSearch())output::put(out,"rollout_diagnostics",output::take(std::move(rolloutDiagnostics)));
        output::put(out,"segments",output::take(std::move(segmentRows)));output::put(out,"log",output::take(std::move(logs)));
        return output::take(std::move(out));
    }
};
}
Json runResearch(const Json& task){
    auto started=Clock::now();
    bool frames=research::flag(task,"playback",false),details=research::flag(task,"details",true);
    auto name=research::str(task,"policy",research::str(task,"research_policy","Greedy Survival").c_str());
    // Include model/routing construction, and (for RL) all training, in
    // end-to-end runtime. The existing "seconds" remains evaluation-only.
    auto timed=[&](Json result,double training){
        auto& m=result.get<Object>().at("metrics").get<Object>();
        m["training_seconds"]=research::num(training);
        m["total_seconds"]=research::num(std::chrono::duration<double>(Clock::now()-started).count());
        return result;
    };
    if(name!="Reinforcement Learning")return timed(Engine(task,frames,details).run(),0.);
    const auto& cfg=research::settings(task);
    dts::policy::RuleLearner learner(research::whole(cfg,"rl_training_episodes",30,1,200),research::whole(cfg,"rl_seed",0,0,2147483647));
    auto nominal=task;auto& o=nominal.get<Object>();o["events"]=Json(Array{});o["research_events"]=Json(Array{});o["series_step"]=Json(0.);
    auto nominalCfg=cfg.get<Object>();nominalCfg["failures_per_ambulance_hour"]=Json(0.);nominalCfg["discoveries_per_hour"]=Json(0.);o["research"]=Json(std::move(nominalCfg));
    learner.training=true;
    for(int episode=0;episode<learner.episodes;++episode){
        learner.trace.clear();learner.epsilon=.05+.55*(1.-double(episode)/std::max(1,learner.episodes-1));
        try{Engine training(nominal,false,false,&learner);learner.learn(training.trainEpisode());}
        catch(const dts::policy::TrainingBudget&){break;}
        if(learner.trace.empty())break;
    }
    learner.training=false;learner.trace.clear();
    double training=std::chrono::duration<double>(Clock::now()-started).count();
    return timed(Engine(task,frames,details,&learner).run(),training);
}

Json runResearchComparison(const Json& task){
    research::obj(task);
    std::vector<std::string> names;
    if(task.contains("comparison_policies")){
        for(const auto& entry:array(required(task,"comparison_policies"))){
            auto name=string(entry);
            if(!research::validPolicy(name))throw std::runtime_error("Unknown comparison policy: "+name);
            if(std::find(names.begin(),names.end(),name)!=names.end())throw std::runtime_error("Duplicate comparison policy: "+name);
            names.push_back(std::move(name));
        }
    }else for(auto name:research::comparisonPolicies)names.emplace_back(name);
    if(names.size()<2||names.size()>7)throw std::runtime_error("Compare 2–7 Research policies");
    auto project=task;auto& o=project.get<Object>();
    o.erase("comparison_policies");
    o["playback"]=Json(false);o["details"]=Json(false);o["series_step"]=research::num(0);
    const auto& cfg=research::settings(project);
    int seed=research::whole(cfg,"seed",1,0,2147483647);
    bool resources=research::flag(cfg,"hospital_resources",true);
    int horizon=research::whole(project,"horizon",240,1,1440);
    Array rows;int failures=0;std::optional<double> baseline;std::string baselineName;
    for(const auto& name:names){
        // A fresh engine for every policy. Never reuse mutated patients,
        // reservations, incidents or random-number streams between runs.
        o["policy"]=Json(name);
        Object row{{"policy",Json(name)},{"error",Json()}};
        try{
            auto result=runResearch(project);auto& r=result.get<Object>();
            row["metrics"].swap(r.at("metrics"));row["probabilities"].swap(r.at("probabilities"));
            if(r.contains("rl"))row["rl"].swap(r.at("rl"));
            double score=required(row.at("metrics"),"score").get<double>();
            if(!baseline||name=="Greedy Survival"){baseline=score;baselineName=name;}
        }catch(const std::exception& e){row["error"]=Json(std::string(e.what()));++failures;}
        rows.emplace_back(std::move(row));
    }
    if(baseline)for(auto& row:rows)if(row.contains("metrics"))
        row.get<Object>()["score_difference"]=research::num(required(required(row,"metrics"),"score").get<double>()-*baseline);
    return Json(Object{{"seed",research::num(seed)},{"horizon",research::num(horizon)},
        {"scoring",Json(resources?"treatment initiation":"hospital handover")},
        {"baseline",baseline?Json(baselineName):Json()},{"failed",research::num(failures)},{"results",Json(std::move(rows))}});
}
}
