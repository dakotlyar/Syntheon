// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "app/controllers/app_controller.h"
#include "app/controllers/npu_setup_controller.h"
#include "app/controllers/run_controller.h"
#include "app/models/detail_blocks.h"
#include "app/models/options_model.h"
#include "core/busy_monitor.h"
#include "core/options.h"
#include "storage/run_repository.h"
#include "storage/storage.h"
#include "tests/common/stub_clock.h"
#include "tests/npu/models/pack_fetcher.h"

#include <QJSEngine>
#include <QObject>
#include <QQmlEngine>

#include <memory>
#include <vector>

// QML singleton "Fixtures" (module SyntheonTest): an OptionsModel with one
// option of every kind, for the editor tests, and the stub time scale. Declared
// at build time so qmllint sees it; main.cpp's Setup owns the one instance.
class Fixtures : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

public:
    inline static Fixtures *instance = nullptr;
    static Fixtures *create(QQmlEngine *, QJSEngine *)
    {
        Q_ASSERT(instance);
        QJSEngine::setObjectOwnership(instance, QJSEngine::CppOwnership);
        return instance;
    }

    // Stubs run at this fraction of their real time (tests only).
    Q_INVOKABLE void setStubScale(double scale) { sb::tests::setStubTimeScale(scale); }

    // The power state the app sees (AppController::setPowerForTest), so a
    // test doesn't depend on the host being on AC, on battery or without one.
    // chargePct -1 is "unknown". clearPower() goes back to the real readings.
    inline static sb::AppController *app = nullptr;
    // The interface hold (Phase 4a P10): what a running GPU test would ask for,
    // sent through the orchestrator's own signals.
    inline static sb::RunController *run = nullptr;
    inline static sb::Storage *storage = nullptr;
    inline static sb::NpuSetupController *setup = nullptr;
    Q_INVOKABLE void holdInterface(bool hold) { emit run->orchestrator().interfaceHold(0, hold); }
    Q_INVOKABLE void heldProgress(const QString &part, double fraction = 0.1)
    {
        sb::ProgressUpdate u;
        u.index = 0;
        u.testId = QStringLiteral("ai");
        u.fraction = fraction;
        u.stage = QStringLiteral("stage");
        u.part = part;
        emit run->orchestrator().progress(u);
    }
    // A value the running test measured: a reading, or (x >= 0) a chart point.
    Q_INVOKABLE void liveValue(const QString &key, const QString &label, double value, const QString &unit,
                               double x = -1, double xMax = -1)
    {
        sb::LiveValue v{key, label, value, unit, {}, {}};
        if (x >= 0)
            v.x = x;
        if (xMax >= 0)
            v.xMax = xMax;
        emit run->orchestrator().liveValue(0, v);
        run->flushLive();
    }
    // Stops what the running test reports from reaching the app, so a test can
    // see what the screen does on its own.
    Q_INVOKABLE void muteRun(bool mute) { run->orchestrator().blockSignals(mute); }
    // The running test's sub-test `index` ends with `status` (sb::Status).
    Q_INVOKABLE void endStep(const QString &testId, int index, int status)
    {
        const auto subs = run->registry().find(testId)->info().subTests;
        emit run->orchestrator().subTestChanged(0, subs.value(index).id, true, sb::Status(status));
        run->flushLive();
    }
    Q_INVOKABLE void logLines(int count)
    {
        for (int i = 0; i < count; ++i) {
            sb::LogLine l;
            l.message = QStringLiteral("line %1").arg(i);
            emit run->orchestrator().logLine(l);
        }
        run->flushLive();
    }
    // A table block as the C++ export builds it (buildDetailBlocks), so the QML test sees the real shape
    // of boldCells: "Shading" on DX12 bold.
    Q_INVOKABLE QVariantMap exportedBoldTable() const
    {
        sb::TableBlock t;
        t.columns = {QStringLiteral("Scene"), QStringLiteral("Vulkan"), QStringLiteral("DX12")};
        const auto row = [](const char *a, const char *b, const char *c) {
            return QVector<sb::DetailCell>{sb::DetailCell::literal(QString::fromUtf8(a)), sb::DetailCell::literal(QString::fromUtf8(b)),
                                           sb::DetailCell::literal(QString::fromUtf8(c))};
        };
        t.rows = {row("Geometry", "410 fps", "412 fps"), row("Shading", "205 fps", "199 fps"), row("Particles", "88 fps", "90 fps")};
        t.boldCells = {QPoint(2, 1)};
        sb::DetailLayout layout;
        layout.blocks.append({QString(), t});
        return sb::buildDetailBlocks(layout, sb::TestResult{}, QStringLiteral("t-gpu")).first().toMap();
    }
    // The NPU models (Phase 4d): the real Intel pack is the controller's pack (main.cpp), so
    // the sizes are the real ones. State without a network: phase "asking" | "downloading" | "idle";
    // missing < 0 = what is on disk, 0 = all there.
    Q_INVOKABLE void npuState(const QString &phase, double doneBytes = 0, int missing = -1, double mbps = 0)
    {
        run->npuPack().setStateForTest(phase, qint64(doneBytes), missing, mbps);
    }
    // kind: the sb::npu::FetchError value (Offline = 2, Certificate = 6, DiskSpace = 7).
    Q_INVOKABLE void npuFail(int kind, const QString &detail)
    {
        run->npuPack().failForTest(sb::npu::FetchError(kind), detail, 0,
                                   kind == int(sb::npu::FetchError::DiskSpace) ? QStringLiteral("Not enough space: needs 690 MB, 210 MB free") : QString());
    }
    Q_INVOKABLE void npuClear() { run->npuPack().clearStateForTest(); }
    Q_INVOKABLE void npuRunning(bool on) { run->npuPack().setRunning(on); }
    // The NPU setup (Phase 4d §4): made-up runtime pins, and the controller put in a state without an installer.
    // vendor: "intel" | "qualcomm" | "amd". scenario: see NpuSetupController::setScenarioForTest.
    Q_INVOKABLE void setupScenario(const QString &scenario, const QString &vendor = QStringLiteral("intel"), double doneMb = 412)
    {
        static const QVector<sb::npu::RuntimePin> pins = sb::NpuSetupController::samplePinsForTest();
        sb::NpuSetupController::Backend b;
        b.pinFor = [](sb::npu::NpuVendor v) -> const sb::npu::RuntimePin * {
            for (const sb::npu::RuntimePin &p : pins)
                if (p.vendor == v)
                    return &p;
            return nullptr;
        };
        b.vcMissing = [](const QString &arch) { return arch == QLatin1String("arm64"); };
        setup->setBackendForTest(b);
        setup->setScenarioForTest(scenario, vendor == QLatin1String("qualcomm") ? sb::npu::NpuVendor::Qualcomm
                                                                       : vendor == QLatin1String("amd") ? sb::npu::NpuVendor::Amd : sb::npu::NpuVendor::Intel, doneMb);
    }
    // The NPU card pickable (this PC may have no NPU), or back to what a PC without one shows.
    Q_INVOKABLE void offerNpu(bool on)
    {
        run->selection().setAvailability(QStringLiteral("npu"), on ? sb::Availability::available()
                                                                    : sb::Availability::unavailable(QStringLiteral("No supported NPU was found.")));
    }
    Q_INVOKABLE void setupClear() { setup->clearScenarioForTest(); }
    Q_INVOKABLE bool setupModelsTicked(bool on) { setup->setIncludeModels(on); return setup->includeModels(); }
    // The busy-PC check on made-up readings: the processor share (and the drive's MB/s, -1 = not read)
    // other programs use, and a clock that moves only when busySeconds() says. realBusy() goes back to the machine.
    Q_INVOKABLE void fakeBusy(double cpuPercent, double diskMBps = -1)
    {
        m_busyCpu = cpuPercent;
        m_busyDisk = diskMBps;
        run->setBusySamplerForTest([this] { return sb::BusySample{m_busyCpu, m_busyDisk}; }, [this] { return m_busyNow; });
    }
    Q_INVOKABLE void busySeconds(int n)
    {
        for (int i = 0; i < n; ++i) {
            m_busyNow += 1;
            run->busyTick();
        }
    }
    // Saves a made-up finished run whose PC was busy at the start (`startLoad` %, or -1 for no record) and whose
    // GPU test began busy at `gpuLoad` %; returns its uuid for Results.openRun().
    Q_INVOKABLE QString saveBusyRun(double startLoad, double gpuLoad)
    {
        sb::RunRecord r;
        r.uuid = QUuid::createUuid();
        r.status = sb::RunStatus::Completed;
        r.startedAt = QDateTime::currentDateTimeUtc();
        r.finishedAt = r.startedAt.addSecs(60);
        if (startLoad >= 0) {
            sb::BusyReading reading;
            reading.haveCpu = true;
            reading.cpuPercent = startLoad;
            const bool busy = startLoad >= sb::kBusyLevelPercent;
            r.system.data = sb::withBusyRecord({}, reading, busy, false, busy);
        }
        const auto test = [](const char *id, double load) {
            sb::TestResult t;
            t.testId = QLatin1String(id);
            t.status = sb::Status::Ok;
            t.score = 100;
            t.metrics.append({QStringLiteral("background.load"), {}, QStringLiteral("Background load"), load, QStringLiteral("%"),
                              sb::Direction::LowerIsBetter, false});
            return t;
        };
        r.tests = {test("cpu", startLoad < 0 ? 2 : startLoad), test("gpu", gpuLoad)};
        r.overall = 200;
        sb::RunRepository repo(storage->connection());
        repo.saveRun(r);
        return r.uuid.toString(QUuid::WithoutBraces);
    }
    // Saves a made-up run: tests = [{id, score (or -1 for none), status (sb::Status)}], at `minutesAgo`, on `machine`.
    // Returns its uuid for Results.openRun().
    Q_INVOKABLE QString saveRun(const QVariantList &tests, int status = int(sb::RunStatus::Completed), int minutesAgo = 0,
                                const QString &machine = QStringLiteral("example pc"), bool startToday = false)
    {
        sb::RunRecord r;
        r.uuid = QUuid::createUuid();
        r.status = sb::RunStatus(status);
        // startToday pins the run to the current local day for the Results "Today" line without touching the
        // time-of-day, so runs saved at different minutesAgo keep their order; otherwise stamp minutesAgo ago.
        r.startedAt = startToday ? QDate::currentDate().startOfDay().toUTC()
                                 : QDateTime::currentDateTimeUtc().addSecs(-60 * minutesAgo - 1200);
        r.finishedAt = r.startedAt.addSecs(1200);
        r.system.machineLabel = machine;
        if (tests.size() == 1 && tests.first().toMap().value("id").toString() == QLatin1String("battery"))
            r.kind = sb::RunKind::Exclusive;  // a Battery run runs alone
        r.system.data = QJsonObject{{"cpu", QJsonObject{{"name", "Made-up(R) Core(TM) 9 9999X"}}}};
        double sum = 0;
        for (const QVariant &v : tests) {
            const QVariantMap m = v.toMap();
            sb::TestResult t;
            t.testId = m.value("id").toString();
            t.status = sb::Status(m.value("status", int(sb::Status::Ok)).toInt());
            t.testVersion = m.value("testVersion", 1).toInt();
            t.formulaVersion = 1;
            if (m.contains(QStringLiteral("subtests")))
                t.options.insert(QStringLiteral("subtests"), m.value(QStringLiteral("subtests")).toStringList());
            if (const double score = m.value("score", -1).toDouble(); score >= 0) {
                t.score = score;
                if (t.testId != QLatin1String("battery"))
                    sum += score;
            }
            for (const QVariant &mv : m.value("metrics").toList()) {  // [{key, label, value, unit}]
                const QVariantMap mm = mv.toMap();
                t.metrics.append({mm.value("key").toString(), {}, mm.value("label").toString(), mm.value("value").toDouble(), mm.value("unit").toString(),
                                  sb::Direction::HigherIsBetter, false});
            }
            if (!m.value("reason").toString().isEmpty())
                t.statusReason = m.value("reason").toString();
            r.tests.append(t);
        }
        r.overall = r.tests.isEmpty() || sum == 0 ? std::nullopt : std::optional<double>(m_overrideOverall >= 0 ? m_overrideOverall : sum);
        sb::RunRepository(storage->connection()).saveRun(r);
        return r.uuid.toString(QUuid::WithoutBraces);
    }
    // The next saveRun() stores this overall instead of the sum (an older run whose total disagrees); -1 = the sum.
    Q_INVOKABLE void overrideOverall(double v) { m_overrideOverall = v; }
    Q_INVOKABLE void realBusy() { run->setBusySamplerForTest(nullptr, nullptr); }
    Q_INVOKABLE void setPower(bool present, bool acOnline, double chargePct)
    {
        sb::BatteryInfo b;
        b.present = present;
        b.acOnline = acOnline;
        b.chargePct = chargePct;
        app->setPowerForTest(b);
    }
    Q_INVOKABLE void clearPower() { app->setPowerForTest(std::nullopt); }

    Q_INVOKABLE QObject *allKindsModel()
    {
        sb::OptionSchema s;
        sb::OptionDef b;
        b.key = QStringLiteral("flag"); b.label = QStringLiteral("A flag"); b.kind = sb::OptionKind::Bool; b.defaultValue = true;
        s.options.append(b);
        sb::OptionDef m;
        m.key = QStringLiteral("multi"); m.label = QStringLiteral("Runtimes"); m.kind = sb::OptionKind::MultiSelect;
        m.items = {{QStringLiteral("a"), QStringLiteral("Alpha")}, {QStringLiteral("b"), QStringLiteral("Beta")},
                   {QStringLiteral("c"), QStringLiteral("Gamma"), false, QStringLiteral("no Intel device")},
                   // a label that already carries its reason: shown once, not twice
                   {QStringLiteral("d"), QStringLiteral("Delta (no NVIDIA GPU)"), false, QStringLiteral("no NVIDIA GPU")}};
        m.defaultValue = QStringList{QStringLiteral("a")};
        s.options.append(m);
        sb::OptionDef seg;
        seg.key = QStringLiteral("seg"); seg.label = QStringLiteral("Profile"); seg.kind = sb::OptionKind::SingleSelect;
        seg.presentation = sb::SelectPresentation::Segmented;
        seg.items = {{QStringLiteral("l"), QStringLiteral("Light")}, {QStringLiteral("m"), QStringLiteral("Mixed")}};
        seg.defaultValue = QStringLiteral("m");
        s.options.append(seg);
        sb::OptionDef drop;
        drop.key = QStringLiteral("drop"); drop.label = QStringLiteral("Buffer"); drop.kind = sb::OptionKind::SingleSelect;
        drop.items = {{QStringLiteral("s"), QStringLiteral("256 MiB")}, {QStringLiteral("g"), QStringLiteral("1 GiB")}};
        drop.defaultValue = QStringLiteral("g");
        s.options.append(drop);
        sb::OptionDef dyn;
        dyn.key = QStringLiteral("dyn"); dyn.label = QStringLiteral("Drive"); dyn.kind = sb::OptionKind::DynamicSelect;
        dyn.items = {{QStringLiteral("/"), QStringLiteral("/"), true, {}, QStringLiteral("NVMe · 812 GB free · btrfs")},
                     {QStringLiteral("/mnt"), QStringLiteral("/mnt")}};
        dyn.defaultValue = QStringLiteral("/");
        s.options.append(dyn);
        sb::OptionDef num;
        num.key = QStringLiteral("num"); num.label = QStringLiteral("Duration"); num.kind = sb::OptionKind::Number;
        num.minimum = 5; num.maximum = 60; num.step = 5; num.unit = QStringLiteral("s"); num.defaultValue = 10.0;
        s.options.append(num);
        sb::OptionDef path;
        path.key = QStringLiteral("path"); path.label = QStringLiteral("Folder"); path.kind = sb::OptionKind::Path;
        path.defaultValue = QString();
        s.options.append(path);
        sb::OptionDef info;
        info.key = QStringLiteral("info"); info.label = QStringLiteral("Window"); info.kind = sb::OptionKind::Info;
        info.infoValue = QStringLiteral("1280×720"); info.infoTone = sb::Tone::Good;
        s.options.append(info);
        sb::OptionDef warn;
        warn.key = QStringLiteral("longinfo"); warn.label = QStringLiteral("Models"); warn.kind = sb::OptionKind::Info;
        warn.infoValue = QStringLiteral("Specific models and precisions are Phase 6 open questions.");
        warn.infoTone = sb::Tone::Warn;
        s.options.append(warn);

        auto *values = new sb::OptionValues;
        m_values.push_back(std::unique_ptr<sb::OptionValues>(values));
        auto *model = new sb::OptionsModel(s, values, this);
        model->setSchema(s);
        return model;
    }

private:
    std::vector<std::unique_ptr<sb::OptionValues>> m_values;

private:
    double m_overrideOverall = -1;
    double m_busyCpu = 3, m_busyDisk = -1, m_busyNow = 0;
};
