#include "engine.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <limits>
#include <map>
#include <numbers>
#include <queue>
#include <set>
#include <stdexcept>
#include <utility>

namespace dts {
Json parse(const std::string& bytes) {
    int depth = 0;
    bool inString = false, escaped = false;
    for (char c : bytes) {
        if (escaped) escaped = false;
        else if (inString && c == '\\') escaped = true;
        else if (c == '"') inString = !inString;
        else if (!inString && (c == '[' || c == '{')) {
            if (++depth > 64) throw std::runtime_error("JSON is nested too deeply.");
        } else if (!inString && (c == ']' || c == '}')) {
            if (--depth < 0) throw std::runtime_error("Invalid JSON.");
        }
    }
    Json document;
    std::string error;
    const auto begin = bytes.starts_with("\xef\xbb\xbf") ? bytes.begin() + 3 : bytes.begin();
    const auto end = picojson::parse(document, begin, bytes.end(), &error);
    if (!error.empty() || end == begin ||
        std::any_of(end, bytes.end(), [](unsigned char c) { return !std::isspace(c); }))
        throw std::runtime_error("Invalid JSON.");
    return document;
}

Json readJson(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) throw std::runtime_error("Could not open " + path);
    return parse(std::string(std::istreambuf_iterator<char>(file), {}));
}

const Json& required(const Json& value, std::string_view key) {
    const std::string name(key);
    if (!value.is<Object>() || !value.contains(name))
        throw std::runtime_error("Missing field " + name);
    return value.get(name);
}

const Array& array(const Json& value) {
    if (!value.is<Array>()) throw std::runtime_error("Expected an array.");
    return value.get<Array>();
}

double number(const Json& value, double min, double max) {
    if (!value.is<double>()) throw std::runtime_error("Expected a number.");
    const double n = value.get<double>();
    if (!std::isfinite(n) || n < min || n > max) throw std::runtime_error("Number is out of range.");
    return n;
}

int integer(const Json& value, int min, int max) {
    const double n = number(value, min, max);
    if (std::floor(n) != n) throw std::runtime_error("Expected a whole number.");
    return static_cast<int>(n);
}

std::string string(const Json& value) {
    if (!value.is<std::string>()) throw std::runtime_error("Expected a string.");
    return value.get<std::string>();
}

Point point(const Json& value, double x, double y) {
    const auto& values = array(value);
    if (values.size() < 2) throw std::runtime_error("Point requires two coordinates.");
    return {number(values[0], 0, x), number(values[1], 0, y)};
}

namespace {
struct Shape { std::string kind, layer; std::vector<Line> paths; };
constexpr double Epsilon = 1e-7;

double length(Point a, Point b) { return std::hypot(a[0]-b[0], a[1]-b[1]); }

std::string tag(const Json& properties, const std::string& key) {
    if (!properties.is<Object>() || !properties.get(key).is<std::string>()) return {};
    auto value = properties.get(key).get<std::string>();
    for (auto& c : value) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return value;
}

std::string layerFor(const Json& properties) {
    static const std::set<std::string> drivable{
        "motorway","trunk","primary","secondary","tertiary","unclassified","residential",
        "living_street","service","road","track"
    };
    auto highway = tag(properties, "highway");
    const auto layer = tag(properties, "layer");
    if (!highway.empty()) {
        if (highway.ends_with("_link")) highway.resize(highway.size()-5);
        return drivable.contains(highway) ? "road" : "nonroad";
    }
    if (layer == "road" || layer == "roads" || layer == "street" || layer == "streets") return "road";
    if (!tag(properties, "waterway").empty() || layer == "river" || layer == "lake" ||
        layer == "water" || layer == "waterway") return "water";
    if (!tag(properties, "railway").empty()) return "nonroad";
    if (properties.is<Object>() && properties.get("layer").is<double>()) return {};
    if (!layer.empty() && layer.find_first_not_of("-0123456789") == std::string::npos) return {};
    return layer;
}

Point geographic(const Json& value) {
    const auto& values = array(value);
    if (values.size() < 2) throw std::runtime_error("A coordinate needs longitude and latitude.");
    return {number(values[0], -180, 180), number(values[1], -90, 90)};
}

Line geographicLine(const Json& value, std::size_t min) {
    Line line;
    for (const auto& entry : array(value)) line.push_back(geographic(entry));
    if (line.size() < min) throw std::runtime_error("GeoJSON geometry has too few points.");
    return line;
}

void geometry(const Json& value, const std::string& layer, std::vector<Shape>& shapes, int depth = 0) {
    if (depth > 32) throw std::runtime_error("GeoJSON is nested too deeply.");
    const auto type = string(required(value, "type"));
    if (type == "FeatureCollection" || type == "GeometryCollection") {
        const auto field = type == "FeatureCollection" ? "features" : "geometries";
        for (const auto& child : array(required(value, field))) geometry(child, layer, shapes, depth+1);
    } else if (type == "Feature") {
        const auto& child = required(value, "geometry");
        if (!child.is<picojson::null>()) geometry(child, layerFor(value.get("properties")), shapes, depth+1);
    } else if (type.starts_with("Multi")) {
        const auto single = type.substr(5);
        if (single != "Point" && single != "LineString" && single != "Polygon")
            throw std::runtime_error("Unsupported geometry " + type);
        for (const auto& coordinates : array(required(value, "coordinates")))
            geometry(Json(Object{{"type", Json(single)}, {"coordinates", coordinates}}), layer, shapes, depth+1);
    } else {
        const auto& coords = required(value, "coordinates");
        Shape shape{type, layer, {}};
        if (type == "Point") shape.paths.push_back({geographic(coords)});
        else if (type == "LineString") shape.paths.push_back(geographicLine(coords, 2));
        else if (type == "Polygon") {
            for (const auto& ring : array(coords)) {
                auto line = geographicLine(ring, 4);
                if (line.front() != line.back()) throw std::runtime_error("Polygon rings must be closed.");
                shape.paths.push_back(std::move(line));
            }
            if (shape.paths.empty()) throw std::runtime_error("Polygon needs an exterior ring.");
        } else throw std::runtime_error("Unsupported geometry " + type);
        shapes.push_back(std::move(shape));
    }
}

Json pointJson(Point p) { return Json(Array{Json(p[0]), Json(p[1])}); }

struct Edge { int a, b; };
using Graph = std::vector<std::vector<std::pair<int, double>>>;

struct Network {
    Line nodes;
    std::map<Point, int> index;
    std::vector<Edge> edges;
    std::set<std::pair<int, int>> uniqueEdges;
    int node(Point p) {
        const auto [at, added] = index.emplace(p, static_cast<int>(nodes.size()));
        if (added) nodes.push_back(p);
        return at->second;
    }
    void edge(int a, int b) {
        if (a > b) std::swap(a, b);
        if (a != b && uniqueEdges.emplace(a, b).second) edges.push_back({a,b});
    }
};

double projection(Point p, Point a, Point b) {
    const double x = b[0]-a[0], y = b[1]-a[1];
    return ((p[0]-a[0])*x + (p[1]-a[1])*y) / (x*x+y*y);
}

Point interpolate(Point a, Point b, double t) {
    return {a[0]+t*(b[0]-a[0]), a[1]+t*(b[1]-a[1])};
}

Network buildNetwork(const std::vector<Line>& roads) {
    Network network;
    std::set<Point> endpoints;
    for (const auto& line : roads) {
        endpoints.insert(line.front());
        endpoints.insert(line.back());
    }
    for (const auto& line : roads) {
        for (std::size_t i=1; i<line.size(); ++i) {
            const auto a=line[i-1], b=line[i];
            if (a==b) continue;
            std::vector<std::pair<double, int>> stops{{0, network.node(a)}, {1, network.node(b)}};
            const auto left=std::min(a[0],b[0])-Epsilon, right=std::max(a[0],b[0])+Epsilon;
            const auto low=std::min(a[1],b[1])-Epsilon, high=std::max(a[1],b[1])+Epsilon;
            for (auto at=endpoints.lower_bound({left,-1}); at!=endpoints.end() && (*at)[0]<=right; ++at) {
                if ((*at)[1]<low || (*at)[1]>high) continue;
                const double t=projection(*at,a,b);
                if (t>0 && t<1 && length(*at,interpolate(a,b,t))<=Epsilon)
                    stops.emplace_back(t,network.node(*at));
            }
            std::sort(stops.begin(),stops.end());
            for (std::size_t j=1;j<stops.size();++j) network.edge(stops[j-1].second,stops[j].second);
        }
    }
    return network;
}
}

Json importMap(const Json& geojson) {
    std::vector<Shape> shapes;
    geometry(geojson, {}, shapes);
    if (shapes.empty()) throw std::runtime_error("The map contains no drawable features.");
    double west=180, east=-180, south=90, north=-90;
    for (const auto& shape : shapes) for (const auto& path : shape.paths) for (Point p : path) {
        west=std::min(west,p[0]); east=std::max(east,p[0]);
        south=std::min(south,p[1]); north=std::max(north,p[1]);
    }
    constexpr double kmPerDegree=111.195;
    const auto horizontal=kmPerDegree*std::cos((south+north)*std::numbers::pi/360.0);
    const auto scale=std::max({1e-6,(east-west)*horizontal/(Width-64),(north-south)*kmPerDegree/(Height-64)});
    Array drawings, roads, untagged;
    for (const auto& shape : shapes) {
        Array paths;
        for (const auto& line : shape.paths) {
            Array vertices;
            for (auto p : line) vertices.push_back(pointJson({
                Width/2+(p[0]-(west+east)/2)*horizontal/scale,
                Height/2-(p[1]-(south+north)/2)*kmPerDegree/scale
            }));
            if (shape.kind == "LineString") {
                if (shape.layer=="road") roads.emplace_back(vertices);
                if (shape.layer.empty()) untagged.emplace_back(vertices);
            }
            paths.emplace_back(std::move(vertices));
        }
        drawings.emplace_back(Object{{"kind",Json(shape.kind)},{"layer",Json(shape.layer)},{"paths",Json(std::move(paths))}});
    }
    return Json(Object{{"scale",Json(scale)},{"roads",Json(roads.empty()?std::move(untagged):std::move(roads))},
                       {"drawings",Json(std::move(drawings))}});
}

RouteMatrix roadRoutes(const std::vector<Line>& roads, double scale,
                       const std::vector<Point>& hospitals, const std::vector<Point>& sites) {
    auto network=buildNetwork(roads);
    std::vector<std::vector<std::pair<double,int>>> splits(network.edges.size());
    std::map<Point,int> snapped;
    for (const auto* locations : {&hospitals,&sites}) for (Point p : *locations) {
        if (snapped.contains(p)) continue;
        double best=std::numeric_limits<double>::infinity(), fraction=0;
        std::size_t chosen=0;
        for (std::size_t i=0;i<network.edges.size();++i) {
            const auto [a,b]=network.edges[i];
            const auto start=network.nodes[a], end=network.nodes[b];
            const auto t=std::clamp(projection(p,start,end),0.0,1.0);
            const auto offset=length(p,interpolate(start,end,t));
            if (offset<best) { best=offset; chosen=i; fraction=t; }
        }
        if (best*scale>AccessKm) { snapped[p]=-1; continue; }
        const auto [a,b]=network.edges[chosen];
        if (fraction==0 || fraction==1) snapped[p]=fraction==0?a:b;
        else {
            auto& stops=splits[chosen];
            const auto at=std::find_if(stops.begin(),stops.end(),[&](auto stop){return stop.first==fraction;});
            if (at!=stops.end()) snapped[p]=at->second;
            else {
                const int index=static_cast<int>(network.nodes.size());
                network.nodes.push_back(interpolate(network.nodes[a],network.nodes[b],fraction));
                stops.emplace_back(fraction,index);
                snapped[p]=index;
            }
        }
    }
    Graph graph(network.nodes.size());
    auto connect=[&](int a,int b){
        const auto distance=length(network.nodes[a],network.nodes[b]);
        graph[a].emplace_back(b,distance); graph[b].emplace_back(a,distance);
    };
    for (std::size_t i=0;i<network.edges.size();++i) {
        auto [a,b]=network.edges[i];
        auto& stops=splits[i];
        std::sort(stops.begin(),stops.end());
        for (const auto& [fraction,node] : stops) { connect(a,node); a=node; }
        connect(a,b);
    }
    RouteMatrix matrix(hospitals.size(),std::vector<std::optional<Route>>(sites.size()));
    for (std::size_t h=0;h<hospitals.size();++h) {
        const int start=snapped.at(hospitals[h]);
        if (start<0) continue;
        std::vector<double> distance(graph.size(),std::numeric_limits<double>::infinity());
        std::vector<int> previous(graph.size(),-1);
        using Entry=std::pair<double,int>;
        std::priority_queue<Entry,std::vector<Entry>,std::greater<>> queue;
        distance[start]=0; queue.emplace(0,start);
        while (!queue.empty()) {
            const auto [cost,node]=queue.top(); queue.pop();
            if (cost!=distance[node]) continue;
            for (const auto& [next,leg] : graph[node]) if (cost+leg<distance[next]) {
                distance[next]=cost+leg; previous[next]=node; queue.emplace(distance[next],next);
            }
        }
        for (std::size_t s=0;s<sites.size();++s) {
            const int target=snapped.at(sites[s]);
            if (target<0 || !std::isfinite(distance[target])) continue;
            const auto km=scale*(distance[target]+length(hospitals[h],network.nodes[start])+
                                 length(sites[s],network.nodes[target]));
            Line points{sites[s]};
            for (int node=target;node>=0;node=previous[node])
                if (length(points.back(),network.nodes[node])>Epsilon) points.push_back(network.nodes[node]);
            if (length(points.back(),hospitals[h])>Epsilon) points.push_back(hospitals[h]);
            matrix[h][s]=Route{km,std::move(points)};
        }
    }
    return matrix;
}

int minutes(double distance) { return std::max(1, static_cast<int>(std::ceil(distance*60/Speed))); }
}

