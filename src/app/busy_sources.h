// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/busy_monitor.h"

#include <QString>

#include <optional>

namespace sb {

// Where the busy-PC check reads the machine: the processor time every program
// used (minus Syntheon's own), and the traffic on the chosen drive. Read-only,
// no extra rights, no new dependency. The numbers are made into a BusySample once
// a second; the rules that judge them are in core/busy_monitor.
class BusySources
{
public:
    // One reading. `diskMount` is the Drive option's value ("/", "C:"); empty = skip the disk.
    // A reading that can't be taken is -1 in the sample, which means "no warning".
    BusySample sample(const QString &diskMount, double dtSec);
    // Starts over (the next sample has nothing to subtract from).
    void reset();

    // For the unit tests: the pieces on their own.
    static std::optional<CpuClock> readCpuClock();
    // Linux: "/" -> "nvme0n1p2" through mountinfo and the device's real name; empty if unknown.
    static QString linuxDeviceOfMount(const QString &mountInfoText, const QString &mount);
    // Linux: sectors read + written (512 bytes each) of `device` in /proc/diskstats text.
    static std::optional<double> linuxDiskBytes(const QString &diskStatsText, const QString &device);

private:
    std::optional<CpuClock> m_prevCpu;
    std::optional<double> m_prevDiskBytes;
    QString m_diskMount, m_device;
#ifdef _WIN32
    struct Pdh;
    Pdh *m_pdh = nullptr;
public:
    BusySources();
    ~BusySources();
    BusySources(const BusySources &) = delete;
    BusySources &operator=(const BusySources &) = delete;
#endif
};

} // namespace sb
