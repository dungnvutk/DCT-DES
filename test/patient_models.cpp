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
  std::cout<<"Patient survival curves, Moderate default, and reference ranges passed.\n";
 }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
