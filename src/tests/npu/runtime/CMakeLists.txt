# SPDX-License-Identifier: GPL-3.0-or-later
# The pinned vendor runtimes and the installer (Phase 4d §4): the table (generated from the real archives by
# tools/npu-runtime/make_pins.py), the installer, and the system side (tar, the Visual C++ runtime on Windows).
target_sources(syntheon_test_npu PRIVATE
    runtime_pins.h runtime_pins.cpp runtime_pins_data.inc
    runtime_installer.h runtime_installer.cpp
    runtime_system.cpp
    deb_archive.h deb_archive.cpp
    runtime_security.h runtime_security.cpp
)
if(WIN32)
    target_link_libraries(syntheon_test_npu PRIVATE wintrust crypt32 shell32 ole32 advapi32)
endif()
