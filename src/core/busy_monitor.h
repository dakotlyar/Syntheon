// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/result.h"

#include <QString>
#include <QStringList>
#include <QVariantMap>

#include <deque>
#include <functional>
#include <optional>

namespace sb {

// The busy-PC check (Phase UI design §11). It only warns: nothing here changes a
// measurement, a score or a stored key, and nothing starts or stops another
// program. Plain logic with no timers and no system calls, so it is tested with
// made-up readings; the readers are in app/busy_sources.

// Decided 2026-12-17: the level is 15% of the processor, averaged over
// 10 seconds, and with Storage picked about 100 MB/s moved by other programs on
// the chosen drive counts as busy too. The CPU and GPU result pages use the same
// level for their notes.
inline constexpr double kBusyLevelPercent = 15.0;
inline constexpr double kBusyDiskMBps = 100.0;
inline constexpr int kBusyWindowSeconds = 10;
inline constexpr int kBusyCheckSeconds = 3;      // "Checking…" lasts at most this long
inline constexpr int kBusyGiveUpSeconds = 300;   // Wait stops after 5 minutes

// Two readings of the machine's processor time, all CPUs, in seconds: the time
// every program used (`busy`), the time passed (`total`, all CPUs added up) and
// Syntheon's own share of `busy`.
struct CpuClock {
    double busySec = 0, totalSec = 0, ownSec = 0;
};

// The share of the processor that OTHER programs used between two readings, in
// percent, 0..100: (busy - own) / total. nullopt if time didn't move forward.
std::optional<double> otherProgramsPercent(const CpuClock &before, const CpuClock &after);

// One second's reading. -1 means "couldn't be read".
struct BusySample {
    double cpuPercent = -1;
    double diskMBps = -1;
};

struct BusyReading {
    int seconds = 0;           // readings in the window, up to kBusyWindowSeconds
    bool windowFull = false;
    bool haveCpu = false;
    double cpuPercent = 0;     // average over the window
    bool haveDisk = false;
    double diskMBps = 0;       // average over the window
    // Every single reading of the window is under the level (the disk rule too): what Wait needs. The average can hide a spike.
    bool allQuiet = true;
    bool cpuBusy = false;
    bool diskBusy = false;     // only when the disk rule is on
    bool busy() const { return cpuBusy || diskBusy; }
};

// The last ten one-second readings.
class BusyMonitor
{
public:
    void addSample(const BusySample &s);
    // Readings taken while Syntheon checks the hardware are dropped, and so are
    // the ones from before a run.
    void clear() { m_samples.clear(); }
    // The disk rule applies only when Storage is picked.
    void setDiskRule(bool on) { m_diskRule = on; }
    bool diskRule() const { return m_diskRule; }
    BusyReading reading() const;

private:
    std::deque<BusySample> m_samples;
    bool m_diskRule = false;
};

// What happens when Start is pressed, and while the dialog is up. Times are
// seconds on any steady clock; the caller passes them in.
class BusyGate
{
public:
    enum class State { Idle, Checking, Busy, Waiting, GaveUp };
    enum class Outcome { Nothing, StartNow, Changed };

    explicit BusyGate(BusyMonitor &monitor) : m_monitor(monitor) {}

    State state() const { return m_state; }
    // Start pressed. StartNow: quiet, or the load can't be read (no warning).
    // Changed: the state is now Checking or Busy.
    Outcome press(double nowSec);
    // Once a second while the state is Checking or Waiting, after the sample was added.
    Outcome tick(double nowSec);
    Outcome wait(double nowSec);          // Busy -> Waiting
    Outcome keepWaiting(double nowSec);   // GaveUp -> Waiting, a new 5 minutes
    Outcome runAnyway();                  // -> StartNow, remembers it
    void cancel();

    bool warned() const { return m_warned; }
    bool waited() const { return m_waited; }
    bool ranAnyway() const { return m_ranAnyway; }
    // The reading the dialog showed last (what is recorded with the run).
    const BusyReading &shown() const { return m_shown; }
    void reset();

private:
    Outcome decide();

    BusyMonitor &m_monitor;
    State m_state = State::Idle;
    double m_since = 0;
    bool m_warned = false, m_waited = false, m_ranAnyway = false;
    BusyReading m_shown;
};

// What Results says about a stored run (§11, "What's recorded"). Read from the
// run's own record: the "busy_at_start" key of its system information, and the
// "background.load" metric the CPU, RAM and GPU tests store. Older runs have
// neither and give an empty note.
struct BusyNote {
    bool startedBusy = false;
    int startLoad = 0;              // percent, rounded
    bool startDiskBusy = false;     // the drive rule tripped at the start (Storage picked)
    int startDiskMBps = 0;
    QStringList laterTests;         // names of tests after the first that began busy, in run order
    bool isEmpty() const { return !startedBusy && laterTests.isEmpty(); }
};
using TestNameFn = std::function<QString(const QString &testId)>;
BusyNote busyNoteFor(const RunRecord &run, const TestNameFn &nameOf);
// The same, for QML: {startedBusy, startLoad, laterTests, title, text}; empty map for no note.
QVariantMap busyNoteMap(const RunRecord &run, const TestNameFn &nameOf);

// The run's system data with the "busy_at_start" record added.
QJsonObject withBusyRecord(QJsonObject systemData, const BusyReading &reading, bool warned, bool waited, bool ranAnyway);

} // namespace sb
