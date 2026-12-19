#include "engine.hpp"

#include <httplib.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {
std::string readFile(const std::filesystem::path& path) {
    std::ifstream stream(path,std::ios::binary);
    if (!stream) throw std::runtime_error("Could not open "+path.string());
    return std::string(std::istreambuf_iterator<char>(stream),{});
}

using Handler=dts::Json(*)(const dts::Json&);
auto api(Handler handler,int port) {
    return [handler,port](const httplib::Request& request,httplib::Response& response){
        const std::string origin="http://127.0.0.1:"+std::to_string(port);
        if (request.get_header_value("Host")!="127.0.0.1:"+std::to_string(port) ||
            (!request.get_header_value("Origin").empty() && request.get_header_value("Origin")!=origin) ||
            request.get_header_value("Content-Type")!="application/json") {
            response.status=403;
            return;
        }
        try {
            response.set_content(handler(dts::parse(request.body)).serialize(),"application/json");
        } catch (const std::exception& error) {
            response.status=400;
            response.set_content(dts::Json(dts::Object{{"error",dts::Json(std::string(error.what()))}}).serialize(),
                                 "application/json");
        }
    };
}

void serve(const std::filesystem::path& web,int port) {
    httplib::Server server;
    server.set_payload_max_length(32*1024*1024);
    server.set_default_headers({
        {"Cache-Control","no-store"},
        {"X-Content-Type-Options","nosniff"},
        {"Content-Security-Policy","default-src 'self'; object-src 'none'; base-uri 'none'; frame-ancestors 'none'; img-src 'self' data:"}
    });
    for (const auto& [url,file,mime] : {
        std::tuple{"/","index.html","text/html; charset=utf-8"},
        std::tuple{"/app.js","app.js","text/javascript; charset=utf-8"},
        std::tuple{"/style.css","style.css","text/css; charset=utf-8"},
        std::tuple{"/demo.geojson","demo.geojson","application/geo+json"},
        std::tuple{"/thessaloniki.jpg","thessaloniki.jpg","image/jpeg"}
    }) {
        const auto content=readFile(web/file);
        server.Get(url,[content,mime,port](const auto& req,auto& res){
            if (req.get_header_value("Host")!="127.0.0.1:"+std::to_string(port)) {
                res.status=403;
                return;
            }
            res.set_content(content,mime);
        });
    }
    server.Post("/api/map",api(dts::importMap,port));
    server.Post("/api/run",api(dts::runScenario,port));
    server.Post("/api/patient-model",api(dts::patientModels,port));
    server.Post("/api/dynamic",api(dts::runDynamic,port));
    server.Post("/api/research",api(dts::runResearch,port));
    server.Post("/api/research-compare",api(dts::runResearchComparison,port));
    server.Post("/api/experiments",api(dts::runExperiments,port));
    server.Post("/api/experiment-start",api(dts::startExperiment,port));
    server.Post("/api/experiment-status",api(dts::experimentStatus,port));
    server.Post("/api/experiment-cancel",api(dts::cancelExperiment,port));
    server.Post("/api/placement",api(dts::optimizePlacement,port));
    server.Post("/api/gps-validation",api(dts::validateGps,port));
    server.Post("/api/xml",api([](const dts::Json& v){return dts::importOsmXml(dts::string(v));},port));
    if (!server.bind_to_port("127.0.0.1",port)) throw std::runtime_error("Could not bind the local server port.");
    std::cout<<"Open http://127.0.0.1:"<<port<<" in a browser. Press Ctrl+C to stop."<<std::endl;
    if (!server.listen_after_bind()) throw std::runtime_error("Could not start the local server.");
}
}

int main(int argc,char** argv) {
    try {
        if (argc==2 && std::string(argv[1])=="--verify-paper") dts::verifyPaper();
        else if (argc==3 && std::string(argv[1])=="--map") {
            auto raw=readFile(argv[2]);
            auto ext=std::filesystem::path(argv[2]).extension().string();
            std::cout<<(ext==".xml"||ext==".osm"?dts::importOsmXml(raw):dts::importMap(dts::parse(raw))).serialize()<<'\n';
        } else if (argc==3 && std::string(argv[1])=="--dynamic")
            std::cout<<dts::runDynamic(dts::readJson(argv[2])).serialize()<<'\n';
        else if (argc==3 && std::string(argv[1])=="--research")
            std::cout<<dts::runResearch(dts::readJson(argv[2])).serialize()<<'\n';
        else if (argc==3 && std::string(argv[1])=="--research-compare")
            std::cout<<dts::runResearchComparison(dts::readJson(argv[2])).serialize()<<'\n';
        else if (argc==3 && std::string(argv[1])=="--experiment")
            std::cout<<dts::runExperiments(dts::readJson(argv[2])).serialize()<<'\n';
        else if (argc==3 && std::string(argv[1])=="--placement")
            std::cout<<dts::optimizePlacement(dts::readJson(argv[2])).serialize()<<'\n';
        else if (argc==3 && std::string(argv[1])=="--gps-validation")
            std::cout<<dts::validateGps(dts::readJson(argv[2])).serialize()<<'\n';
        else if (argc==3 && std::string(argv[1])=="--run")
            std::cout<<dts::runScenario(dts::readJson(argv[2])).serialize()<<'\n';
        else if (argc==1 || (argc>=2 && argc<=4 && std::string(argv[1])=="--serve")) {
            const auto web=argc>=3?std::filesystem::path(argv[2]):
                std::filesystem::absolute(argv[0]).parent_path()/"web";
            const int port=argc==4?std::stoi(argv[3]):8080;
            if (port<1024||port>65535) throw std::runtime_error("Port must be between 1024 and 65535.");
            serve(web,port);
        } else {
            std::cerr<<"Usage: digital_twin [--serve [web-directory [port]] | --map input.geojson|input.xml | --run scenario.dts | --dynamic scenario.json | --research scenario.json | --research-compare scenario.json | --experiment request.json | --placement request.json | --gps-validation request.json | --verify-paper]\n";
            return 2;
        }
    } catch (const std::exception& error) {
        std::cerr<<error.what()<<'\n';
        return 1;
    }
}

