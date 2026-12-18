// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/busy_sources.h"

#include "tests/cpu/cpu_context.h"

#include <QFile>
#include <QFileInfo>
#include <QStringList>

#if defined(__linux__)
#include <sys/resource.h>
#include <unistd.h>
#elif defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <pdh.h>
#include <pdhmsg.h>  // PDH_CSTATUS_VALID_DATA
#endif

namespace sb {

std::optional<CpuClock> BusySources::readCpuClock()
{
    const auto sys = cpu::systemCpuTimes();
    if (!sys)
        return std::nullopt;
    CpuClock c;
#if defined(__linux__)
    // /proc/stat counts jiffies; getrusage gives microseconds.
    const double hz = double(sysconf(_SC_CLK_TCK) > 0 ? sysconf(_SC_CLK_TCK) : 100);
    c.busySec = double(sys->busy) / hz;
    c.totalSec = double(sys->total) / hz;
    struct rusage ru {};
    if (getrusage(RUSAGE_SELF, &ru) != 0)
        return std::nullopt;
    c.ownSec = double(ru.ru_utime.tv_sec) + double(ru.ru_utime.tv_usec) / 1e6 + double(ru.ru_stime.tv_sec)
               + double(ru.ru_stime.tv_usec) / 1e6;
#elif defined(_WIN32)
    // GetSystemTimes and GetProcessTimes both count 100 ns.
    c.busySec = double(sys->busy) / 1e7;
    c.totalSec = double(sys->total) / 1e7;
    FILETIME created, exited, kernel, user;
    if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user))
        return std::nullopt;
    const auto u64 = [](const FILETIME &t) { return (quint64(t.dwHighDateTime) << 32) | t.dwLowDateTime; };
    c.ownSec = double(u64(kernel) + u64(user)) / 1e7;
#else
    return std::nullopt;
#endif
    return c;
}

QString BusySources::linuxDeviceOfMount(const QString &mountInfoText, const QString &mount)
{
    // mountinfo: id parent major:minor root mount-point options [optional fields] - fstype source super-options
    QString found;
    for (const QString &line : mountInfoText.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
        const QStringList f = line.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        const int dash = int(f.indexOf(QStringLiteral("-")));
        if (f.size() < 7 || dash < 6 || dash + 2 >= f.size())
            continue;
        if (f.at(4) == mount)
            found = f.at(dash + 2);  // a later mount on the same point hides the earlier one
    }
    if (!found.startsWith(QLatin1String("/dev/")))
        return {};
    // /dev/mapper/x and /dev/disk/by-… are links to the name diskstats uses.
    const QFileInfo info(found);
    const QString real = info.canonicalFilePath();
    return QFileInfo(real.isEmpty() ? found : real).fileName();
}

std::optional<double> BusySources::linuxDiskBytes(const QString &text, const QString &device)
{
    if (device.isEmpty())
        return std::nullopt;
    for (const QString &line : text.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
        const QStringList f = line.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        // major minor name reads merged sectors-read ms writes merged sectors-written …
        if (f.size() < 10 || f.at(2) != device)
            continue;
        bool ok1 = false, ok2 = false;
        const double read = f.at(5).toDouble(&ok1), written = f.at(9).toDouble(&ok2);
        if (ok1 && ok2)
            return (read + written) * 512.0;
        return std::nullopt;
    }
    return std::nullopt;
}

#ifdef _WIN32
struct BusySources::Pdh {
    PDH_HQUERY query = nullptr;
    PDH_HCOUNTER counter = nullptr;
    QString drive;
    bool discardNext = false;  // the next value spans readings that were dropped
};

BusySources::BusySources() = default;

BusySources::~BusySources()
{
    if (m_pdh) {
        if (m_pdh->query)
            PdhCloseQuery(m_pdh->query);
        delete m_pdh;
    }
}
#endif

void BusySources::reset()
{
    m_prevCpu.reset();
    m_prevDiskBytes.reset();
    m_diskClock.invalidate();
#ifdef _WIN32
    // The counter kept collecting while readings were dropped: its next value covers that whole gap, so it is thrown away.
    if (m_pdh)
        m_pdh->discardNext = true;
#endif
}

std::optional<double> BusySources::diskRateMBps(double prevBytes, double bytes, double elapsedSec)
{
    if (!(elapsedSec > 0) || bytes < prevBytes)
        return std::nullopt;
    return (bytes - prevBytes) / elapsedSec / 1e6;
}

BusySample BusySources::sample(const QString &diskMount)
{
    BusySample s;
    if (const auto now = readCpuClock()) {
        if (m_prevCpu) {
            if (const auto pct = otherProgramsPercent(*m_prevCpu, *now))
                s.cpuPercent = *pct;
        }
        m_prevCpu = now;
    } else {
        m_prevCpu.reset();
    }

    if (diskMount.isEmpty()) {
        m_prevDiskBytes.reset();
        m_diskClock.invalidate();
#ifdef _WIN32
        if (m_pdh)
            m_pdh->discardNext = true;  // the counter will have run on without us
#endif
        return s;
    }
#if defined(__linux__)
    if (diskMount != m_diskMount) {
        m_diskMount = diskMount;
        m_prevDiskBytes.reset();
        QFile mi(QStringLiteral("/proc/self/mountinfo"));
        m_device = mi.open(QIODevice::ReadOnly) ? linuxDeviceOfMount(QString::fromUtf8(mi.readAll()), diskMount) : QString();
    }
    QFile ds(QStringLiteral("/proc/diskstats"));
    if (m_device.isEmpty() || !ds.open(QIODevice::ReadOnly))
        return s;
    const auto bytes = linuxDiskBytes(QString::fromUtf8(ds.readAll()), m_device);
    const double elapsed = m_diskClock.isValid() ? double(m_diskClock.nsecsElapsed()) / 1e9 : 0.0;
    if (bytes && m_prevDiskBytes)
        if (const auto rate = diskRateMBps(*m_prevDiskBytes, *bytes, elapsed))
            s.diskMBps = *rate;
    m_prevDiskBytes = bytes;
    m_diskClock.restart();
#elif defined(_WIN32)
    // The logical disk's "Disk Bytes/sec" counter for the chosen drive letter. Rate counters need two
    // collections; the first sample after a change stays -1.
    const QString drive = diskMount.left(2).toUpper();
    if (!m_pdh)
        m_pdh = new Pdh;
    if (m_pdh->drive != drive) {
        if (m_pdh->query)
            PdhCloseQuery(m_pdh->query);
        m_pdh->query = nullptr;
        m_pdh->counter = nullptr;
        m_pdh->drive = drive;
        const QString path = QStringLiteral("\\LogicalDisk(%1)\\Disk Bytes/sec").arg(drive);
        if (PdhOpenQueryW(nullptr, 0, &m_pdh->query) != ERROR_SUCCESS
            || PdhAddEnglishCounterW(m_pdh->query, reinterpret_cast<LPCWSTR>(path.utf16()), 0, &m_pdh->counter) != ERROR_SUCCESS) {
            if (m_pdh->query)
                PdhCloseQuery(m_pdh->query);
            m_pdh->query = nullptr;
            m_pdh->counter = nullptr;
            return s;
        }
        PdhCollectQueryData(m_pdh->query);
        return s;
    }
    if (m_pdh->query && PdhCollectQueryData(m_pdh->query) == ERROR_SUCCESS) {
        if (m_pdh->discardNext) {
            m_pdh->discardNext = false;  // this value spans readings that were dropped: no reading this second
        } else {
            PDH_FMT_COUNTERVALUE v;
            DWORD type = 0;
            if (PdhGetFormattedCounterValue(m_pdh->counter, PDH_FMT_DOUBLE, &type, &v) == ERROR_SUCCESS
                && v.CStatus == PDH_CSTATUS_VALID_DATA)
                s.diskMBps = v.doubleValue / 1e6;
        }
    }
#endif
    return s;
}

} // namespace sb
