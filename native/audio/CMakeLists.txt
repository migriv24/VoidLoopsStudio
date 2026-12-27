# vls_audio — Void Loops Studio's audio library.
#
# Stands alone on purpose: a game (Void Squid, the character studio) adds this directory
# and links `vls_audio_static` (C++: vls/session.hpp, vls/engine.hpp) or the
# shared `vls_audio` (the C ABI, vls/vls.h) without Void Maiz, ImGui or Void
# Core. The engine consumes render snapshots; it never sees the model.
cmake_minimum_required(VERSION 3.20)
project(vls_audio C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_RUNTIME_OUTPUT_DIRECTORY)
  set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
endif()

option(VLS_COMPAT_MINIAUDIO
  "Compile the miniaudio compatibility backend (every platform without a first-party backend yet) and FLAC/MP3 decoding" ON)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  set(_vls_top ON)
else()
  set(_vls_top OFF)
endif()
option(VLS_AUDIO_TESTS "Build vls_audio's tests" ${_vls_top})

set(VLS_AUDIO_SOURCES
  src/composition.cpp src/leitmotif.cpp src/engine.cpp src/program.cpp src/processors.cpp src/world.cpp src/theory.cpp src/music.cpp
  src/rules.cpp src/wav.cpp src/device.cpp
  src/session.cpp src/capi.cpp
  vendor/cJSON.c)
if(WIN32)
  list(APPEND VLS_AUDIO_SOURCES src/device_wasapi.cpp)
endif()
if(VLS_COMPAT_MINIAUDIO)
  list(APPEND VLS_AUDIO_SOURCES src/device_miniaudio.cpp src/miniaudio_impl.c)
  set_source_files_properties(src/miniaudio_impl.c PROPERTIES COMPILE_OPTIONS "-w")
endif()

function(vls_audio_setup t)
  target_include_directories(${t} PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include
                             PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/vendor
                                     ${CMAKE_CURRENT_SOURCE_DIR}/vendor/miniaudio)
  if(VLS_COMPAT_MINIAUDIO)
    target_compile_definitions(${t} PRIVATE VLS_COMPAT_MINIAUDIO
      MA_NO_ENGINE MA_NO_NODE_GRAPH MA_NO_RESOURCE_MANAGER MA_NO_GENERATION MA_NO_ENCODING)
  endif()
  if(WIN32)
    target_link_libraries(${t} PRIVATE ole32 avrt)
  else()
    find_package(Threads REQUIRED)
    target_link_libraries(${t} PRIVATE Threads::Threads ${CMAKE_DL_LIBS} m)
  endif()
  if(NOT MSVC)
    target_compile_options(${t} PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-Wall -Wextra>)
  endif()
endfunction()

# Static: for C++ hosts (the studio, a game's engine).
add_library(vls_audio_static STATIC ${VLS_AUDIO_SOURCES})
vls_audio_setup(vls_audio_static)

# Shared: the C ABI for everything else (Python's ctypes binding, other languages).
add_library(vls_audio SHARED ${VLS_AUDIO_SOURCES})
vls_audio_setup(vls_audio)
target_compile_definitions(vls_audio PRIVATE VLS_BUILDING_SHARED)
set_target_properties(vls_audio PROPERTIES PREFIX "" CXX_VISIBILITY_PRESET default)
if(MINGW)
  # self-contained DLL: loadable from a Python with no msys runtime on PATH
  target_link_options(vls_audio PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# The command line.
add_executable(vls ${CMAKE_CURRENT_SOURCE_DIR}/../cli/vls.cpp)
target_link_libraries(vls PRIVATE vls_audio_static)
if(MINGW)
  target_link_options(vls PRIVATE -static -static-libgcc -static-libstdc++)
endif()

if(VLS_AUDIO_TESTS)
  enable_testing()
  add_executable(vls_audio_test tests/engine_test.cpp)
  target_link_libraries(vls_audio_test PRIVATE vls_audio_static)
  target_include_directories(vls_audio_test PRIVATE src vendor)
  add_test(NAME vls_audio_test COMMAND vls_audio_test)
  foreach(t core world theory composition leitmotif shared_time)
    add_executable(vls_${t}_test tests/${t}_test.cpp)
    target_link_libraries(vls_${t}_test PRIVATE vls_audio_static)
    add_test(NAME vls_${t}_test COMMAND vls_${t}_test)
  endforeach()
endif()
