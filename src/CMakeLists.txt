cmake_minimum_required(VERSION 3.15)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  project(spx_g2p LANGUAGES CXX)
  include(CTest)
endif()

add_executable(g2p main.cpp)
add_library(g2p_static STATIC main.cpp)
set_target_properties(g2p_static PROPERTIES OUTPUT_NAME g2p)
target_compile_definitions(g2p_static PRIVATE G2P_LIBRARY)
target_include_directories(g2p_static PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

add_library(g2p_frontend STATIC
  normalization/markdown.cpp
  normalization/latex.cpp
  normalization/text_normalizer.cpp
  normalization/number_context.cpp
  normalization/symbols.cpp
  normalization/symbol_context.cpp
  normalization/units.cpp
  normalization/unit_context.cpp
  normalization/year_context.cpp
  speech/english_frontend.cpp
  speech/speech_frontend.cpp)
target_link_libraries(g2p_frontend PUBLIC g2p_static)
target_include_directories(g2p_frontend PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/normalization ${CMAKE_CURRENT_SOURCE_DIR}/speech)
add_executable(g2p-frontend frontend_main.cpp)
target_link_libraries(g2p-frontend PRIVATE g2p_frontend)

foreach(target IN ITEMS g2p g2p_static g2p_frontend g2p-frontend)
  target_compile_features(${target} PUBLIC cxx_std_17)
  target_compile_options(${target} PRIVATE -Wall -Wextra)
endforeach()

if(BUILD_TESTING)
  add_executable(english_lexicon_check ../tests/english_lexicon_check.cpp)
  target_link_libraries(english_lexicon_check PRIVATE g2p_frontend)
  add_executable(spx_frontend_smoke ../tests/spx_frontend_smoke.cpp)
  target_link_libraries(spx_frontend_smoke PRIVATE g2p_frontend)
  add_test(NAME spx_frontend_smoke COMMAND spx_frontend_smoke "${CMAKE_CURRENT_SOURCE_DIR}/../assets")
endif()
option(G2P_LOCAL_CPU "Optimize for the build machine's CPU" OFF)
if(G2P_LOCAL_CPU AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(g2p PRIVATE -march=native)
  target_compile_options(g2p_static PRIVATE -march=native)
endif()
