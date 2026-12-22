cmake_minimum_required(VERSION 3.22)

project(Cantor VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Without a build type CMake compiles with no optimisation at all, far too slow for this DSP.
get_property(CANTOR_MULTI_CONFIG GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
if (NOT CANTOR_MULTI_CONFIG AND NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

if (APPLE AND NOT CMAKE_OSX_DEPLOYMENT_TARGET)
    set(CMAKE_OSX_DEPLOYMENT_TARGET "10.13" CACHE STRING "" FORCE)
endif()

option(CANTOR_BUILD_PLUGIN "Build the JUCE plugin and CLI (fetches JUCE)" ON)
option(CANTOR_COPY_PLUGIN "Install the plugin into the user's plugin folders after each build" ON)

# Memory and thread checking for the tests: -DCANTOR_SANITIZE=address;undefined or thread.
set(CANTOR_SANITIZE "" CACHE STRING "Sanitizers to build everything with (clang)")
if (CANTOR_SANITIZE)
    string(REPLACE ";" "," CANTOR_SANITIZE_LIST "${CANTOR_SANITIZE}")
    add_compile_options(-fsanitize=${CANTOR_SANITIZE_LIST} -fno-omit-frame-pointer -g
        "-fsanitize-ignorelist=${CMAKE_CURRENT_SOURCE_DIR}/cmake/sanitizer-ignore.txt")
    add_link_options(-fsanitize=${CANTOR_SANITIZE_LIST})
endif()

if (MSVC)
    add_compile_definitions(_USE_MATH_DEFINES NOMINMAX)
    add_compile_options(/utf-8)
endif()

# ---- core: dependency-free DSP + model -------------------------------------
add_library(cantor_core STATIC
    core/src/FFT.cpp
    core/src/PitchDetector.cpp
    core/src/NoteModel.cpp
    core/src/NoteSegmenter.cpp
    core/src/PitchCurve.cpp
    core/src/Resynth.cpp
    core/src/Interpolation.cpp
    core/src/AnalysisFile.cpp
    core/src/MidiExport.cpp
    core/src/MidiPreview.cpp
    core/src/LivePitch.cpp)
target_include_directories(cantor_core PUBLIC core/include)
target_compile_options(cantor_core PRIVATE $<IF:$<CXX_COMPILER_ID:MSVC>,/W3,-Wall -Wextra>)
set_target_properties(cantor_core PROPERTIES POSITION_INDEPENDENT_CODE ON)

# ---- tests ------------------------------------------------------------------
enable_testing()
add_executable(cantor_tests
    tests/TestMain.cpp
    tests/AnalysisTests.cpp
    tests/ResynthTests.cpp
    tests/TimingTests.cpp
    tests/MidiTests.cpp
    tests/WhistleTests.cpp
    tests/QualityTests.cpp
    tests/LivePitchTests.cpp)
target_link_libraries(cantor_tests PRIVATE cantor_core)
target_include_directories(cantor_tests PRIVATE tests)
add_test(NAME cantor_tests COMMAND cantor_tests)

if (NOT CANTOR_BUILD_PLUGIN)
    return()
endif()

# ---- JUCE -------------------------------------------------------------------
include(FetchContent)
FetchContent_Declare(
    JUCE
    GIT_REPOSITORY https://github.com/juce-framework/JUCE.git
    GIT_TAG        8.0.4
    GIT_SHALLOW    TRUE)
FetchContent_MakeAvailable(JUCE)

set(CANTOR_JUCE_DEFINITIONS
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_VST3_CAN_REPLACE_VST2=0
    JUCE_DISPLAY_SPLASH_SCREEN=0)

# ---- plugin -----------------------------------------------------------------
juce_add_plugin(Cantor
    PRODUCT_NAME              "Cantor"
    COMPANY_NAME              "HappyAccidents"
    BUNDLE_ID                 "com.happyaccidents.cantor"
    PLUGIN_MANUFACTURER_CODE  Hapy
    PLUGIN_CODE               Cnt1
    FORMATS                   VST3 AU Standalone
    IS_SYNTH                  FALSE
    NEEDS_MIDI_INPUT          FALSE
    NEEDS_MIDI_OUTPUT         FALSE
    IS_MIDI_EFFECT            FALSE
    COPY_PLUGIN_AFTER_BUILD   ${CANTOR_COPY_PLUGIN})

juce_generate_juce_header(Cantor)

target_sources(Cantor PRIVATE
    plugin/Source/PluginProcessor.cpp
    plugin/Source/PluginEditor.cpp
    plugin/Source/TakeEngine.cpp
    plugin/Source/AudioFiles.cpp
    plugin/Source/Theme.cpp
    plugin/Source/NoteEditor.cpp)

target_compile_definitions(Cantor PUBLIC ${CANTOR_JUCE_DEFINITIONS})

target_link_libraries(Cantor PRIVATE
    cantor_core
    juce::juce_audio_utils
    PUBLIC
    juce::juce_recommended_config_flags
    juce::juce_recommended_lto_flags
    juce::juce_recommended_warning_flags)

# ---- CLI for offline QA on real recordings ----------------------------------
juce_add_console_app(cantor_cli PRODUCT_NAME "cantor_cli")
target_sources(cantor_cli PRIVATE tools/cantor_cli.cpp)
target_compile_definitions(cantor_cli PRIVATE ${CANTOR_JUCE_DEFINITIONS})
target_link_libraries(cantor_cli PRIVATE
    cantor_core
    juce::juce_audio_formats
    PUBLIC
    juce::juce_recommended_config_flags
    juce::juce_recommended_warning_flags)

# ---- JUCE + plug-in sources compiled once for the QA apps ------------------------
# The four QA apps that drive the processor and editor used to compile JUCE and the plug-in
# sources each (most of the CI build time on Windows). They now link this library instead.
add_library(cantor_plugin_testable STATIC
    plugin/Source/PluginProcessor.cpp
    plugin/Source/PluginEditor.cpp
    plugin/Source/TakeEngine.cpp
    plugin/Source/AudioFiles.cpp
    plugin/Source/Theme.cpp
    plugin/Source/NoteEditor.cpp)
target_include_directories(cantor_plugin_testable PUBLIC tests/support plugin/Source)
target_compile_definitions(cantor_plugin_testable PUBLIC
    ${CANTOR_JUCE_DEFINITIONS}
    JUCE_GLOBAL_MODULE_SETTINGS_INCLUDED=1
    JUCE_STANDALONE_APPLICATION=1
    JUCE_MODAL_LOOPS_PERMITTED=1
    JucePlugin_Name="Cantor")
target_link_libraries(cantor_plugin_testable
    PRIVATE juce::juce_audio_utils
    PUBLIC cantor_core juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)
target_include_directories(cantor_plugin_testable INTERFACE $<TARGET_PROPERTY:cantor_plugin_testable,INCLUDE_DIRECTORIES>)
set_target_properties(cantor_plugin_testable PROPERTIES POSITION_INDEPENDENT_CODE TRUE)

# ---- QA tests (owned by QA) ---------------------------------------------------
# Headless integration test: the plugin sources compiled into a console app so the
# processor can be driven with a fake play head and a pumped message loop.
add_executable(qa_plugin_integration
    tests/qa_plugin_integration.cpp
    tests/EditorUiTests.cpp)
target_include_directories(qa_plugin_integration PRIVATE tests)
target_link_libraries(qa_plugin_integration PRIVATE cantor_plugin_testable)
# Mostly waits on the worker thread, so the tests are split over processes: run ctest -j8.
foreach(shard RANGE 15)
    add_test(NAME qa_plugin_integration_${shard} COMMAND qa_plugin_integration --shard ${shard} 16)
    set_tests_properties(qa_plugin_integration_${shard} PROPERTIES TIMEOUT 900)
endforeach()

juce_add_console_app(qa_audio_quality PRODUCT_NAME "qa_audio_quality")
target_sources(qa_audio_quality PRIVATE tests/qa_audio_quality.cpp)
target_include_directories(qa_audio_quality PRIVATE tests)
target_compile_definitions(qa_audio_quality PRIVATE ${CANTOR_JUCE_DEFINITIONS})
target_link_libraries(qa_audio_quality PRIVATE
    cantor_core
    juce::juce_audio_formats
    PUBLIC
    juce::juce_recommended_config_flags
    juce::juce_recommended_warning_flags)
add_test(NAME qa_audio_quality COMMAND qa_audio_quality)

add_executable(qa_sprint2 tests/TestMain.cpp tests/qa_sprint2.cpp)
target_link_libraries(qa_sprint2 PRIVATE cantor_core)
target_include_directories(qa_sprint2 PRIVATE tests)
add_test(NAME qa_sprint2 COMMAND qa_sprint2)

# QA, Sprint 3 timing edits: core and plugin tests in one console app (plugin sources compiled in).
add_executable(qa_timing
    tests/qa_timing.cpp)
target_include_directories(qa_timing PRIVATE tests)
target_link_libraries(qa_timing PRIVATE cantor_plugin_testable)
add_test(NAME qa_timing COMMAND qa_timing)
set_tests_properties(qa_timing PROPERTIES TIMEOUT 600)

# QA, Sprint 3 missed words (D-011): breath/noise, rate and alignment, absorbed notes, edge inputs. Core only.
# qa_detection_defects: regression guards for the D-011 defects QA found (fixed).
add_executable(qa_detection tests/qa_detection.cpp)
target_link_libraries(qa_detection PRIVATE cantor_core)
target_include_directories(qa_detection PRIVATE tests)
add_test(NAME qa_detection COMMAND qa_detection)
set_tests_properties(qa_detection PROPERTIES TIMEOUT 600)
add_test(NAME qa_detection_defects COMMAND qa_detection defect)
set_tests_properties(qa_detection_defects PROPERTIES TIMEOUT 600)

# Audit (Sprint 8): one guard per finding: stereo, clicks, rate conversion, offline renders, failed saves, the
# Transfer state, projects on other computers, closing mid-analysis, idle cost. The DSP ones are in cantor_tests.
add_executable(qa_audit tests/qa_audit.cpp)
target_include_directories(qa_audit PRIVATE tests)
target_link_libraries(qa_audit PRIVATE cantor_plugin_testable)
add_test(NAME qa_audit COMMAND qa_audit)
set_tests_properties(qa_audit PROPERTIES TIMEOUT 600 PROCESSORS 2)
# QA's own probes of the audit fixes and the new look (Sprint 8/9 review), kept as guards.
add_executable(qa_audit2 tests/qa_audit2.cpp)
target_include_directories(qa_audit2 PRIVATE tests)
target_link_libraries(qa_audit2 PRIVATE cantor_plugin_testable)
add_test(NAME qa_audit2 COMMAND qa_audit2)
set_tests_properties(qa_audit2 PROPERTIES TIMEOUT 600 PROCESSORS 2)
add_executable(qa_audit3 tests/qa_audit3.cpp) # includes qa_audit2.cpp for its helpers; runs only its own cases
target_include_directories(qa_audit3 PRIVATE tests)
target_link_libraries(qa_audit3 PRIVATE cantor_plugin_testable)
add_test(NAME qa_audit3 COMMAND qa_audit3)
set_tests_properties(qa_audit3 PROPERTIES TIMEOUT 600 PROCESSORS 2)
add_executable(qa_audit4 tests/qa_audit4.cpp) # likewise
target_include_directories(qa_audit4 PRIVATE tests)
target_link_libraries(qa_audit4 PRIVATE cantor_plugin_testable)
add_test(NAME qa_audit4 COMMAND qa_audit4)
set_tests_properties(qa_audit4 PROPERTIES TIMEOUT 600 PROCESSORS 2)

# QA, Sprint 4 Hum-to-MIDI export (D-012): strict SMF reader + juce::MidiFile, core and plugin export.
# qa_midi_defects: reproductions of open defects (Hear MIDI: dropped take's synth after a restore), fail until fixed: disabled.
# Fixed QA defects run in qa_midi as "fixed (QA S4...)" guards.
add_executable(qa_midi
    tests/qa_midi.cpp)
target_include_directories(qa_midi PRIVATE tests)
target_link_libraries(qa_midi PRIVATE cantor_plugin_testable)
add_test(NAME qa_midi COMMAND qa_midi)
set_tests_properties(qa_midi PROPERTIES TIMEOUT 600 PROCESSORS 2)  # its stress tests run an audio thread + renders; counted as 2 CPUs so ctest -j does not starve timing-sensitive tests
add_test(NAME qa_midi_defects COMMAND qa_midi defect)
set_tests_properties(qa_midi_defects PROPERTIES TIMEOUT 600)

# QA, Sprint 5: live pitch while recording (BL-344) and MIDI bend range (BL-353). Core tracker + plugin capture/editor.
# qa_live_defects: reproductions of open defects, fail until fixed: disabled.
add_executable(qa_live
    tests/qa_live.cpp)
target_include_directories(qa_live PRIVATE tests)
target_link_libraries(qa_live PRIVATE cantor_plugin_testable)
# Two shards (every other test) so the ~105 s suite runs in parallel; each paces a worker + message loop.
foreach(shard 0 1)
    add_test(NAME qa_live_${shard} COMMAND qa_live --shard ${shard}/2)
    set_tests_properties(qa_live_${shard} PROPERTIES TIMEOUT 600 PROCESSORS 2)
endforeach()
add_test(NAME qa_live_defects COMMAND qa_live defect)
set_tests_properties(qa_live_defects PROPERTIES DISABLED TRUE TIMEOUT 900)  # no open defects: an empty run fails

# QA, Hum-to-Bass MIDI preset (BL-348): octave mapping, folding, legato, blips, Musical mode, edits,
# Hear MIDI preview, project state and the editor's instrument/bend boxes.
# qa_bass_defects: the QA S6 defects (Musical blips, rest after a dropped blip, octave by fewest folds), fixed: guards.
add_executable(qa_bass
    tests/qa_bass.cpp)
target_include_directories(qa_bass PRIVATE tests)
target_link_libraries(qa_bass PRIVATE cantor_plugin_testable)
add_test(NAME qa_bass COMMAND qa_bass)
set_tests_properties(qa_bass PROPERTIES TIMEOUT 300)
add_test(NAME qa_bass_defects COMMAND qa_bass defect)
set_tests_properties(qa_bass_defects PROPERTIES TIMEOUT 300)

# QA, Whistle-to-MIDI (BL-358, D-014): detection on synthetic whistles (F5-C8, vibrato, slides, breath,
# onsets, 44.1/48/96 kHz, quiet takes), cross-source takes, source-switch re-analysis and its races
# (renders, Transfer, restores, loads, rate changes), live view, project state and the editor's box,
# MIDI export/Hum-to-Bass/Hear MIDI and resynthesis of whistled notes.
# qa_whistle_defects: reproductions of open defects, fail until fixed: disabled.
add_executable(qa_whistle
    tests/qa_whistle.cpp)
target_include_directories(qa_whistle PRIVATE tests)
target_link_libraries(qa_whistle PRIVATE cantor_plugin_testable)
add_test(NAME qa_whistle COMMAND qa_whistle)
set_tests_properties(qa_whistle PROPERTIES TIMEOUT 600 PROCESSORS 2)
add_test(NAME qa_whistle_defects COMMAND qa_whistle defect)
set_tests_properties(qa_whistle_defects PROPERTIES DISABLED TRUE TIMEOUT 600)

# QA, Export Audio (BL-047): the exported WAV against processBlock playback for every edit kind at 44.1/48/96 kHz
# (loaded, recorded-on-the-timeline, whistled takes, rate changes), snapshot semantics while an export runs,
# queued/concurrent exports, destinations and temp files, 24-bit/32f formats, long takes, the Export... menu.
# The QA S7 defects (status messages, queued exports on close, long names) run in qa_export as "fixed (QA S7 ...)" guards.
add_executable(qa_export
    tests/qa_export.cpp)
target_include_directories(qa_export PRIVATE tests)
target_link_libraries(qa_export PRIVATE cantor_plugin_testable)
add_test(NAME qa_export COMMAND qa_export)
set_tests_properties(qa_export PROPERTIES TIMEOUT 600 PROCESSORS 2)
