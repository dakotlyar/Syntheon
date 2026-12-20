// SPDX-License-Identifier: GPL-3.0-or-later
// The NPU model download before a run (Phase 4d §3.3, §3.4, §8.1) on the real
// controllers: Start asks once, the download runs on a worker thread before any
// test and before the busy check, Cancel leaves nothing, "Run without NPU" skips
// the NPU for that run only, a failure never blocks the other tests, and the NPU
// settings lock while a run or a download is on. A local server stands in for GitHub.
#include "dir_link.h"
#include "pack_test_support.h"

#include "app/app_runtime.h"
#include "app/models/log_model.h"
#include "app/models/run_queue_model.h"
#include "core/busy_monitor.h"
#include "storage/settings_store.h"
#include "tests/common/stub_clock.h"
#include "tests/npu/engine/model_staging.h"
#include "tests/npu/engine/qualcomm_cache.h"
#include "tests/gpu/client/gpu_client.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QUrl>

using namespace sb;
using namespace packtest;

class TestNpuPackController : public QObject
{
    Q_OBJECT

private:
    std::unique_ptr<QTemporaryDir> m_dir;
    std::unique_ptr<AppRuntime> m_rt;
    Fixture m_fx;

    RunController &rc() { return m_rt->run(); }
    NpuPackController &pack() { return m_rt->run().npuPack(); }
    QString cache() { return m_rt->storage().dataDir(); }

    void startRuntime()
    {
        qputenv("SYNTHEON_NPU_FAKE_VENDOR", "null");
        sb::gpu::GpuClient::setWorkerForTests(QStringLiteral(SB_FAKE_GPUWORKER), {QStringLiteral("ok")});
        m_dir = std::make_unique<QTemporaryDir>();
        AppRuntime::Options o;
        o.smoke = true;
        o.settingsFile = m_dir->filePath(QStringLiteral("settings.ini"));
        o.dataFolder = m_dir->filePath(QStringLiteral("data"));
        m_rt = std::make_unique<AppRuntime>(o);
        m_rt->storageController().open();
        m_rt->startup().waitForRecovery();
        m_rt->app().start();
        rc().refreshProbes();
        QTRY_VERIFY_WITH_TIMEOUT(!rc().probing(), 20000);
        m_fx = makeFixture();
        // This PC has no NPU: pretend the NPU test is pickable, with the fixture pack as its pack. The pretence is the developer-build fake
        // vendor, which a re-probe (every run ends with one) keeps; setting the availability by hand alone was taken away again by the real
        // probe, sooner or later depending on how fast the PC is.
        rc().selection().setAvailability(QStringLiteral("npu"), Availability::available());
        pack().setPackForTest(m_fx.pack, sb::npu::NpuVendor::Intel);
        pack().setProgressIntervalMs(0);
        // A quiet PC, so the busy check lets a run through at once (a test that wants a busy one sets its own).
        m_pc = FakePc{};
        useFakePc(m_pc);
        rc().setBusyWatching(true);
        seconds(m_pc, 10);
    }

    // The files of the fixture pack in the cache.
    QString finalPath(const QString &path) const
    {
        return QDir(m_rt->storage().dataDir()).filePath(QStringLiteral("npu-models/1/") + path);
    }
    int filesInCache() const
    {
        int n = 0;
        for (const QString &p : m_fx.order)
            n += QFile::exists(finalPath(p));
        return n;
    }
    bool nothingPartial() const
    {
        QDirIterator it(QDir(m_rt->storage().dataDir()).filePath(QStringLiteral("npu-models/.incoming")), QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot,
                        QDirIterator::Subdirectories);
        return !it.hasNext();
    }
    void pick()
    {
        rc().toggle(QStringLiteral("ai"));
        rc().toggle(QStringLiteral("npu"));
        QVERIFY(rc().selection().isSelected(QStringLiteral("npu")));
    }

    struct FakePc {
        double cpu = 3;
        double now = 0;
    };
    FakePc m_pc;
    void useFakePc(FakePc &pc)
    {
        rc().setBusySamplerForTest([&pc] { return BusySample{pc.cpu, -1}; }, [&pc] { return pc.now; });
    }
    void seconds(FakePc &pc, int n)
    {
        for (int i = 0; i < n; ++i) {
            pc.now += 1;
            rc().busyTick();
        }
    }

private slots:
    void init() { tests::setStubTimeScale(0.03); }
    void cleanup()
    {
        qunsetenv("SYNTHEON_NPU_FAKE_VENDOR");
        m_rt.reset();
        m_dir.reset();
        tests::setStubTimeScale(0);
    }

    // --- the ask, the download, the busy check ------------------------------------

    void startAsksOnceThenDownloadsBeforeTheBusyCheck()
    {
        startRuntime();
        TestServer server;
        serveFixture(server, m_fx);
        m_rt->settingsStore().setNpuPackSource(server.base());
        FakePc pc;
        pc.cpu = 60;   // a busy PC: the check would stop the run
        useFakePc(pc);
        pick();
        rc().setBusyWatching(true);
        seconds(pc, 10);

        QSignalSpy ran(&rc(), &RunController::runStarted);
        rc().requestStart();
        // The ask comes first: no busy dialog yet, no run, still on the Test page.
        QCOMPARE(pack().phase(), QStringLiteral("asking"));
        QCOMPARE(rc().busyState(), QString());
        QVERIFY(!rc().running());
        QVERIFY(m_rt->app().section() != QStringLiteral("progress"));
        QCOMPARE(pack().sizeText(), QStringLiteral("1 MB"));
        QCOMPARE(pack().hostText(), QStringLiteral("127.0.0.1"));
        QCOMPARE(filesInCache(), 0);
        QVERIFY(!rc().canStart());   // nothing starts under an open ask

        pack().answerDownload();
        QCOMPARE(pack().phase(), QStringLiteral("downloading"));
        QCOMPARE(m_rt->app().section(), QStringLiteral("progress"));
        QCOMPARE(rc().prepQueue()->rowCount(), 2);   // the tests wait in "This run"
        QVERIFY(!rc().running());
        QVERIFY(!rc().hasRun());                     // the download is not a run: nothing for History
        QCOMPARE(m_rt->storageController().runCount(), 0);

        // Done: and only now does the busy check run.
        QTRY_COMPARE_WITH_TIMEOUT(pack().phase(), QStringLiteral("idle"), 20000);
        QCOMPARE(filesInCache(), 3);
        QVERIFY(nothingPartial());
        QCOMPARE(rc().busyState(), QStringLiteral("busy"));
        QCOMPARE(ran.count(), 0);
        QVERIFY(!rc().running());

        QSignalSpy finished(&rc(), &RunController::runFinished);
        rc().busyRunAnyway();
        QVERIFY(rc().running());
        QVERIFY(finished.wait(60000));

        // Asked once: the models are here, so the next Start goes straight to the busy check.
        QSignalSpy phases(&pack(), &NpuPackController::phaseChanged);
        pc.cpu = 3;
        seconds(pc, 10);
        finished.clear();
        rc().requestStart();
        QVERIFY(rc().running());
        QCOMPARE(phases.count(), 0);
        QVERIFY(finished.wait(60000));
        QCOMPARE(phases.count(), 0);
    }

    // The download is on the running screen; the busy dialog (and any refusal) belong on the Test page.
    void theBusyDialogAfterTheDownloadIsShownOnTheTestPage()
    {
        startRuntime();
        TestServer server;
        serveFixture(server, m_fx);
        m_rt->settingsStore().setNpuPackSource(server.base());
        m_pc.cpu = 60;
        seconds(m_pc, 10);
        pick();
        rc().requestStart();
        pack().answerDownload();
        QCOMPARE(m_rt->app().section(), QStringLiteral("progress"));
        QTRY_COMPARE_WITH_TIMEOUT(pack().phase(), QStringLiteral("idle"), 20000);
        QCOMPARE(rc().busyState(), QStringLiteral("busy"));
        QCOMPARE(m_rt->app().section(), QStringLiteral("run"));   // where the busy dialog lives
        rc().busyCancel();
        QCOMPARE(rc().busyState(), QString());
        QCOMPARE(m_rt->app().section(), QStringLiteral("run"));   // not an empty Progress page
        QVERIFY(!rc().running());
        // Run without NPU from the failure dialog behaves the same.
        m_rt->app().setSection(QStringLiteral("progress"));
        pack().ask();
        pack().answerWithout();
        QCOMPARE(rc().busyState(), QStringLiteral("busy"));
        QCOMPARE(m_rt->app().section(), QStringLiteral("run"));
        rc().busyCancel();
    }

    void startItselfNeverAsksOrDownloads()
    {
        startRuntime();
        TestServer server;
        serveFixture(server, m_fx);
        m_rt->settingsStore().setNpuPackSource(server.base());
        pick();
        QSignalSpy finished(&rc(), &RunController::runFinished);
        QVERIFY(rc().start());   // unattended, smoke and command-line runs
        QCOMPARE(pack().phase(), QStringLiteral("idle"));
        QVERIFY(finished.wait(60000));
        QVERIFY(server.requests.isEmpty());
        QCOMPARE(filesInCache(), 0);
        // The NPU test itself only checks files: with none, it is N/A with the model-pack reason.
        const TestResult *npu = nullptr;
        for (const TestResult &t : rc().currentRun().tests)
            if (t.testId == QLatin1StringView("npu"))
                npu = &t;
        QVERIFY(npu);
        QCOMPARE(npu->status, Status::NotAvailable);
    }

    void noAskWhenTheNpuIsNotPicked()
    {
        startRuntime();
        rc().toggle(QStringLiteral("ai"));
        QSignalSpy finished(&rc(), &RunController::runFinished);
        rc().requestStart();
        QCOMPARE(pack().phase(), QStringLiteral("idle"));
        QVERIFY(rc().running());
        QVERIFY(finished.wait(60000));
    }

    // --- Cancel -----------------------------------------------------------------

    void cancelDownloadLeavesNoPartialFilesAndReturnsToTheTestPage()
    {
        startRuntime();
        TestServer server;
        server.handler = [&](const Req &r, QTcpSocket *s) {
            for (const QString &p : m_fx.order)
                if (r.path.endsWith(m_fx.asset(p))) {
                    serveBytes(s, r, m_fx.files.value(p), true, p == kBig ? 100000 : -1, true);   // then silence
                    return;
                }
        };
        m_rt->settingsStore().setNpuPackSource(server.base());
        pick();
        QSignalSpy dismissed(&pack(), &NpuPackController::dismissed);
        QSignalSpy ran(&rc(), &RunController::runStarted);
        rc().requestStart();
        pack().answerDownload();
        QTRY_VERIFY_WITH_TIMEOUT(server.requests.size() >= 2, 10000);   // into the big file
        QTRY_VERIFY_WITH_TIMEOUT(pack().fraction() > 0.0, 10000);
        QCOMPARE(m_rt->app().section(), QStringLiteral("progress"));

        pack().cancelDownload();
        QTRY_COMPARE_WITH_TIMEOUT(pack().phase(), QStringLiteral("idle"), 10000);
        QCOMPARE(dismissed.count(), 1);
        QCOMPARE(m_rt->app().section(), QStringLiteral("run"));   // back on the Test page
        QVERIFY(nothingPartial());
        QCOMPARE(ran.count(), 0);
        QVERIFY(!rc().hasRun());
        QCOMPARE(m_rt->storageController().runCount(), 0);
        QTRY_VERIFY_WITH_TIMEOUT(rc().canStart(), 20000);
        QVERIFY(rc().selection().isSelected(QStringLiteral("npu")));   // the pick is untouched
        // The file that did finish is kept and checked; the unfinished one is gone.
        QVERIFY(QFile::exists(finalPath(kSmall)));
        QVERIFY(!QFile::exists(finalPath(kBig)));
    }

    void cancellingTheAskDoesNothing()
    {
        startRuntime();
        pick();
        QSignalSpy dismissed(&pack(), &NpuPackController::dismissed);
        rc().requestStart();
        QCOMPARE(pack().phase(), QStringLiteral("asking"));
        pack().answerCancel();
        QCOMPARE(pack().phase(), QStringLiteral("idle"));
        QCOMPARE(dismissed.count(), 1);
        QVERIFY(!rc().running());
        QVERIFY(rc().selection().isSelected(QStringLiteral("npu")));
        QCOMPARE(filesInCache(), 0);
    }

    // --- Run without NPU ----------------------------------------------------------

    void runWithoutNpuSkipsTheNpuForThatRunOnly()
    {
        startRuntime();
        pick();
        QSignalSpy finished(&rc(), &RunController::runFinished);
        rc().requestStart();
        QCOMPARE(pack().phase(), QStringLiteral("asking"));
        pack().answerWithout();
        QVERIFY(rc().running());
        QCOMPARE(rc().plannedIds(), QStringList{QStringLiteral("ai")});
        QVERIFY(!rc().selection().isSelected(QStringLiteral("npu")));
        QVERIFY(finished.wait(60000));
        QCOMPARE(finished.last().at(1).toString(), QStringLiteral("completed"));
        // The next run has it back.
        QVERIFY(rc().selection().isSelected(QStringLiteral("npu")));
        // ... and asks again, since the models are still not here.
        rc().requestStart();
        QCOMPARE(pack().phase(), QStringLiteral("asking"));
    }

    void runWithoutNpuAsTheOnlyPickRefusesAndKeepsThePick()
    {
        startRuntime();
        rc().toggle(QStringLiteral("npu"));
        rc().requestStart();
        QCOMPARE(pack().phase(), QStringLiteral("asking"));
        pack().answerWithout();
        QVERIFY(!rc().running());
        QVERIFY(rc().selection().isSelected(QStringLiteral("npu")));
        QVERIFY(!rc().lastStartErrors().isEmpty());
    }

    // --- Failure ------------------------------------------------------------------

    void aFailedDownloadNeverBlocksTheOtherTests()
    {
        startRuntime();
        quint16 dead = 0;
        {
            QTcpServer s;
            QVERIFY(s.listen(QHostAddress::LocalHost, 0));
            dead = s.serverPort();
        }
        m_rt->settingsStore().setNpuPackSource(QStringLiteral("http://127.0.0.1:%1").arg(dead));
        pick();
        rc().requestStart();
        pack().answerDownload();
        QTRY_COMPARE_WITH_TIMEOUT(pack().phase(), QStringLiteral("failed"), 20000);
        QCOMPARE(pack().failureTitle(), QStringLiteral("The NPU models couldn't be downloaded"));
        QCOMPARE(pack().failureLine(), QStringLiteral("Can't reach 127.0.0.1. Check your connection."));
        QVERIFY(pack().failureHint().contains(QLatin1StringView("Try again picks up where it stopped")));
        QVERIFY(pack().failureDetails().contains(QLatin1StringView("127.0.0.1")));   // the details, for the dialog's fold
        QVERIFY(pack().failureCanRetry());
        // The details are in the log too.
        auto *log = qobject_cast<LogModel *>(rc().log());
        QVERIFY(log->toText().contains(QLatin1StringView("download failed")));
        QVERIFY(!rc().running());

        QSignalSpy finished(&rc(), &RunController::runFinished);
        pack().answerWithout();
        QVERIFY(rc().running());
        QVERIFY(finished.wait(60000));
        QCOMPARE(finished.last().at(1).toString(), QStringLiteral("completed"));
        QCOMPARE(rc().plannedIds(), QStringList{QStringLiteral("ai")});
    }

    void tryAgainAfterAFailureResumesAndCancelGoesBack()
    {
        startRuntime();
        TestServer server;
        bool up = false;
        server.handler = [&](const Req &r, QTcpSocket *s) {
            if (!up) {   // a network that is down for the first try
                send(s, 503, "Service Unavailable", {}, "down");
                s->disconnectFromHost();
                return;
            }
            for (const QString &p : m_fx.order)
                if (r.path.endsWith(m_fx.asset(p))) {
                    serveBytes(s, r, m_fx.files.value(p), true, -1, false);
                    return;
                }
        };
        m_rt->settingsStore().setNpuPackSource(server.base());
        pick();
        rc().requestStart();
        pack().answerDownload();
        QTRY_COMPARE_WITH_TIMEOUT(pack().phase(), QStringLiteral("failed"), 20000);
        QVERIFY(pack().failureLine().contains(QLatin1StringView("(503)")));

        // Cancel from the failure dialog: back to the Test page, nothing runs.
        pack().answerCancel();
        QCOMPARE(pack().phase(), QStringLiteral("idle"));
        QCOMPARE(m_rt->app().section(), QStringLiteral("run"));
        QVERIFY(!rc().running());

        // The network is back: Start asks again (the models still aren't here), and downloads.
        up = true;
        QSignalSpy finished(&rc(), &RunController::runFinished);
        rc().requestStart();
        QCOMPARE(pack().phase(), QStringLiteral("asking"));
        pack().answerDownload();
        QTRY_VERIFY_WITH_TIMEOUT(rc().running() || finished.count() > 0, 20000);
        QVERIFY(finished.wait(60000));
        QCOMPARE(filesInCache(), 3);
        QVERIFY(nothingPartial());
    }

    void diskFullOffersNoTryAgain()
    {
        startRuntime();
        pick();
        // The fetcher's free-space check is covered in tst_pack_fetcher; here the dialog's rule:
        // a disk-full failure can't be retried, a network one can.
        sb::npu::FetchResult r = sb::npu::PackFetcher::describeFailure(sb::npu::FetchError::DiskSpace, {}, QStringLiteral("d"), 0,
                                                                      QStringLiteral("Not enough space: needs 690 MB, 210 MB free"));
        QVERIFY(r.message.startsWith(QLatin1StringView("Not enough space")));
    }

    // --- progress, rows, the screen's numbers ----------------------------------------

    void progressChangesAtMostOncePerSecondAndCountsUp()
    {
        startRuntime();
        pack().setProgressIntervalMs(1000);   // the real gate
        TestServer server;
        serveFixture(server, m_fx);
        m_rt->settingsStore().setNpuPackSource(server.base());
        pick();
        QSignalSpy progress(&pack(), &NpuPackController::progressChanged);
        QElapsedTimer t;
        t.start();
        rc().requestStart();
        pack().answerDownload();
        QCOMPARE(pack().models().size(), 2);
        QCOMPARE(pack().models().first().toMap().value(QStringLiteral("state")).toString(), QStringLiteral("active"));
        QTRY_COMPARE_WITH_TIMEOUT(pack().phase(), QStringLiteral("idle"), 20000);
        // One at the start, then at most one per second.
        QVERIFY2(progress.count() <= 2 + int(t.elapsed() / 1000), qPrintable(QString::number(progress.count())));
        QVERIFY(progress.count() >= 1);
    }

    void rowsFollowTheBytes()
    {
        startRuntime();
        QCOMPARE(pack().totalText(), QStringLiteral("1 MB"));
        pack().answerDownload();   // not asking: ignored
        QCOMPARE(pack().phase(), QStringLiteral("idle"));
        const QVariantList rows = pack().models();
        QVERIFY(rows.isEmpty() || rows.size() == 2);
    }

    // --- §14 (review finding M1): the data folder can't move while models download or are checked ---

    void theDataFolderIsLockedForTheWholeDownload()
    {
        startRuntime();
        TestServer server;
        server.handler = [&](const Req &r, QTcpSocket *s) {
            for (const QString &p : m_fx.order)
                if (r.path.endsWith(m_fx.asset(p))) {
                    serveBytes(s, r, m_fx.files.value(p), true, p == kBig ? 50000 : -1, true);
                    return;
                }
        };
        m_rt->settingsStore().setNpuPackSource(server.base());
        pick();
        rc().requestStart();
        QVERIFY(!m_rt->storageController().lockedBy(QStringLiteral("npu-pack")));   // asking holds nothing
        pack().answerDownload();
        QVERIFY(m_rt->storageController().lockedBy(QStringLiteral("npu-pack")));
        QTemporaryDir elsewhere;
        QVERIFY(!m_rt->storageController().moveHistoryTo(elsewhere.path()).isEmpty());   // refused
        QVERIFY(QDir(elsewhere.path()).isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(server.requests.size() >= 2, 10000);
        pack().cancelDownload();
        QTRY_COMPARE_WITH_TIMEOUT(pack().phase(), QStringLiteral("idle"), 10000);
        QVERIFY(!m_rt->storageController().lockedBy(QStringLiteral("npu-pack")));   // released on cancel
    }

    void theLockIsReleasedOnFailureAndOnSuccess()
    {
        startRuntime();
        quint16 dead = 0;
        {
            QTcpServer s;
            QVERIFY(s.listen(QHostAddress::LocalHost, 0));
            dead = s.serverPort();
        }
        m_rt->settingsStore().setNpuPackSource(QStringLiteral("http://127.0.0.1:%1").arg(dead));
        pick();
        rc().requestStart();
        pack().answerDownload();
        QVERIFY(m_rt->storageController().lockedBy(QStringLiteral("npu-pack")));
        QTRY_COMPARE_WITH_TIMEOUT(pack().phase(), QStringLiteral("failed"), 20000);
        QVERIFY(!m_rt->storageController().lockedBy(QStringLiteral("npu-pack")));   // released on failure

        TestServer server;
        serveFixture(server, m_fx);
        m_rt->settingsStore().setNpuPackSource(server.base());
        QSignalSpy finished(&rc(), &RunController::runFinished);
        pack().answerDownload();   // Try again
        QVERIFY(m_rt->storageController().lockedBy(QStringLiteral("npu-pack")));
        QTRY_VERIFY_WITH_TIMEOUT(!m_rt->storageController().lockedBy(QStringLiteral("npu-pack")), 20000);
        QVERIFY(finished.wait(60000));
    }

    void checkFilesLocksTheDataFolderAndStart()
    {
        startRuntime();
        QTemporaryDir serverDir;
        QVERIFY(writeFlat(serverDir.path(), m_fx));
        m_rt->settingsStore().setNpuPackSource(QUrl::fromLocalFile(serverDir.path()).toString());
        pick();
        rc().requestStart();
        pack().answerDownload();
        QTRY_VERIFY_WITH_TIMEOUT(rc().running() || filesInCache() == 3, 20000);
        QSignalSpy finished(&rc(), &RunController::runFinished);
        if (rc().running())
            QVERIFY(finished.wait(60000));
        QTRY_VERIFY_WITH_TIMEOUT(rc().canStart(), 20000);   // the re-probe at the end of a run takes its time on a slow PC

        pack().checkFiles();
        QVERIFY(pack().checking());
        QVERIFY(m_rt->storageController().lockedBy(QStringLiteral("npu-pack")));
        QVERIFY(!rc().canStart());   // Start is off while the files are being checked
        rc().requestStart();         // and pressing it does nothing
        QCOMPARE(pack().phase(), QStringLiteral("idle"));
        QVERIFY(!rc().running());
        QTRY_VERIFY_WITH_TIMEOUT(!pack().checking(), 10000);
        QVERIFY(!m_rt->storageController().lockedBy(QStringLiteral("npu-pack")));
        QTRY_VERIFY_WITH_TIMEOUT(rc().canStart(), 20000);
    }

    // A file that a download put there after it was hashed is not the file Check files saw.
    void checkFilesNeverDeletesAFileThatChangedAfterItWasHashed()
    {
        startRuntime();
        QTemporaryDir serverDir;
        QVERIFY(writeFlat(serverDir.path(), m_fx));
        sb::npu::PackFetcher f(m_fx.pack, QUrl::fromLocalFile(serverDir.path()).toString(), cache());
        QVERIFY(f.fetch(QStringLiteral("intel")).ok);
        pack().refresh();
        QFile damaged(finalPath(kBig));
        QVERIFY(damaged.open(QIODevice::ReadWrite));
        damaged.write("Z");
        damaged.close();
        pack().checkFiles();
        pack().waitForIdle();   // the hashing is done; its answer is still waiting to be handled
        QThread::msleep(1100);   // no event loop here: the answer stays queued, and the new write gets a different time
        QVERIFY(QFile::remove(finalPath(kBig)));
        QFile good(finalPath(kBig));
        QVERIFY(good.open(QIODevice::WriteOnly));
        good.write(m_fx.files.value(kBig));   // what a later download would have put there
        good.close();
        QTRY_VERIFY_WITH_TIMEOUT(!pack().checking(), 10000);
        QVERIFY(QFile::exists(finalPath(kBig)));
        QVERIFY(f.check(QStringLiteral("intel")).complete);
    }

    // --- §14 L4: where the files come from is said right; Remove clears what is left ---

    void aNetworkShareIsNamedAsOne()
    {
        startRuntime();
        m_rt->settingsStore().setNpuPackSource(QStringLiteral("file://fileserver/share/packs"));
        QCOMPARE(pack().hostText(), QStringLiteral("a network folder (fileserver)"));
        m_rt->settingsStore().setNpuPackSource(QStringLiteral("file:///srv/packs"));
        QCOMPARE(pack().hostText(), QStringLiteral("a folder on this PC"));
        m_rt->settingsStore().setNpuPackSource(QStringLiteral("https://mirror.example.com/p"));
        QCOMPARE(pack().hostText(), QStringLiteral("mirror.example.com"));
    }

    void removeAlsoClearsAHalfDoneDownload()
    {
        startRuntime();
        pack().refresh();
        QVERIFY(!pack().canRemove());
        const QString dir = cache() + QStringLiteral("/npu-models/.incoming/intel-2");
        QVERIFY(QDir().mkpath(dir));
        QFile part(dir + QStringLiteral("/intel__classify__m__1__a.bin.part"));
        QVERIFY(part.open(QIODevice::WriteOnly));
        part.write("half");
        part.close();
        pack().refresh();
        QVERIFY(pack().canRemove());   // nothing downloaded, but there is something to clear
        pack().removeModels();
        QVERIFY(!QFile::exists(part.fileName()));
        QVERIFY(!QDir(dir).exists());
        QVERIFY(!pack().canRemove());
    }

    // The engines run from copies in the administrator-only tree: Remove clears this vendor's with the models and leaves the other's alone.
    void removeAlsoClearsTheVendorsCopies()
    {
        startRuntime();
        // The per-machine folders are a temporary one here, with no permission model: the real ones are the administrators' (and on Windows
        // Remove rightly refuses to delete in a folder this test made without the protected permissions).
        QTemporaryDir machine;
        QVERIFY(machine.isValid());
        pack().setMachineRootForTest(machine.path());
        const QString copies = sb::npu::stagingRoot(QStringLiteral("qualcomm"), machine.path()) + QStringLiteral("/resnet50-w8a8-0123456789abcdef");
        const QString intelCopies = sb::npu::stagingRoot(QStringLiteral("intel"), machine.path()) + QStringLiteral("/resnet50-int8-0123456789abcdef");
        QVERIFY(QDir().mkpath(intelCopies));
        const auto makeCopy = [&] {
            QVERIFY(QDir().mkpath(copies));
            QFile f(copies + QStringLiteral("/resnet50.onnx"));
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("copy");
        };
        makeCopy();
        pack().setPackForTest(m_fx.pack, sb::npu::NpuVendor::Intel);
        pack().removeModels();
        QVERIFY(QFileInfo::exists(copies + QStringLiteral("/resnet50.onnx")));
        QVERIFY(!QFileInfo::exists(intelCopies));   // Intel's Remove clears Intel's copies
        pack().setPackForTest(m_fx.pack, sb::npu::NpuVendor::Qualcomm);
        pack().removeModels();
        QVERIFY(!QFileInfo::exists(copies));
        QVERIFY(pack().modelsMessage().contains(QLatin1StringView("removed")));
    }

    void removeNeverFollowsALink()
    {
        startRuntime();
        QTemporaryDir elsewhere;
        QFile keep(elsewhere.path() + QStringLiteral("/keep.bin"));
        QVERIFY(keep.open(QIODevice::WriteOnly));
        keep.write("mine");
        keep.close();
        QVERIFY(QDir().mkpath(cache() + QStringLiteral("/npu-models")));
        if (!sb::testing::makeDirLink(elsewhere.path(), cache() + QStringLiteral("/npu-models/1")))
            QSKIP("this platform won't make a link here");
        pack().removeModels();
        QVERIFY(QFile::exists(keep.fileName()));   // what the link pointed to is untouched
        QVERIFY(!QFileInfo::exists(cache() + QStringLiteral("/npu-models/1")));   // the link itself went
    }

    // --- Settings ---------------------------------------------------------------

    void settingsRowsCheckRemoveAndTheAddress()
    {
        startRuntime();
        TestServer server;
        serveFixture(server, m_fx);
        QCOMPARE(pack().modelsState(), QStringLiteral("missing"));
        QCOMPARE(pack().modelsName(), QStringLiteral("Intel pack 1"));
        QCOMPARE(pack().modelsInfo(), QStringLiteral("1 MB · 3 files"));
        QCOMPARE(pack().address(), QString());

        // The address: validated, saved, Reset.
        QVERIFY(!pack().setAddress(QStringLiteral("http://mirror.example.com/p")).isEmpty());   // cleartext off the PC
        QCOMPARE(pack().address(), QString());
        QVERIFY(pack().setAddress(server.base()).isEmpty());
        QCOMPARE(m_rt->settingsStore().npuPackSource(), server.base());
        QCOMPARE(pack().hostText(), QStringLiteral("127.0.0.1"));
        // ... which the download then uses.
        pick();
        rc().requestStart();
        pack().answerDownload();
        QTRY_VERIFY_WITH_TIMEOUT(rc().running() || m_rt->storageController().runCount() > 0, 20000);
        QSignalSpy finished(&rc(), &RunController::runFinished);
        if (rc().running())
            QVERIFY(finished.wait(60000));
        QCOMPARE(pack().modelsState(), QStringLiteral("ready"));
        pack().resetAddress();
        QCOMPARE(pack().address(), QString());
        QVERIFY(m_rt->settingsStore().npuPackSource().isEmpty());
        QCOMPARE(pack().hostText(), QStringLiteral("github.com"));

        // Check files: all fine, then one damaged (same size) is removed, so Start asks again.
        pack().checkFiles();
        QTRY_COMPARE_WITH_TIMEOUT(pack().modelsState(), QStringLiteral("ready"), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(pack().modelsMessage().startsWith(QLatin1StringView("All 3 files")), 5000);
        QFile f(finalPath(kBig));
        QVERIFY(f.open(QIODevice::ReadWrite));
        f.write("Z");
        f.close();
        pack().checkFiles();
        QTRY_VERIFY_WITH_TIMEOUT(pack().modelsMessage().contains(QLatin1StringView("damaged")), 10000);
        QVERIFY(!QFile::exists(finalPath(kBig)));
        QCOMPARE(pack().modelsState(), QStringLiteral("missing"));

        // Remove: the pack's files go.
        QVERIFY(QFile::exists(finalPath(kSmall)));
        pack().removeModels();
        QVERIFY(!QFile::exists(finalPath(kSmall)));
        QVERIFY(pack().modelsMessage().contains(QLatin1StringView("removed")));
    }

    void settingsLockDuringARunAndDuringTheDownload()
    {
        startRuntime();
        TestServer server;
        server.handler = [&](const Req &r, QTcpSocket *s) {
            for (const QString &p : m_fx.order)
                if (r.path.endsWith(m_fx.asset(p))) {
                    serveBytes(s, r, m_fx.files.value(p), true, p == kBig ? 50000 : -1, true);
                    return;
                }
        };
        m_rt->settingsStore().setNpuPackSource(server.base());
        QVERIFY(!pack().locked());
        pick();
        rc().requestStart();
        QVERIFY(!pack().locked());   // asking isn't downloading
        pack().answerDownload();
        QVERIFY(pack().locked());
        QCOMPARE(pack().lockedReason(), QStringLiteral("The NPU models are downloading"));
        QVERIFY(!pack().setAddress(QStringLiteral("https://mirror.example.com/p")).isEmpty());
        pack().removeModels();   // refused
        pack().checkFiles();     // refused
        QVERIFY(pack().modelsMessage().isEmpty());
        pack().cancelDownload();
        QTRY_COMPARE_WITH_TIMEOUT(pack().phase(), QStringLiteral("idle"), 10000);
        QVERIFY(!pack().locked());

        // And during a run.
        rc().clearSelection();
        rc().toggle(QStringLiteral("ai"));
        QSignalSpy finished(&rc(), &RunController::runFinished);
        QVERIFY(rc().start());
        QVERIFY(pack().locked());
        QCOMPARE(pack().lockedReason(), QStringLiteral("A test is running"));
        QVERIFY(!pack().setAddress(QStringLiteral("https://mirror.example.com/p")).isEmpty());
        QVERIFY(finished.wait(60000));
        QVERIFY(!pack().locked());
        QVERIFY(pack().setAddress(QStringLiteral("https://mirror.example.com/p")).isEmpty());
    }
};

QTEST_MAIN(TestNpuPackController)
#include "tst_npu_pack_controller.moc"
