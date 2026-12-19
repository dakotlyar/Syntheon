// SPDX-License-Identifier: GPL-3.0-or-later
#include "tests/npu/worker/cache_rules.h"

#include <cctype>
#include <vector>

namespace sb::npu::worker {

int hexagonArchFromCompat(const std::string &compat)
{
    std::vector<std::string> parts;
    std::string cur;
    for (char c : compat) {
        if (c == ':') {
            parts.push_back(cur);
            cur.clear();
        } else {
            cur += c;
        }
    }
    parts.push_back(cur);
    if (parts.size() < 5 || parts[0] != "v2")
        return -1;
    const std::string &arch = parts[4];
    if (arch.empty() || arch.size() > 3)
        return -1;
    int n = 0;
    for (char c : arch) {
        if (!std::isdigit(static_cast<unsigned char>(c)))
            return -1;
        n = n * 10 + (c - '0');
    }
    return n;
}

int hexagonArchForSoc(const std::string &soc)
{
    // Snapdragon X (X1E / X1P: Hexagon v73), Snapdragon X2 (X2E: v81). The names come from the NPU's own device name,
    // which carries them ("Snapdragon(R) X Elite - X1E78100 - Qualcomm(R) Hexagon(TM) NPU").
    const auto find = [&](const char *token) { return soc.find(token) != std::string::npos; };
    if (find("X1E") || find("X1P"))
        return 73;
    if (find("X2E"))
        return 81;
    return -1;
}

PerfRequest perfRequestForArch(int arch)
{
    switch (arch) {
    case 81:
        return {true, "qualcomm:v81-genie-vote"};
    case 73:
        return {false, "qualcomm:v73-burst"};
    default:
        return {false, "qualcomm:burst"};
    }
}

} // namespace sb::npu::worker
