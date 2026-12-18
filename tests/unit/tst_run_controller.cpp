// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/app_runtime.h"
#include "tests/gpu/client/gpu_client.h"
#include "app/models/live_model.h"
#include "app/models/log_model.h"
#include "app/models/options_model.h"
#include "app/models/run_queue_model.h"
#include "storage/run_repository.h"
#include "core/busy_monitor.h"
#include "tests/common/stub_clock.h"
#include "core/units.h"

#include <QAbstractItemModelTester>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

using namespace sb;

class TestRunController : public QObject
{
    Q_OBJECT

private:
    std::unique_ptr<QTemporaryDir> m_dir;
    std::unique_ptr<AppRuntime> m_rt;

    RunController &rc() { return m_rt->run(); }

    void startRuntime()
    {
        // The GPU test's worker is a fake on every OS (it answers the probe with one GPU), so these
        // tests don't depend on the machine's GPU or its drivers (Windows CI has no software GPU).
        sb::gpu::GpuClient::setWorkerForTests(QStringLiteral(SB_FAKE_GPUWORKER), {QStringLiteral("ok")});
        m_dir = std::make_unique<QTemporaryDir>();
        AppRuntime::Options o;
        o.smoke = true;
        o.settingsFile = m_dir->filePath(QStringLiteral("settings.ini"));
        o.dataFolder = m_dir->filePath(QStringLiteral("data"));
        m_rt = std::make_unique<AppRuntime>(o);
        m_rt->storageController().open();
        m_rt->startup().waitForRecovery();
        m_rt->app().start();  // no elevation: the gate opens at once
        rc().refreshProbes();
        QTRY_VERIFY_WITH_TIMEOUT(!rc().probing(), 20000);
    }

    QStringList queueStates()
    {
        auto *q = qobject_cast<RunQueueModel *>(rc().queue());
        QStringList out;
        for (int i = 0; i < q->rowCount(); ++i)
            out.append(q->data(q->index(i), RunQueueModel::StateRole).toString());
        return out;
    }

private slots:
    // 48b6f17: the scratch root is copied from the config before the
    // orchestrator's initialiser moves the config; it used to read the
    // moved-from (empty) string.
    void scratchRootIsTheConfigs()
    {
        if (!m_rt)
            startRuntime();
        Orchestrator::Config config;
        config.scratchRoot = m_dir->filePath(QStringLiteral("scratch-root"));
        RunController controller(m_rt->settingsStore(), m_rt->storage(), m_rt->storageController(), m_rt->app(), config);
        QCOMPARE(controller.scratchRoot(), config.scratchRoot);
        QVERIFY(!controller.scratchRoot().isEmpty());
    }

    // The live log shows the test in its own column, so its message
    // drops a leading "<name>: " (only that; anything else is left alone).
    void logBodyDropsTheTestNamePrefix()
    {
        QCOMPARE(LogModel::withoutNamePrefix(QStringLiteral("GPU: Native 2D"), QStringLiteral("GPU")), QStringLiteral("Native 2D"));
        QCOMPARE(LogModel::withoutNamePrefix(QStringLiteral("AI inference: LLM text generation"), QStringLiteral("AI inference")),
                 QStringLiteral("LLM text generation"));
        QCOMPARE(LogModel::withoutNamePrefix(QStringLiteral("Starting AI inference"), QStringLiteral("AI inference")),
                 QStringLiteral("Starting AI inference"));
        QCOMPARE(LogModel::withoutNamePrefix(QStringLiteral("GPU: "), QStringLiteral("GPU")), QStringLiteral("GPU: "));
        QCOMPARE(LogModel::withoutNamePrefix(QStringLiteral("x"), QString()), QStringLiteral("x"));
        LogModel m;
        m.setNameResolver([](const QString &) { return QStringLiteral("GPU"); });
        m.setColorResolver([](const QString &) { return QStringLiteral("t-gpu"); });
        LogLine l;
        l.testId = QStringLiteral("gpu");
        l.message = QStringLiteral("GPU: Vulkan 3D");
        m.append(l);
        QCOMPARE(m.data(m.index(0), LogModel::BodyRole).toString(), QStringLiteral("Vulkan 3D"));
        QCOMPARE(m.data(m.index(0), LogModel::MessageRole).toString(), QStringLiteral("GPU: Vulkan 3D"));  // stored as is
        QCOMPARE(m.data(m.index(0), LogModel::TestColorRole).toString(), QStringLiteral("t-gpu"));
    }
    // A ticked MultiSelect entry that has gone away or been disabled
    // is dropped from the value when the schema is refreshed (SingleSelect
    // already was).
    void multiSelectIsPrunedWhenAnItemGoesAway()
    {
        OptionDef d;
        d.key = QStringLiteral("runtimes");
        d.kind = OptionKind::MultiSelect;
        d.items = {{QStringLiteral("a"), QStringLiteral("A")}, {QStringLiteral("b"), QStringLiteral("B")}, {QStringLiteral("c"), QStringLiteral("C")}};
        d.defaultValue = QStringList{QStringLiteral("a")};
        OptionSchema first;
        first.options = {d};
        OptionValues values;
        OptionsModel model(first, &values);
        model.setSchema(first);
        model.setValue(QStringLiteral("runtimes"), QStringList{QStringLiteral("a"), QStringLiteral("b"), QStringLiteral("c")});
        QCOMPARE(values.value(QStringLiteral("runtimes")).toStringList(), (QStringList{QStringLiteral("a"), QStringLiteral("b"), QStringLiteral("c")}));

        OptionDef d2 = d;
        d2.items[1].enabled = false;        // b: now disabled
        d2.items.removeAt(2);               // c: gone
        OptionSchema second;
        second.options = {d2};
        model.setSchema(second);
        QCOMPARE(values.value(QStringLiteral("runtimes")).toStringList(), (QStringList{QStringLiteral("a")}));
    }

    // DEF-3: an Info row that follows a select shows the selected value's text, and updates when the
    // selection changes (the GPU test's APIs row: the picked GPU's versions, not the default's).
    void infoRowFollowsItsSelect()
    {
        OptionDef gpu;
        gpu.key = QStringLiteral("gpu");
        gpu.kind = OptionKind::DynamicSelect;
        gpu.items = {{QStringLiteral("nv"), QStringLiteral("NVIDIA")}, {QStringLiteral("amd"), QStringLiteral("610M")}};
        gpu.defaultValue = QStringLiteral("nv");
        OptionDef apis;
        apis.key = QStringLiteral("apis");
        apis.kind = OptionKind::Info;
        apis.infoValue = QStringLiteral("Vulkan 1.4.351");
        apis.infoFollows = QStringLiteral("gpu");
        apis.infoByValue = {{QStringLiteral("nv"), QStringLiteral("Vulkan 1.4.351")}, {QStringLiteral("amd"), QStringLiteral("Vulkan 1.4.318 · N/A: DirectX is Windows only")}};
        OptionSchema schema;
        schema.options = {gpu, apis};
        OptionValues values;
        OptionsModel model(schema, &values);
        model.setSchema(schema);
        const QModelIndex row = model.index(1);
        QCOMPARE(model.data(row, OptionsModel::InfoValueRole).toString(), QStringLiteral("Vulkan 1.4.351"));
        QSignalSpy changed(&model, &QAbstractItemModel::dataChanged);
        model.setValue(QStringLiteral("gpu"), QStringLiteral("amd"));
        QCOMPARE(model.data(row, OptionsModel::InfoValueRole).toString(), QStringLiteral("Vulkan 1.4.318 · N/A: DirectX is Windows only"));
        bool infoRowSignalled = false;
        for (const QList<QVariant> &args : changed)
            infoRowSignalled = infoRowSignalled || (args.at(0).value<QModelIndex>().row() == 1 && args.at(2).value<QList<int>>().contains(OptionsModel::InfoValueRole));
        QVERIFY(infoRowSignalled);
    }

    // A refused Start says why (and the reason clears on the next edit).
    void refusedStartExposesItsReason()
    {
        startRuntime();
        rc().toggle(QStringLiteral("cpu"));
        QSignalSpy changed(&rc(), &RunController::startErrorsChanged);
        m_rt->storageController().lock(QStringLiteral("recovery"), QStringLiteral("checking"));
        QVERIFY(!rc().canStart());
        QVERIFY(!rc().start());
        QVERIFY(!rc().lastStartErrors().isEmpty());
        QVERIFY(changed.count() >= 1);
        rc().toggle(QStringLiteral("ram"));  // any edit clears it
        QVERIFY(rc().lastStartErrors().isEmpty());
        m_rt->storageController().unlock(QStringLiteral("recovery"));
        QVERIFY(rc().canStart());
    }

    void init() { tests::setStubTimeScale(0.03); }

    // ---------------------------------------------------------------- the busy-PC check (design §11)

private:
    // Made-up readings and a made-up clock, one tick a second.
    struct FakePc {
        double cpu = 3;
        double now = 0;
    };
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
    QJsonObject storedBusyRecord()
    {
        RunRepository repo(m_rt->storage().connection());
        const auto run = repo.load(QUuid::fromString(rc().runUuid()));
        return run ? run->system.data.value(QStringLiteral("busy_at_start")).toObject() : QJsonObject{};
    }

private slots:
    void startNeverAsksEvenOnABusyPc()
    {
        startRuntime();
        FakePc pc;
        pc.cpu = 60;
        useFakePc(pc);
        rc().toggle(QStringLiteral("ai"));
        rc().setBusyWatching(true);
        seconds(pc, 10);
        QCOMPARE(rc().busyState(), QString());
        QSignalSpy finished(&rc(), &RunController::runFinished);
        QVERIFY(rc().start());  // unattended, smoke and command-line paths call this: no dialog, no wait
        QCOMPARE(rc().busyState(), QString());
        QVERIFY(finished.wait(60000));
        // Recorded, with "warned" false: nobody was asked.
        const QJsonObject rec = storedBusyRecord();
        QCOMPARE(int(rec.value("load_percent").toDouble()), 60);
        QVERIFY(!rec.value("warned").toBool());
        QVERIFY(!rec.value("ran_anyway").toBool());
    }

    void aQuietPcStartsAtOnce()
    {
        startRuntime();
        FakePc pc;
        useFakePc(pc);
        rc().toggle(QStringLiteral("ai"));
        rc().setBusyWatching(true);
        seconds(pc, 10);
        QSignalSpy finished(&rc(), &RunController::runFinished);
        rc().requestStart();
        QCOMPARE(rc().busyState(), QString());
        QVERIFY(rc().running());
        QVERIFY(finished.wait(60000));
        QVERIFY(!storedBusyRecord().value("warned").toBool());
        QVERIFY(!rc().busyMonitor().reading().haveCpu);  // sampling stopped with the run
    }

    void aBusyPcAsksAndRunAnywayStarts()
    {
        startRuntime();
        FakePc pc;
        pc.cpu = 31;
        useFakePc(pc);
        rc().toggle(QStringLiteral("ai"));
        rc().setBusyWatching(true);
        seconds(pc, 10);
        QSignalSpy changed(&rc(), &RunController::busyChanged);
        rc().requestStart();
        QCOMPARE(rc().busyState(), QStringLiteral("busy"));
        QCOMPARE(rc().busyPercent(), 31);
        QVERIFY(!rc().busyDisk());
        QVERIFY(!rc().running());
        QVERIFY(changed.count() >= 1);
        QSignalSpy finished(&rc(), &RunController::runFinished);
        rc().busyRunAnyway();
        QVERIFY(rc().running());
        QCOMPARE(rc().busyState(), QString());
        QVERIFY(finished.wait(60000));
        const QJsonObject rec = storedBusyRecord();  // survives save and load
        QCOMPARE(int(rec.value("load_percent").toDouble()), 31);
        QVERIFY(rec.value("warned").toBool());
        QVERIFY(rec.value("ran_anyway").toBool());
        QVERIFY(!rec.value("waited").toBool());
        QCOMPARE(rec.value("level_percent").toDouble(), 15.0);
    }

    void waitStartsByItselfWhenThingsSettle()
    {
        startRuntime();
        FakePc pc;
        pc.cpu = 40;
        useFakePc(pc);
        rc().toggle(QStringLiteral("ai"));
        rc().setBusyWatching(true);
        seconds(pc, 10);
        rc().requestStart();
        rc().busyWait();
        QCOMPARE(rc().busyState(), QStringLiteral("waiting"));
        seconds(pc, 3);
        QVERIFY(!rc().running());  // still busy on average: never starts by itself
        pc.cpu = 1;
        QSignalSpy finished(&rc(), &RunController::runFinished);
        seconds(pc, 10);
        QVERIFY(rc().running() || finished.count() > 0 || rc().hasRun());
        QCOMPARE(rc().busyState(), QString());
        if (finished.isEmpty())
            QVERIFY(finished.wait(60000));
        const QJsonObject rec = storedBusyRecord();
        QVERIFY(rec.value("warned").toBool());
        QVERIFY(rec.value("waited").toBool());
        QVERIFY(!rec.value("ran_anyway").toBool());
    }

    // The run Wait started is recorded with the load at the moment it really started: quiet, so no "busy" line (bug 4).
    void aRunWaitStartedOnAQuietPcIsNotCalledBusy()
    {
        startRuntime();
        FakePc pc;
        pc.cpu = 40;
        useFakePc(pc);
        rc().toggle(QStringLiteral("ai"));
        rc().setBusyWatching(true);
        seconds(pc, 10);
        rc().requestStart();
        rc().busyWait();
        pc.cpu = 6;
        QSignalSpy finished(&rc(), &RunController::runFinished);
        seconds(pc, 12);
        if (finished.isEmpty())
            QVERIFY(finished.wait(60000));
        const QJsonObject rec = storedBusyRecord();
        QVERIFY(rec.value("warned").toBool());                      // that the warning was shown stays on record
        QVERIFY(rec.value("load_percent").toDouble() < kBusyLevelPercent);  // the load when it started, not the 40% before
        RunRepository repo(m_rt->storage().connection());
        const auto run = repo.load(QUuid::fromString(rc().runUuid()));
        QVERIFY(run);
        QVERIFY(!busyNoteFor(*run, {}).startedBusy);
        QVERIFY(busyNoteMap(*run, {}).value("title").toString().isEmpty());
    }

    // Run anyway on a PC that is still busy does record it.
    void aRunStartedAnywayOnABusyPcSaysSo()
    {
        startRuntime();
        FakePc pc;
        pc.cpu = 33;
        useFakePc(pc);
        rc().toggle(QStringLiteral("ai"));
        rc().setBusyWatching(true);
        seconds(pc, 10);
        rc().requestStart();
        QSignalSpy finished(&rc(), &RunController::runFinished);
        rc().busyRunAnyway();
        QVERIFY(finished.wait(60000));
        RunRepository repo(m_rt->storage().connection());
        const auto run = repo.load(QUuid::fromString(rc().runUuid()));
        QVERIFY(run);
        QVERIFY(busyNoteFor(*run, {}).startedBusy);
        QCOMPARE(busyNoteFor(*run, {}).startLoad, 33);
    }

    // What the Welcome window says beside a test (bug 7).
    void theHardwareCheckSaysWhatItActuallyIs()
    {
        Availability ready;
        ready.capabilities.append({QStringLiteral("runtime 2026.4"), Tone::Neutral});
        QCOMPARE(RunController::hardwareRow(ready, true).word, QStringLiteral("Ready"));
        Availability npu = ready;
        npu.capabilities.append({QStringLiteral("model pack not configured"), Tone::Warn});
        const auto n = RunController::hardwareRow(npu, true);
        QCOMPARE(n.word, QStringLiteral("Needs its models"));
        QCOMPARE(n.state, QStringLiteral("partial"));
        QVERIFY(n.detail.contains(QStringLiteral("model pack not configured")));
        Availability gpu;
        gpu.capabilities.append({QStringLiteral("Little video memory (128 MB)"), Tone::Warn});
        QCOMPARE(RunController::hardwareRow(gpu, true).word, QStringLiteral("Limited"));
        const auto na = RunController::hardwareRow(Availability::unavailable(QStringLiteral("an Intel NPU is present but its driver isn't installed")), true);
        QCOMPARE(na.word, QStringLiteral("Not available"));
        QCOMPARE(na.detail, QStringLiteral("An Intel NPU is present but its driver isn't installed"));
        QCOMPARE(RunController::hardwareRow({}, false).detail, QStringLiteral("Checking…"));
    }

    void waitGivesUpAfterFiveMinutesAndCancelClosesTheDialog()
    {
        startRuntime();
        FakePc pc;
        pc.cpu = 28;
        useFakePc(pc);
        rc().toggle(QStringLiteral("ai"));
        rc().setBusyWatching(true);
        seconds(pc, 10);
        rc().requestStart();
        rc().busyWait();
        seconds(pc, kBusyGiveUpSeconds);
        QCOMPARE(rc().busyState(), QStringLiteral("gaveup"));
        QVERIFY(!rc().running());
        rc().busyKeepWaiting();
        QCOMPARE(rc().busyState(), QStringLiteral("waiting"));
        rc().busyCancel();
        QCOMPARE(rc().busyState(), QString());
        QVERIFY(!rc().running());
    }

    void hardwareCheckDropsTheReadings()
    {
        startRuntime();
        FakePc pc;
        pc.cpu = 50;
        useFakePc(pc);
        rc().setBusyWatching(true);
        seconds(pc, 5);
        QCOMPARE(rc().busyMonitor().reading().seconds, 5);
        rc().refreshProbes();
        QVERIFY(rc().probing());
        seconds(pc, 1);
        QCOMPARE(rc().busyMonitor().reading().seconds, 0);
        QTRY_VERIFY_WITH_TIMEOUT(!rc().probing(), 20000);
    }

    void hardwareLineFollowsThePick()
    {
        startRuntime();
        QVERIFY(!rc().hardwareOf(QStringLiteral("cpu")).isEmpty());
        QCOMPARE(rc().hardwareOf(QStringLiteral("ai")), QStringLiteral("LLM, vision, speech"));
        QCOMPARE(rc().hardwareOf(QStringLiteral("nonsense")), QString());
        // A change of the system information or of a pick bumps the revision the cards watch.
        const int before = rc().hardwareRevision();
        rc().refreshProbes();
        QTRY_VERIFY_WITH_TIMEOUT(!rc().probing(), 20000);
        QVERIFY(rc().hardwareRevision() > before);
    }

    void cleanup()
    {
        m_rt.reset();
        m_dir.reset();
        tests::setStubTimeScale(0);
    }

    void probesFillAvailabilityAndOptions()
    {
        startRuntime();
        QCOMPARE(rc().selection().rowCount(), 7);
        const QModelIndex npu = rc().selection().index(5);
        QCOMPARE(rc().selection().data(npu, SelectionModel::AvailableRole).toBool(), false);
        QVERIFY(rc().selection().data(npu, SelectionModel::UnavailableReasonRole).toString().contains(QLatin1StringView("NPU")));
        rc().toggle(QStringLiteral("npu"));
        QCOMPARE(rc().selectedCount(), 0);  // N/A can't be ticked

        // A stub's options (Phase 3 N6: the real RAM test has info rows only).
        rc().toggle(QStringLiteral("ai"));
        QCOMPARE(rc().activeTab(), QStringLiteral("ai"));
        auto *options = qobject_cast<OptionsModel *>(rc().options());
        QVERIFY(options);
        QAbstractItemModelTester tester(options, QAbstractItemModelTester::FailureReportingMode::QtTest);
        QVERIFY(options->rowCount() >= 6);  // model pack, runtimes, note, sub-tests, simulate, seed
        QCOMPARE(options->value(QStringLiteral("runtimes")).toStringList().size(), 3);  // openvino is disabled
        QCOMPARE(options->value(QStringLiteral("subtests")).toStringList().size(), 4);
    }

    void exclusivityAndTexts()
    {
        startRuntime();
        QCOMPARE(rc().runButtonText(), QStringLiteral("Run selected tests"));
        QVERIFY(rc().estimateText().isEmpty());
        rc().toggle(QStringLiteral("cpu"));
        rc().toggle(QStringLiteral("gpu"));
        QVERIFY(rc().estimateText().startsWith(QLatin1StringView("estimated")));
        QCOMPARE(rc().tabs().size(), 2);
        rc().toggle(QStringLiteral("battery"));
        QCOMPARE(rc().selectedCount(), 1);
        QCOMPARE(rc().runButtonText(), QStringLiteral("Start battery run"));
        QVERIFY(rc().estimateText().contains(QLatin1StringView("battery is empty")));
        QVERIFY(rc().estimateOf(QStringLiteral("cpu")).startsWith(QLatin1Char('~')));
    }

    void optionEditsReachTheRun()
    {
        startRuntime();
        // A stub's options (Phase 4b: the Storage stub is gone; the RAM stub's
        // duration option is gone too). The AI stub's sub-tests scale its estimate.
        rc().toggle(QStringLiteral("ai"));
        const QString before = rc().estimateText();
        rc().setOption(QStringLiteral("ai"), QStringLiteral("subtests"), QVariantList{QStringLiteral("vision")});
        QVERIFY(rc().estimateText() != before);
        QCOMPARE(rc().valuesFor(QStringLiteral("ai")).value(QStringLiteral("subtests")).toStringList(), QStringList{QStringLiteral("vision")});
        rc().setOption(QStringLiteral("ai"), QStringLiteral("seed"), 9999);
        QCOMPARE(rc().valuesFor(QStringLiteral("ai")).value(QStringLiteral("seed")).toDouble(), 9999.0);
        rc().setOption(QStringLiteral("ai"), QStringLiteral("seed"), 99999);  // clamped
        QCOMPARE(rc().valuesFor(QStringLiteral("ai")).value(QStringLiteral("seed")).toDouble(), 9999.0);
        rc().setOption(QStringLiteral("ai"), QStringLiteral("subtests"), QVariantList{QStringLiteral("vision"), QStringLiteral("llm")});
        QCOMPARE(rc().valuesFor(QStringLiteral("ai")).value(QStringLiteral("subtests")).toStringList(),
                 (QStringList{QStringLiteral("llm"), QStringLiteral("vision")}));  // declaration order
        // An invalid choice is a problem that blocks Start, in words.
        rc().setOption(QStringLiteral("ai"), QStringLiteral("subtests"), QVariantList{});
        QVERIFY(!rc().canStart());
        QVERIFY(rc().problems().join(u' ').contains(QLatin1StringView("sub-test")));
    }

    void aRunFlowsThroughTheModelsAndLocksStorage()
    {
        startRuntime();
        rc().toggle(QStringLiteral("cpu"));
        rc().toggle(QStringLiteral("ai"));
        QVERIFY(rc().canStart());
        QSignalSpy started(&rc(), &RunController::runStarted);
        QSignalSpy finished(&rc(), &RunController::runFinished);
        QVERIFY(rc().start());
        QCOMPARE(started.count(), 1);
        QVERIFY(rc().running());
        QCOMPARE(m_rt->app().section(), QStringLiteral("progress"));
        QVERIFY(m_rt->storageController().locked());  // no location change or Clear history during a run
        QVERIFY(!rc().canStart());                    // "a run is already in progress"
        QCOMPARE(queueStates().size(), 2);
        QCOMPARE(rc().runTitle(), QStringLiteral("Running 2 tests"));

        QVERIFY(finished.wait(60000));
        QCOMPARE(finished.last().at(1).toString(), QStringLiteral("completed"));
        QVERIFY(!rc().running());
        QVERIFY(!m_rt->storageController().locked());
        QCOMPARE(queueStates(), (QStringList{QStringLiteral("done"), QStringLiteral("done")}));
        auto *q = qobject_cast<RunQueueModel *>(rc().queue());
        QVERIFY(q->data(q->index(0), RunQueueModel::StageRole).toString().startsWith(QLatin1StringView("Done")));
        QCOMPARE(q->data(q->index(0), RunQueueModel::StateTextRole).toString(), QStringLiteral("✓ done"));
        // The score column, from the result (empty without one).
        for (int i = 0; i < 2; ++i) {
            const TestResult &t = rc().currentRun().tests[i];
            QCOMPARE(q->data(q->index(i), RunQueueModel::ScoreRole).toString(),
                     t.score ? Units::format(*t.score, QStringLiteral("points"), false) : QString());
        }
        QVERIFY(!q->data(q->index(1), RunQueueModel::ScoreRole).toString().isEmpty());
        QCOMPARE(rc().testNumber(), 2);
        QCOMPARE(rc().testCount(), 2);
        QCOMPARE(rc().stepCount(), 4);  // the AI stub's sub-tests
        QCOMPARE(rc().stepNumber(), 4);

        auto *log = qobject_cast<LogModel *>(rc().log());
        QVERIFY(log->rowCount() >= 4);
        QVERIFY(log->toText().contains(QLatin1StringView("CPU")));
        QVERIFY(log->toText(QStringLiteral("ai")).contains(QLatin1StringView("AI inference")));
        QVERIFY(!log->toText(QStringLiteral("ai")).contains(QLatin1StringView("CPU")));
        QCOMPARE(m_rt->storageController().runCount(), 1);

        // And a second run works.
        finished.clear();
        QVERIFY(rc().start());
        QVERIFY(finished.wait(60000));
        QCOMPARE(m_rt->storageController().runCount(), 2);
    }

    void stopSavesAStoppedRun()
    {
        tests::setStubTimeScale(1.0);
        startRuntime();
        rc().toggle(QStringLiteral("cpu"));
        rc().toggle(QStringLiteral("ai"));
        QSignalSpy finished(&rc(), &RunController::runFinished);
        QVERIFY(rc().start());
        QTRY_COMPARE_WITH_TIMEOUT(queueStates().value(0), QStringLiteral("running"), 5000);
        QTest::qWait(300);
        // The pre-start checks are paused during a run.
        QSignalSpy checks(&rc(), &RunController::preconditionsChanged);
        rc().toggle(QStringLiteral("battery"));
        QCOMPARE(checks.count(), 0);
        rc().stop();
        QVERIFY(rc().stopping() || !rc().running());
        QVERIFY(finished.wait(20000));
        QCOMPARE(finished.last().at(1).toString(), QStringLiteral("stopped"));
        QCOMPARE(queueStates(), (QStringList{QStringLiteral("cancelled"), QStringLiteral("not_run")}));
        QCOMPARE(m_rt->storageController().runCount(), 1);  // saved, D3
        QVERIFY(checks.count() >= 1);  // ...and refreshed when it ends
        QVERIFY(!rc().preconditions().isEmpty());
    }

    // Closing Syntheon mid-run: the orchestrator stops the run from its own
    // destructor, when the controller's models are already gone.
    void quittingMidRunDoesNotCrash()
    {
        tests::setStubTimeScale(1.0);
        startRuntime();
        rc().toggle(QStringLiteral("cpu"));
        QVERIFY(rc().start());
        QTRY_COMPARE_WITH_TIMEOUT(queueStates().value(0), QStringLiteral("running"), 5000);
        QTest::qWait(1500);  // something to flush
        m_rt.reset();
    }

    void startIsRefusedWithReasons()
    {
        startRuntime();
        rc().toggle(QStringLiteral("battery"));
        QTRY_VERIFY_WITH_TIMEOUT(!rc().preconditions().isEmpty(), 5000);
        // A machine with no battery (or on AC) can't start it...
        QVERIFY(!rc().canStart());
        QVERIFY(!rc().problems().isEmpty());
        QSignalSpy refused(&rc(), &RunController::startRefused);
        QVERIFY(!rc().start());
        QCOMPARE(refused.count(), 1);
        QVERIFY(!rc().lastStartErrors().isEmpty());
        QVERIFY(!rc().running());
        // ...until the Phase 1 override is ticked.
        rc().setOption(QStringLiteral("battery"), QStringLiteral("override_preconditions"), true);
        QTRY_VERIFY_WITH_TIMEOUT(rc().canStart(), 5000);
    }

    // The ETA counts down inside a running test (it used to move only
    // when a test finished), and durations read "4 min 30 s" like the log.
    void durationWording()
    {
        QCOMPARE(RunController::durationText(0), QStringLiteral("1 s"));
        QCOMPARE(RunController::durationText(45), QStringLiteral("45 s"));
        QCOMPARE(RunController::durationText(89), QStringLiteral("89 s"));
        QCOMPARE(RunController::durationText(90), QStringLiteral("1 min 30 s"));
        QCOMPARE(RunController::durationText(270), QStringLiteral("4 min 30 s"));
        QCOMPARE(RunController::durationText(299), QStringLiteral("5 min"));
        QCOMPARE(RunController::durationText(3565), QStringLiteral("59 min 30 s"));
        QCOMPARE(RunController::durationText(3580), QStringLiteral("1 h 00 min"));
        QCOMPARE(RunController::durationText(3900), QStringLiteral("1 h 05 min"));
        QCOMPARE(RunController::durationText(7200), QStringLiteral("2 h 00 min"));
    }

    // Phase 4a P10, M8: while the interface is held, progress and log lines are
    // kept back (only the part shows), and applied in order on release.
    void heldInterfaceBuffersUpdates()
    {
        startRuntime();
        RunController &r = rc();
        QAbstractItemModel *log = r.log();
        const QString stageBefore = r.currentStage();
        const int rowsBefore = log->rowCount();
        QSignalSpy heldSpy(&r, &RunController::interfaceHeldChanged);
        QSignalSpy partSpy(&r, &RunController::heldPartChanged);
        QVERIFY(!r.interfaceHeld());
        r.orchestrator().interfaceHold(0, true);
        QVERIFY(r.interfaceHeld());
        QCOMPARE(heldSpy.count(), 1);

        const auto update = [&](const char *part, double fraction) {
            ProgressUpdate u;
            u.index = 0;
            u.testId = QStringLiteral("gpu");
            u.fraction = fraction;
            u.stage = QStringLiteral("stage");
            u.part = QString::fromUtf8(part);
            r.orchestrator().progress(u);
        };
        update("Geometry · Vulkan", 0.1);
        update("Geometry · Vulkan", 0.2);
        update("Geometry · DirectX 12", 0.3);
        for (const char *text : {"first", "second"}) {
            LogLine l;
            l.testId = QStringLiteral("gpu");
            l.message = QString::fromLatin1(text);
            r.orchestrator().logLine(l);
        }
        QCOMPARE(partSpy.count(), 2);
        QCOMPARE(r.heldPart(), QStringLiteral("Geometry · DirectX 12"));
        QCOMPARE(r.currentStage(), stageBefore);
        QCOMPARE(log->rowCount(), rowsBefore);

        r.orchestrator().interfaceHold(0, false);
        QVERIFY(!r.interfaceHeld());
        QCOMPARE(heldSpy.count(), 2);
        QCOMPARE(log->rowCount(), rowsBefore + 2);
        QCOMPARE(r.currentStage(), QStringLiteral("GPU · Geometry · DirectX 12"));  // the last update, applied once; the part never repeats the test name
        QVERIFY(r.heldPart().isEmpty());
        // Not held any more: updates apply at once again.
        update("", 0.5);
        r.flushLive();
        QCOMPARE(r.currentStage(), QStringLiteral("GPU · stage"));
    }

    // A hung test's testFinished arrives before runFinished. The held
    // progress must not be replayed over the row's final "did not respond" text.
    void hungTestKeepsItsReasonAfterAHold()
    {
        startRuntime();
        RunController &r = rc();
        const QString reason = QStringLiteral("Did not respond, restart Syntheon");
        r.orchestrator().runStarted(RunRecord{}, QStringList{QStringLiteral("gpu")});
        r.orchestrator().testStarted(0, QStringLiteral("gpu"));
        r.orchestrator().interfaceHold(0, true);
        QVERIFY(r.interfaceHeld());
        QCOMPARE(r.heldTestName(), QStringLiteral("GPU"));
        ProgressUpdate u;
        u.index = 0;
        u.testId = QStringLiteral("gpu");
        u.fraction = 0.4;
        u.stage = QStringLiteral("stale stage");
        r.orchestrator().progress(u);
        TestResult hung = TestResult::withStatus(Status::Interrupted, reason);
        hung.testId = QStringLiteral("gpu");
        r.orchestrator().testFinished(0, hung);
        QVERIFY(!r.interfaceHeld());  // released by the test finishing
        const auto stage = [&] { return r.queue()->data(r.queue()->index(0, 0), RunQueueModel::StageRole).toString(); };
        QCOMPARE(stage(), reason);
        r.orchestrator().runFinished(RunRecord{});  // the safety net doesn't replay anything
        QCOMPARE(stage(), reason);
    }

    // A long hold keeps the newest lines, up to the log's own capacity.
    void heldLogIsCapped()
    {
        startRuntime();
        RunController &r = rc();
        QAbstractItemModel *log = r.log();
        const int before = log->rowCount();
        r.orchestrator().interfaceHold(0, true);
        for (int i = 0; i < 5200; ++i) {
            LogLine l;
            l.message = QString::number(i);
            r.orchestrator().logLine(l);
        }
        r.orchestrator().interfaceHold(0, false);
        QCOMPARE(log->rowCount(), std::min(5000, before + 5000));
        const QModelIndex last = log->index(log->rowCount() - 1, 0);
        QCOMPARE(log->data(last, LogModel::MessageRole).toString(), QStringLiteral("5199"));  // the newest kept
    }

    void timeLeftWording()
    {
        QCOMPARE(RunController::timeLeftWords(0), QStringLiteral("Almost done"));
        QCOMPARE(RunController::timeLeftWords(1), QStringLiteral("Almost done"));
        QCOMPARE(RunController::timeLeftWords(1.5), QStringLiteral("2 s left"));
        QCOMPARE(RunController::timeLeftWords(89), QStringLiteral("89 s left"));
        QCOMPARE(RunController::timeLeftWords(90), QStringLiteral("2 min left"));
        QCOMPARE(RunController::timeLeftWords(840.5), QStringLiteral("15 min left"));
        QCOMPARE(RunController::timeLeftWords(3601), QStringLiteral("1 h 01 min left"));
    }

    // However much a test reports, the screen changes once per tick.
    void manyUpdatesMakeOneChange()
    {
        startRuntime();
        RunController &r = rc();
        r.orchestrator().runStarted(RunRecord{}, QStringList{QStringLiteral("cpu")});
        r.orchestrator().testStarted(0, QStringLiteral("cpu"));
        QSignalSpy current(&r, &RunController::currentChanged);
        QSignalSpy rows(r.queue(), &QAbstractItemModel::dataChanged);
        QSignalSpy live(r.live(), &LiveModel::changed);
        const int logBefore = r.log()->rowCount();
        r.orchestrator().subTestChanged(0, QStringLiteral("int"), false, Status::Ok);
        const auto report = [&](int i) {
            ProgressUpdate u{0, QStringLiteral("cpu"), i / 100.0, QStringLiteral("stage %1").arg(i), {}};
            r.orchestrator().progress(u);
            r.orchestrator().liveValue(0, {QStringLiteral("telemetry.clock"), QStringLiteral("Clock"), 4000.0 + i,
                                           QStringLiteral("MHz"), double(i), {}});
            LogLine l;
            l.testId = QStringLiteral("cpu");
            l.message = QString::number(i);
            r.orchestrator().logLine(l);
        };
        for (int i = 0; i < 100; ++i)
            report(i);
        QCOMPARE(current.count(), 0);
        QCOMPARE(rows.count(), 0);
        QCOMPARE(live.count(), 0);
        QCOMPARE(r.log()->rowCount(), logBefore);
        QCOMPARE(r.stepNumber(), 0);

        QVERIFY(r.flushLive());
        QCOMPARE(current.count(), 1);
        QCOMPARE(rows.count(), 1);
        QCOMPARE(live.count(), 1);
        QCOMPARE(r.log()->rowCount(), logBefore + 100);
        QCOMPARE(r.stageText(), QStringLiteral("stage 99"));
        QCOMPARE(r.currentTestName(), QStringLiteral("CPU"));
        QCOMPARE(r.stepNumber(), 1);
        QCOMPARE(r.stepCount(), 7);
        QCOMPARE(r.live()->valueText(), QStringLiteral("4.1 GHz"));
        QVERIFY(!r.flushLive());  // nothing left
        QCOMPARE(current.count(), 1);
        QCOMPARE(live.count(), 1);

        // The 1 s tick does the same without being asked.
        report(100);
        QTRY_COMPARE_WITH_TIMEOUT(r.stageText(), QStringLiteral("stage 100"), 2000);
    }

    void heldShowsNoLiveValuesUntilRelease()
    {
        startRuntime();
        RunController &r = rc();
        r.orchestrator().interfaceHold(0, true);
        QSignalSpy live(r.live(), &LiveModel::changed);
        QSignalSpy current(&r, &RunController::currentChanged);
        const int logBefore = r.log()->rowCount();
        for (int i = 0; i < 100; ++i) {
            r.orchestrator().liveValue(0, {QStringLiteral("x"), QStringLiteral("X"), double(i), QStringLiteral("ns"), {}, {}});
            r.orchestrator().logLine(LogLine{});
            r.orchestrator().subTestChanged(0, QStringLiteral("x"), false, Status::Ok);
        }
        QVERIFY(!r.flushLive());
        QCOMPARE(live.count(), 0);
        QCOMPARE(current.count(), 0);
        QCOMPARE(r.log()->rowCount(), logBefore);
        r.orchestrator().interfaceHold(0, false);
        QCOMPARE(live.count(), 1);
        QCOMPARE(r.live()->readings().size(), 1);
        QCOMPARE(r.log()->rowCount(), logBefore + 100);
    }

    // A long run keeps its whole time line: the points thin out, the first and
    // the newest stay.
    void liveChartThinsAndKeepsTheStart()
    {
        LiveModel m;
        const QString key = QStringLiteral("telemetry.clock");
        for (int i = 0; i < 5000; ++i) {
            m.apply({LiveValue{key, QStringLiteral("Clock"), 4000.0, QStringLiteral("MHz"), double(i), {}}});
            const QVector<QPointF> points = m.points(key);
            QVERIFY(points.size() <= LiveModel::kMaxPoints);
            QCOMPARE(points.first().x(), 0.0);
            QCOMPARE(points.last().x(), double(i));
        }
        // Still evenly spread: no gap wider than the thinnest step.
        const QVector<QPointF> points = m.points(key);
        QVERIFY(points.size() >= LiveModel::kMaxPoints / 2);
        const double step = points[1].x() - points[0].x();
        for (qsizetype i = 1; i + 1 < points.size(); ++i)
            QCOMPARE(points[i].x() - points[i - 1].x(), step);
        QVERIFY(points.last().x() - points[points.size() - 2].x() <= step);
    }

    // A step that didn't succeed never reads as done, and the chart drops its
    // step once that step is over.
    void stepsKeepHowTheyEndedAndTheChartItsStep()
    {
        startRuntime();
        RunController &r = rc();
        r.orchestrator().runStarted(RunRecord{}, QStringList{QStringLiteral("cpu")});
        r.orchestrator().testStarted(0, QStringLiteral("cpu"));
        const auto subs = r.registry().find(QStringLiteral("cpu"))->info().subTests;
        const auto begin = [&](int i) { r.orchestrator().subTestChanged(0, subs[i].id, false, Status::Ok); };
        const auto end = [&](int i, Status s) { r.orchestrator().subTestChanged(0, subs[i].id, true, s); };
        const auto state = [&](int i) { return r.steps().value(i).toMap().value(QStringLiteral("state")).toString(); };

        begin(0);
        r.orchestrator().liveValue(0, {QStringLiteral("latency_curve"), QStringLiteral("L"), 1, QStringLiteral("ns"), 4.0, {}});
        r.flushLive();
        QCOMPARE(r.chartStep(), 1);
        QCOMPARE(state(0), QStringLiteral("now"));

        QSignalSpy current(&r, &RunController::currentChanged);
        end(0, Status::Ok);
        r.flushLive();
        QCOMPARE(current.count(), 1);  // an end alone reaches the screen
        QCOMPARE(state(0), QStringLiteral("done"));
        QCOMPARE(r.chartStep(), 0);
        begin(1);
        r.flushLive();
        QCOMPARE(r.stepNumber(), 2);
        QCOMPARE(r.chartStep(), 0);  // the chart is step 1's

        end(1, Status::Error);
        begin(2);
        end(2, Status::Cancelled);
        end(3, Status::NotAvailable);  // skipped without beginning
        begin(4);
        end(4, Status::TimedOut);
        r.flushLive();
        QCOMPARE(state(1), QStringLiteral("error"));
        QCOMPARE(state(2), QStringLiteral("cancelled"));
        QCOMPARE(state(3), QStringLiteral("skipped"));
        QCOMPARE(state(4), QStringLiteral("timed_out"));
        QCOMPARE(state(5), QStringLiteral("waiting"));
    }

    void liveModelChartAndReadings()
    {
        LiveModel m;
        const auto point = [](const char *key, double x, double value, const char *unit, std::optional<double> xMax = {}) {
            return LiveValue{QLatin1StringView(key), QStringLiteral("label"), value, QString::fromUtf8(unit), x, xMax};
        };
        QVERIFY(m.kind().isEmpty());
        QVERIFY(m.chart().isEmpty());

        // The temperature stands in until a clock arrives, and never after.
        m.apply({point("telemetry.temp", 0, 40, "°C")});
        QCOMPARE(m.kind(), QStringLiteral("chart"));
        QCOMPARE(m.chart().value(QStringLiteral("yUnit")).toString(), QStringLiteral("°C"));
        m.apply({point("telemetry.clock", 1, 4700, "MHz"), point("telemetry.temp", 1, 41, "°C")});
        QCOMPARE(m.chart().value(QStringLiteral("yUnit")).toString(), QStringLiteral("MHz"));
        QCOMPARE(m.valueText(), QStringLiteral("4.7 GHz"));

        for (int i = 2; i < 400; ++i)
            m.apply({point("telemetry.clock", i, 4000, "MHz")});
        QVERIFY(m.chart().value(QStringLiteral("points")).toList().size() <= LiveModel::kMaxPoints);

        // Latency: the x axis runs to the end from the first point; a size
        // measured again replaces its point.
        m.clear(QStringLiteral("t-ram"));
        QVERIFY(m.kind().isEmpty());
        m.apply({point("latency_curve", 4, 1, "ns", 1048576), point("latency_curve", 8, 2, "ns", 1048576),
                 point("latency_curve", 4, 1.5, "ns", 1048576)});
        QCOMPARE(m.points(QStringLiteral("latency_curve")), (QVector<QPointF>{{4, 1.5}, {8, 2}}));
        QVERIFY(m.chart().value(QStringLiteral("logX")).toBool());
        QVERIFY(m.chart().value(QStringLiteral("logY")).toBool());
        QCOMPARE(m.chart().value(QStringLiteral("colorToken")).toString(), QStringLiteral("t-ram"));
        const QVariantList ticks = m.chart().value(QStringLiteral("xTicks")).toList();
        QCOMPARE(ticks.last().toMap().value(QStringLiteral("x")).toDouble(), 1048576.0);

        // Readings: one row per key, in the order they first arrived.
        QSignalSpy changed(&m, &LiveModel::changed);
        const auto reading = [](const char *key, double value) {
            return LiveValue{QLatin1StringView(key), QLatin1StringView(key), value, QStringLiteral("MB/s"), {}, {}};
        };
        m.apply({reading("a", 1), reading("b", 2), reading("a", 3)});
        QCOMPARE(changed.count(), 1);
        QCOMPARE(m.kind(), QStringLiteral("readings"));
        QCOMPARE(m.readings().size(), 2);
        QCOMPARE(m.readings().first().toMap().value(QStringLiteral("valueText")).toString(),
                 Units::format(3, QStringLiteral("MB/s")));
        // A point of a series with no chart is ignored.
        m.apply({point("unknown", 1, 1, "ns")});
        QCOMPARE(changed.count(), 1);
    }

    void etaCountsDownWithinATest()
    {
        tests::setStubTimeScale(1.0);
        startRuntime();
        rc().toggle(QStringLiteral("cpu"));
        QCOMPARE(rc().estimateText(), QStringLiteral("estimated 4 min 30 s"));
        QCOMPARE(rc().estimateOf(QStringLiteral("cpu")), QStringLiteral("~4 min 30 s"));
        rc().clearSelection();
        rc().toggle(QStringLiteral("ai"));  // a 30 s stub
        QSignalSpy finished(&rc(), &RunController::runFinished);
        QVERIFY(rc().start());
        QTRY_VERIFY_WITH_TIMEOUT(rc().runSubtitle().contains(QLatin1StringView("left")), 5000);
        const auto secondsLeft = [&] {
            return rc().timeLeftText().section(QLatin1Char(' '), 0, 0).toInt();
        };
        const int first = secondsLeft();
        QTest::qWait(3200);
        const int later = secondsLeft();
        QVERIFY2(later < first, qPrintable(QStringLiteral("%1 -> %2").arg(first).arg(later)));
        rc().stop();
        QVERIFY(finished.wait(20000));
    }

    void etaAndTitles()
    {
        tests::setStubTimeScale(1.0);
        startRuntime();
        rc().toggle(QStringLiteral("cpu"));
        QSignalSpy finished(&rc(), &RunController::runFinished);
        QVERIFY(rc().start());
        QTRY_VERIFY_WITH_TIMEOUT(rc().runSubtitle().contains(QLatin1StringView("left")), 5000);
        QVERIFY(rc().runSubtitle().startsWith(QLatin1StringView("Started")));
        QCOMPARE(rc().runTitle(), QStringLiteral("Running CPU"));
        rc().stop();
        QVERIFY(finished.wait(20000));
        QCOMPARE(rc().runTitle(), QStringLiteral("Run of CPU"));
        QVERIFY(!rc().runSubtitle().contains(QLatin1StringView("left")));
    }
};

QTEST_MAIN(TestRunController)
#include "tst_run_controller.moc"
