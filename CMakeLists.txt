cmake_minimum_required(VERSION 3.20)
project(RiddickFix C CXX ASM)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(CMAKE_SIZEOF_VOID_P EQUAL 8)
    set(RF_ARCH x64)
else()
    set(RF_ARCH x86)
endif()

add_library(minhook STATIC
    third_party/minhook/src/buffer.c
    third_party/minhook/src/hook.c
    third_party/minhook/src/trampoline.c
    third_party/minhook/src/hde/hde32.c
    third_party/minhook/src/hde/hde64.c)
target_include_directories(minhook PUBLIC third_party/minhook/include)

add_library(rf_shader STATIC src/shader.cpp)
target_include_directories(rf_shader PUBLIC src)

add_library(riddickfix SHARED
    src/main.cpp
    src/iat.cpp
    src/gl.cpp
    src/display.cpp
    src/input.cpp
    src/hud.cpp
    src/audio.cpp
    src/color.cpp
    src/msaa.cpp
    src/fps.cpp
    src/fov.cpp
    src/findfile.cpp
    src/viewmodel.cpp
    src/proxy/winmm_${RF_ARCH}.S
    src/proxy/winmm_${RF_ARCH}.def)
target_include_directories(riddickfix PRIVATE src)
target_link_libraries(riddickfix PRIVATE rf_shader minhook opengl32)
set_target_properties(riddickfix PROPERTIES OUTPUT_NAME winmm PREFIX "")
target_link_options(riddickfix PRIVATE -static -s)

add_executable(rf_tests tests/tests.cpp)
target_link_libraries(rf_tests PRIVATE rf_shader opengl32 gdi32)
target_include_directories(rf_tests PRIVATE src)
target_link_options(rf_tests PRIVATE -static)
