#include "engine.hpp"
#include <expat.h>
#include <map>
#include <memory>
#include <stdexcept>
#include <cmath>
namespace dts {
namespace {
using Tags = std::map<std::string,std::string>;
struct Way { std::string id; std::vector<std::pair<std::string, std::optional<Point>>> refs; Tags tags; };
struct Node { Point point; Tags tags; };
struct Osm {
    std::map<std::string,Node> nodes; std::vector<Way> ways;
    std::string currentNode, error; Way* way=nullptr; int depth=0; XML_Parser parser=nullptr;
};
std::string attr(const XML_Char** attrs,const std::string& key) {
    for (;*attrs;attrs+=2) if (*attrs==key) return attrs[1]; return {};
}
Point coordinates(const XML_Char** attrs) {
    auto x=attr(attrs,"lon"),y=attr(attrs,"lat");
    std::size_t i=0,j=0; double lon=std::stod(x,&i),lat=std::stod(y,&j);
    if(i!=x.size()||j!=y.size()||!std::isfinite(lon)||!std::isfinite(lat)||std::abs(lon)>180||std::abs(lat)>90)
        throw std::runtime_error("Invalid OSM coordinates");
    return {lon,lat};
}
void XMLCALL start(void* raw,const XML_Char* name,const XML_Char** attrs) {
    auto& o=*static_cast<Osm*>(raw); try {
        std::string t=name; ++o.depth;
        if(o.depth==1 && t!="osm") throw std::runtime_error("Expected an OpenStreetMap XML root");
        if(o.depth==2 && attr(attrs,"visible")!="false") {
            if(t=="node") { o.currentNode=attr(attrs,"id"); if(o.currentNode.empty())throw std::runtime_error("Missing node ID"); o.nodes[o.currentNode]={coordinates(attrs),{}}; }
            if(t=="way") { o.ways.push_back({attr(attrs,"id"),{}, {}}); o.way=&o.ways.back(); }
        } else if(o.depth==3 && t=="tag") {
            auto key=attr(attrs,"k"),value=attr(attrs,"v");
            if(o.way) o.way->tags[key]=value;
            else if(!o.currentNode.empty()) o.nodes.at(o.currentNode).tags[key]=value;
        } else if(o.depth==3 && t=="nd" && o.way) {
            std::optional<Point> p;
            if(!attr(attrs,"lon").empty()||!attr(attrs,"lat").empty()) p=coordinates(attrs);
            o.way->refs.emplace_back(attr(attrs,"ref"),p);
        }
    } catch(const std::exception& e) { o.error=e.what(); XML_StopParser(o.parser,XML_FALSE); }
}
void XMLCALL end(void* raw,const XML_Char*) {
    auto& o=*static_cast<Osm*>(raw); if(o.depth--==2) {o.currentNode.clear();o.way=nullptr;}
}
void XMLCALL doctype(void* raw,const XML_Char*,const XML_Char*,const XML_Char*,int) {
    auto& o=*static_cast<Osm*>(raw);o.error="DTD declarations are not supported";XML_StopParser(o.parser,XML_FALSE);
}
Json coord(Point p){return Json(Array{Json(p[0]),Json(p[1])});}
Json feature(const std::string& kind,Json coords,Tags tags) {
    Object props;for(auto& [k,v]:tags)props.emplace(k,Json(v));
    if(!tags.contains("highway")&&!tags.contains("waterway")&&!tags.contains("railway"))props["layer"]=Json("nonroad");
    if(tags["area"]=="yes") {props.erase("highway");props["layer"]=Json("nonroad");}
    return Json(Object{{"type",Json("Feature")},{"properties",Json(props)},{"geometry",Json(Object{{"type",Json(kind)},{"coordinates",coords}})}});
}
}
Json importOsmXml(const std::string& xml) {
    if(xml.size()>32*1024*1024)throw std::runtime_error("XML is too large");
    Osm o; std::unique_ptr<std::remove_pointer_t<XML_Parser>,decltype(&XML_ParserFree)> parser(XML_ParserCreate(nullptr),XML_ParserFree);
    if(!parser)throw std::runtime_error("Could not initialize XML parser");
    o.parser=parser.get();XML_SetUserData(o.parser,&o);XML_SetElementHandler(o.parser,start,end);XML_SetStartDoctypeDeclHandler(o.parser,doctype);
    if(XML_Parse(o.parser,xml.data(),static_cast<int>(xml.size()),XML_TRUE)==XML_STATUS_ERROR)
        throw std::runtime_error(o.error.empty()?XML_ErrorString(XML_GetErrorCode(o.parser)):o.error);
    Array features;
    for(const auto& [id,n]:o.nodes)if(!n.tags.empty())features.push_back(feature("Point",coord(n.point),n.tags));
    for(auto& w:o.ways) {
        if(w.tags.empty())continue;
        Array points;
        for(auto& [id,p]:w.refs){if(p)points.push_back(coord(*p));else if(o.nodes.contains(id))points.push_back(coord(o.nodes.at(id).point));else throw std::runtime_error("Missing referenced node "+id+"; export nodes or use out geom");}
        if(points.size()<2)throw std::runtime_error("OSM way has fewer than two coordinates");
        bool area=w.tags["area"]=="yes"||(!w.tags.contains("highway")&&(w.tags.contains("building")||w.tags.contains("landuse")||w.tags.contains("leisure")));
        if(area&&points.size()>=4&&points.front()==points.back()) features.push_back(feature("Polygon",Json(Array{Json(points)}),w.tags));
        else features.push_back(feature("LineString",Json(points),w.tags));
    }
    return importMap(Json(Object{{"type",Json("FeatureCollection")},{"features",Json(features)}}));
}
}
