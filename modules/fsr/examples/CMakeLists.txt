add_executable(dazzle_fans_example fans/fans.cpp)
target_link_libraries(dazzle_fans_example PRIVATE dazzle::fsr dazzle::latency dazzle::window)
dazzle_no_exceptions(dazzle_fans_example)
dazzle_deploy(dazzle_fans_example FSR DEBUG_LAYER)
