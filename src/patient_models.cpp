#include "engine.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>

namespace dts {
namespace {
constexpr std::array<const char*, 2> triages{"Immediate", "Delayed"};
// Sun, Argon & Ziya (2018), doi:10.1287/mnsc.2017.2855, §6.3.
// Mean untreated lifetimes (minutes) at eta=0.90 and eta=0.95.
constexpr double weibullMeans[2][2]={{60.96,423.61},{92.95,434.62}};
constexpr double shape=1.5;
// Sacco et al. (2005), doi:10.1197/j.aem.2005.04.003.
// Blunt trauma probabilities: US20050177393A1; deterioration: Wang (2011), Table 3.1.
constexpr double rpmProbability[13]={.052,.089,.147,.234,.351,.489,.629,.750,.842,.904,.943,.967,.981};
constexpr int rpmTrajectory[13][13]={
    {0,0,0,0,0,0,0,0,0,0,0,0,0},
    {1,0,0,0,0,0,0,0,0,0,0,0,0},
    {2,0,0,0,0,0,0,0,0,0,0,0,0},
    {3,1,0,0,0,0,0,0,0,0,0,0,0},
    {4,2,0,0,0,0,0,0,0,0,0,0,0},
    {5,3,2,0,0,0,0,0,0,0,0,0,0},
    {6,4,3,2,1,0,0,0,0,0,0,0,0},
    {7,6,5,3,1,0,0,0,0,0,0,0,0},
    {8,7,6,4,3,3,2,2,0,0,0,0,0},
    {9,9,8,8,7,5,4,3,1,0,0,0,0},
    {10,10,9,9,8,8,7,6,5,5,5,4,4},
    {11,11,11,10,10,9,8,7,7,7,6,5,5},
    {12,12,12,12,11,11,10,10,9,9,9,8,8}
};
constexpr std::array<const char*,13> rpmColors{
    "#bd2526","#d94b14","#e88a17","#d6b916","#a3b51e","#5c9c21",
    "#14884c","#008b78","#06899e","#1683bd","#3864be","#7350ab","#653184"
};
Json series(const std::string& label,const char* color,const char* dash,bool step,Array points){
    return Json(Object{{"label",Json(label)},{"color",Json(color)},{"dash",Json(dash)},
                       {"step",Json(step)},{"points",Json(std::move(points))}});
}
template<typename F> Array smooth(int horizon,F probability){
    Array points;
    for(int i=0;i<=500;++i){double t=horizon*i/500.;points.emplace_back(Array{Json(t),Json(probability(t))});}
    return points;
}
}
double weibullSurvival(int etaCase,int triage,double elapsed){
    if(etaCase<0||etaCase>1||triage<0||triage>1||!std::isfinite(elapsed)||elapsed<0)
        throw std::runtime_error("Invalid Weibull case, triage or elapsed time");
    double scale=weibullMeans[etaCase][triage]/std::tgamma(1+1/shape);
    return std::exp(-std::pow(elapsed/scale,shape));
}
double rpmSurvival(int rpm,double elapsed){
    if(rpm<0||rpm>12||!std::isfinite(elapsed)||elapsed<0||elapsed>360)
        throw std::runtime_error("RPM score must be 0–12; data cover 0–360 minutes");
    return rpmProbability[rpmTrajectory[rpm][static_cast<int>(elapsed/30)]];
}
Json patientModels(const Json& request){
    const auto model=string(required(request,"model"));
    int horizon=request.contains("horizon")?integer(required(request,"horizon"),1,1440):Horizon;
    Array rows;
    std::string title,source,xlabel,ylabel,note;
    if(model=="dct"){
        title="DCT Survival Model";source="Kilanitis et al. (2026) · scaled log-logistic";
        xlabel="Elapsed time since injury (min)";ylabel="Survival probability (%)";
        note="The existing dispatch scoring model; three levels of severity / pessimism.";
        constexpr std::array<const char*,3> names{"Low","Moderate","High"},colors{"#0072b2","#d55e00","#995192"};
        for(int t=0;t<2;++t)for(int i=0;i<3;++i)
            rows.push_back(series(std::string(triages[t])+"-"+names[i],colors[i],t?"8 4":"",false,
                smooth(horizon,[&](double x){return survival(3-i,t,x);})));
    }else if(model=="weibull"){
        title="Weibull Survival Model";source="Sun, Argon & Ziya (2018) · penetrating-trauma scenario";
        xlabel="Elapsed time since incident (min)";ylabel="Probability alive before treatment (%)";
        note="Published mean-lifetime cases η=0.90 and 0.95; not DCT severity levels. Reference only.";
        for(int t=0;t<2;++t)for(int i=0;i<2;++i)
            rows.push_back(series(std::string(triages[t])+(i?" · η=0.95":" · η=0.90"),
                i?"#d55e00":"#0072b2",t?"8 4":"",false,smooth(horizon,[&](double x){return weibullSurvival(i,t,x);})));
    }else if(model=="sacco"){
        title="Sacco RPM Survival Model";source="Sacco et al. (2005) · blunt trauma, 30-minute estimates";
        xlabel="Elapsed time since initial assessment (min)";ylabel="Estimated survival probability (%)";
        note="Initial RPM scores 0–12; stepwise estimates, no extrapolation beyond 360 minutes. Reference only.";
        horizon=std::min(horizon,360);
        for(int rpm=12;rpm>=0;--rpm){
            Array points;
            for(int t=0;t<horizon;t+=30)points.emplace_back(Array{Json(double(t)),Json(rpmSurvival(rpm,t))});
            points.emplace_back(Array{Json(double(horizon)),Json(rpmSurvival(rpm,horizon))});
            rows.push_back(series("RPM "+std::to_string(rpm),rpmColors[rpm],
                rpm%3==1?"8 4":rpm%3==2?"8 3 2 3":"",true,std::move(points)));
        }
    }else throw std::runtime_error("Unknown patient survival model");
    return Json(Object{{"title",Json(title)},{"source",Json(source)},{"xlabel",Json(xlabel)},{"ylabel",Json(ylabel)},
                       {"note",Json(note)},{"horizon",Json(double(horizon))},{"series",Json(std::move(rows))}});
}
}
