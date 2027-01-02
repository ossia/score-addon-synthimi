cmake_minimum_required(VERSION 3.24 FATAL_ERROR)

if("${CMAKE_SYSTEM_PROCESSOR}" MATCHES armhf)
  return()
endif()

if(NOT TARGET score_lib_base)
  include(ScoreExternalAddon)
endif()

if(NOT TARGET score_plugin_avnd)
  return()
endif()

if(MSVC)
  if(DEFINED ENV{GITHUB_ACTIONS})
    # OOM in kabang
    return()
  endif()
endif()
project(score_addon_synthimi LANGUAGES CXX)

qt_add_resources(QRCS "${CMAKE_CURRENT_SOURCE_DIR}/synthimi.qrc")
avnd_score_plugin_init(
  BASE_TARGET score_addon_synthimi
)

target_link_libraries(score_addon_synthimi
  PRIVATE
    score_plugin_engine score_plugin_avnd
)

set(SYNTHIMI_KFR_INCLUDE_DIR "${OSSIA_3RDPARTY_FOLDER}/kfr/include")

if(TARGET gamma AND TARGET dspfilters AND TARGET r8brain)
  target_link_libraries(score_addon_synthimi
    PRIVATE
      "$<BUILD_INTERFACE:gamma>"
      "$<BUILD_INTERFACE:dspfilters>"
      "$<BUILD_INTERFACE:r8brain>"
  )
else()
  if(EXISTS "${SCORE_SDK}")
    include(FetchContent)
    FetchContent_Declare(synthimi_gamma
      URL https://github.com/LancePutnam/Gamma/archive/65f98a3bfcc476e8434f94ea712c67d0f589321d.tar.gz
      SOURCE_SUBDIR no-cmake
    )
    FetchContent_Declare(synthimi_dspfilters
      URL https://github.com/jcelerier/DSPFilters/archive/b0688e6417a4915b4000ebc41836485911631857.tar.gz
      SOURCE_SUBDIR no-cmake
    )
    FetchContent_Declare(synthimi_r8brain
      URL https://github.com/avaneev/r8brain-free-src/archive/b3f0753d90b3325b8ea8a08fd699e8e6db26e5b5.tar.gz
      SOURCE_SUBDIR no-cmake
    )
    FetchContent_Declare(synthimi_kfr
      URL https://github.com/jcelerier/kfr/archive/32549939f5d4967e5d99327fd431fd5241effc8f.tar.gz
      SOURCE_SUBDIR no-cmake
    )
    FetchContent_MakeAvailable(synthimi_gamma synthimi_dspfilters synthimi_r8brain synthimi_kfr)

    set(SYNTHIMI_GAMMA_DIR "${synthimi_gamma_SOURCE_DIR}")
    set(SYNTHIMI_DSPFILTERS_DIR "${synthimi_dspfilters_SOURCE_DIR}/DSPFilters")
    set(SYNTHIMI_R8BRAIN_DIR "${synthimi_r8brain_SOURCE_DIR}")
    set(SYNTHIMI_KFR_INCLUDE_DIR "${synthimi_kfr_SOURCE_DIR}/include")
  else()
    set(SYNTHIMI_GAMMA_DIR "${3RDPARTY_FOLDER}/Gamma")
    set(SYNTHIMI_DSPFILTERS_DIR "${3RDPARTY_FOLDER}/DSPFilters/DSPFilters")
    set(SYNTHIMI_R8BRAIN_DIR "${OSSIA_3RDPARTY_FOLDER}/r8brain-free-src")
  endif()

  file(GLOB SYNTHIMI_DSPFILTERS_SRCS "${SYNTHIMI_DSPFILTERS_DIR}/source/*.cpp")
  set(SYNTHIMI_DEPENDENCIES_SRCS
    "${SYNTHIMI_GAMMA_DIR}/src/Conversion.cpp"
    "${SYNTHIMI_R8BRAIN_DIR}/r8bbase.cpp"
    ${SYNTHIMI_DSPFILTERS_SRCS}
  )
  set_source_files_properties(${SYNTHIMI_DEPENDENCIES_SRCS}
    PROPERTIES
      SKIP_UNITY_BUILD_INCLUSION ON
      COMPILE_OPTIONS "$<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-w>"
  )
  target_sources(score_addon_synthimi PRIVATE ${SYNTHIMI_DEPENDENCIES_SRCS})
  target_include_directories(score_addon_synthimi
    SYSTEM PRIVATE
      "${SYNTHIMI_GAMMA_DIR}"
      "${SYNTHIMI_DSPFILTERS_DIR}/include"
      "${SYNTHIMI_R8BRAIN_DIR}"
  )
endif()

if(OSSIA_ENABLE_KFR AND TARGET kfr)
  target_link_libraries(score_addon_synthimi
    PRIVATE
      "$<BUILD_INTERFACE:kfr>"
  )
else()
  target_include_directories(score_addon_synthimi
    PRIVATE
      "$<BUILD_INTERFACE:${SYNTHIMI_KFR_INCLUDE_DIR}>"
  )
endif()

if("${CMAKE_CXX_COMPILER_ID}" MATCHES "Clang")
  target_compile_options(score_addon_synthimi PRIVATE -fbracket-depth=1024)
endif()

# Kabang's sampler pitch-shifts through RubberBand; the target PUBLICly
# exports the include dir that satisfies Sampler.hpp's __has_include chain
# (without it the include silently vanishes and RubberBand:: fails to
# resolve on every platform).
if(TARGET rubberband)
  target_link_libraries(score_addon_synthimi
    PRIVATE
      "$<BUILD_INTERFACE:rubberband>"
  )
else()
  target_include_directories(score_addon_synthimi
    PRIVATE
      "$<BUILD_INTERFACE:${OSSIA_3RDPARTY_FOLDER}/rubberband/rubberband>"
  )
endif()

avnd_score_plugin_add(
  BASE_TARGET score_addon_synthimi
  SOURCES
    Synthimi/Synthimi.hpp
    Synthimi/SynthimiModel.hpp
    Synthimi/SynthimiModel.cpp
    Synthimi/SynthimiUi.hpp
    ${QRCS}
  TARGET synthimi
  MAIN_CLASS Synthimi
  NAMESPACE Synthimi
  OPTIMIZED
)

avnd_score_plugin_add(
  BASE_TARGET score_addon_synthimi
  SOURCES
    Fomo/Fomo.hpp
  TARGET fomo
  MAIN_CLASS Fomo
  NAMESPACE Synthimi
  OPTIMIZED
)

avnd_score_plugin_add(
  BASE_TARGET score_addon_synthimi
  SOURCES
    Cordito/Cordito.hpp
    Cordito/CorditoDsp.hpp
    Cordito/Dsp/Body.hpp
    Cordito/Dsp/Common.hpp
    Cordito/Dsp/Exciters.hpp
    Cordito/Dsp/Filters.hpp
    Cordito/Dsp/Lfo.hpp
    Cordito/Dsp/Modal.hpp
    Cordito/Dsp/Sympathetic.hpp
    Cordito/Dsp/Waveguide.hpp
    Dsp/Denormals.hpp
    Dsp/Numeric.hpp
    Dsp/Stiffness.hpp
  TARGET cordito
  MAIN_CLASS Cordito
  NAMESPACE crd
  OPTIMIZED
)

avnd_score_plugin_add(
  BASE_TARGET score_addon_synthimi
  SOURCES
    CZumarzu/CZumarzu.hpp
    CZumarzu/CZumarzuDsp.hpp
    CZumarzu/EnvelopeWidget.hpp
    CZumarzu/Dsp/Envelope.hpp
    CZumarzu/Dsp/PhaseMaps.hpp
    Dsp/Denormals.hpp
    Dsp/Halfband.hpp
    Dsp/Mono.hpp
    Dsp/Numeric.hpp
    Dsp/Output.hpp
  TARGET czumarzu
  MAIN_CLASS CZumarzu
  NAMESPACE czumarzu
  OPTIMIZED
)

avnd_score_plugin_add(
  BASE_TARGET score_addon_synthimi
  SOURCES
    ViceVersa/ViceVersa.hpp
    ViceVersa/ViceVersaDsp.hpp
    ViceVersa/VectorWidget.hpp
    ViceVersa/Dsp/Banks.hpp
    ViceVersa/Dsp/Base.hpp
    ViceVersa/Dsp/Ladder.hpp
    ViceVersa/Dsp/Modulation.hpp
    ViceVersa/Dsp/Simd.hpp
    ViceVersa/Dsp/Vector.hpp
    ViceVersa/Dsp/Wavetable.hpp
    Dsp/Adsr.hpp
    Dsp/Denormals.hpp
    Dsp/Halfband.hpp
    Dsp/Lfo.hpp
    Dsp/Mono.hpp
    Dsp/Numeric.hpp
    Dsp/Output.hpp
    Dsp/SampledBanks.hpp
    Dsp/Spectra.hpp
  TARGET viceversa
  MAIN_CLASS ViceVersa
  NAMESPACE viceversa
  OPTIMIZED
)

# Kaboom's port count is large enough that instantiating it through the
# boost.pfr fallback exhausts the compiler: g++-14 peaks at 40 GB and is
# OOM-killed, and -fsyntax-only alone reaches 10 GB, so no optimisation flag
# helps. GCC only leaves that fallback with P1061 packs: g++ >= 16, as C++26.
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU"
   AND (CMAKE_CXX_COMPILER_VERSION VERSION_LESS 16
        OR NOT CXX_VERSION_FLAG STREQUAL "cxx_std_26"))
  message(STATUS "score-addon-synthimi: skipping kaboom, it needs g++ >= 16 in C++26 mode")
else()
avnd_score_plugin_add(
  BASE_TARGET score_addon_synthimi
  SOURCES
    Kaboom/Kaboom.hpp
    Kabang/PlayButton.hpp
  TARGET kaboom
  MAIN_CLASS Kaboom
  NAMESPACE kbm
  OPTIMIZED
)
endif()

# At the default inline threshold clang spends ~3h30 in the WebAssembly backend
# lowering this one object; 40 is the highest value that still compiles it in
# under two minutes. Set on the generated TU alone so no other object changes,
# and -fno-lto so the inliner actually runs here rather than at link time.
if("${CMAKE_CXX_COMPILER_ID}" MATCHES ".*Clang")
  set_property(SOURCE "${CMAKE_BINARY_DIR}/kaboom_avnd.cpp" APPEND PROPERTY
    COMPILE_OPTIONS -fno-lto -fno-whole-program-vtables -mllvm -inline-threshold=40)
endif()

# Kabang and Minibang, moved here from avendish's examples: they are score
# objects, not avendish demos, and building them from the examples tree meant
# score-plugin-avnd carried sources it did not own.
#
# The guard is inherited from that move: the objects use P1061 structured-binding
# packs, which g++ only supports from 16 in C++26 mode, and they are not built
# for the web.
if(NOT EMSCRIPTEN AND NOT (CMAKE_CXX_COMPILER_ID STREQUAL "GNU"
                           AND (CMAKE_CXX_COMPILER_VERSION VERSION_LESS 16
                                OR NOT CXX_VERSION_FLAG STREQUAL "cxx_std_26")))
avnd_score_plugin_add(
  BASE_TARGET score_addon_synthimi
  SOURCES
    Kabang/Kabang.hpp
    Kabang/Kabang.cpp
    Kabang/PlayButton.hpp
    Kabang/Sampler.hpp
    Kabang/Sampler.cpp
  TARGET kabang
  MAIN_CLASS Kabang
  NAMESPACE kbng
  OPTIMIZED
)

avnd_score_plugin_add(
  BASE_TARGET score_addon_synthimi
  SOURCES
    Kabang/Minibang.hpp
    Kabang/Kabang.cpp
    Kabang/Sampler.hpp
    Kabang/Sampler.cpp
  TARGET minibang
  MAIN_CLASS Minibang
  NAMESPACE kbng
  OPTIMIZED
)

# Kabang's port count puts it in the range where clang's inliner turns the
# generated walkers into functions the backend takes hours to lower. 40 is the
# highest threshold that still compiles quickly. Only the generated TU is
# touched, and -fno-lto keeps the inliner here instead of at link time.
# Minibang is the reduced variant -- 4 ports against 45 -- and does not need it.
if("${CMAKE_CXX_COMPILER_ID}" MATCHES ".*Clang")
  set_property(SOURCE "${CMAKE_BINARY_DIR}/kabang_avnd.cpp" APPEND PROPERTY
    COMPILE_OPTIONS -fno-lto -fno-whole-program-vtables -mllvm -inline-threshold=40)
endif()
endif()

avnd_score_plugin_add(
  BASE_TARGET score_addon_synthimi
  SOURCES
    PicoPlus/PicoPlus.hpp
    PicoPlus/PicoPlusDsp.hpp
    PicoPlus/SpectrumView.hpp
    PicoPlus/Dsp/Analysis.hpp
    PicoPlus/Dsp/Analysis.cpp
    PicoPlus/Dsp/Base.hpp
    PicoPlus/Dsp/Shaping.hpp
    PicoPlus/Dsp/Sources.hpp
    Dsp/Adsr.hpp
    Dsp/Denormals.hpp
    Dsp/Lfo.hpp
    Dsp/Mono.hpp
    Dsp/Numeric.hpp
    Dsp/Output.hpp
    Dsp/SampledBanks.hpp
    Dsp/Spectra.hpp
    Dsp/Stiffness.hpp
  TARGET picoplus
  MAIN_CLASS PicoPlus
  NAMESPACE picoplus
  OPTIMIZED
)

avnd_score_plugin_finalize(
  BASE_TARGET score_addon_synthimi
  PLUGIN_VERSION 1
  PLUGIN_UUID "59d3b321-2f74-4c13-ad1c-72af76c6bb1d"
)

if(SCORE_TESTING AND TARGET Catch2::Catch2WithMain AND NOT SCORE_FAST_DEV_BUILD)
  add_executable(score_addon_synthimi_mode_test
    tests/SynthimiModeTest.cpp
    tests/SynthimiVoiceTest.cpp
    Synthimi/SynthimiModel.cpp)
  target_include_directories(score_addon_synthimi_mode_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${OSSIA_3RDPARTY_FOLDER}/kfr/include")
  target_link_libraries(score_addon_synthimi_mode_test PRIVATE
    Catch2::Catch2WithMain score_plugin_avnd gamma dspfilters r8brain)
  set_target_properties(score_addon_synthimi_mode_test PROPERTIES UNITY_BUILD OFF)
  add_test(NAME score_addon_synthimi_mode_test COMMAND score_addon_synthimi_mode_test)

  # Kabang / Minibang pitch modulation: pure math, no sampler around it.
  add_executable(score_addon_synthimi_kabang_pitch_envelope_test
    tests/KabangPitchEnvelopeTest.cpp)
  target_include_directories(score_addon_synthimi_kabang_pitch_envelope_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}")
  target_link_libraries(score_addon_synthimi_kabang_pitch_envelope_test PRIVATE
    Catch2::Catch2WithMain)
  add_test(NAME score_addon_synthimi_kabang_pitch_envelope_test
    COMMAND score_addon_synthimi_kabang_pitch_envelope_test)

  # Sampler lifecycle: unloaded samples and pitch release in Kabang / Minibang.
  add_executable(score_addon_synthimi_minibang_no_sample_test
    tests/MinibangNoSampleTest.cpp
    tests/KabangPitchReleaseTest.cpp
    tests/KabangSamplerTest.cpp
    Kabang/Kabang.cpp
    Kabang/Sampler.cpp)
  target_include_directories(score_addon_synthimi_minibang_no_sample_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}")
  target_link_libraries(score_addon_synthimi_minibang_no_sample_test PRIVATE
    Catch2::Catch2WithMain score_plugin_avnd gamma dspfilters r8brain)
  if(TARGET rubberband)
    target_link_libraries(score_addon_synthimi_minibang_no_sample_test PRIVATE rubberband)
  else()
    target_include_directories(score_addon_synthimi_minibang_no_sample_test PRIVATE
      "${OSSIA_3RDPARTY_FOLDER}/rubberband/rubberband")
  endif()
  set_target_properties(score_addon_synthimi_minibang_no_sample_test PROPERTIES UNITY_BUILD OFF)
  add_test(NAME score_addon_synthimi_minibang_no_sample_test
    COMMAND score_addon_synthimi_minibang_no_sample_test)

  add_executable(score_addon_synthimi_fomo_envelope_test
    tests/FomoEnvelopeTest.cpp
    tests/FomoLfoDelayTest.cpp
    tests/FomoMidiTest.cpp)
  target_include_directories(score_addon_synthimi_fomo_envelope_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${OSSIA_3RDPARTY_FOLDER}/kfr/include")
  target_link_libraries(score_addon_synthimi_fomo_envelope_test PRIVATE
    Catch2::Catch2WithMain score_plugin_avnd)
  set_target_properties(score_addon_synthimi_fomo_envelope_test PROPERTIES UNITY_BUILD OFF)
  add_test(NAME score_addon_synthimi_fomo_envelope_test
    COMMAND score_addon_synthimi_fomo_envelope_test)

  # Cordito: tuning, decay, expression, voices, and robustness to any input
  add_executable(score_addon_synthimi_cordito_test tests/CorditoTest.cpp)
  target_include_directories(score_addon_synthimi_cordito_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}")
  target_link_libraries(score_addon_synthimi_cordito_test PRIVATE
    Catch2::Catch2WithMain score_plugin_avnd)
  add_test(NAME score_addon_synthimi_cordito_test COMMAND score_addon_synthimi_cordito_test)

  # CZumarzu: its waveforms against the uPD933 (tests/ref/upd933, from MAME),
  # the antialiasing, tuning, voices, and robustness to any input. Optimised
  # even in Debug builds: the spectral tests render several minutes of audio.
  add_executable(score_addon_synthimi_czumarzu_test tests/CZumarzuTest.cpp)
  target_include_directories(score_addon_synthimi_czumarzu_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests"
    "${OSSIA_3RDPARTY_FOLDER}/kfr/include")
  target_link_libraries(score_addon_synthimi_czumarzu_test PRIVATE
    Catch2::Catch2WithMain score_plugin_avnd)
  if(NOT MSVC)
    target_compile_options(score_addon_synthimi_czumarzu_test PRIVATE -O2)
  endif()
  add_test(NAME score_addon_synthimi_czumarzu_test COMMAND score_addon_synthimi_czumarzu_test)

  # ViceVersa: the mixing law, the wave banks, aliasing, the mix envelope, the
  # ladder filter, voices and robustness. Optimised, as CZumarzu's.
  add_executable(score_addon_synthimi_viceversa_test tests/ViceVersaTest.cpp)
  target_include_directories(score_addon_synthimi_viceversa_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${OSSIA_3RDPARTY_FOLDER}/kfr/include")
  target_link_libraries(score_addon_synthimi_viceversa_test PRIVATE
    Catch2::Catch2WithMain score_plugin_avnd)
  if(NOT MSVC)
    target_compile_options(score_addon_synthimi_viceversa_test PRIVATE -O2)
  endif()
  add_test(NAME score_addon_synthimi_viceversa_test COMMAND score_addon_synthimi_viceversa_test)

  # PicoPlus: where its partials are and how loud, its phases, its filter,
  # envelopes, noise and unison, the sound file's analysis and its hand-off,
  # voices and robustness. Built as the object is, for the AVX2 it runs on.
  add_executable(score_addon_synthimi_picoplus_test
    tests/PicoPlusTest.cpp
    PicoPlus/Dsp/Analysis.cpp)
  target_include_directories(score_addon_synthimi_picoplus_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${OSSIA_3RDPARTY_FOLDER}/kfr/include")
  target_link_libraries(score_addon_synthimi_picoplus_test PRIVATE
    Catch2::Catch2WithMain score_plugin_avnd)
  if(NOT MSVC)
    target_compile_options(score_addon_synthimi_picoplus_test PRIVATE ${SCORE_AVND_OPT_FLAGS})
  endif()
  set_target_properties(score_addon_synthimi_picoplus_test PROPERTIES UNITY_BUILD OFF)
  add_test(NAME score_addon_synthimi_picoplus_test COMMAND score_addon_synthimi_picoplus_test)

  # Writes CZumarzu's and ViceVersa's presets for the default package:
  #   score_addon_synthimi_make_presets <package>/Presets
  add_executable(score_addon_synthimi_make_presets
    tools/SynthimiPresets.cpp tools/SynthimiPresets.hpp PicoPlus/Dsp/Analysis.cpp)
  target_include_directories(score_addon_synthimi_make_presets PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${OSSIA_3RDPARTY_FOLDER}/kfr/include")
  target_link_libraries(score_addon_synthimi_make_presets PRIVATE score_plugin_avnd)
  if(NOT MSVC)
    target_compile_options(score_addon_synthimi_make_presets PRIVATE -O2)
  endif()

  # The presets the tool writes: loaded back by name onto the right ports,
  # each at -24 dBFS
  add_executable(score_addon_synthimi_presets_test tests/SynthimiPresetsTest.cpp
    PicoPlus/Dsp/Analysis.cpp)
  target_include_directories(score_addon_synthimi_presets_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${OSSIA_3RDPARTY_FOLDER}/kfr/include")
  target_link_libraries(score_addon_synthimi_presets_test PRIVATE
    Catch2::Catch2WithMain score_plugin_avnd)
  if(NOT MSVC)
    target_compile_options(score_addon_synthimi_presets_test PRIVATE -O2)
  endif()
  add_test(NAME score_addon_synthimi_presets_test COMMAND score_addon_synthimi_presets_test)

  # Same compiler requirement as the kaboom object itself
  if(NOT (CMAKE_CXX_COMPILER_ID STREQUAL "GNU"
          AND (CMAKE_CXX_COMPILER_VERSION VERSION_LESS 16
               OR NOT CXX_VERSION_FLAG STREQUAL "cxx_std_26")))
    add_executable(score_addon_synthimi_kaboom_play_test
      tests/KaboomPlayTest.cpp
      tests/KaboomChokeTest.cpp)
    target_include_directories(score_addon_synthimi_kaboom_play_test PRIVATE
      "${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(score_addon_synthimi_kaboom_play_test PRIVATE
      Catch2::Catch2WithMain score_plugin_avnd)
    set_target_properties(score_addon_synthimi_kaboom_play_test PROPERTIES UNITY_BUILD OFF)
    add_test(NAME score_addon_synthimi_kaboom_play_test
      COMMAND score_addon_synthimi_kaboom_play_test)
  endif()
endif()

# Documents saved when the envelope times were log knobs, loaded by the
# application with this add-on: the knobs come back as time choosers.
if(SCORE_TESTING AND COMMAND score_add_test)
  score_add_test(score_addon_synthimi_envelope_times_upgrade_test
    SOURCES tests/EnvelopeTimesUpgradeTest.cpp
    APP
    PLUGINS score_plugin_engine score_plugin_scenario score_lib_process)
  add_dependencies(score_addon_synthimi_envelope_times_upgrade_test score_addon_synthimi)
  target_include_directories(score_addon_synthimi_envelope_times_upgrade_test PRIVATE
    # score_test_fixtures carries this include dir, but it is declared after
    # the addons, so its INTERFACE properties are not there to inherit yet.
    "${SCORE_ROOT_SOURCE_DIR}/tests/fixtures")
  target_compile_definitions(score_addon_synthimi_envelope_times_upgrade_test PRIVATE
    SYNTHIMI_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/data")

  # Cordito in the application: port order, layer, and the default package's
  # presets (CORDITO_PRESET_DIR overrides where they are looked for)
  score_add_test(score_addon_synthimi_cordito_app_test
    SOURCES tests/CorditoAppTest.cpp
    APP
    PLUGINS score_plugin_engine score_plugin_scenario score_lib_process)
  add_dependencies(score_addon_synthimi_cordito_app_test score_addon_synthimi)
  target_include_directories(score_addon_synthimi_cordito_app_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${SCORE_ROOT_SOURCE_DIR}/tests/fixtures")

  # FoMo in the application: the Matrix port starts as the matrix the DSP plays
  score_add_test(score_addon_synthimi_fomo_app_test
    SOURCES tests/FomoAppTest.cpp
    APP
    PLUGINS score_plugin_avnd score_plugin_engine score_plugin_scenario score_lib_process)
  add_dependencies(score_addon_synthimi_fomo_app_test score_addon_synthimi)
  target_include_directories(score_addon_synthimi_fomo_app_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${SCORE_ROOT_SOURCE_DIR}/tests/fixtures"
    "${OSSIA_3RDPARTY_FOLDER}/kfr/include")

  # Cordito through score's execution: presets, controls, MIDI in, audio out
  score_add_test(score_addon_synthimi_cordito_exec_test
    SOURCES tests/CorditoExecTest.cpp
    APP
    PLUGINS score_plugin_avnd score_plugin_dataflow score_plugin_engine score_plugin_scenario score_lib_process)
  add_dependencies(score_addon_synthimi_cordito_exec_test score_addon_synthimi)
  target_include_directories(score_addon_synthimi_cordito_exec_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${SCORE_ROOT_SOURCE_DIR}/tests/fixtures"
    "${SCORE_ROOT_SOURCE_DIR}/3rdparty/avendish")

  # PicoPlus through score's execution: controls, a drawing, MIDI in, audio
  # out; a sound file loaded while it plays, analysed by its worker
  score_add_test(score_addon_synthimi_picoplus_exec_test
    SOURCES tests/PicoPlusExecTest.cpp PicoPlus/Dsp/Analysis.cpp
    APP
    PLUGINS score_plugin_avnd score_plugin_dataflow score_plugin_engine score_plugin_scenario score_lib_process)
  add_dependencies(score_addon_synthimi_picoplus_exec_test score_addon_synthimi)
  target_include_directories(score_addon_synthimi_picoplus_exec_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${SCORE_ROOT_SOURCE_DIR}/tests/fixtures"
    "${SCORE_ROOT_SOURCE_DIR}/3rdparty/avendish"
    "${OSSIA_3RDPARTY_FOLDER}/kfr/include")

  # PicoPlus's node: the spectrum view and every control in its layout
  score_add_test(score_addon_synthimi_picoplus_ui_test
    SOURCES tests/PicoPlusUiTest.cpp PicoPlus/Dsp/Analysis.cpp
    GUI
    APP
    PLUGINS score_plugin_avnd score_plugin_scenario score_lib_process)
  add_dependencies(score_addon_synthimi_picoplus_ui_test score_addon_synthimi)
  target_include_directories(score_addon_synthimi_picoplus_ui_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${SCORE_ROOT_SOURCE_DIR}/tests/fixtures"
    "${SCORE_ROOT_SOURCE_DIR}/3rdparty/avendish"
    "${OSSIA_3RDPARTY_FOLDER}/kfr/include")

  # Kabang through score's execution: the stretchers of a sample loaded with
  # the document or while it plays. Same compiler requirement as the object.
  if(NOT EMSCRIPTEN AND NOT (CMAKE_CXX_COMPILER_ID STREQUAL "GNU"
                             AND (CMAKE_CXX_COMPILER_VERSION VERSION_LESS 16
                                  OR NOT CXX_VERSION_FLAG STREQUAL "cxx_std_26")))
    score_add_test(score_addon_synthimi_kabang_exec_test
      SOURCES tests/KabangExecTest.cpp
      APP
      PLUGINS score_plugin_avnd score_plugin_dataflow score_plugin_engine score_plugin_scenario score_lib_process)
    add_dependencies(score_addon_synthimi_kabang_exec_test score_addon_synthimi)
    target_include_directories(score_addon_synthimi_kabang_exec_test PRIVATE
      "${CMAKE_CURRENT_SOURCE_DIR}"
      "${SCORE_ROOT_SOURCE_DIR}/tests/fixtures"
      "${SCORE_ROOT_SOURCE_DIR}/3rdparty/avendish")
    target_link_libraries(score_addon_synthimi_kabang_exec_test PRIVATE gamma dspfilters)
    if(TARGET rubberband)
      target_link_libraries(score_addon_synthimi_kabang_exec_test PRIVATE rubberband)
    else()
      target_include_directories(score_addon_synthimi_kabang_exec_test PRIVATE
        "${OSSIA_3RDPARTY_FOLDER}/rubberband/rubberband")
    endif()
  endif()
endif()
