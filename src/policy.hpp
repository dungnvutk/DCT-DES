#pragma once
#include "engine.hpp"
#include <algorithm>
#include <array>
#include <limits>
#include <map>
#include <random>
#include <vector>

namespace dts::policy {
inline Json numberJson(double x){return Json(x);}
enum Rule { Survival=0, Earliest=1, Immediate=2 };
inline int ruleFor(const std::string& name){return name=="Immediate-first"?Immediate:name=="Earliest Arrival"?Earliest:Survival;}
inline double patientRank(int rule,int triage,double probability){return rule==Immediate?double(triage):-probability;}
// Monte Carlo control over a small set of feasible dispatch heuristics.
// The coarse state summarizes the current fleet/bed/demand context; the
// action selects a ranking rule, never an unconstrained patient assignment.
using RlState=std::array<int,5>; // nearest hospital, time, urgent share, waiting share, bed pressure
struct RlValue {double mean=0;int visits=0;};
struct RlTrace {RlState state;int action;double earned;};
struct TrainingBudget {};
struct RuleLearner {
    int episodes=200,seed=0,completed=0,trainingDecisions=0,unseen=0;
    bool training=false;
    size_t work=0;
    static constexpr size_t workLimit=5'000'000;
    double epsilon=0;
    std::mt19937 rng;
    std::map<RlState,std::array<RlValue,3>> values;
    std::vector<RlTrace> trace;
    std::array<int,3> actions{};
    RuleLearner(int episodes,int seed):episodes(episodes),seed(seed),rng(seed){}
    void spend(size_t n){if(training){work+=n;if(work>workLimit)throw TrainingBudget{};}}
    std::pair<int,bool> select(const RlState& state) {
        int best=0;bool seen=false;double maximum=-std::numeric_limits<double>::infinity();
        if(auto it=values.find(state);it!=values.end())for(int a=0;a<3;++a){
            const auto& v=it->second[a];if(v.visits&&v.mean>maximum){best=a;maximum=v.mean;seen=true;}
        }
        if(training&&std::uniform_real_distribution<double>(0,1)(rng)<epsilon)
            best=std::uniform_int_distribution<int>(0,2)(rng);
        return {best,seen};
    }
    void record(const RlState& state,int action,bool seen,double earned){
        if(training)trace.push_back({state,action,earned});
        else {++actions[action];unseen+=!seen;}
    }
    void learn(double total){
        // Every-visit Monte Carlo: realized team reward remaining after
        // each decision, not a proxy prediction or a greedy-label target.
        for(auto& t:trace){auto& v=values[t.state][t.action];v.mean+=(std::max(0.,total-t.earned)-v.mean)/++v.visits;}
        trainingDecisions+=int(trace.size());++completed;
    }
    Json info()const{return Json(Object{{"seed",numberJson(seed)},{"requested_episodes",numberJson(episodes)},{"training_episodes",numberJson(completed)},
        {"training_decisions",numberJson(trainingDecisions)},{"learned_states",numberJson(values.size())},{"budget_limited",Json(work>workLimit)},
        {"unseen_state_dispatches",numberJson(unseen)},{"action_counts",Json(Object{{"Greedy Survival",numberJson(actions[0])},{"Earliest Arrival",numberJson(actions[1])},{"Immediate-first",numberJson(actions[2])}})}});}
};

}
