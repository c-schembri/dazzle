cmake_minimum_required(VERSION 3.25)
project(consumer LANGUAGES CXX)

find_package(dazzle REQUIRED COMPONENTS window gpu shaders imgui render compress streaming
  latency fsr)
find_package(dazzle QUIET COMPONENTS nonsense)
if(dazzle_FOUND)
  message(FATAL_ERROR "A component that does not exist was found")
endif()

# With exceptions, which Dazzle leaves to its users.
add_executable(consumer consumer.cpp)
target_link_libraries(consumer PRIVATE dazzle::window dazzle::shaders dazzle::imgui dazzle::render dazzle::compress
  dazzle::streaming dazzle::latency dazzle::fsr)
dazzle_add_shaders(consumer SOURCE consumer.hlsl ENTRIES DoubleCS)
dazzle_add_surface(consumer SOURCE land.hlsl NAME Land)
dazzle_add_sky(consumer SOURCE land.hlsl NAME Plain DEFINES SKY=1)
dazzle_deploy(consumer WARP FSR COMPILER)
