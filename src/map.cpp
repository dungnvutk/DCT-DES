#include "engine.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <limits>
#include <map>
#include <numbers>
#include <numeric>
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
struct Shape { std::string kind, layer; std::vector<Line> paths; std::string roadType; int direction=0; };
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

int directionFor(const Json& properties){
    auto one=tag(properties,"oneway");
    if(!properties.is<Object>())return 0;
    auto& raw=properties.get("oneway");
    if(raw.is<bool>())return raw.get<bool>()?1:0;
    if(raw.is<double>()){double n=raw.get<double>();if(n==1||n==-1)return int(n);if(n==0)return 0;}
    if(one=="yes"||one=="true"||one=="1")return 1;
    if(one=="-1"||one=="reverse")return -1;
    if(one=="no"||one=="false"||one=="0")return 0;
    return tag(properties,"junction")=="roundabout"||tag(properties,"highway")=="motorway"?1:0;
}
void geometry(const Json& value, const std::string& layer, std::vector<Shape>& shapes, int depth = 0, const std::string& roadType = {}, int direction=0) {
    if (depth > 32) throw std::runtime_error("GeoJSON is nested too deeply.");
    const auto type = string(required(value, "type"));
    if (type == "FeatureCollection" || type == "GeometryCollection") {
        const auto field = type == "FeatureCollection" ? "features" : "geometries";
        for (const auto& child : array(required(value, field))) geometry(child, layer, shapes, depth+1, roadType, direction);
    } else if (type == "Feature") {
        const auto& child = required(value, "geometry");
        if (!child.is<picojson::null>()) geometry(child, layerFor(value.get("properties")), shapes, depth+1, tag(value.get("properties"),"highway"),directionFor(value.get("properties")));
    } else if (type.starts_with("Multi")) {
        const auto single = type.substr(5);
        if (single != "Point" && single != "LineString" && single != "Polygon")
            throw std::runtime_error("Unsupported geometry " + type);
        for (const auto& coordinates : array(required(value, "coordinates")))
            geometry(Json(Object{{"type", Json(single)}, {"coordinates", coordinates}}), layer, shapes, depth+1, roadType, direction);
    } else {
        const auto& coords = required(value, "coordinates");
        Shape shape{type, layer, {}, roadType,direction};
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

struct Edge { int a, b; double weight=1; int direction=0; };
using Graph = std::vector<std::vector<std::pair<int, double>>>;

struct Network {
    Line nodes;
    std::map<Point, int> index;
    std::vector<Edge> edges;
    std::map<std::pair<int,int>,size_t> uniqueEdges;
    int node(Point p) {
        const auto [at, added] = index.emplace(p, static_cast<int>(nodes.size()));
        if (added) nodes.push_back(p);
        return at->second;
    }
    void edge(int a, int b,double weight,int direction) {
        if(a>b){std::swap(a,b);direction=-direction;}
        if(a==b)return;
        auto [it,added]=uniqueEdges.emplace(std::pair{a,b},edges.size());
        if(added)edges.push_back({a,b,weight,direction});
        else if(edges[it->second].direction!=direction)edges[it->second].direction=0;
    }
};

double projection(Point p, Point a, Point b) {
    const double x = b[0]-a[0], y = b[1]-a[1];
    return ((p[0]-a[0])*x + (p[1]-a[1])*y) / (x*x+y*y);
}

Point interpolate(Point a, Point b, double t) {
    return {a[0]+t*(b[0]-a[0]), a[1]+t*(b[1]-a[1])};
}

Network buildNetwork(const std::vector<Line>& roads,const std::vector<double>& speeds,const std::vector<int>& directions) {
    Network network;
    std::set<Point> endpoints;
    for (const auto& line : roads) {
        if(line.empty())continue;
        endpoints.insert(line.front());
        endpoints.insert(line.back());
    }
    // Index endpoints on both axes so near-vertical segments need not scan
    // every endpoint in a long, narrow x-band (and vice versa).
    std::vector<Point> byX(endpoints.begin(),endpoints.end()),byY=byX;
    std::sort(byY.begin(),byY.end(),[](Point a,Point b){return std::array{a[1],a[0]}<std::array{b[1],b[0]};});
    for (size_t road=0;road<roads.size();++road) {
        const auto& line=roads[road];
        const double weight=speeds.empty()?1:Speed/speeds[road];
        for (std::size_t i=1; i<line.size(); ++i) {
            const auto a=line[i-1], b=line[i];
            if (a==b) continue;
            std::vector<std::pair<double, int>> stops{{0, network.node(a)}, {1, network.node(b)}};
            const auto left=std::min(a[0],b[0])-Epsilon, right=std::max(a[0],b[0])+Epsilon;
            const auto low=std::min(a[1],b[1])-Epsilon, high=std::max(a[1],b[1])+Epsilon;
            auto xFirst=std::lower_bound(byX.begin(),byX.end(),left,[](Point p,double x){return p[0]<x;});
            auto xLast=std::upper_bound(xFirst,byX.end(),right,[](double x,Point p){return x<p[0];});
            auto yFirst=std::lower_bound(byY.begin(),byY.end(),low,[](Point p,double y){return p[1]<y;});
            auto yLast=std::upper_bound(yFirst,byY.end(),high,[](double y,Point p){return y<p[1];});
            // Preserve the original endpoint insertion order, hence node IDs
            // and shortest-path tie breaking.
            std::vector<Point> matches;
            auto inspect=[&](Point p){
                if(p[0]<left||p[0]>right||p[1]<low||p[1]>high)return;
                const double t=projection(p,a,b);
                if(t>0&&t<1&&length(p,interpolate(a,b,t))<=Epsilon)matches.push_back(p);
            };
            if(xLast-xFirst<=yLast-yFirst)for(auto at=xFirst;at!=xLast;++at)inspect(*at);
            else {for(auto at=yFirst;at!=yLast;++at)inspect(*at);std::sort(matches.begin(),matches.end());}
            for(Point p:matches)stops.emplace_back(projection(p,a,b),network.node(p));
            std::sort(stops.begin(),stops.end());
            for (std::size_t j=1;j<stops.size();++j) network.edge(stops[j-1].second,stops[j].second,weight,directions.empty()?0:directions[road]);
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
    Array drawings, roads, untagged, roadTypes, untaggedTypes,dir,untaggedDir;
    for (const auto& shape : shapes) {
        Array paths;
        for (const auto& line : shape.paths) {
            Array vertices;
            for (auto p : line) vertices.push_back(pointJson({
                Width/2+(p[0]-(west+east)/2)*horizontal/scale,
                Height/2-(p[1]-(south+north)/2)*kmPerDegree/scale
            }));
            if (shape.kind == "LineString") {
                if (shape.layer=="road"){roads.emplace_back(vertices);roadTypes.emplace_back(shape.roadType.empty()?"unknown":shape.roadType);dir.emplace_back(double(shape.direction));}
                if (shape.layer.empty()){untagged.emplace_back(vertices);untaggedTypes.emplace_back("unknown");untaggedDir.emplace_back(double(shape.direction));}
            }
            paths.emplace_back(std::move(vertices));
        }
        drawings.emplace_back(Object{{"kind",Json(shape.kind)},{"layer",Json(shape.layer)},{"paths",Json(std::move(paths))}});
    }
    return Json(Object{{"scale",Json(scale)},{"roads",Json(roads.empty()?std::move(untagged):std::move(roads))},
                       {"drawings",Json(std::move(drawings))},{"road_types",Json(roadTypes.empty()?std::move(untaggedTypes):std::move(roadTypes))},
                       {"road_directions",Json(dir.empty()?std::move(untaggedDir):std::move(dir))},
                       {"projection",Json(Object{{"center_lon",Json((west+east)/2)},{"center_lat",Json((south+north)/2)},{"km_per_lon_degree",Json(horizontal)},{"km_per_lat_degree",Json(kmPerDegree)}})}});
}

std::vector<int> roadDirections(const Json& map,size_t count){
    std::vector<int> directions(count,0);
    if(map.contains("road_directions")){
        auto& a=array(required(map,"road_directions"));if(a.size()!=count)throw std::runtime_error("road_directions must match roads");
        for(size_t i=0;i<count;++i)directions[i]=integer(a[i],-1,1);
    }return directions;
}

// Immutable adjacency and a bounding-volume hierarchy are shared by all
// queries. Marker splits live in a sparse, query-local overlay.
struct RoadNetwork::Impl {
    struct Box {
        Point lo{std::numeric_limits<double>::infinity(),std::numeric_limits<double>::infinity()};
        Point hi{-std::numeric_limits<double>::infinity(),-std::numeric_limits<double>::infinity()};
        void include(Point p){for(int d=0;d<2;++d){lo[d]=std::min(lo[d],p[d]);hi[d]=std::max(hi[d],p[d]);}}
        double distance(Point p)const{return std::hypot(std::max({lo[0]-p[0],0.,p[0]-hi[0]}),
                                                       std::max({lo[1]-p[1],0.,p[1]-hi[1]}));}
    };
    struct Cell {Box bounds;size_t first,last;int left=-1,right=-1;};
    struct Snap {double distance=std::numeric_limits<double>::infinity(),fraction=0;size_t edge=0;};
    Line nodes;
    std::vector<Edge> edges;
    Graph graph;
    std::vector<std::array<size_t,2>> slots;
    std::vector<size_t> spatialOrder;
    std::vector<Cell> cells;
    bool weighted;
    int buildCell(size_t first,size_t last){
        Box bounds;
        for(size_t i=first;i<last;++i){const auto& e=edges[spatialOrder[i]];bounds.include(nodes[e.a]);bounds.include(nodes[e.b]);}
        const int id=int(cells.size());cells.push_back({bounds,first,last});
        if(last-first>8){
            int axis=(bounds.hi[1]-bounds.lo[1]>bounds.hi[0]-bounds.lo[0])?1:0;
            auto mid=first+(last-first)/2;
            auto center=[&](size_t i){const auto& e=edges[i];return nodes[e.a][axis]+nodes[e.b][axis];};
            std::nth_element(spatialOrder.begin()+first,spatialOrder.begin()+mid,spatialOrder.begin()+last,
                [&](size_t a,size_t b){return std::pair{center(a),a}<std::pair{center(b),b};});
            int left=buildCell(first,mid),right=buildCell(mid,last);
            cells[id].left=left;cells[id].right=right;
        }
        return id;
    }
    void nearest(int id,Point p,Snap& best)const{
        const auto& c=cells[id];
        // Conservatively pad the lower bound for floating-point interpolation.
        // Exact projection and original edge index decide all equal distances.
        if(c.bounds.distance(p)>best.distance+1e-10*std::max(1.,best.distance))return;
        if(c.left<0){
            for(size_t j=c.first;j<c.last;++j){
                size_t i=spatialOrder[j];const auto& e=edges[i];
                auto a=nodes[e.a],b=nodes[e.b];
                double t=std::clamp(projection(p,a,b),0.,1.);
                double offset=length(p,interpolate(a,b,t));
                if(offset<best.distance||(offset==best.distance&&i<best.edge))best={offset,t,i};
            }
        }else{
            int a=c.left,b=c.right;
            if(cells[b].bounds.distance(p)<cells[a].bounds.distance(p))std::swap(a,b);
            nearest(a,p,best);nearest(b,p,best);
        }
    }
    explicit Impl(const std::vector<Line>& roads,const std::vector<double>& speeds={},const std::vector<int>& directions={}):weighted(!speeds.empty()){
        if(weighted&&(roads.size()!=speeds.size()||std::any_of(speeds.begin(),speeds.end(),[](double a){return !std::isfinite(a)||a<=0;})))throw std::runtime_error("Invalid road speeds");
        if(!directions.empty()&&(directions.size()!=roads.size()||std::any_of(directions.begin(),directions.end(),[](int v){return v< -1||v>1;})))throw std::runtime_error("Invalid road directions");
        auto network=buildNetwork(roads,speeds,directions);
        nodes=std::move(network.nodes);edges=std::move(network.edges);
        graph.resize(nodes.size());slots.reserve(edges.size());
        for(auto [a,b,weight,direction]:edges){
            slots.push_back({graph[a].size(),graph[b].size()});
            double distance=length(nodes[a],nodes[b])*weight;
            // Search backwards from the destination, so the graph stores reversed arcs.
            if(direction<=0)graph[a].emplace_back(b,distance);if(direction>=0)graph[b].emplace_back(a,distance);
        }
        spatialOrder.resize(edges.size());std::iota(spatialOrder.begin(),spatialOrder.end(),size_t(0));
        if(!edges.empty())buildCell(0,edges.size());
    }
};
RoadNetwork::RoadNetwork(const std::vector<Line>& roads):impl(std::make_shared<Impl>(roads)){}
RoadNetwork::RoadNetwork(const std::vector<Line>& roads,const std::vector<double>& speeds):impl(std::make_shared<Impl>(roads,speeds)){}
RoadNetwork::RoadNetwork(const std::vector<Line>& roads,const std::vector<double>& speeds,const std::vector<int>& directions):impl(std::make_shared<Impl>(roads,speeds,directions)){}
RouteMatrix RoadNetwork::routes(double scale,const std::vector<Point>& hospitals,const std::vector<Point>& sites)const {
    const auto& nodes=impl->nodes;
    const auto& edges=impl->edges;
    const int baseCount=int(nodes.size());
    Line extraNodes;
    auto location=[&](int i)->Point{return i<baseCount?nodes[i]:extraNodes[i-baseCount];};
    std::map<size_t,std::vector<std::pair<double,int>>> splits;
    std::map<Point,int> snapped;
    for (const auto* locations : {&hospitals,&sites}) for (Point p : *locations) {
        if (snapped.contains(p)) continue;
        if(edges.empty()){snapped[p]=-1;continue;}
        Impl::Snap snap;
        impl->nearest(0,p,snap);
        if (snap.distance*scale>AccessKm) { snapped[p]=-1; continue; }
        const auto [a,b,weight,direction]=edges[snap.edge];
        const double fraction=snap.fraction;
        if (fraction==0 || fraction==1) snapped[p]=fraction==0?a:b;
        else {
            auto& stops=splits[snap.edge];
            const auto at=std::find_if(stops.begin(),stops.end(),[&](auto stop){return stop.first==fraction;});
            if (at!=stops.end()) snapped[p]=at->second;
            else {
                const int index=baseCount+int(extraNodes.size());
                extraNodes.push_back(interpolate(nodes[a],nodes[b],fraction));
                stops.emplace_back(fraction,index);
                snapped[p]=index;
            }
        }
    }
    // Preserve base adjacency order and node numbering exactly, even for
    // multiple marker splits on one edge. Only touched endpoints are copied.
    const size_t graphSize=nodes.size()+extraNodes.size();
    const auto& baseGraph=impl->graph;
    Graph overlay;
    std::vector<int> changed;
    if(!splits.empty())changed.assign(graphSize,-1);
    auto modify=[&](int n)->std::vector<std::pair<int,double>>&{
        int& slot=changed[n];
        if(slot<0){slot=int(overlay.size());if(n<baseCount)overlay.push_back(baseGraph[n]);else overlay.emplace_back();}
        return overlay[slot];
    };
    for(auto& [i,stops]:splits){
        const auto [a,b,weight,direction]=edges[i];
        std::sort(stops.begin(),stops.end());
        int prev=a;
        for(auto [fraction,n]:stops){
            modify(n);
            double d=length(location(prev),location(n))*weight;
            if(direction<=0){if(prev==a)modify(a)[impl->slots[i][0]]={n,d};else modify(prev).emplace_back(n,d);}
            if(direction>=0)modify(n).emplace_back(prev,d);prev=n;
        }
        double d=length(location(prev),location(b))*weight;
        if(direction<=0)modify(prev).emplace_back(b,d);
        if(direction>=0)modify(b)[impl->slots[i][1]]={prev,d};
    }
    auto neighbors=[&](int n)->const std::vector<std::pair<int,double>>&{
        if(!changed.empty()&&changed[n]>=0)return overlay[changed[n]];
        return baseGraph[n];
    };
    RouteMatrix matrix(hospitals.size(),std::vector<std::optional<Route>>(sites.size()));
    std::vector<bool> targets(graphSize);
    int targetCount=0;
    for(Point site:sites){int target=snapped.at(site);if(target>=0&&!targets[target]){targets[target]=true;++targetCount;}}
    for (std::size_t h=0;h<hospitals.size();++h) {
        const int start=snapped.at(hospitals[h]);
        if (start<0) continue;
        std::vector<double> distance(graphSize,std::numeric_limits<double>::infinity());
        std::vector<int> previous(graphSize,-1);
        using Entry=std::pair<double,int>;
        std::priority_queue<Entry,std::vector<Entry>,std::greater<>> queue;
        distance[start]=0; queue.emplace(0,start);
        int remaining=targetCount;
        while (!queue.empty() && remaining) {
            const auto [cost,node]=queue.top(); queue.pop();
            if (cost!=distance[node]) continue;
            if(targets[node]&&!--remaining)break;
            for (const auto& [next,leg] : neighbors(node)) if (cost+leg<distance[next]) {
                distance[next]=cost+leg; previous[next]=node; queue.emplace(distance[next],next);
            }
        }
        for (std::size_t s=0;s<sites.size();++s) {
            const int target=snapped.at(sites[s]);
            if (target<0 || !std::isfinite(distance[target])) continue;
            const auto km=scale*(distance[target]+length(hospitals[h],location(start))+
                                 length(sites[s],location(target)));
            Line points{sites[s]};
            for (int node=target;node>=0;node=previous[node])
                if (length(points.back(),location(node))>Epsilon) points.push_back(location(node));
            if (length(points.back(),hospitals[h])>Epsilon) points.push_back(hospitals[h]);
            if(!impl->weighted)matrix[h][s]=Route{km,std::move(points)};
            else {
                Route route{0,{sites[s]},0,{}};
                auto append=[&](Point pos,double weightedPixels){
                    double d=length(route.points.back(),pos);
                    if(d<=Epsilon)return;
                    route.km+=d*scale;route.travelMinutes+=weightedPixels*scale*60/Speed;
                    route.points.push_back(pos);route.segmentMinutes.push_back(weightedPixels*scale*60/Speed);
                };
                append(location(target),length(sites[s],location(target)));
                for(int n=target;previous[n]>=0;n=previous[n])
                    append(location(previous[n]),distance[n]-distance[previous[n]]);
                append(hospitals[h],length(location(start),hospitals[h]));
                matrix[h][s]=std::move(route);
            }
        }
    }
    return matrix;
}

RouteMatrix roadRoutes(const std::vector<Line>& roads,double scale,
                       const std::vector<Point>& hospitals,const std::vector<Point>& sites){
    return RoadNetwork(roads).routes(scale,hospitals,sites);
}

int minutes(double distance) { return std::max(1, static_cast<int>(std::ceil(distance*60/Speed))); }
}

