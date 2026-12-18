#include "engine.hpp"
#include <cmath>
#include <iostream>
#include <stdexcept>
using namespace dts;
void check(bool b,const char* m){if(!b)throw std::runtime_error(m);}
int main(){
 try{
  check(Inputs{}.curve==2,"Default is not Moderate");
  auto d=patientModels(parse(R"({"model":"dct","horizon":240})"));
  auto& curves=array(required(d,"series"));
  check(curves.size()==6,"DCT curve count");
  check(string(required(curves[0],"label"))=="Immediate-Low","DCT label");
  for(int i=0;i<6;++i){auto& points=array(required(curves[i],"points"));auto& p=array(points[250]);
   check(std::abs(p[1].get<double>()-survival(3-i%3,i/3,p[0].get<double>()))<1e-12,"DCT mismatch");}
  auto w=patientModels(parse(R"({"model":"weibull","horizon":240})"));
  check(array(required(w,"series")).size()==4,"Weibull curve count");
  check(std::abs(weibullSurvival(0,0,60.96/std::tgamma(1+1/1.5))-std::exp(-1.0))<1e-12,"Weibull scale");
  check(std::abs(rpmSurvival(8,29.9)-.842)<1e-12 && std::abs(rpmSurvival(8,30)-.750)<1e-12 && std::abs(rpmSurvival(8,60)-.629)<1e-12,"RPM steps");
  auto r=patientModels(parse(R"({"model":"sacco","horizon":720})"));
  check(array(required(r,"series")).size()==13,"RPM curve count");
  check(required(r,"horizon").get<double>()==360,"RPM extrapolation");
  bool rejected=false;try{rpmSurvival(8,361);}catch(...){rejected=true;}check(rejected,"RPM invalid time accepted");
  check(std::abs(stochasticFrailty(42,0,.35)-1.0867592856192756)<1e-12,"Frailty generator differs from Python fixture");
  check(std::abs(stochasticFrailty(42,1,.35)-.697002809270663)<1e-12,"Frailty generator sample 1 mismatch");
  check(std::abs(stochasticFrailty(0,10,1)-.5513971197618998)<1e-12,"Frailty generator CV 1 mismatch");
  auto req=parse(R"({"model":"stochastic","horizon":240,"seed":42,"samples":1000,"cv":0.35})");
  auto stochastic=patientModels(req),repeated=patientModels(req);
  check(stochastic==repeated,"Stochastic plot not reproducible");
  req.get<Object>()["seed"]=Json(43.);
  check(patientModels(req)!=stochastic,"Changing seed has no effect");
  req.get<Object>()["cv"]=Json(0.);
  auto zero=patientModels(req);
  const auto& st=array(required(stochastic,"series"));const auto& zs=array(required(zero,"series"));
  check(st.size()==6&&zs.size()==6,"Stochastic curve count");
  for(int i=0;i<6;++i){
      auto& points=array(required(st[i],"points"));auto& band=array(required(st[i],"band"));
      auto& zPoints=array(required(zs[i],"points"));auto& zBand=array(required(zs[i],"band"));
      check(points.size()==501&&band.size()==501,"Stochastic series length");
      double previous=1,previousLo=1,previousHi=1;
      for(size_t j=0;j<points.size();++j){auto& p=array(points[j]);auto& b=array(band[j]);auto& zp=array(zPoints[j]);auto& zb=array(zBand[j]);
          double t=p[0].get<double>(),mean=p[1].get<double>(),lo=b[1].get<double>(),hi=b[2].get<double>(),base=survival(3-i%3,i/3,t);
          check(mean>=0&&mean<=1&&lo>=0&&hi<=1&&lo<=hi,"Invalid stochastic probabilities");
          check(mean<=previous+1e-12&&lo<=previousLo+1e-12&&hi<=previousHi+1e-12,"Nonmonotone stochastic curves");
          check(std::abs(zp[1].get<double>()-base)<1e-12&&std::abs(zb[1].get<double>()-base)<1e-12&&std::abs(zb[2].get<double>()-base)<1e-12,"Zero CV not DCT");
          if(j==0)check(std::abs(mean-base)<1e-12&&std::abs(lo-base)<1e-12&&std::abs(hi-base)<1e-12,"Initial probability changed");
          else check(hi>lo,"Stochastic range has no variability");
          previous=mean;previousLo=lo;previousHi=hi;
      }
  }
  check(stochasticSurvival(2,0,60,2)<stochasticSurvival(2,0,60,.5),"Higher frailty should lower survival");
  for(const char* data:{R"({"model":"stochastic","samples":99})",R"({"model":"stochastic","seed":-1})",R"({"model":"stochastic","cv":1.1})"}){
      rejected=false;try{patientModels(parse(data));}catch(...){rejected=true;}check(rejected,"Invalid stochastic parameters accepted");
  }
  std::cout<<"Patient survival curves, Moderate default, reference ranges and stochastic frailty passed.\n";
 }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
