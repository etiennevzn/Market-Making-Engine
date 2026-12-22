add_library(sim STATIC NoiseTraders.cpp QueueReactiveTraders.cpp QrCalibration.cpp StatsCollector.cpp Portfolio.cpp MarketMaker.cpp Scenario.cpp BenchStats.cpp)
target_include_directories(sim PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(sim PUBLIC orderbook)

add_executable(mm_run mm_run.cpp)
target_link_libraries(mm_run PRIVATE sim)

add_executable(mm_bench mm_bench.cpp)   # compares market maker configurations on the same seeds
target_link_libraries(mm_bench PRIVATE sim)

add_executable(qr_hist qr_hist.cpp)   # queue-reactive flow: empirical queue sizes vs stationary distribution
target_link_libraries(qr_hist PRIVATE sim)

add_executable(qr_price qr_price.cpp)   # queue-reactive Model III: volatility and mean reversion vs (theta, thetaReinit)
target_link_libraries(qr_price PRIVATE sim)

add_executable(qr_calib qr_calib.cpp)   # queue-reactive Model III: sigma and k of Avellaneda-Stoikov
target_link_libraries(qr_calib PRIVATE sim)

if(BUILD_TESTING)
    if(NOT TARGET gtest)
        include(FetchContent)
        set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
        set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
        FetchContent_Declare(googletest 
            URL https://github.com/google/googletest/archive/refs/tags/v1.15.2.zip
            DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
        FetchContent_MakeAvailable(googletest)
    endif()

    add_executable(sim_tests tests/sim_tests.cpp tests/portfolio_tests.cpp tests/informed_tests.cpp tests/as_tests.cpp tests/reprice_tests.cpp tests/qr_tests.cpp tests/qr_price_tests.cpp tests/qr_calib_tests.cpp tests/bench_tests.cpp tests/qr_count_tests.cpp)
    target_link_libraries(sim_tests PRIVATE sim gtest gtest_main)

    include(GoogleTest)
    gtest_discover_tests(sim_tests PROPERTIES TIMEOUT 60)
endif()
