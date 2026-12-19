#pragma once

#include <array>
#include <optional>
#include <memory>
#include <cstddef>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include <picojson.h>

namespace dts {
using Json = picojson::value;
using Object = picojson::object;
using Array = picojson::array;
using Point = std::array<double, 2>;
using Line = std::vector<Point>;
inline constexpr double Speed = 35.0;
inline constexpr double AccessKm = 0.25;
inline constexpr int Horizon = 240;
inline constexpr int DefaultCurve = 2;
inline constexpr double Width = 1715;
inline constexpr double Height = 810;
inline constexpr std::array<const char*, 5> Methods{
    "DCT", "Immediate-first", "Reinforcement Learning", "Earliest Arrival", "Greedy Survival"
};

struct Route {
    double km=0;
    Line points{};
    double travelMinutes = 0; // weighted routes only
    std::vector<double> segmentMinutes{};
};
// Exact row identity; hashing affects lookup speed, never row numbering.
struct RowKeyHash {
    std::size_t operator()(const std::array<int,3>& key)const noexcept {
        std::size_t seed=0;
        for(int value:key)seed^=std::hash<int>{}(value)+0x9e3779b9u+(seed<<6)+(seed>>2);
        return seed;
    }
};
using RouteMatrix = std::vector<std::vector<std::optional<Route>>>;

struct Inputs {
    std::vector<std::vector<int>> travel; // Zero denotes an unreachable pair.
    std::vector<std::array<int, 2>> demand;
    std::vector<int> beds, fleet;
    int curve = DefaultCurve;
    int horizon = Horizon;
    std::vector<std::vector<int>> outboundTravel; // empty for symmetric paper inputs
    int outbound(int h,int s)const{return outboundTravel.empty()?travel[h][s]:outboundTravel[h][s];}
};
struct Trip {
    int ambulance, site, triage, hospital, pickup, arrival;
};
struct Result {
    std::vector<Trip> trips;
    double score = 0;
    double seconds = 0;
    std::string status;
};

Json parse(const std::string& bytes);
Json readJson(const std::string& path);
const Json& required(const Json& value, std::string_view key);
const Array& array(const Json& value);
double number(const Json& value, double min, double max);
int integer(const Json& value, int min, int max);
std::string string(const Json& value);
Point point(const Json& value, double maxX, double maxY);
Json importMap(const Json& geojson);
// 0 = both directions, +1 = first to last, -1 = last to first.
std::vector<int> roadDirections(const Json& map,size_t count);
Json importOsmXml(const std::string& xml);
Json runDynamic(const Json& scenario);
// Build the immutable road topology once; reuse it for subsequent marker queries.
class RoadNetwork {
    struct Impl;
    std::shared_ptr<const Impl> impl;
public:
    explicit RoadNetwork(const std::vector<Line>& roads);
    RoadNetwork(const std::vector<Line>& roads,const std::vector<double>& speeds);
    RoadNetwork(const std::vector<Line>& roads,const std::vector<double>& speeds,const std::vector<int>& directions);
    RouteMatrix routes(double scale, const std::vector<Point>& hospitals,
                       const std::vector<Point>& sites) const;
};
RouteMatrix roadRoutes(const std::vector<Line>& roads, double scale,
                       const std::vector<Point>& hospitals, const std::vector<Point>& sites);
int minutes(double distance);
double survival(int curve, int triage, double arrival);
double weibullSurvival(int etaCase,int triage,double elapsed);
double rpmSurvival(int rpm,double elapsed);
double stochasticFrailty(int seed,int index,double cv=0.35);
double stochasticSurvival(int curve,int triage,double elapsed,double frailty);
Json patientModels(const Json& request);
Result dispatch(const Inputs& inputs, int method);
Result optimize(const Inputs& inputs, bool immediateFirst);
Json runScenario(const Json& scenario);
void verifyPaper();
Json runResearch(const Json& request);
Json runResearchComparison(const Json& request);
Json runExperiments(const Json& request);
Json runExperimentsControlled(const Json& request,const std::function<void(int,int)>& progress,const std::function<bool()>& cancelled);
Json startExperiment(const Json& request);
Json experimentStatus(const Json& request);
Json cancelExperiment(const Json& request);
Json optimizePlacement(const Json& request);
Json validateGps(const Json& request);
}

