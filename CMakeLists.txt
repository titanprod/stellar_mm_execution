cmake_minimum_required(VERSION 3.12)
project(LgnExecutionSystem)

set(CMAKE_BUILD_TYPE Release)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(OpenSSL REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(SODIUM REQUIRED libsodium)

if(POLICY CMP0167)
  cmake_policy(SET CMP0167 NEW)
endif()
find_package(Boost 1.66 REQUIRED COMPONENTS thread chrono)
find_package(nlohmann_json 3.2.0 REQUIRED)
find_package(CURL REQUIRED)

include_directories(
    ${CMAKE_SOURCE_DIR}/include
    ${Boost_INCLUDE_DIRS}
    ${OPENSSL_INCLUDE_DIR}
    ${CURL_INCLUDE_DIRS}
    ${SODIUM_INCLUDE_DIRS}
    ${SODIUM_INCLUDE_DIRS}/sodium
)

link_directories(
    ${SODIUM_LIBRARY_DIRS}
)

file(GLOB SOURCES "${CMAKE_SOURCE_DIR}/src/*.cpp")
list(REMOVE_ITEM SOURCES "${CMAKE_SOURCE_DIR}/src/main.cpp")
list(REMOVE_ITEM SOURCES "${CMAKE_SOURCE_DIR}/src/main_test.cpp")

add_library(LgnExecutionLib ${SOURCES})

target_compile_options(LgnExecutionLib PRIVATE ${SODIUM_CFLAGS_OTHER})

target_link_libraries(LgnExecutionLib
    ${Boost_LIBRARIES}
    OpenSSL::SSL
    OpenSSL::Crypto
    CURL::libcurl
    ${SODIUM_LIBRARIES}
    pthread
)

add_executable(BinanceTradingSystem src/main.cpp)
target_compile_options(BinanceTradingSystem PRIVATE ${SODIUM_CFLAGS_OTHER})
target_link_libraries(BinanceTradingSystem
    LgnExecutionLib
    OpenSSL::SSL
    OpenSSL::Crypto
    CURL::libcurl
    ${SODIUM_LIBRARIES}
    pthread
)