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

# Textures for phones (KTX2). Only the parts for writing them and reading them
# back as plain pixels; what other graphics chips need is switched off.
set(basis third_party/basis_universal)
add_library(basis STATIC
  ${basis}/encoder/basisu_backend.cpp ${basis}/encoder/basisu_basis_file.cpp ${basis}/encoder/basisu_bc7enc.cpp
  ${basis}/encoder/basisu_comp.cpp ${basis}/encoder/basisu_enc.cpp ${basis}/encoder/basisu_etc.cpp
  ${basis}/encoder/basisu_frontend.cpp ${basis}/encoder/basisu_gpu_texture.cpp
  ${basis}/encoder/basisu_kernels_sse.cpp ${basis}/encoder/basisu_opencl.cpp
  ${basis}/encoder/basisu_pvrtc1_4.cpp ${basis}/encoder/basisu_resample_filters.cpp
  ${basis}/encoder/basisu_resampler.cpp ${basis}/encoder/basisu_ssim.cpp ${basis}/encoder/basisu_uastc_enc.cpp
  ${basis}/encoder/jpgd.cpp ${basis}/encoder/pvpngreader.cpp ${basis}/transcoder/basisu_transcoder.cpp
  ${basis}/zstd/zstd.c)
target_include_directories(basis SYSTEM PUBLIC ${basis})
target_compile_definitions(basis PUBLIC BASISU_SUPPORT_SSE=0 BASISU_SUPPORT_OPENCL=0 BASISD_USE_UNALIGNED_WORD_READS=0
  BASISD_SUPPORT_ATC=0 BASISD_SUPPORT_PVRTC2=0 BASISD_SUPPORT_FXT1=0 BASISD_SUPPORT_ASTC=0
  BASISD_SUPPORT_DXT1=0 BASISD_SUPPORT_DXT5A=0 BASISD_SUPPORT_BC7_MODE5=0)
if(MSVC)
  target_compile_options(basis PRIVATE /W0)
  target_compile_definitions(basis PRIVATE _CRT_SECURE_NO_WARNINGS)
else()
  target_compile_options(basis PRIVATE -w -fno-strict-aliasing)
endif()
set(THREADS_PREFER_PTHREAD_FLAG ON)
find_package(Threads REQUIRED)
target_link_libraries(basis PUBLIC Threads::Threads)

add_library(g3d_engine STATIC
  src/core.c src/mesh.c src/shapes.c src/edit.c src/boolean.c src/uv.c src/texture.c src/ktx2.cpp src/cutout.c src/cards.c src/scene.c src/skeleton.c
  src/animation.c src/model.c src/bake.c src/surface.c src/render.c src/gltf.c src/commands.c src/mcp.c)
target_include_directories(g3d_engine PUBLIC src)
target_link_libraries(g3d_engine PUBLIC third_party PRIVATE basis)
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
