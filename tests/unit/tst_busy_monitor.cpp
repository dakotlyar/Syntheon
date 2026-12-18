// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/busy_sources.h"
#include "core/busy_monitor.h"

#include <QTest>

using namespace sb;

namespace {

// Made-up readings: one second each.
void feed(BusyMonitor &m, int seconds, double cpu, double disk = -1)
{
    for (int i = 0; i < seconds; ++i)
        m.addSample({cpu, disk});
}

TestResult withLoad(const QString &id, double load)
{
    TestResult t;
    t.testId = id;
    t.metrics.append({QStringLiteral("background.load"), {}, QStringLiteral("Background load"), load, QStringLiteral("%"),
                      Direction::LowerIsBetter, false});
    return t;
}

} // namespace

class TestBusyMonitor : public QObject
{
    Q_OBJECT

private slots:
    // --- what is measured ---
    void ownTimeIsSubtracted()
    {
        // 10 s on 8 processors = 80 s of time. Busy 20 s, of which Syntheon used 8 s: other programs 12 s = 15%.
        const CpuClock a{100, 1000, 5}, b{120, 1080, 13};
        const auto p = otherProgramsPercent(a, b);
        QVERIFY(p);
        QCOMPARE(*p, 15.0);
        // Syntheon alone: nothing from other programs.
        const CpuClock c{100, 1000, 5}, d{108, 1080, 13};
        QCOMPARE(*otherProgramsPercent(c, d), 0.0);
        // Own time larger than the busy time (reading skew): clamped, never negative.
        const CpuClock e{100, 1000, 5}, f{101, 1080, 13};
        QCOMPARE(*otherProgramsPercent(e, f), 0.0);
        // Time that didn't move, or went back: no reading.
        QVERIFY(!otherProgramsPercent(a, a));
        QVERIFY(!otherProgramsPercent(b, a));
    }

    void windowIsTenSeconds()
    {
        BusyMonitor m;
        feed(m, 10, 100);  // a burst...
        QVERIFY(m.reading().windowFull);
        feed(m, 10, 0);    // ...and ten quiet seconds push it out entirely
        QCOMPARE(m.reading().cpuPercent, 0.0);
        QCOMPARE(m.reading().seconds, 10);
        // Average, not the last reading: nine quiet seconds and one 100% second is 10%.
        BusyMonitor n;
        feed(n, 9, 0);
        feed(n, 1, 100);
        QCOMPARE(n.reading().cpuPercent, 10.0);
        QVERIFY(!n.reading().busy());
    }

    void levelEdges()
    {
        for (const auto &[avg, busy] : {std::pair{14.9, false}, std::pair{15.0, true}, std::pair{15.1, true}, std::pair{0.0, false}}) {
            BusyMonitor m;
            feed(m, 10, avg);
            QCOMPARE(m.reading().busy(), busy);
            QCOMPARE(m.reading().cpuBusy, busy);
        }
        QCOMPARE(kBusyLevelPercent, 15.0);
    }

    void storageDriveRule()
    {
        BusyMonitor m;
        feed(m, 10, 2, 99.9);
        m.setDiskRule(true);
        QVERIFY(!m.reading().busy());
        BusyMonitor n;
        feed(n, 10, 2, 100.0);
        n.setDiskRule(true);
        QVERIFY(n.reading().busy());
        QVERIFY(n.reading().diskBusy);
        QVERIFY(!n.reading().cpuBusy);
        // Storage isn't picked: the drive is not looked at.
        n.setDiskRule(false);
        QVERIFY(!n.reading().busy());
    }

    void unreadableLoadIsNoWarning()
    {
        BusyMonitor m;
        feed(m, 10, -1);
        QVERIFY(!m.reading().haveCpu);
        QVERIFY(!m.reading().busy());
        BusyGate g(m);
        QCOMPARE(g.press(0), BusyGate::Outcome::StartNow);
        QVERIFY(!g.warned());
    }

    void clearDropsReadings()
    {
        BusyMonitor m;
        feed(m, 10, 90);
        m.clear();  // the hardware was being checked
        QCOMPARE(m.reading().seconds, 0);
        QVERIFY(!m.reading().busy());
    }

    // --- the gate ---
    void quietPcStartsAtOnce()
    {
        BusyMonitor m;
        feed(m, 10, 3);
        BusyGate g(m);
        QCOMPARE(g.press(0), BusyGate::Outcome::StartNow);
        QVERIFY(!g.warned());
    }

    void busyPcAsks()
    {
        BusyMonitor m;
        feed(m, 10, 31);
        BusyGate g(m);
        QCOMPARE(g.press(0), BusyGate::Outcome::Changed);
        QCOMPARE(g.state(), BusyGate::State::Busy);
        QVERIFY(g.warned());
        QCOMPARE(int(g.shown().cpuPercent), 31);
    }

    void aFreshPageChecksForThreeSecondsAtMost()
    {
        BusyMonitor m;
        BusyGate g(m);
        QCOMPARE(g.press(0), BusyGate::Outcome::Changed);
        QCOMPARE(g.state(), BusyGate::State::Checking);
        feed(m, 1, 40);
        QCOMPARE(g.tick(1), BusyGate::Outcome::Nothing);
        feed(m, 1, 40);
        QCOMPARE(g.tick(2), BusyGate::Outcome::Nothing);
        feed(m, 1, 40);
        QCOMPARE(g.tick(3), BusyGate::Outcome::Changed);  // decides with the three seconds it has
        QCOMPARE(g.state(), BusyGate::State::Busy);
        // A fresh page on a quiet PC starts after the look.
        BusyMonitor q;
        BusyGate h(q);
        h.press(0);
        feed(q, 3, 1);
        h.tick(1);
        QCOMPARE(h.tick(3), BusyGate::Outcome::StartNow);
    }

    void noReadingAtAllAfterThreeSecondsStarts()
    {
        BusyMonitor m;
        BusyGate g(m);
        g.press(0);
        QCOMPARE(g.tick(3), BusyGate::Outcome::StartNow);
        QVERIFY(!g.warned());
    }

    void waitStartsOnlyAfterAFullQuietWindow()
    {
        BusyMonitor m;
        feed(m, 10, 40);
        BusyGate g(m);
        g.press(0);
        QCOMPARE(g.wait(1), BusyGate::Outcome::Changed);
        QCOMPARE(g.state(), BusyGate::State::Waiting);
        QVERIFY(g.waited());
        // Quiet seconds arrive; the average of the last ten is still over the level until enough have.
        double now = 1;
        BusyGate::Outcome last = BusyGate::Outcome::Nothing;
        int seconds = 0;
        while (last != BusyGate::Outcome::StartNow && seconds < 30) {
            feed(m, 1, 2);
            ++seconds;
            last = g.tick(now += 1);
        }
        QCOMPARE(last, BusyGate::Outcome::StartNow);
        QCOMPARE(seconds, 10);  // every one of ten readings must be quiet; the average dropping under 15% sooner doesn't count
        // Never by itself on a PC that stays busy.
        BusyMonitor busy;
        feed(busy, 10, 40);
        BusyGate h(busy);
        h.press(0);
        h.wait(0);
        for (int t = 1; t < 299; ++t) {
            feed(busy, 1, 40);
            QVERIFY(h.tick(t) != BusyGate::Outcome::StartNow);
        }
    }

    // One spike in the window keeps Wait waiting even though the average is far under the level (§11).
    void oneSpikeKeepsWaitingUntilItLeavesTheWindow()
    {
        BusyMonitor m;
        feed(m, 10, 40);
        BusyGate g(m);
        g.press(0);
        g.wait(0);
        double now = 0;
        feed(m, 9, 2);  // nine quiet seconds and, in the window, the last of the busy ones is gone after a tenth
        feed(m, 1, 20);  // a spike: the average of this window is 3.8%
        QVERIFY(m.reading().cpuPercent < kBusyLevelPercent);
        QVERIFY(!m.reading().allQuiet);
        QVERIFY(g.tick(now += 1) != BusyGate::Outcome::StartNow);
        for (int i = 0; i < 9; ++i) {  // nine more quiet seconds: the spike is still inside the window
            feed(m, 1, 2);
            QVERIFY2(g.tick(now += 1) != BusyGate::Outcome::StartNow, qPrintable(QString::number(i)));
        }
        feed(m, 1, 2);  // the spike has left: ten quiet readings
        QCOMPARE(g.tick(now += 1), BusyGate::Outcome::StartNow);
        // The very first decision (the dialog) still uses the average: a 20% spike in an otherwise quiet window doesn't ask.
        BusyMonitor q;
        feed(q, 9, 2);
        feed(q, 1, 20);
        BusyGate h(q);
        QCOMPARE(h.press(0), BusyGate::Outcome::StartNow);
    }

    void aStalledTickDoesNotInflateTheDiskRate()
    {
        // 300 MB moved over a stalled 3 s tick is 100 MB/s, not 300.
        QCOMPARE(*BusySources::diskRateMBps(0, 300e6, 3.0), 100.0);
        QCOMPARE(*BusySources::diskRateMBps(1e9, 1e9 + 99.9e6, 1.0), 99.9);
        QVERIFY(!BusySources::diskRateMBps(5, 4, 1.0));    // the counter went back
        QVERIFY(!BusySources::diskRateMBps(0, 1e6, 0.0));  // no time passed
        // And the monitor sees the corrected rate: a stalled tick doesn't trip the Storage rule.
        BusyMonitor m;
        m.setDiskRule(true);
        for (int i = 0; i < 10; ++i)
            m.addSample({2, *BusySources::diskRateMBps(0, 250e6, 3.0)});  // 83 MB/s
        QVERIFY(!m.reading().busy());
    }

    void givesUpAfterFiveMinutesAndKeepsWaiting()
    {
        BusyMonitor m;
        feed(m, 10, 28);
        BusyGate g(m);
        g.press(0);
        g.wait(0);
        for (int t = 1; t < kBusyGiveUpSeconds; ++t) {
            feed(m, 1, 28);
            g.tick(t);
            QCOMPARE(g.state(), BusyGate::State::Waiting);
        }
        feed(m, 1, 28);
        g.tick(kBusyGiveUpSeconds);
        QCOMPARE(g.state(), BusyGate::State::GaveUp);
        // Keep waiting: a new five minutes from now.
        QCOMPARE(g.keepWaiting(300), BusyGate::Outcome::Changed);
        QCOMPARE(g.state(), BusyGate::State::Waiting);
        feed(m, 1, 28);
        g.tick(500);
        QCOMPARE(g.state(), BusyGate::State::Waiting);
        feed(m, 1, 28);
        g.tick(600);
        QCOMPARE(g.state(), BusyGate::State::GaveUp);
    }

    void runAnywayStartsAndRemembers()
    {
        for (const BusyGate::State from : {BusyGate::State::Busy, BusyGate::State::Waiting, BusyGate::State::GaveUp}) {
            BusyMonitor m;
            feed(m, 10, 31);
            BusyGate g(m);
            g.press(0);
            if (from != BusyGate::State::Busy)
                g.wait(0);
            if (from == BusyGate::State::GaveUp) {
                feed(m, 1, 31);
                g.tick(kBusyGiveUpSeconds);
            }
            QCOMPARE(g.state(), from);
            QCOMPARE(g.runAnyway(), BusyGate::Outcome::StartNow);
            QVERIFY(g.ranAnyway());
            QVERIFY(g.warned());
        }
    }

    void cancelStartsNothing()
    {
        BusyMonitor m;
        feed(m, 10, 31);
        BusyGate g(m);
        g.press(0);
        g.cancel();
        QCOMPARE(g.state(), BusyGate::State::Idle);
        QVERIFY(!g.warned());
        QCOMPARE(g.runAnyway(), BusyGate::Outcome::Nothing);  // nothing is asking
    }

    void batteryIsNotBusy()
    {
        // Only the load counts; there is no input for power at all, by design (§11 edge table).
        BusyMonitor m;
        feed(m, 10, 2);
        BusyGate g(m);
        QCOMPARE(g.press(0), BusyGate::Outcome::StartNow);
    }

    // --- the record and what Results says ---
    void recordCarriesTheLoad()
    {
        BusyMonitor m;
        feed(m, 10, 31);
        const QJsonObject data = withBusyRecord(QJsonObject{{"os", QJsonObject{{"name", "Made-up OS"}}}}, m.reading(), true, true, false);
        QCOMPARE(data.value("os").toObject().value("name").toString(), QString("Made-up OS"));  // the rest is kept
        const QJsonObject rec = data.value("busy_at_start").toObject();
        QCOMPARE(rec.value("load_percent").toDouble(), 31.0);
        QVERIFY(rec.value("disk_mbps").isNull());
        QCOMPARE(rec.value("level_percent").toDouble(), 15.0);
        QVERIFY(rec.value("warned").toBool());
        QVERIFY(rec.value("waited").toBool());
        QVERIFY(!rec.value("ran_anyway").toBool());
    }

    void resultsLineForTheStartAndLaterTests()
    {
        const auto name = [](const QString &id) { return id.toUpper(); };
        RunRecord run;
        BusyMonitor m;
        feed(m, 10, 31);
        run.system.data = withBusyRecord({}, m.reading(), true, false, true);
        run.tests = {withLoad("cpu", 31), withLoad("ram", 3), withLoad("gpu", 22)};
        const BusyNote n = busyNoteFor(run, name);
        QVERIFY(n.startedBusy);
        QCOMPARE(n.startLoad, 31);
        QCOMPARE(n.laterTests, QStringList{"GPU"});  // RAM was quiet; CPU is the start
        const QVariantMap map = busyNoteMap(run, name);
        QCOMPARE(map.value("title").toString(), QString("This PC was busy when the run started (31%)"));
        QVERIFY(map.value("text").toString().contains("It was also busy when the GPU test started."));
        QVERIFY(!map.value("text").toString().contains("quiet"));  // never claims the PC was quiet
    }

    // A record of a warning that was shown but a start that wasn't busy says nothing; a busy drive says so.
    void theLineNeedsABusyStartNotJustAShownWarning()
    {
        RunRecord run;
        BusyMonitor quiet;
        feed(quiet, 10, 6);
        run.system.data = withBusyRecord({}, quiet.reading(), true, true, false);  // warned, waited, started at 6%
        QVERIFY(!busyNoteFor(run, {}).startedBusy);
        QVERIFY(busyNoteMap(run, {}).isEmpty());
        BusyMonitor disk;
        disk.setDiskRule(true);
        feed(disk, 10, 3, 140);
        run.system.data = withBusyRecord({}, disk.reading(), true, false, true);
        const BusyNote n = busyNoteFor(run, {});
        QVERIFY(n.startedBusy);
        QVERIFY(n.startDiskBusy);
        QVERIFY(busyNoteMap(run, {}).value("title").toString().contains("drive was busy"));
        // Exactly at the level counts.
        BusyMonitor edge;
        feed(edge, 10, 15);
        run.system.data = withBusyRecord({}, edge.reading(), false, false, false);
        QVERIFY(busyNoteFor(run, {}).startedBusy);
    }

    void laterTestsAloneAndOlderRuns()
    {
        const auto name = [](const QString &id) { return id.toUpper(); };
        RunRecord run;  // no record: an older run, or a start with nothing to read
        run.tests = {withLoad("cpu", 4), withLoad("ram", 17.5)};
        QVERIFY(!busyNoteFor(run, name).startedBusy);
        QCOMPARE(busyNoteFor(run, name).laterTests, QStringList{"RAM"});
        QCOMPARE(busyNoteMap(run, name).value("title").toString(), QString("The PC was busy when RAM started"));
        run.tests = {withLoad("cpu", 4), withLoad("ram", 14.9), withLoad("storage", 90)};  // Storage stores no load
        QVERIFY(busyNoteMap(run, name).isEmpty());
        RunRecord empty;
        QVERIFY(busyNoteMap(empty, name).isEmpty());
    }

    // --- the readers ---
    void linuxDeviceOfAMount()
    {
        const QString info = "36 1 259:2 / / rw,relatime shared:1 - ext4 /dev/null rw\n"
                             "40 36 0:30 / /mnt/net rw - nfs4 host:/share rw\n";
        QCOMPARE(BusySources::linuxDeviceOfMount(info, "/"), QString("null"));  // /dev/null stands in for a real device node
        QCOMPARE(BusySources::linuxDeviceOfMount(info, "/mnt/net"), QString());  // not a device
        QCOMPARE(BusySources::linuxDeviceOfMount(info, "/nowhere"), QString());
        QCOMPARE(BusySources::linuxDeviceOfMount("garbage\n", "/"), QString());
    }

    void linuxDiskBytes()
    {
        const QString stats = "   8       0 sda 100 0 2000 5 50 0 1000 7 0 0 0\n"
                              " 259       1 nvme0n1p1 10 0 8 1 10 0 16 1 0 0 0\n";
        QCOMPARE(*BusySources::linuxDiskBytes(stats, "sda"), (2000 + 1000) * 512.0);
        QCOMPARE(*BusySources::linuxDiskBytes(stats, "nvme0n1p1"), (8 + 16) * 512.0);
        QVERIFY(!BusySources::linuxDiskBytes(stats, "sdb"));
        QVERIFY(!BusySources::linuxDiskBytes(stats, QString()));
    }

    void thisMachineGivesAnOwnTimeReading()
    {
        const auto c = BusySources::readCpuClock();
        if (!c)
            QSKIP("no processor times on this platform");
        QVERIFY(c->totalSec > 0);
        QVERIFY(c->ownSec >= 0);
        BusySources src;
        const BusySample first = src.sample({});
        QCOMPARE(first.cpuPercent, -1.0);  // nothing to subtract from yet
        QCOMPARE(first.diskMBps, -1.0);
    }
};

QTEST_APPLESS_MAIN(TestBusyMonitor)
#include "tst_busy_monitor.moc"
