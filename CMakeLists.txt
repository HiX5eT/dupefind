cmake_minimum_required(VERSION 3.16)
project(dupefind VERSION 1.0.3 LANGUAGES CXX)

add_executable(dupefind
    src/main.cpp
    src/scanner.cpp
    src/report.cpp
    src/sha256.cpp
    src/util.cpp
)

target_compile_features(dupefind PRIVATE cxx_std_17)

find_package(Threads REQUIRED)
target_link_libraries(dupefind PRIVATE Threads::Threads)

if(MSVC)
    target_compile_options(dupefind PRIVATE /W4 /utf-8 /permissive-)
else()
    target_compile_options(dupefind PRIVATE -Wall -Wextra -Wpedantic)
endif()

install(TARGETS dupefind RUNTIME DESTINATION bin)

enable_testing()
add_test(NAME selftest COMMAND dupefind selftest)
