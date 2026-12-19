#include "research.hpp"
#include "output_json.hpp"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>
#include <iterator>
#include <map>
#include <numeric>
#include <thread>
#include <tuple>

namespace dts {
namespace {
using namespace research;
struct Stats {
    int n=0;double mean=0,m2=0;
    void add(double x){++n;double delta=x-mean;mean+=delta/n;m2+=delta*(x-mean);}
    Json json()const{double sd=n>1?std::sqrt(std::max(0.,m2/(n-1))):0;double half=n>1?1.96*sd/std::sqrt(n):0;
        return Json(Object{{"n",num(n)},{"mean",num(mean)},{"sd",n>1?num(sd):Json()},{"ci_low",n>1?num(mean-half):Json()},{"ci_high",n>1?num(mean+half):Json()}});}
};
std::vector<int> sweep(const Json& spec,const char* key,int fallback,int min,int max){
    if(!spec.contains(key))return {fallback};
    std::vector<int> out;
    for(auto& v:array(required(spec,key)))out.push_back(integer(v,min,max));
    if(out.empty()||out.size()>25)throw std::runtime_error("Sweep must contain 1–25 values");
    std::sort(out.begin(),out.end());out.erase(std::unique(out.begin(),out.end()),out.end());return out;
}
std::vector<std::string> selectedPolicies(const Json& spec,const std::string& mode){
    bool legacy=mode!="research",stat=mode=="legacy_static";
    if(!spec.contains("policies"))return stat?std::vector<std::string>(Methods.begin(),Methods.end()):legacy?std::vector<std::string>{"Greedy Survival","Advanced DCT","Immediate-first","Reinforcement Learning","Adaptive Rollout"}:std::vector<std::string>(std::begin(comparisonPolicies),std::end(comparisonPolicies));
    std::vector<std::string> out;
    for(auto& p:array(required(spec,"policies"))){auto name=string(p);
        if(stat?std::find(Methods.begin(),Methods.end(),name)==Methods.end():legacy?(name!="Greedy Survival"&&name!="Advanced DCT"&&name!="Immediate-first"&&name!="Reinforcement Learning"&&name!="Adaptive Rollout"):!validPolicy(name))throw std::runtime_error("Policy unavailable in selected experiment mode");
        if(std::find(out.begin(),out.end(),name)==out.end())out.push_back(name);}
    if(out.empty())throw std::runtime_error("Select at least one policy");
    return out;
}
Json copyProject(const Json& req){return obj(required(req,"project"));}
void setFleet(Json& project,int fleet){
    if(fleet<0)return;
    // Total fleet swept over hospitals, preserving the prior relative allocation where possible.
    auto& hs=project.get<Object>().at("hospitals").get<Array>();
    int total=0;for(auto& h:hs)total+=integer(required(h,"ambulances"),0,100);
    std::vector<std::pair<double,size_t>> residuals;int assigned=0;
    for(size_t i=0;i<hs.size();++i){double exact=total?double(fleet)*required(hs[i],"ambulances").get<double>()/total:double(fleet)/hs.size();
        int n=std::floor(exact);if(n>100)throw std::runtime_error("Fleet sweep exceeds 100 ambulances at one hospital");assigned+=n;
        hs[i].get<Object>()["ambulances"]=num(n);residuals.emplace_back(-(exact-n),i);}
    std::sort(residuals.begin(),residuals.end());for(int i=0;i<fleet-assigned;++i){auto& a=hs[residuals[i].second].get<Object>().at("ambulances");double n=a.get<double>()+1;if(n>100)throw std::runtime_error("Fleet sweep exceeds hospital limit");a=num(n);}
}
Json legacyMetrics(Json& task,const std::string& policy,bool staticMode=false){
    if(!staticMode){
        task.get<Object>()["policy"]=Json(policy);task.get<Object>()["summary_only"]=Json(true);
        if(!task.contains("events")&&task.contains("research_events"))task.get<Object>()["events"]=required(task,"research_events");
        // Original dynamic comparison: omit playback frames for experiments.
        const auto r=runDynamic(task);
        const auto& row=required(r,policy);const auto& f=required(row,"final");
        double score=required(f,"score").get<double>();Object metrics{{"score",num(score)},{"arrived",required(f,"admitted")},{"treated",required(f,"admitted")},{"total",required(f,"total")},{"fallbacks",required(f,"fallbacks")},{"quality_fallbacks",required(f,"quality_fallbacks")},{"solves",required(f,"replans")},{"trips",required(f,"completed_trips")},{"transfers",required(f,"transfers")},{"deteriorations",required(f,"deteriorations")}};
        if(row.contains("solver_diagnostics")){double secs=0,vars=0;int timeouts=0;for(auto& d:array(required(row,"solver_diagnostics"))){if(d.contains("solver_seconds"))secs+=required(d,"solver_seconds").get<double>();if(d.contains("variables"))vars=std::max(vars,required(d,"variables").get<double>());timeouts+=d.contains("status")&&string(required(d,"status"))=="time_limit";}metrics["solver_seconds"]=num(secs);metrics["peak_milp_variables"]=num(vars);metrics["solver_timeouts"]=num(timeouts);}
        if(row.contains("rollout_diagnostics")){double seconds=0,trials=0,limited=0;for(auto& d:array(required(row,"rollout_diagnostics"))){seconds+=required(d,"seconds").get<double>();trials+=required(d,"trials_completed").get<double>();limited+=required(d,"budget_limited").get<bool>();}metrics["rollout_seconds"]=num(seconds);metrics["rollout_trials"]=num(trials);metrics["rollout_budget_limits"]=num(limited);}
        if(row.contains("rl")){const auto& rl=required(row,"rl");for(auto key:{"training_episodes","training_decisions","learned_states","unseen_state_dispatches"})metrics[key]=required(rl,key);}
        return Json(std::move(metrics));
    }
    task.get<Object>()["method"]=Json(policy);auto r=runScenario(task);
    auto& results=required(r,"results");if(!results.contains(policy))throw std::runtime_error("Static policy failed");
    auto& row=required(results,policy);return Json(Object{{"score",required(row,"score")},{"arrived",num(array(required(row,"trips")).size())},{"treated",num(array(required(row,"trips")).size())},{"seconds",required(row,"seconds")}});
}
struct Job {int fleet,cap,curve,seed,rep;std::string policy;};
double metric(const Json& row,const char* name){return required(row,name).get<double>();}
double dist(Point a,Point b){return std::hypot(a[0]-b[0],a[1]-b[1]);}
double routeOffset(Point p,const Route& r,double scale){
    double best=std::numeric_limits<double>::infinity();for(size_t i=1;i<r.points.size();++i){auto a=r.points[i-1],b=r.points[i];double dx=b[0]-a[0],dy=b[1]-a[1],den=dx*dx+dy*dy;
        double f=den?std::clamp(((p[0]-a[0])*dx+(p[1]-a[1])*dy)/den,0.,1.):0;
        best=std::min(best,dist(p,{a[0]+f*dx,a[1]+f*dy}));}
    return best*scale;
}
struct GpsTrace{std::vector<std::pair<double,Point>> points;Route route;};
double positionalRmse(const GpsTrace& trace,double scale,double uniformSpeed=0){
    auto& r=trace.route;double sum=0;std::vector<double> prefix{0};
    for(size_t i=1;i<r.points.size();++i)prefix.push_back(prefix.back()+(uniformSpeed?dist(r.points[i],r.points[i-1])*scale*60/uniformSpeed:r.segmentMinutes[i-1]));
    for(auto& [t,p]:trace.points){double delta=std::clamp(t-trace.points.front().first,0.,prefix.back());auto at=std::upper_bound(prefix.begin(),prefix.end(),delta);
        Point pred=r.points.back();if(at!=prefix.end()){size_t i=at-prefix.begin();double f=(delta-prefix[i-1])/(prefix[i]-prefix[i-1]);auto a=r.points[i-1],b=r.points[i];pred={a[0]+f*(b[0]-a[0]),a[1]+f*(b[1]-a[1])};}
        double e=dist(p,pred)*scale;sum+=e*e;}
    return std::sqrt(sum/trace.points.size());
}
Json gpsStats(const Array& rows,bool test){
    Stats error,absError,sq,position,offset;int n=0;for(auto& row:rows){if(flag(row,"holdout",false)!=test)continue;double e=metric(row,"predicted_minutes")-metric(row,"observed_minutes");
        error.add(e);absError.add(std::abs(e));sq.add(e*e);position.add(metric(row,"position_rmse_km"));offset.add(metric(row,"mean_cross_track_km"));++n;}
    return Json(Object{{"n",num(n)},{"bias",n?num(error.mean):Json()},{"mae",n?num(absError.mean):Json()},{"rmse",n?num(std::sqrt(sq.mean)):Json()},{"mean_position_rmse_km",n?num(position.mean):Json()},{"mean_cross_track_km",n?num(offset.mean):Json()}});
}
}
Json runExperimentsControlled(const Json& request,const std::function<void(int,int)>& progress,const std::function<bool()>& cancelled){
    auto project=copyProject(request);const auto& spec=obj(required(request,"experiment"));
    auto mode=str(spec,"mode",flag(spec,"legacy",false)?"legacy_dynamic":"research");
    if(mode!="research"&&mode!="legacy_dynamic"&&mode!="legacy_static")throw std::runtime_error("Unknown experiment mode");
    bool legacy=mode!="research";
    int reps=whole(spec,"repetitions",10,1,1000),seed=whole(spec,"seed",1,0,2147482647),workers=whole(spec,"workers",2,1,8);
    auto fleets=sweep(spec,"fleets",-1,1,2500),caps=sweep(spec,"capacities",whole(project,"ambulance_capacity",1,1,1000),1,1000),curves=sweep(spec,"curves",whole(project,"curve",2,1,3),1,3);
    auto policies=selectedPolicies(spec,mode);
    if(legacy&&reps!=1)throw std::runtime_error("Original engines are deterministic; use one repetition or Research for Monte Carlo");
    if(mode=="legacy_static"&&(caps.size()!=1||caps.front()!=1))throw std::runtime_error("Original static methods support only capacity 1; use Original dynamic or Research for capacity sweeps");
    if(legacy&&(std::find(policies.begin(),policies.end(),"Advanced DCT")!=policies.end()||std::find(policies.begin(),policies.end(),"DCT")!=policies.end()))workers=1;
    size_t count=size_t(reps)*fleets.size()*caps.size()*curves.size()*policies.size();
    if(count>10000)throw std::runtime_error("Limit experiments to 10,000 runs per request");
    int seriesStep=legacy?0:whole(spec,"trajectory_step",15,0,1440);
    if(seriesStep&&count*(whole(project,"horizon",240,1,1440)/seriesStep+2)>250000)throw std::runtime_error("Trajectory sample limit: increase sampling interval or reduce runs");
    if(progress)progress(0,int(count));
    auto events=project.contains("events")?array(required(project,"events")):project.contains("research_events")?array(required(project,"research_events")):Array{};
    if(fleets.front()>=0&&std::any_of(events.begin(),events.end(),[](const Json& e){return incidents::ambulanceTarget(str(e,"kind",""));}))throw std::runtime_error("Fleet sweeps with explicit ambulance-ID failure, fuel or rescue events are ambiguous; remove those events or keep the initial fleet fixed");
    if(mode=="legacy_dynamic"&&std::any_of(events.begin(),events.end(),[](const Json& e){return incidents::researchOnly(str(e,"kind",""));}))throw std::runtime_error("Hospital bed reductions and medical resource shortages require Research mode");
    std::vector<Job> jobs;for(int fleet:fleets)for(int cap:caps)for(int curve:curves)for(int rep=0;rep<reps;++rep)for(auto& p:policies)jobs.push_back({fleet,cap,curve,seed+rep,rep,p});
    std::vector<Json> rows(jobs.size());std::atomic<size_t> next=0;std::atomic<int> completed=0;
    std::vector<std::jthread> pool;
    for(int w=0;w<std::min<int>(workers,jobs.size());++w)pool.emplace_back([&]{
        // Reuse a private project per worker instead of copying the entire
        // road map for every replication. Restore the original fleet before
        // each sweep so proportional allocation cannot drift across jobs.
        std::optional<Json> workerProject;
        while(true){if(cancelled&&cancelled())break;size_t i=next.fetch_add(1);if(i>=jobs.size())break;auto& j=jobs[i];
            Object row{{"fleet",j.fleet<0?Json():num(j.fleet)},{"capacity",num(j.cap)},{"curve",num(j.curve)},{"seed",num(j.seed)},{"replication",num(j.rep+1)},{"policy",Json(j.policy)}};
            try{if(!workerProject)workerProject.emplace(project);auto& p=*workerProject;auto& o=p.get<Object>();if(j.fleet>=0)o["hospitals"]=required(project,"hospitals");setFleet(p,j.fleet);o["ambulance_capacity"]=num(j.cap);o["curve"]=num(j.curve);o["policy"]=Json(j.policy);o["playback"]=Json(false);o["details"]=Json(false);o["series_step"]=num(seriesStep);
                auto cfg=settings(project).get<Object>();cfg["seed"]=num(j.seed);output::put(o,"research",output::take(std::move(cfg)));
                if(legacy)output::put(row,"metrics",legacyMetrics(p,j.policy,mode=="legacy_static"));
                else {auto r=runResearch(p);row["metrics"].swap(r.get<Object>().at("metrics"));row["trajectory"].swap(r.get<Object>().at("trajectory"));if(r.contains("rl")){auto& m=row["metrics"].get<Object>();for(auto key:{"training_episodes","training_decisions","learned_states","unseen_state_dispatches"})m[key]=required(required(r,"rl"),key);}}
                row["error"]=Json();
            }catch(const std::exception& e){row["error"]=Json(std::string(e.what()));}
            auto out=output::take(std::move(row));rows[i].swap(out);int done=++completed;if(progress)progress(done,int(count));
        }
    });
    pool.clear(); // jthread joins all workers before accessing result rows
    using Key=std::tuple<int,int,int,std::string>;
    struct Group{std::map<std::string,Stats> metrics;std::map<int,std::array<Stats,4>> trajectory;int failures=0;};
    std::map<Key,Group> groups;std::map<std::tuple<int,int,int,int>,double> baseline;
    for(size_t i=0;i<rows.size();++i){auto& row=rows[i];if(!row.is<Object>())continue;auto& j=jobs[i];auto& g=groups[{j.fleet,j.cap,j.curve,j.policy}];
        if(!row.contains("metrics")){++g.failures;continue;}
        auto& m=required(row,"metrics");for(auto& [key,value]:m.get<Object>())if(value.is<double>())g.metrics[key].add(value.get<double>());
        if(row.contains("trajectory")){for(auto& point:array(required(row,"trajectory"))){auto& a=array(point);auto& bucket=g.trajectory[int(a[0].get<double>())];for(int k=0;k<4;++k)bucket[k].add(a[k+1].get<double>());}
            row.get<Object>().erase("trajectory");}
        if(j.policy==policies.front())baseline[{j.fleet,j.cap,j.curve,j.rep}]=metric(m,"score");
    }
    for(size_t i=0;i<rows.size();++i){auto& j=jobs[i];if(!rows[i].is<Object>()||!rows[i].contains("metrics"))continue;
        auto at=baseline.find({j.fleet,j.cap,j.curve,j.rep});if(at!=baseline.end())groups[{j.fleet,j.cap,j.curve,j.policy}].metrics["paired_score_difference"].add(metric(required(rows[i],"metrics"),"score")-at->second);}
    Array summary;int failed=0;
    for(auto& [key,g]:groups){auto [fleet,cap,curve,policy]=key;Object ms;for(auto& [name,st]:g.metrics)ms[name]=st.json();failed+=g.failures;
        Array trajectory;for(auto& [minute,b]:g.trajectory)trajectory.emplace_back(Object{{"minute",num(minute)},{"score",b[0].json()},{"arrived",b[1].json()},{"treated",b[2].json()},{"total",b[3].json()}});
        summary.emplace_back(Object{{"fleet",fleet<0?Json():num(fleet)},{"capacity",num(cap)},{"curve",num(curve)},{"policy",Json(policy)},{"failures",num(g.failures)},{"metrics",Json(std::move(ms))},{"trajectory",Json(std::move(trajectory))}});}
    rows.erase(std::remove_if(rows.begin(),rows.end(),[](const Json& r){return !r.is<Object>();}),rows.end());
    Object out{{"count",num(count)},{"completed",num(rows.size())},{"cancelled",Json(rows.size()!=count)},{"mode",Json(mode)},{"failed",num(failed)},{"baseline_policy",Json(policies.front())},
        {"interval",Json("Approximate normal 95% interval for the mean; paired score differences use common replication seeds. Vehicle-operation random streams are indexed by seed, vehicle and operation count; different routes/action counts still limit exact pairing.")}};
    output::put(out,"summary",output::take(std::move(summary)));output::put(out,"runs",output::take(std::move(rows)));
    return output::take(std::move(out));
}
Json runExperiments(const Json& request){return runExperimentsControlled(request,{},{});}
Json optimizePlacement(const Json& request){
    auto project=copyProject(request);auto& task=project.get<Object>();const auto& spec=obj(required(request,"placement"));
    auto kind=str(spec,"kind","hospitals");if(kind!="hospitals"&&kind!="ccps")throw std::runtime_error("Choose hospitals or CCPs");
    auto& items=task.at(kind).get<Array>();int id=integer(required(spec,"id"),1,items.size())-1;
    auto candidates=array(required(spec,"candidates"));if(candidates.empty()||candidates.size()>50)throw std::runtime_error("Supply 1–50 candidate coordinates");
    Point original=point(required(items[id],"position"),Width,Height);
    std::vector<Point> points{original};for(auto& x:candidates){auto p=point(x,Width,Height);if(std::find(points.begin(),points.end(),p)==points.end())points.push_back(p);}
    task["policy"]=Json(str(spec,"policy","Greedy Survival"));task["playback"]=Json(false);task["details"]=Json(false);
    bool legacy=flag(spec,"legacy",false);
    Array result;std::optional<std::tuple<double,double,double>> best;Point choice=original;int valid=0;
    for(auto p:points){Object row{{"position",xy(p)}};
        try{items[id].get<Object>()["position"]=xy(p);
            auto m=legacy?legacyMetrics(project,string(task["policy"])):required(runResearch(project),"metrics");
            double score=metric(m,"score"),arrived=metric(m,"arrived");double move=std::hypot(p[0]-original[0],p[1]-original[1]);
            auto key=std::tuple{score,arrived,-move};if(!best||key>*best){best=key;choice=p;}
            row["score"]=num(score);row["arrived"]=num(arrived);++valid;
        }catch(const std::exception& e){row["error"]=Json(std::string(e.what()));}
        result.emplace_back(std::move(row));
    }
    if(!best)throw std::runtime_error("No valid candidate placements");
    return Json(Object{{"kind",Json(kind)},{"id",num(id+1)},{"original",xy(original)},{"best",xy(choice)},{"best_score",num(std::get<0>(*best))},{"evaluated",num(valid)},{"candidates",Json(std::move(result))},
        {"note",Json("One-facility exhaustive candidate search; fixed demand and other facility locations. Uses chosen policy, not a global continuous placement optimum.")}});
}
Json validateGps(const Json& request){
    auto project=copyProject(request);RoadMap map(project);
    const auto& traces=array(required(request,"traces"));if(traces.empty()||traces.size()>1000)throw std::runtime_error("Supply 1–1000 trace groups");
    const auto& mapData=required(project,"map");bool geographic=flag(request,"geographic",false);
    int holdoutEvery=whole(request,"holdout_every",5,2,1000);
    bool preserve=flag(request,"preserve_road_speeds",false);
    // An optional group (e.g. vehicle or mission) must stay entirely on one
    // side of the split, avoiding leakage among correlated traces.
    std::map<std::string,bool> split;for(auto& trace:traces){
        std::string key=str(trace,"group",string(required(trace,"id")).c_str());
        if(!split.contains(key)){bool test=(split.size()+1)%holdoutEvery==0;split.emplace(key,test);}
    }
    double centerLon=0,centerLat=0,lonScale=0,latScale=0;
    if(geographic){auto& pr=obj(required(mapData,"projection"));centerLon=number(required(pr,"center_lon"),-180,180);centerLat=number(required(pr,"center_lat"),-90,90);lonScale=number(required(pr,"km_per_lon_degree"),1e-9,112);latScale=number(required(pr,"km_per_lat_degree"),1,112);}
    auto convert=[&](const Json& j){
        if(!geographic)return point(j,Width,Height);
        const auto& a=array(j);if(a.size()!=2)throw std::runtime_error("GPS coordinate must be longitude, latitude");
        Point p{Width/2+(number(a[0],-180,180)-centerLon)*lonScale/map.scale,Height/2-(number(a[1],-90,90)-centerLat)*latScale/map.scale};
        if(p[0]<0||p[0]>Width||p[1]<0||p[1]>Height)throw std::runtime_error("GPS point outside loaded map");
        return p;
    };
    Array rows,errors;std::vector<GpsTrace> validTraces;std::set<std::string> ids;size_t sampleCount=0,geometryWork=0;double routeSum=0,timeSum=0,predictedSum=0;
    for(size_t i=0;i<traces.size();++i){auto& t=traces[i];auto id=string(required(t,"id"));if(!ids.emplace(id).second)throw std::runtime_error("Duplicate trace ID");
        try{
            auto& samples=array(required(t,"samples"));sampleCount+=samples.size();if(sampleCount>200000)throw std::runtime_error("GPS sample limit reached");
            if(samples.size()<2)throw std::runtime_error("Trace needs at least two samples");
            std::vector<std::pair<double,Point>> pts;for(auto& s:samples)pts.emplace_back(number(required(s,"minute"),-1e9,1e9),convert(required(s,"position")));
            std::sort(pts.begin(),pts.end(),[](auto& a,auto& b){return a.first<b.first;});
            double observed=pts.back().first-pts.front().first;if(observed<=0)throw std::runtime_error("Trace duration must be positive");
            double observedKm=0;for(size_t j=1;j<pts.size();++j){if(pts[j].first<=pts[j-1].first)throw std::runtime_error("Duplicate sample timestamp");observedKm+=map.scale*std::hypot(pts[j].second[0]-pts[j-1].second[0],pts[j].second[1]-pts[j-1].second[1]);}
            auto& route=map.route(pts.front().second,pts.back().second);if(!route||route->km<=0)throw std::runtime_error("No positive-distance route between trace endpoints");
            const size_t work=pts.size()*(route->points.size()-1);
            if(work>50000000||geometryWork>50000000-work)throw std::runtime_error("GPS geometry work limit; downsample traces");
            geometryWork+=work;
            std::string group=str(t,"group",id.c_str());bool holdout=split.at(group);if(!holdout){routeSum+=route->km;timeSum+=observed;predictedSum+=route->travelMinutes;}
            double offset=0;for(auto& p:pts)offset+=routeOffset(p.second,*route,map.scale);offset/=pts.size();
            validTraces.push_back({std::move(pts),*route});double posError=positionalRmse(validTraces.back(),map.scale);
            rows.emplace_back(Object{{"id",Json(id)},{"group",Json(group)},{"holdout",Json(holdout)},{"observed_km",num(observedKm)},{"routed_km",num(route->km)},{"observed_minutes",num(observed)},{"predicted_minutes",num(route->travelMinutes)},{"error_minutes",num(route->travelMinutes-observed)},{"observed_speed_kmh",num(observedKm*60/observed)},{"position_rmse_km",num(posError)},{"mean_cross_track_km",num(offset)}});
        }catch(const std::exception& e){errors.emplace_back(Object{{"id",Json(id)},{"error",Json(std::string(e.what()))}});}
    }
    if(rows.empty()||timeSum<=0)throw std::runtime_error("No valid calibration traces");
    double calibrated=preserve?map.baseSpeed*predictedSum/timeSum:routeSum*60/timeSum;
    Object overrides;auto& cfg=settings(project);
    if(preserve&&cfg.contains("road_speeds"))for(auto& [key,value]:required(cfg,"road_speeds").get<Object>())overrides[key]=num(value.get<double>()*predictedSum/timeSum);
    bool applicable=calibrated>=1&&calibrated<=200;for(auto& [k,v]:overrides)applicable=applicable&&v.get<double>()>=1&&v.get<double>()<=200;
    Array calibratedRows=rows;Stats factors;double factor=timeSum/predictedSum;
    if(applicable){
        auto changed=project;auto config=settings(changed).get<Object>();config["speed_kmh"]=num(calibrated);config["road_speeds"]=Json(overrides);changed.get<Object>()["research"]=Json(std::move(config));
        RoadMap calibratedMap(changed);
        for(size_t i=0;i<calibratedRows.size();++i){auto& row=calibratedRows[i];auto& o=row.get<Object>();auto& original=validTraces[i];
            const auto& route=calibratedMap.route(original.points.front().second,original.points.back().second);
            if(!route||route->travelMinutes<=0)throw std::runtime_error("Calibrated route is unreachable");
            const size_t work=original.points.size()*(route->points.size()-1);if(work>50000000||geometryWork>100000000-work)throw std::runtime_error("Calibrated GPS geometry work limit; downsample traces");geometryWork+=work;
            GpsTrace revised{original.points,*route};double off=0;for(auto& q:revised.points)off+=routeOffset(q.second,revised.route,map.scale);
            o["routed_km"]=num(route->km);o["predicted_minutes"]=num(route->travelMinutes);o["error_minutes"]=num(route->travelMinutes-metric(row,"observed_minutes"));o["position_rmse_km"]=num(positionalRmse(revised,map.scale));o["mean_cross_track_km"]=num(off/revised.points.size());
            if(!flag(row,"holdout",false))factors.add(metric(row,"observed_minutes")/route->travelMinutes);
        }
    }else for(size_t i=0;i<calibratedRows.size();++i){auto& row=calibratedRows[i];auto& o=row.get<Object>();double predicted=preserve?metric(row,"predicted_minutes")*factor:metric(row,"routed_km")*60/calibrated;
        o["predicted_minutes"]=num(predicted);o["error_minutes"]=num(predicted-metric(row,"observed_minutes"));o["position_rmse_km"]=num(preserve?positionalRmse(validTraces[i],map.scale):positionalRmse(validTraces[i],map.scale,calibrated));if(!flag(row,"holdout",false))factors.add(metric(row,"observed_minutes")/predicted);
    }
    Json speedCv;if(factors.n>1&&factors.mean>0)speedCv=num(std::clamp(std::sqrt(std::max(0.,factors.m2/(factors.n-1)))/factors.mean,0.,1.));
    return Json(Object{{"calibrated_speed_kmh",num(calibrated)},{"calibrated_speed_cv",speedCv},{"original_speed_kmh",num(map.baseSpeed)},{"preserve_road_speeds",Json(preserve)},{"calibrated_road_speeds",Json(overrides)},{"can_apply",Json(applicable)},{"rows",Json(rows)},{"calibrated_rows",Json(calibratedRows)},{"errors",Json(std::move(errors))},
        {"training",gpsStats(rows,false)},{"holdout",gpsStats(rows,true)},{"calibrated_training",gpsStats(calibratedRows,false)},{"calibrated_holdout",gpsStats(calibratedRows,true)},
        {"note",Json(std::string("Endpoint routing, not full GPS map matching. Calibration uses training groups only; optional group IDs keep related trips together. CV estimates training trip-time variability only (bounded to 1), including possible dwell time. No operational validation is implied. ")+(applicable?"Calibrated settings were rerouted.":"Calibrated speeds are out of range; displayed estimates are approximate and cannot be applied."))}});
}
}
