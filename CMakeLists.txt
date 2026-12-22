cmake_minimum_required(VERSION 3.16)

project(PsiConnect
    VERSION 0.5.0
    DESCRIPTION "Qt GUI frontend for plptools - Psion PDA connectivity"
    LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC ON)
set(CMAKE_AUTOUIC_SEARCH_PATHS ${CMAKE_CURRENT_SOURCE_DIR}/src/ui)

# Build type
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Debug)
endif()

# Qt5 components
find_package(Qt5 REQUIRED COMPONENTS
    Core
    Gui
    Widgets
    Network
    SerialPort
    Svg
    Charts
    Xml
    Concurrent
    Sql
)

# ── plptools bundled static library ────────────────────────────────────────────
# Build libplp from the vendored sources in third_party/plptools so we
# avoid ABI mismatches with the system package.
set(PLPTOOLS_DIR ${CMAKE_CURRENT_SOURCE_DIR}/third_party/plptools)

file(GLOB PLPTOOLS_SOURCES "${PLPTOOLS_DIR}/*.cc")

add_library(plp_static STATIC ${PLPTOOLS_SOURCES})

target_include_directories(plp_static PUBLIC ${PLPTOOLS_DIR})

target_compile_options(plp_static PRIVATE
    -w                        # suppress warnings from vendored code
    -DHAVE_CONFIG_H           # our stub config.h in the same dir
)

# plptools needs pthreads
find_package(Threads REQUIRED)
target_link_libraries(plp_static PUBLIC Threads::Threads)

set(PLPTOOLS_INCLUDE_DIR ${PLPTOOLS_DIR})

add_subdirectory(src)

include(CTest)
if(BUILD_TESTING)
    add_subdirectory(tests)
endif()
