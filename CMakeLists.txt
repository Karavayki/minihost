cmake_minimum_required(VERSION 3.25)
project(MiniHost VERSION 2.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# MiniHost's own code builds with JUCE's recommended warnings for the compiler. This
# option makes them errors. It's off by default, so a newer compiler's new warnings
# can't stop anyone's build; the presets in CMakePresets.json turn it on.
option(MINIHOST_WERROR "Treat warnings in MiniHost's own code as errors" OFF)

# Compiles go through ccache when it's installed, so a file compiled before with the same
# command and inputs, after switching branches for example, comes from its cache.
option(MINIHOST_CCACHE "Compile through ccache when it's installed" ON)
if(MINIHOST_CCACHE)
    find_program(CCACHE_PROGRAM ccache)
    if(CCACHE_PROGRAM)
        # The sloppiness lets ccache cache files compiled with the precompiled header
        set(CMAKE_C_COMPILER_LAUNCHER "${CCACHE_PROGRAM}" sloppiness=pch_defines,time_macros,include_file_mtime,include_file_ctime)
        set(CMAKE_CXX_COMPILER_LAUNCHER ${CMAKE_C_COMPILER_LAUNCHER})
    endif()
endif()

# Sanitizers, for the test builds in CMakePresets.json: "address,undefined", "thread"
# or "realtime". They apply to everything built, JUCE included, so that every call
# across the boundary is checked. "realtime" needs Clang; it turns on the checks
# that MINIHOST_NONBLOCKING (Source/Realtime.h) marks functions for.
set(MINIHOST_SANITIZERS "" CACHE STRING "Comma-separated sanitizers to build with, such as address,undefined")

if(MINIHOST_SANITIZERS)
    add_compile_options(-fsanitize=${MINIHOST_SANITIZERS} -fno-sanitize-recover=all -fno-omit-frame-pointer)
    add_link_options(-fsanitize=${MINIHOST_SANITIZERS})

    # The LV2 libraries bundled with JUCE (serd, sord) call C callbacks through
    # pointers of a slightly different type, which works on every real platform but
    # which UndefinedBehaviorSanitizer's function check reports.
    if(MINIHOST_SANITIZERS MATCHES "undefined" AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        add_compile_options(-fno-sanitize=function)
    endif()

    if(MINIHOST_SANITIZERS MATCHES "realtime")
        add_compile_definitions(MINIHOST_REALTIME_CHECKS)
        # Marking a function nonblocking makes Clang suggest noexcept too. The audio
        # thread's functions override JUCE's, which aren't noexcept.
        add_compile_options(-Wno-perf-constraint-implies-noexcept)
    endif()
endif()

# Line coverage of MiniHost's own code by the tests, with GCC. The coverage target
# writes the report from the counts the tests leave behind; see the coverage preset.
option(MINIHOST_COVERAGE "Measure which lines of MiniHost's code the tests run" OFF)

if(MINIHOST_COVERAGE)
    if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        message(FATAL_ERROR "MINIHOST_COVERAGE needs GCC, for gcov")
    endif()
    add_link_options(--coverage)
endif()

# JUCE is vendored as a git checkout (tag 8.0.15) in external/JUCE. Its headers are
# system headers to our code, so their warnings don't show up among ours.
add_subdirectory(external/JUCE SYSTEM)

# Code shared by the app and the test runner
set(MINIHOST_CORE_SOURCES
    Source/Log.cpp
    Source/PluginScanner.cpp
    Source/PluginValidator.cpp
    Source/HostEngine.cpp
    Source/MainComponent.cpp
    Source/PluginListView.cpp
    Source/SimpleSequence.cpp
    Source/StepSequencer.cpp
    Source/SimplePlayer.cpp
    Source/Pattern.cpp
    Source/PatternPlayer.cpp
    Source/PatternView.cpp
    Source/SimpleView.cpp
    Source/ComputerKeyboard.cpp
    Source/LivePanel.cpp
    Source/PatternEditor.cpp)

set(MINIHOST_DEFINES
    JUCE_PLUGINHOST_VST3=1
    JUCE_PLUGINHOST_LV2=1
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_ALSA=1
    JUCE_JACK=1)

set(MINIHOST_LIBS
    juce::juce_audio_utils
    juce::juce_audio_processors
    juce::juce_audio_devices
    juce::juce_gui_extra)

# JUCE's headers are most of each file's compile time, so our files share them
# precompiled. JUCE's own module files are left out: each defines settings before it
# includes its module's header. Off for clang-tidy, which can't always read the
# compiler's precompiled header.
option(MINIHOST_PCH "Precompile the JUCE headers" ON)
set(MINIHOST_PCH_HEADERS
    "$<$<COMPILE_LANGUAGE:CXX>:<juce_core/juce_core.h$<ANGLE-R>>"
    "$<$<COMPILE_LANGUAGE:CXX>:<juce_audio_basics/juce_audio_basics.h$<ANGLE-R>>"
    "$<$<COMPILE_LANGUAGE:CXX>:<juce_audio_processors/juce_audio_processors.h$<ANGLE-R>>"
    "$<$<COMPILE_LANGUAGE:CXX>:<juce_audio_utils/juce_audio_utils.h$<ANGLE-R>>"
    "$<$<COMPILE_LANGUAGE:CXX>:<juce_gui_basics/juce_gui_basics.h$<ANGLE-R>>")
file(GLOB JUCE_MODULE_SOURCES ${CMAKE_SOURCE_DIR}/external/JUCE/modules/*/*.cpp)
set_source_files_properties(${JUCE_MODULE_SOURCES} PROPERTIES SKIP_PRECOMPILE_HEADERS ON)

function(minihost_precompile target)
    if(MINIHOST_PCH)
        target_precompile_headers(${target} PRIVATE ${MINIHOST_PCH_HEADERS})
    endif()
endfunction()

#==============================================================================
# The app
juce_add_gui_app(MiniHost
    PRODUCT_NAME "MiniHost"
    COMPANY_NAME "MiniHost")

set(MINIHOST_APP_SOURCES Source/Main.cpp ${MINIHOST_CORE_SOURCES})
target_sources(MiniHost PRIVATE ${MINIHOST_APP_SOURCES})

target_compile_definitions(MiniHost PRIVATE
    ${MINIHOST_DEFINES}
    JUCE_APPLICATION_NAME_STRING="$<TARGET_PROPERTY:MiniHost,JUCE_PRODUCT_NAME>"
    JUCE_APPLICATION_VERSION_STRING="$<TARGET_PROPERTY:MiniHost,JUCE_VERSION>")

target_link_libraries(MiniHost
    PRIVATE ${MINIHOST_LIBS}
    PUBLIC juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)
minihost_precompile(MiniHost)

#==============================================================================
# Tests
option(MINIHOST_BUILD_TESTS "Build the MiniHost test suite" ON)

if(MINIHOST_BUILD_TESTS)
    enable_testing()

    # Plugins that are broken on purpose: one crashes when loaded, one hangs.
    # They're laid out as real VST3 bundles so the scanner treats them like real plugins.
    set(FIXTURE_DIR ${CMAKE_BINARY_DIR}/test-plugins)
    foreach(kind Crash Hang)
        add_library(Fixture${kind} MODULE Tests/fixtures/${kind}Plugin.c)
        target_link_libraries(Fixture${kind} PRIVATE juce::juce_recommended_warning_flags)
        set_target_properties(Fixture${kind} PROPERTIES
            PREFIX ""
            OUTPUT_NAME "${kind}Test"
            LIBRARY_OUTPUT_DIRECTORY ${FIXTURE_DIR}/${kind}Test.vst3/Contents/${CMAKE_SYSTEM_PROCESSOR}-linux)
    endforeach()

    # LV2 bundle with three broken plugins: crashes on instantiate, hangs in run(), outputs NaN
    set(LV2_FIXTURE_BUNDLE ${FIXTURE_DIR}/lv2/minihost-fixtures.lv2)
    add_library(FixtureLv2 MODULE Tests/fixtures/Lv2Fixtures.c)
    target_link_libraries(FixtureLv2 PRIVATE juce::juce_recommended_warning_flags)
    set_target_properties(FixtureLv2 PROPERTIES
        PREFIX ""
        OUTPUT_NAME "fixtures"
        LIBRARY_OUTPUT_DIRECTORY ${LV2_FIXTURE_BUNDLE})
    configure_file(Tests/fixtures/lv2/manifest.ttl ${LV2_FIXTURE_BUNDLE}/manifest.ttl COPYONLY)
    configure_file(Tests/fixtures/lv2/plugins.ttl ${LV2_FIXTURE_BUNDLE}/plugins.ttl COPYONLY)

    juce_add_console_app(MiniHostTests PRODUCT_NAME "MiniHostTests")

    set(MINIHOST_TEST_SOURCES
        Tests/TestMain.cpp
        Tests/UnitTests.cpp
        Tests/SimpleTests.cpp
        Tests/PatternTests.cpp
        Tests/LiveTests.cpp
        Tests/EditingTests.cpp
        Tests/IntegrationTests.cpp
        Tests/GuiE2ETests.cpp)

    target_sources(MiniHostTests PRIVATE ${MINIHOST_TEST_SOURCES} ${MINIHOST_CORE_SOURCES})

    target_include_directories(MiniHostTests PRIVATE Source Tests)

    target_compile_definitions(MiniHostTests PRIVATE
        ${MINIHOST_DEFINES}
        JUCE_MODAL_LOOPS_PERMITTED=1
        JUCE_UNIT_TESTS=1
        JUCE_APPLICATION_NAME_STRING="MiniHostTests"
        JUCE_APPLICATION_VERSION_STRING="test")

    # Only the test files need these paths. Kept off JUCE's files and ours, those compile
    # the same in every build folder, so ccache can share them between folders.
    set_property(SOURCE ${MINIHOST_TEST_SOURCES} APPEND PROPERTY COMPILE_DEFINITIONS
                 MINIHOST_FIXTURE_DIR="${FIXTURE_DIR}"
                 MINIHOST_SOURCE_DIR="${CMAKE_SOURCE_DIR}")

    target_link_libraries(MiniHostTests
        PRIVATE ${MINIHOST_LIBS}
        PUBLIC juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)

    minihost_precompile(MiniHostTests)
    add_dependencies(MiniHostTests FixtureCrash FixtureHang FixtureLv2)

    set(TEST_BIN $<TARGET_FILE:MiniHostTests>)
    set(TEST_OUT ${CMAKE_BINARY_DIR}/test-output)

    add_test(NAME unit        COMMAND ${TEST_BIN} --category unit        --out ${TEST_OUT}/unit)
    add_test(NAME integration COMMAND ${TEST_BIN} --category integration --out ${TEST_OUT}/integration)
    add_test(NAME gui_e2e     COMMAND ${TEST_BIN} --category gui         --out ${TEST_OUT}/gui)
    add_test(NAME app_smoke   COMMAND ${CMAKE_SOURCE_DIR}/Tests/smoke_app.sh
                                      $<TARGET_FILE:MiniHost> ${TEST_OUT}/smoke ${PROJECT_VERSION})

    # Outer limits only: the test runner gives up on a stuck test section after 240 s,
    # and on a UI frozen for 30 s during the GUI test.
    set_tests_properties(unit        PROPERTIES TIMEOUT 120 LABELS unit)
    # Exit code 77 is a quick run that passed but skipped the scans: ctest shows "Skipped"
    set_tests_properties(integration PROPERTIES TIMEOUT 900 LABELS integration SKIP_RETURN_CODE 77)
    set_tests_properties(gui_e2e     PROPERTIES TIMEOUT 600 LABELS gui RUN_SERIAL TRUE SKIP_RETURN_CODE 77)
    set_tests_properties(app_smoke   PROPERTIES TIMEOUT 120 LABELS smoke RUN_SERIAL TRUE DEPENDS gui_e2e SKIP_RETURN_CODE 77)

    # Under AddressSanitizer, only the unit suite checks for leaks. The integration suite loads
    # third-party plugins, which leak at exit in code LeakSanitizer can't attribute: plugin
    # modules already unloaded, and JUCE's LV2 host, which never frees lilv's scale points.
    # The unit suite loads no plugins, so every leak it reports is MiniHost's.
    set_tests_properties(integration PROPERTIES ENVIRONMENT_MODIFICATION "ASAN_OPTIONS=string_append::detect_leaks=0")

    #==========================================================================
    # Static checks, as tests labelled "static": clang-tidy with the checks in
    # .clang-tidy, cppcheck and codespell. clang-tidy reads the compile commands of a
    # Clang build, so the checks need one; the clang preset turns them on.
    option(MINIHOST_STATIC_CHECKS "Add clang-tidy, cppcheck and codespell to the tests" OFF)

    if(MINIHOST_STATIC_CHECKS)
        if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
            message(FATAL_ERROR "MINIHOST_STATIC_CHECKS needs a Clang build, for clang-tidy")
        endif()

        find_program(RUN_CLANG_TIDY NAMES run-clang-tidy REQUIRED)
        find_program(CPPCHECK NAMES cppcheck REQUIRED)
        find_program(CODESPELL NAMES codespell REQUIRED)

        add_test(NAME clang_tidy
                 COMMAND ${RUN_CLANG_TIDY} -p ${CMAKE_BINARY_DIR} -quiet
                         "${CMAKE_SOURCE_DIR}/(Source|Tests)/[^/]+\\.cpp$")

        # cppcheck reads our code without JUCE's headers, which it can't follow
        # usefully, and without the C test fixtures. Turned off: unusedStructMember,
        # because a member used only in another file looks unused to it, and
        # useStlAlgorithm, because it suggests an algorithm for every loop.
        add_test(NAME cppcheck
                 COMMAND ${CPPCHECK} --std=c++20 --language=c++ --quiet --error-exitcode=1 --inline-suppr
                         --enable=warning,style,performance,portability
                         --suppress=missingInclude --suppress=missingIncludeSystem
                         --suppress=unusedStructMember --suppress=useStlAlgorithm
                         -D__linux__ -I ${CMAKE_SOURCE_DIR}/Source -I ${CMAKE_SOURCE_DIR}/Tests
                         -i ${CMAKE_SOURCE_DIR}/Tests/fixtures
                         ${CMAKE_SOURCE_DIR}/Source ${CMAKE_SOURCE_DIR}/Tests)

        add_test(NAME spelling COMMAND ${CODESPELL} WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

        set_tests_properties(clang_tidy PROPERTIES TIMEOUT 1800 LABELS static)
        set_tests_properties(cppcheck spelling PROPERTIES TIMEOUT 300 LABELS static)
    endif()
endif()

#==============================================================================
# Options for MiniHost's own sources only: JUCE's sources compile into the same
# targets, and their warnings are JUCE's to fix.
set(MINIHOST_OWN_OPTIONS)

if(MINIHOST_WERROR AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    list(APPEND MINIHOST_OWN_OPTIONS -Werror)
endif()

if(MINIHOST_COVERAGE)
    list(APPEND MINIHOST_OWN_OPTIONS --coverage)
endif()

# Clang's -Wfloat-equal also fires inside defaulted comparisons, which compare their
# floating-point members exactly on purpose. GCC's doesn't, so GCC keeps the check.
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    list(APPEND MINIHOST_OWN_OPTIONS -Wno-float-equal)
endif()

set_source_files_properties(${MINIHOST_APP_SOURCES} ${MINIHOST_TEST_SOURCES}
    Tests/fixtures/CrashPlugin.c Tests/fixtures/HangPlugin.c Tests/fixtures/Lv2Fixtures.c
    PROPERTIES COMPILE_OPTIONS "${MINIHOST_OWN_OPTIONS}")

if(MINIHOST_COVERAGE)
    find_program(GCOVR NAMES gcovr REQUIRED)
    add_custom_target(coverage
        COMMAND ${GCOVR} --root ${CMAKE_SOURCE_DIR} --object-directory ${CMAKE_BINARY_DIR}
                --filter ${CMAKE_SOURCE_DIR}/Source/ --print-summary --sort uncovered-percent
                --txt ${CMAKE_BINARY_DIR}/coverage.txt --html-details ${CMAKE_BINARY_DIR}/coverage/index.html
        COMMENT "Writing the coverage report to ${CMAKE_BINARY_DIR}/coverage"
        VERBATIM)
    file(MAKE_DIRECTORY ${CMAKE_BINARY_DIR}/coverage)
endif()
