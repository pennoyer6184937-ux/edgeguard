cmake_minimum_required(VERSION 3.16)
project(EdgeGuard
        VERSION 1.0.0
        DESCRIPTION "EdgeGuard Industrial Device Monitoring & Remote O&M Platform (Linux Multi-Reactor + Qt5)"
        LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

add_compile_definitions(OS_LINUX NOLOG TIMER_EXPIRATION=0)

find_package(Threads REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(SQLITE3 REQUIRED sqlite3)
find_package(JPEG REQUIRED)
find_package(Qt5 COMPONENTS Widgets Network REQUIRED)

set(WARN_FLAGS -Wall -Wextra -Werror)

# 1. Hardened Multi-Reactor Core Library
file(GLOB CORE_SOURCES "src/core/*.cpp")
add_library(reactor_core STATIC ${CORE_SOURCES} src/log/logger.cpp)
target_include_directories(reactor_core PUBLIC ${PROJECT_SOURCE_DIR}/src/include)
target_link_libraries(reactor_core PUBLIC Threads::Threads)
target_compile_options(reactor_core PRIVATE ${WARN_FLAGS})

# 2. EdgeGuard Common Protocol + EventStore Library
add_library(edgeguard_common STATIC
    src/common/protocol.cpp
    src/server/event_store.cpp
)
target_include_directories(edgeguard_common PUBLIC
    ${PROJECT_SOURCE_DIR}/src/common
    ${PROJECT_SOURCE_DIR}/src/server
    ${SQLITE3_INCLUDE_DIRS}
)
target_link_libraries(edgeguard_common PUBLIC ${SQLITE3_LIBRARIES} Threads::Threads)
target_compile_options(edgeguard_common PRIVATE ${WARN_FLAGS})

# 3. EdgeGuard Multi-Reactor Central Server
add_library(edgeguard_server_lib STATIC src/server/edgeguard_server.cpp)
target_link_libraries(edgeguard_server_lib PUBLIC reactor_core edgeguard_common)
target_compile_options(edgeguard_server_lib PRIVATE ${WARN_FLAGS})

add_executable(edgeguard_server src/server/server_main.cpp)
target_link_libraries(edgeguard_server PRIVATE edgeguard_server_lib)
target_compile_options(edgeguard_server PRIVATE ${WARN_FLAGS})

# 4. Multi-Device Virtual Edge Agent (libjpeg-turbo + 200Hz attitude + remote control)
add_executable(edge_agent_sim src/agent/edge_agent_sim.cpp)
target_link_libraries(edge_agent_sim PRIVATE edgeguard_common ${JPEG_LIBRARIES})
target_include_directories(edge_agent_sim PRIVATE ${JPEG_INCLUDE_DIR})
target_compile_options(edge_agent_sim PRIVATE ${WARN_FLAGS})

# 5. Qt5 Industrial Monitoring & Remote O&M Console
add_executable(edgeguard_console
    src/console/net_worker.h
    src/console/net_worker.cpp
    src/console/waveform_widget.h
    src/console/waveform_widget.cpp
    src/console/event_table_model.h
    src/console/event_table_model.cpp
    src/console/main_window.h
    src/console/main_window.cpp
    src/console/console_main.cpp
)
target_link_libraries(edgeguard_console PRIVATE edgeguard_common Qt5::Widgets Qt5::Network)
target_compile_options(edgeguard_console PRIVATE -Wall -Wextra)

# 6. Full-Stack Integration & Load Benchmark Suite
add_executable(edgeguard_integration_test test/edgeguard_integration_test.cpp)
target_link_libraries(edgeguard_integration_test PRIVATE edgeguard_server_lib)
target_compile_options(edgeguard_integration_test PRIVATE ${WARN_FLAGS})

add_executable(edgeguard_bench tools/edgeguard_bench.cpp)
target_link_libraries(edgeguard_bench PRIVATE edgeguard_common)
target_compile_options(edgeguard_bench PRIVATE ${WARN_FLAGS})
