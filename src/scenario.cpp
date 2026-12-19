#include "engine.hpp"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <stdexcept>

namespace dts {
namespace {
Json encode(int n) { return Json(static_cast<double>(n)); }
Json encode(Point p) { return Json(Array{Json(p[0]),Json(p[1])}); }
Json resultJson(const Result& result, int curve) {
    Array trips;
    for (const auto& t : result.trips) trips.emplace_back(Array{
        encode(t.ambulance),encode(t.site),encode(t.triage),encode(t.hospital),encode(t.pickup),
        encode(t.arrival),Json(survival(curve,t.triage,t.arrival))
    });
    return Json(Object{{"trips",Json(std::move(trips))},{"score",Json(result.score)},
                       {"seconds",Json(result.seconds)},{"status",Json(result.status)}});
}
}

Json runScenario(const Json& scenario) {
    const auto& map=required(scenario,"map");
    const auto scale=number(required(map,"scale"),1e-6,40);
    const bool paper=map.contains("paper")&&required(map,"paper").is<bool>()&&required(map,"paper").get<bool>();
    std::vector<Line> roads;
    std::size_t vertices=0;
    for (const auto& entry : array(required(map,"roads"))) {
        Line line;
        const auto& points=array(entry);
        vertices+=points.size();
        if (vertices>250'000) throw std::runtime_error("The map exceeds 250,000 road vertices.");
        for (const auto& pos : points) line.push_back(point(pos,Width,Height));
        if (line.size()<2) throw std::runtime_error("A road must have at least two points.");
        roads.push_back(std::move(line));
    }
    if (roads.empty()&&!paper) throw std::runtime_error("This map contains no road lines.");
    Inputs inputs;
    inputs.curve=(scenario.contains("curve")?integer(required(scenario,"curve"),1,3):DefaultCurve);
    if (scenario.contains("horizon")) inputs.horizon=integer(required(scenario,"horizon"),1,1440);
    std::vector<Point> sites,hospitals;
    const auto& ccpData=array(required(scenario,"ccps"));
    const auto& hospitalData=array(required(scenario,"hospitals"));
    if (ccpData.empty() || hospitalData.empty() || ccpData.size()>25 || hospitalData.size()>25)
        throw std::runtime_error("Place between 1 and 25 CCPs and hospitals.");
    for (const auto& ccp : ccpData) {
        sites.push_back(point(required(ccp,"position"),Width,Height));
        inputs.demand.push_back({integer(required(ccp,"immediate"),0,1000),
                                integer(required(ccp,"delayed"),0,1000)});
    }
    for (const auto& hospital : hospitalData) {
        hospitals.push_back(point(required(hospital,"position"),Width,Height));
        inputs.fleet.push_back(integer(required(hospital,"ambulances"),0,100));
        inputs.beds.push_back(integer(required(hospital,"capacity"),0,1000));
    }
    if (std::accumulate(inputs.fleet.begin(),inputs.fleet.end(),0)==0 ||
        std::accumulate(inputs.beds.begin(),inputs.beds.end(),0)==0 ||
        std::none_of(inputs.demand.begin(),inputs.demand.end(),[](auto d){return d[0]||d[1];}))
        throw std::runtime_error("Enter at least one casualty, one ambulance, and one hospital bed.");
    auto dirs=roadDirections(map,roads.size());RoadNetwork network(roads,{},dirs);
    auto matrix=network.routes(scale,hospitals,sites);
    bool directed=!paper&&std::any_of(dirs.begin(),dirs.end(),[](int v){return v!=0;});
    if(directed){auto outgoing=network.routes(scale,sites,hospitals);inputs.outboundTravel.assign(hospitals.size(),std::vector<int>(sites.size()));
        for(size_t s=0;s<sites.size();++s)for(size_t h=0;h<hospitals.size();++h)if(outgoing[s][h])inputs.outboundTravel[h][s]=minutes(outgoing[s][h]->km);}

    static const std::array<Point,7> paperHospitals{{{950,740},{1251,523},{904,496},{909,527},{889,510},{918,596},{914,340}}};
    static const std::array<std::array<Point,2>,2> paperSites{{{{{830,515},{865,652}}},{{{32,584},{1601,140}}}}};
    static const int times[2][7][2]={{{7,5},{11,12},{5,6},{5,6},{4,5},{5,4},{8,9}},{{18,25},{21,23},{15,21},{15,22},{15,21},{16,22},{16,17}}};
    if(paper)for(size_t h=0;h<hospitals.size();++h)for(size_t c=0;c<sites.size();++c){
        double km=std::hypot((hospitals[h][0]-sites[c][0])*.021,(hospitals[h][1]-sites[c][1])*.027);
        auto hi=std::find(paperHospitals.begin(),paperHospitals.end(),hospitals[h]);
        if(hi!=paperHospitals.end())for(int i=0;i<2;++i)for(int j=0;j<2;++j)if(paperSites[i][j]==sites[c])
            km=(times[i][hi-paperHospitals.begin()][j]-.01)*Speed/60;
        matrix[h][c]=Route{km,{sites[c],hospitals[h]}};
    }
    Array paths;
    bool reachable=false;
    int inaccessible=0;
    for (std::size_t h=0;h<hospitals.size();++h) {
        Array row;
        auto& travel=inputs.travel.emplace_back();
        for (const auto& route : matrix[h]) {
            const auto leg=route?minutes(route->km):0;
            travel.push_back(leg);
            int outbound=inputs.outbound(h,travel.size()-1);
            if (outbound && outbound<=inputs.horizon && inputs.fleet[h]) reachable=true;
            if (!route) { row.emplace_back(); ++inaccessible; continue; }
            Array points;
            for (const auto pos : route->points) points.push_back(encode(pos));
            row.emplace_back(Object{{"km",Json(route->km)},{"minutes",encode(leg)},
                                    {"points",Json(std::move(points))}});
        }
        paths.emplace_back(std::move(row));
    }
    if (!reachable) throw std::runtime_error("No starting ambulance can reach a CCP within the pickup horizon. Markers must be within 250 m of connected roads.");
    const auto method=string(required(scenario,"method"));
    if (method!="All" && std::find(Methods.begin(),Methods.end(),method)==Methods.end())
        throw std::runtime_error("Unknown dispatch method.");
    Object results,errors;
    for (int i=0;i<static_cast<int>(Methods.size());++i) if (method=="All"||method==Methods[i]) {
        try {
            results.emplace(Methods[i],resultJson(i<2?optimize(inputs,i==1):dispatch(inputs,i),inputs.curve));
        } catch (const std::exception& error) {
            errors.emplace(Methods[i],Json(std::string(error.what())));
        }
    }
    return Json(Object{{"results",Json(std::move(results))},{"errors",Json(std::move(errors))},
                       {"routes",Json(std::move(paths))},{"unreachable",encode(inaccessible)}});
}
}

