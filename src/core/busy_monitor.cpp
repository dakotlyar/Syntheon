// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/busy_monitor.h"

#include <QJsonValue>

#include <algorithm>
#include <cmath>

namespace sb {

std::optional<double> otherProgramsPercent(const CpuClock &before, const CpuClock &after)
{
    const double total = after.totalSec - before.totalSec;
    if (!(total > 0))
        return std::nullopt;
    const double busy = after.busySec - before.busySec;
    const double own = after.ownSec - before.ownSec;
    if (busy < 0)
        return std::nullopt;
    const double others = busy - std::max(0.0, own);
    return std::clamp(100.0 * others / total, 0.0, 100.0);
}

void BusyMonitor::addSample(const BusySample &s)
{
    m_samples.push_back(s);
    while (m_samples.size() > size_t(kBusyWindowSeconds))
        m_samples.pop_front();
}

BusyReading BusyMonitor::reading() const
{
    BusyReading r;
    r.seconds = int(m_samples.size());
    r.windowFull = r.seconds >= kBusyWindowSeconds;
    double cpu = 0, disk = 0;
    int nCpu = 0, nDisk = 0;
    for (const BusySample &s : m_samples) {
        if (s.cpuPercent >= kBusyLevelPercent || (m_diskRule && s.diskMBps >= kBusyDiskMBps))
            r.allQuiet = false;
        if (s.cpuPercent >= 0) {
            cpu += s.cpuPercent;
            ++nCpu;
        }
        if (s.diskMBps >= 0) {
            disk += s.diskMBps;
            ++nDisk;
        }
    }
    if (nCpu > 0) {
        r.haveCpu = true;
        r.cpuPercent = cpu / nCpu;
        r.cpuBusy = r.cpuPercent >= kBusyLevelPercent;
    }
    if (nDisk > 0) {
        r.haveDisk = true;
        r.diskMBps = disk / nDisk;
        r.diskBusy = m_diskRule && r.diskMBps >= kBusyDiskMBps;
    }
    return r;
}

// ---------------------------------------------------------------- the gate

void BusyGate::reset()
{
    m_state = State::Idle;
    m_warned = m_waited = m_ranAnyway = false;
    m_shown = {};
}

BusyGate::Outcome BusyGate::decide()
{
    const BusyReading r = m_monitor.reading();
    m_shown = r;
    // No reading at all (the load can't be read, or nothing was taken yet): no warning.
    if (!r.haveCpu && !r.haveDisk) {
        m_state = State::Idle;
        return Outcome::StartNow;
    }
    if (!r.busy()) {
        m_state = State::Idle;
        return Outcome::StartNow;
    }
    m_state = State::Busy;
    m_warned = true;
    return Outcome::Changed;
}

BusyGate::Outcome BusyGate::press(double nowSec)
{
    reset();
    const BusyReading r = m_monitor.reading();
    if (r.windowFull || (!r.haveCpu && !r.haveDisk && r.seconds > 0))
        return decide();
    // The page has only just opened: look for a few seconds at most.
    m_state = State::Checking;
    m_since = nowSec;
    return Outcome::Changed;
}

BusyGate::Outcome BusyGate::tick(double nowSec)
{
    const BusyReading r = m_monitor.reading();
    m_shown = r;
    switch (m_state) {
    case State::Checking:
        if (r.windowFull || nowSec - m_since >= kBusyCheckSeconds)
            return decide();
        return Outcome::Nothing;
    case State::Waiting:
        // Ends when every reading of a full 10 seconds is under the level (§11), not when their average is: one spike
        // keeps it waiting. It never starts a run on a busy PC.
        if (r.windowFull && r.allQuiet)
            return Outcome::StartNow;
        if (nowSec - m_since >= kBusyGiveUpSeconds) {
            m_state = State::GaveUp;
            return Outcome::Changed;
        }
        return Outcome::Changed;  // the number on the dialog moves
    default:
        return Outcome::Nothing;
    }
}

BusyGate::Outcome BusyGate::wait(double nowSec)
{
    if (m_state != State::Busy)
        return Outcome::Nothing;
    m_state = State::Waiting;
    m_waited = true;
    m_since = nowSec;
    return Outcome::Changed;
}

BusyGate::Outcome BusyGate::keepWaiting(double nowSec)
{
    if (m_state != State::GaveUp)
        return Outcome::Nothing;
    m_state = State::Waiting;
    m_since = nowSec;
    return Outcome::Changed;
}

BusyGate::Outcome BusyGate::runAnyway()
{
    if (m_state != State::Busy && m_state != State::Waiting && m_state != State::GaveUp)
        return Outcome::Nothing;
    m_ranAnyway = true;
    m_shown = m_monitor.reading();
    m_state = State::Idle;
    return Outcome::StartNow;
}

void BusyGate::cancel()
{
    reset();
}

// ---------------------------------------------------------------- the record

namespace {

constexpr const char *kRecordKey = "busy_at_start";

bool isLoadTest(const QString &id)
{
    return id == QLatin1String("cpu") || id == QLatin1String("ram") || id == QLatin1String("gpu");
}

} // namespace

QJsonObject withBusyRecord(QJsonObject systemData, const BusyReading &r, bool warned, bool waited, bool ranAnyway)
{
    QJsonObject rec;
    rec.insert(QStringLiteral("load_percent"), r.haveCpu ? QJsonValue(r.cpuPercent) : QJsonValue());
    rec.insert(QStringLiteral("disk_mbps"), r.haveDisk ? QJsonValue(r.diskMBps) : QJsonValue());
    rec.insert(QStringLiteral("level_percent"), kBusyLevelPercent);
    rec.insert(QStringLiteral("disk_busy"), r.diskBusy);
    rec.insert(QStringLiteral("warned"), warned);
    rec.insert(QStringLiteral("waited"), waited);
    rec.insert(QStringLiteral("ran_anyway"), ranAnyway);
    systemData.insert(QLatin1String(kRecordKey), rec);
    return systemData;
}

BusyNote busyNoteFor(const RunRecord &run, const TestNameFn &nameOf)
{
    BusyNote n;
    // The run's own record, kept with its system information. It holds the load at the moment the run really started and
    // whether the warning was shown. The Results line is only for a start that was busy: that load at or above the level,
    // or the drive rule tripped. A run that Wait started on a PC that had gone quiet was warned about, but wasn't busy.
    const QJsonObject rec = run.system.data.value(QLatin1String(kRecordKey)).toObject();
    if (!rec.isEmpty()) {
        const QJsonValue load = rec.value(QStringLiteral("load_percent"));
        if (load.isDouble())
            n.startLoad = int(std::lround(load.toDouble()));
        const QJsonValue disk = rec.value(QStringLiteral("disk_mbps"));
        if (disk.isDouble())
            n.startDiskMBps = int(std::lround(disk.toDouble()));
        n.startDiskBusy = rec.value(QStringLiteral("disk_busy")).toBool();
        n.startedBusy = (load.isDouble() && load.toDouble() >= kBusyLevelPercent) || n.startDiskBusy;
    }
    // Later tests: the load each of the CPU, RAM and GPU tests measured as it began. The first
    // test's own reading is the start of the run, which the line above already covers.
    for (int i = 1; i < run.tests.size(); ++i) {
        const TestResult &t = run.tests[i];
        if (!isLoadTest(t.testId))
            continue;
        const Metric *m = t.metric(QStringLiteral("background.load"));
        if (m && m->isNumeric() && std::get<double>(m->value) >= kBusyLevelPercent)
            n.laterTests << (nameOf ? nameOf(t.testId) : t.testId);
    }
    return n;
}

QVariantMap busyNoteMap(const RunRecord &run, const TestNameFn &nameOf)
{
    const BusyNote n = busyNoteFor(run, nameOf);
    if (n.isEmpty())
        return {};
    QVariantMap m;
    m.insert(QStringLiteral("startedBusy"), n.startedBusy);
    m.insert(QStringLiteral("startLoad"), n.startLoad);
    m.insert(QStringLiteral("laterTests"), n.laterTests);
    QString title, text;
    if (n.startedBusy) {
        title = n.startLoad >= int(kBusyLevelPercent) || !n.startDiskBusy
            ? QObject::tr("This PC was busy when the run started (%1%)").arg(n.startLoad)
            : QObject::tr("The drive was busy when the run started (%1 MB/s)").arg(n.startDiskMBps);
        text = QObject::tr("Scores may be lower than usual.");
        if (!n.laterTests.isEmpty())
            text += QLatin1Char(' ') + (n.laterTests.size() == 1
                ? QObject::tr("It was also busy when the %1 test started.").arg(n.laterTests.first())
                : QObject::tr("It was also busy when these tests started: %1.").arg(n.laterTests.join(QStringLiteral(", "))));
    } else {
        title = n.laterTests.size() == 1
            ? QObject::tr("The PC was busy when %1 started").arg(n.laterTests.first())
            : QObject::tr("The PC was busy when these tests started: %1").arg(n.laterTests.join(QStringLiteral(", ")));
        text = QObject::tr("Scores may be lower than usual.");
    }
    m.insert(QStringLiteral("title"), title);
    m.insert(QStringLiteral("text"), text);
    return m;
}

} // namespace sb
