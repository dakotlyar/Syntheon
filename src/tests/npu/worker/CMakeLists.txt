# SPDX-License-Identifier: GPL-3.0-or-later
# syntheon-npu-worker, the NPU test's worker (Phase 4d design §5.1, Phase 4e §1): its own executable, Windows only. No Qt.
# ONNX Runtime, GenieX and ORT GenAI are loaded at run time from the pinned runtime folder: only their public C headers
# (src/third_party) are compiled in, and nothing is linked (P-VENDOR).
#
# The line protocol, the known-answer rules, the LLM window rules and the decode rate are plain C++ in this folder and
# in ../workloads, shared with the app (they live in syntheon_test_npu) and tested everywhere.
# The shared, plain C++ parts go into the app's NPU library on every OS, so they are built and tested everywhere.
target_sources(syntheon_test_npu PRIVATE
    protocol.h protocol.cpp
    known_answer.h known_answer.cpp
    llm_window.h llm_window.cpp
    cache_rules.h cache_rules.cpp
    amd_rules.h amd_rules.cpp
)

# One worker for every Windows CPU: Qualcomm's Hexagon path (GenieX) is used on ARM64, AMD's Ryzen AI path (ORT GenAI) on x64.
# Both engines compile everywhere (their libraries are only looked up at run time); the command loop picks by init's `vendor`.
if(WIN32 OR (UNIX AND NOT APPLE AND CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64"))
    add_executable(syntheon-npu-worker
        worker_main.cpp
        win_util.h
        engine_types.h
        ort_engine.h ort_engine.cpp
        oga_engine.h oga_engine.cpp
        protocol.h protocol.cpp
        known_answer.h known_answer.cpp
        llm_window.h llm_window.cpp
        cache_rules.h cache_rules.cpp
        amd_rules.h amd_rules.cpp
        "${PROJECT_SOURCE_DIR}/src/tests/npu/workloads/decode_rate.h"
        "${PROJECT_SOURCE_DIR}/src/tests/npu/workloads/decode_rate.cpp"
    )
    if(WIN32)
        target_sources(syntheon-npu-worker PRIVATE win_util.cpp geniex_engine.h geniex_engine.cpp)
        target_link_libraries(syntheon-npu-worker PRIVATE shlwapi)
    else()
        # Linux (AMD only, Phase 4e): the same engines over POSIX helpers; libraries are opened with dlopen.
        target_sources(syntheon-npu-worker PRIVATE win_util_linux.cpp)
        target_link_libraries(syntheon-npu-worker PRIVATE ${CMAKE_DL_LIBS} Threads::Threads)
    endif()
    target_include_directories(syntheon-npu-worker PRIVATE "${PROJECT_SOURCE_DIR}/src")
    if(NOT MSVC)
        target_compile_options(syntheon-npu-worker PRIVATE -Wno-macro-redefined)   # ONNX Runtime's header redefines some SAL macros
    endif()
    set_target_properties(syntheon-npu-worker PROPERTIES
        AUTOMOC OFF AUTOUIC OFF AUTORCC OFF)
    if(MSVC)
        # The loader resolves the worker's own imports from System32 and its folder only
        # (LOAD_LIBRARY_SEARCH_SYSTEM32 | LOAD_LIBRARY_SEARCH_APPLICATION_DIR); packaging/checks/pe-loadflags.py checks it.
        target_link_options(syntheon-npu-worker PRIVATE /DEPENDENTLOADFLAG:0xA00)
    endif()
    # Next to Syntheon.exe, where the NPU test starts it from (Linux: libexec, which the app looks in too).
    if(WIN32)
        install(TARGETS syntheon-npu-worker RUNTIME DESTINATION .)
    else()
        install(TARGETS syntheon-npu-worker RUNTIME DESTINATION libexec)
    endif()
endif()
