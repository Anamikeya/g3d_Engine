cmake_minimum_required(VERSION 3.16)
project(g3d VERSION 0.1.0 LANGUAGES C CXX)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

add_library(third_party STATIC
  src/stb.c
  src/cgltf.c
  third_party/cjson/cJSON.c
  third_party/mikktspace/mikktspace.c
  third_party/meshoptimizer/allocator.cpp
  third_party/meshoptimizer/indexcodec.cpp
  third_party/meshoptimizer/indexgenerator.cpp
  third_party/meshoptimizer/simplifier.cpp
  third_party/meshoptimizer/vcacheoptimizer.cpp
  third_party/meshoptimizer/vertexcodec.cpp
  third_party/meshoptimizer/vertexfilter.cpp
  third_party/meshoptimizer/vfetchoptimizer.cpp)
target_include_directories(third_party SYSTEM PUBLIC
  third_party/cjson third_party/cgltf third_party/meshoptimizer third_party/mikktspace
  third_party/stb)
if(MSVC)
  target_compile_options(third_party PRIVATE /W0)
  target_compile_definitions(third_party PRIVATE _CRT_SECURE_NO_WARNINGS)
else()
  # MikkTSpace rotates bits with a shift of 32, which sanitizer builds report.
  target_compile_options(third_party PRIVATE -w -fno-sanitize=shift)
endif()

add_library(g3d_engine STATIC
  src/core.c src/mesh.c src/shapes.c src/edit.c src/boolean.c src/uv.c src/texture.c src/cutout.c src/cards.c src/scene.c src/skeleton.c
  src/animation.c src/model.c src/bake.c src/surface.c src/render.c src/gltf.c src/commands.c src/mcp.c)
target_include_directories(g3d_engine PUBLIC src)
target_link_libraries(g3d_engine PUBLIC third_party)
if(MSVC)
  # C4204 and C4221 warn about ordinary C99 initialisers.
  target_compile_options(g3d_engine PRIVATE /W3 /wd4204 /wd4221)
  target_compile_definitions(g3d_engine PRIVATE _CRT_SECURE_NO_WARNINGS)
else()
  target_compile_options(g3d_engine PRIVATE -Wall -Wextra)
  target_link_libraries(g3d_engine PUBLIC m)
endif()

add_executable(g3d src/main.c)
target_link_libraries(g3d PRIVATE g3d_engine)
if(WIN32)
  enable_language(RC)
  target_sources(g3d PRIVATE src/g3d.rc)
  if(MSVC)
    target_link_options(g3d PRIVATE /MANIFEST:NO)
  endif()
endif()

include(CTest)
if(BUILD_TESTING)
  add_executable(g3d_tests tests/tests.c)
  target_link_libraries(g3d_tests PRIVATE g3d_engine)
  add_test(NAME engine COMMAND g3d_tests)
  set_tests_properties(engine PROPERTIES WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
  file(GLOB examples ${CMAKE_CURRENT_SOURCE_DIR}/examples/*.json)
  foreach(example ${examples})
    get_filename_component(name ${example} NAME_WE)
    add_test(NAME example_${name} COMMAND g3d run ${example} --root ${CMAKE_CURRENT_BINARY_DIR}/examples)
  endforeach()
endif()
