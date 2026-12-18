#pragma once
#include "engine.hpp"
#include <utility>

namespace dts::output {
// PicoJSON 1.3's value and container constructors copy, even when called with
// std::move. Transfer owned buffers through its public swap API instead.
// Keep third-party headers unmodified and support external PicoJSON installs.
inline Json take(Array&& values){
    Json out(Array{});out.get<Array>().swap(values);return out;
}
inline Json take(Object&& values){
    Json out(Object{});out.get<Object>().swap(values);return out;
}
inline void append(Array& target,Json value){
    target.emplace_back();target.back().swap(value);
}
inline void put(Object& target,const char* key,Json value){
    target[key].swap(value);
}
}
