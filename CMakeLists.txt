cmake_minimum_required(VERSION 3.15)
project(git-symlinks
    VERSION 0.1.0
    DESCRIPTION "Make git follow symbolic links — opt-in, consent-based, future-proof"
    LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Static C/C++ runtime where supported, so the binary doesn't drag a
# system dep onto target machines.
if(MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded")
endif()
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" OR CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    # Mostly relevant on Linux; harmless elsewhere.
    add_link_options($<$<NOT:$<PLATFORM_ID:Darwin>>:-static-libgcc>
                     $<$<NOT:$<PLATFORM_ID:Darwin>>:-static-libstdc++>)
endif()

find_package(ZLIB REQUIRED)

add_executable(git-symlinks
    src/main.cpp
    src/tar_writer.cpp
    src/sha256.cpp
)
target_include_directories(git-symlinks PRIVATE src)
target_link_libraries(git-symlinks PRIVATE ZLIB::ZLIB)

if(MSVC)
    target_compile_options(git-symlinks PRIVATE /W3 /utf-8)
else()
    target_compile_options(git-symlinks PRIVATE -Wall -Wextra -Wpedantic)
endif()

install(TARGETS git-symlinks RUNTIME DESTINATION bin)
