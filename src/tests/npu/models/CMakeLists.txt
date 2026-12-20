# SPDX-License-Identifier: GPL-3.0-or-later
# The NPU model-pack manifest (pure), the per-vendor pack table with its pinned
# manifests (embedded as resources), and the pack fetcher (QtNetwork).
target_sources(syntheon_test_npu PRIVATE
    manifest.h manifest.cpp
    packs.h packs.cpp
    pack_fetcher.h pack_fetcher.cpp
)
qt_add_resources(syntheon_test_npu "syntheon_npu_packs"
    PREFIX "/syntheon/npu-packs"
    BASE "${CMAKE_CURRENT_SOURCE_DIR}/packs"
    FILES
        packs/intel-2.json
        packs/qualcomm-1.json
        packs/amd-1.json
)
