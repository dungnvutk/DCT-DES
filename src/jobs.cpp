#include "research.hpp"
#include <atomic>
#include <mutex>
#include <thread>

namespace dts {
namespace {
using namespace research;
// A single local experiment job, with bounded worker count inside the engine.
class ExperimentJob {
    std::mutex mutex;
    std::atomic<int> completed{0},total{0};
    std::atomic<bool> cancel{false};
    int id=0;bool active=false;Json result;std::string error;
    std::jthread worker;
public:
    ~ExperimentJob(){cancel=true;}
    Json start(const Json& request){
        std::lock_guard lock(mutex);
        if(active)throw std::runtime_error("An experiment is already running; cancel it or wait for it to finish");
        if(worker.joinable())worker.join();
        ++id;active=true;completed=0;total=0;cancel=false;result=Json();error.clear();
        worker=std::jthread([this,request]{
            Json next;std::string err;
            try{next=runExperimentsControlled(request,[this](int n,int t){total=t;int current=completed.load();while(n>current&&!completed.compare_exchange_weak(current,n)){};},[this](){return cancel.load();});}
            catch(const std::exception& e){err=e.what();}
            std::lock_guard lock(mutex);result=std::move(next);error=std::move(err);active=false;
        });
        return Json(Object{{"id",num(id)}});
    }
    Json status(const Json& request,bool stop){
        std::lock_guard lock(mutex);
        if(integer(required(request,"id"),1,2147483647)!=id)throw std::runtime_error("Experiment job not found");
        if(stop&&active)cancel=true;
        Object row{{"id",num(id)},{"running",Json(active)},{"completed",num(completed.load())},{"total",num(total.load())},{"cancelling",Json(cancel.load())}};
        if(!active){if(!error.empty())row["error_message"]=Json(error);else row["result"]=result;}
        return Json(std::move(row));
    }
};
ExperimentJob job;
}
Json startExperiment(const Json& r){return job.start(r);}
Json experimentStatus(const Json& r){return job.status(r,false);}
Json cancelExperiment(const Json& r){return job.status(r,true);}
}
