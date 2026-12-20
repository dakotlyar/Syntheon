# SPDX-License-Identifier: GPL-3.0-or-later
# The NPU engine layer (Phase 4c design §4): the dlopen shims for the three
# vendor runtimes plus the null fake. Every file here compiles as plain C++ — no
# vendor header, .lib or find_package (P-VENDOR); the vendor runtime is loaded at
# run time from the user's own install. So the build stays dependency-free and a
# CI box with no vendor SDK still builds all of it.
target_sources(syntheon_test_npu PRIVATE
    engine.h engine_dlopen.h
    engine_null.cpp          # the null fake + makeEngine() dispatch (always)
    engine_openvino.cpp      # Intel AI Boost — Q_OS_WIN || Q_OS_LINUX (every target here)
    genai_runtime.h genai_runtime.cpp  # the GenAI "second runtime" probe (SDK-free, tested)
    genai_c_api.h            # the GenAI C-API resolve surface (header-only, SDK-free)
    # Qualcomm (Phase 4d §5): the engine in the app that drives syntheon-npu-worker over a line protocol, and the
    # compile cache's key, folder and pruning. Compiled everywhere and tested against a fake worker; makeEngine()
    # only builds the real one on Windows on ARM64.
    qualcomm_engine.h qualcomm_engine.cpp
    qualcomm_cache.h qualcomm_cache.cpp
    # AMD (Phase 4e): the same driver runs the Ryzen AI path; the Vitis AI cache's key and folder, and the NPU's power mode.
    amd_cache.h amd_cache.cpp
    amd_power.h amd_power.cpp
    model_staging.h model_staging.cpp   # the admin-only copies of a model (shared by the vendors)
)
