#include "engine.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <vector>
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
// Indexed SplitMix64 and Box-Muller. Matches patient_models.py; no dependence
// on platform-specific distributions, evaluation order, or dispatch decisions.
double uniform(int seed,uint64_t counter){
    uint64_t z=uint64_t(seed)+UINT64_C(0x9E3779B97F4A7C15)*(counter+1);
    z=(z^(z>>30))*UINT64_C(0xBF58476D1CE4E5B9);
    z=(z^(z>>27))*UINT64_C(0x94D049BB133111EB);
    z^=z>>31;
    return (double(z>>12)+0.5)/4503599627370496.;
}
double conditional(double initial,double baseline,double logRatio,double frailty){
    return frailty==1?baseline:initial*std::exp(frailty*logRatio);
}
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
double stochasticFrailty(int seed,int index,double cv){
    if(seed<0||index<0||!std::isfinite(cv)||cv<0||cv>1)
        throw std::runtime_error("Invalid frailty seed, sample index or CV (0–1)");
    if(cv==0)return 1;
    uint64_t counter=uint64_t(index)*2;
    double normal=std::sqrt(-2*std::log(uniform(seed,counter)))*std::cos(2*std::numbers::pi*uniform(seed,counter+1));
    double sigma2=std::log1p(cv*cv);
    return std::exp(-sigma2/2+std::sqrt(sigma2)*normal);
}
double stochasticSurvival(int curve,int triage,double elapsed,double frailty){
    if(curve<1||curve>3||triage<0||triage>1||!std::isfinite(elapsed)||elapsed<0||!std::isfinite(frailty)||frailty<=0)
        throw std::runtime_error("Invalid stochastic survival inputs");
    double initial=survival(curve,triage,0),baseline=survival(curve,triage,elapsed);
    return conditional(initial,baseline,std::log(baseline/initial),frailty);
}
Json patientModels(const Json& request){
    const auto model=string(required(request,"model"));
    int horizon=request.contains("horizon")?integer(required(request,"horizon"),1,1440):Horizon;
    Array rows;
    std::string title,source,xlabel,ylabel,note;
    Object settings;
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
    }else if(model=="stochastic"){
        title="Stochastic Survival Model";source="DCT + lognormal frailty · Monte Carlo mean and 10–90% patient range";
        xlabel="Elapsed time since injury (min)";ylabel="Survival probability (%)";
        int seed=request.contains("seed")?integer(required(request,"seed"),0,2147483647):42;
        int samples=request.contains("samples")?integer(required(request,"samples"),100,5000):1000;
        double cv=request.contains("cv")?number(required(request,"cv"),0,1):0.35;
        settings={{"seed",Json(double(seed))},{"samples",Json(double(samples))},{"cv",Json(cv)}};
        note="Illustrative patient heterogeneity, not clinically calibrated. Shading is the empirical 10–90% patient range, not a confidence interval. The Patient plot does not change dispatch scoring.";
        std::vector<double> factors;factors.reserve(samples);
        for(int i=0;i<samples;++i)factors.push_back(stochasticFrailty(seed,i,cv));
        std::sort(factors.begin(),factors.end());
        const int lo=samples-int(std::ceil(.10*samples)),hi=samples-int(std::ceil(.90*samples));
        constexpr std::array<const char*,3> names{"Low","Moderate","High"},colors{"#0072b2","#d55e00","#995192"};
        for(int t=0;t<2;++t)for(int i=0;i<3;++i){
            int curve=3-i;double initial=survival(curve,t,0);
            Array points,band;points.reserve(501);band.reserve(501);
            for(int j=0;j<=500;++j){
                double minute=horizon*j/500.,baseline=survival(curve,t,minute),ratio=std::log(baseline/initial);
                double mean=0;
                if(cv==0)mean=baseline;
                else {for(double factor:factors)mean+=conditional(initial,baseline,ratio,factor);mean/=samples;}
                points.emplace_back(Array{Json(minute),Json(mean)});
                band.emplace_back(Array{Json(minute),Json(conditional(initial,baseline,ratio,factors[lo])),Json(conditional(initial,baseline,ratio,factors[hi]))});
            }
            auto row=series(std::string(triages[t])+"-"+names[i],colors[i],t?"8 4":"",false,std::move(points));
            row.get<Object>()["band"]=Json(std::move(band));rows.push_back(std::move(row));
        }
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
    Object result{{"title",Json(title)},{"source",Json(source)},{"xlabel",Json(xlabel)},{"ylabel",Json(ylabel)},
                  {"note",Json(note)},{"horizon",Json(double(horizon))},{"series",Json(std::move(rows))}};
    if(model=="stochastic")result["settings"]=Json(std::move(settings));
    return Json(std::move(result));
}
}
