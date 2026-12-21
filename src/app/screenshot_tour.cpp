// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/screenshot_tour.h"

#include "app/app_runtime.h"
#include "storage/run_repository.h"
#include "app/controllers/run_controller.h"
#include "core/busy_monitor.h"
#include "core/itest.h"
#include "sysinfo/system_info.h"
#include "syntheon_version.h"

#include <QCoreApplication>
#include <QPointF>
#include <QDir>
#include <QImage>
#include <QJsonArray>
#include <QJsonObject>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTimer>

#include <functional>

namespace sb {

ScreenshotTour::ScreenshotTour(QQuickWindow *window, AppRuntime &runtime, QString folder, QObject *parent)
    : QObject(parent), m_window(window), m_runtime(runtime), m_folder(std::move(folder))
{
    const QString wanted = qEnvironmentVariable("SYNTHEON_TOUR_SECTIONS");
    // Section names end up in file names: only the known ones are accepted,
    // so nothing here can name a path ("../x").
    const QStringList known{QStringLiteral("run"),     QStringLiteral("progress"), QStringLiteral("results"), QStringLiteral("history"),
                            QStringLiteral("compare"), QStringLiteral("system"),   QStringLiteral("settings")};
    for (const QString &s : wanted.split(QLatin1Char(','), Qt::SkipEmptyParts)) {
        if (known.contains(s) && !m_sections.contains(s))
            m_sections.append(s);
    }
    if (m_sections.isEmpty())
        m_sections = known;
    QDir().mkpath(m_folder);
}

void ScreenshotTour::start()
{
    QTimer::singleShot(1500, this, &ScreenshotTour::prepare);  // let the first frame, system info and fonts settle
}

// SYNTHEON_TOUR_SELECT=cpu,battery ticks those tests first; SYNTHEON_TOUR_TAB
// picks the option tab to show.
void ScreenshotTour::prepare()
{
    // SYNTHEON_TOUR_SIZE=1100x2600 resizes the window first, so a whole
    // Detail page fits in one image (a mockup comparison).
    if (const QStringList size = qEnvironmentVariable("SYNTHEON_TOUR_SIZE").split(QLatin1Char('x')); size.size() == 2) {
        bool okW = false, okH = false;
        const int w = size[0].toInt(&okW), h = size[1].toInt(&okH);
        if (okW && okH && w >= 640 && h >= 480 && w <= 4000 && h <= 8000)
            m_window->resize(w, h);
    }
    // The first-run dialog covers every screen; SYNTHEON_TOUR_SECTIONS=firstrun
    // leaves it up (the tour then shows the Run screen behind it).
    if (qEnvironmentVariable("SYNTHEON_TOUR_FIRSTRUN").isEmpty())
        m_runtime.settings().setFirstRunDone(true);
    if (qEnvironmentVariableIntValue("SYNTHEON_TOUR_GALLERY") != 0) {
        gallery();
        return;
    }
    for (const QString &id : qEnvironmentVariable("SYNTHEON_TOUR_SELECT").split(QLatin1Char(','), Qt::SkipEmptyParts))
        m_runtime.run().selection().setSelected(id, true);
    const QString tab = qEnvironmentVariable("SYNTHEON_TOUR_TAB");
    if (!tab.isEmpty())
        m_runtime.run().setActiveTab(tab);
    // SYNTHEON_TOUR_SEED=N adds N made-up saved runs (History / Compare
    // screenshots); the newest N are ticked for Compare.
    if (const int n = qEnvironmentVariableIntValue("SYNTHEON_TOUR_SEED"); n > 0)
        seedRuns(n);
    // SYNTHEON_TOUR_SIMULATE=cpu=error,ram=na sets those stubs' Simulate
    // option (Error / N/A outcomes on Progress and Results).
    for (const QString &pair : qEnvironmentVariable("SYNTHEON_TOUR_SIMULATE").split(QLatin1Char(','), Qt::SkipEmptyParts)) {
        const QStringList kv = pair.split(QLatin1Char('='));
        if (kv.size() == 2)
            m_runtime.run().setOption(kv[0], QStringLiteral("simulate"), kv[1]);
    }
    // SYNTHEON_TOUR_SEED_BATTERY=1 adds a made-up Battery run, the newest.
    if (qEnvironmentVariableIntValue("SYNTHEON_TOUR_SEED_BATTERY") != 0)
        seedBatteryRun();
    // SYNTHEON_TOUR_BASELINE=oldest makes the oldest compared run the baseline.
    if (qEnvironmentVariable("SYNTHEON_TOUR_BASELINE") == QLatin1StringView("oldest")) {
        const QVariantList runs = m_runtime.compare().runs();
        if (!runs.isEmpty())
            m_runtime.compare().setBaseline(runs.last().toMap().value(QStringLiteral("uuid")).toString());
    }
    // SYNTHEON_TOUR_BANNER=1 shows a notice banner across the top.
    if (qEnvironmentVariableIntValue("SYNTHEON_TOUR_BANNER") != 0)
        m_runtime.startup().setInstanceWarning(QStringLiteral("A second Syntheon can't ask this one to come to the front (sample notice)."));
    // SYNTHEON_TOUR_PC=made-up shows a made-up PC (names that belong to nobody); SYNTHEON_TOUR_CPUNAME=<text>
    // sets its processor's name (a long one). SYNTHEON_TOUR_POWER=ac|battery|none fakes the power state.
    if (qEnvironmentVariable("SYNTHEON_TOUR_PC") == QLatin1StringView("made-up"))
        useMadeUpPc();
    if (const QString power = qEnvironmentVariable("SYNTHEON_TOUR_POWER"); !power.isEmpty()) {
        BatteryInfo b;
        b.present = power != QLatin1StringView("none");
        b.acOnline = power == QLatin1StringView("ac");
        b.chargePct = b.present ? 100 : -1;
        m_runtime.app().setPowerForTest(b);
    }
    // SYNTHEON_TOUR_SEED_BUSY=1 adds a made-up run that began on a busy PC (a GPU test that did too) and
    // SYNTHEON_TOUR_BUSY_RESULT=1 shows it on Results instead of this session's run.
    if (qEnvironmentVariableIntValue("SYNTHEON_TOUR_SEED_BUSY") != 0)
        m_busyRunUuid = seedBusyRun();
    // SYNTHEON_TOUR_BUSY=busy|waiting|gaveup asks Start on a PC that reads 31% busy, and (waiting, gaveup)
    // presses Wait, then lets 5 minutes pass on a made-up clock. Everything is made-up readings.
    if (const QString busy = qEnvironmentVariable("SYNTHEON_TOUR_BUSY"); !busy.isEmpty())
        askBusy(busy);
    // SYNTHEON_TOUR_RESULTS=full|partial|nothing|battery saves a made-up run of the made-up PC (with an earlier one of the
    // same PC, so the rows say what changed) and shows it on Results. Its numbers are invented; only the pages are real.
    if (const QString kind = qEnvironmentVariable("SYNTHEON_TOUR_RESULTS"); !kind.isEmpty())
        m_busyRunUuid = seedPageRun(kind);
    // SYNTHEON_TOUR_HISTORY=marks saves five runs of the made-up PC, one of each kind History marks (full, stopped, Battery,
    // closed during the run, older scoring). SYNTHEON_TOUR_COMPARE=2|3 then ticks that many of the newest for Compare.
    if (qEnvironmentVariable("SYNTHEON_TOUR_HISTORY") == QLatin1StringView("marks")) {
        seedPageRun(QStringLiteral("full"), 4000, false, true);       // the oldest, with older scoring
        seedPageRun(QStringLiteral("closed"), 3000, false, false);
        seedPageRun(QStringLiteral("battery"), 2000, false, false);
        seedPageRun(QStringLiteral("partial"), 1000, false, false);
        m_busyRunUuid = seedPageRun(QStringLiteral("full"), 0, false, false);
        m_runtime.history().reload();
        if (const int n = qEnvironmentVariableIntValue("SYNTHEON_TOUR_COMPARE"); n >= 2) {
            RunRepository repo(m_runtime.storage().connection());
            QStringList ids;
            for (const auto &sum : repo.listRuns(0, 5))
                if (sum.status != RunStatus::Interrupted && !sum.testIds.contains(QStringLiteral("battery")))
                    ids << sum.uuid.toString(QUuid::WithoutBraces);
            ids = ids.mid(0, n);
            for (const QString &id : ids)
                m_runtime.history().toggleChecked(id);
            m_runtime.compare().setRuns(ids);
        }
    }
    // SYNTHEON_TOUR_RUN=1 starts the ticked tests; screenshots then wait
    // SYNTHEON_TOUR_DELAY ms (default 600) so a run can get under way, or finish.
    if (qEnvironmentVariableIntValue("SYNTHEON_TOUR_RUN") != 0)
        m_runtime.run().start();
    // SYNTHEON_TOUR_DIALOG=<name> opens one of the app's dialogs over every
    // screenshot, with sample text (only the dialogs listed here).
    if (const QString dialog = qEnvironmentVariable("SYNTHEON_TOUR_DIALOG"); !dialog.isEmpty())
        openDialog(dialog);
    bool ok = false;
    const int delay = qEnvironmentVariable("SYNTHEON_TOUR_DELAY").toInt(&ok);
    QTimer::singleShot(ok ? delay : 600, this, &ScreenshotTour::step);
}

void ScreenshotTour::openDialog(const QString &name)
{
    static const QHash<QString, QPair<QString, QVariantMap>> known{
        {QStringLiteral("storage"), {QStringLiteral("StorageProblemDialog"),
                                     {{QStringLiteral("message"), QStringLiteral("The history file at /home/you/.local/share/Syntheon/syntheon.db "
                                                                                  "is damaged or isn't a Syntheon history (file is not a database). "
                                                                                  "It was left untouched.")}}}},
        {QStringLiteral("newer"), {QStringLiteral("StorageProblemDialog"),
                                   {{QStringLiteral("newerVersion"), true},
                                    {QStringLiteral("message"), QStringLiteral("The saved runs in /home/you/.local/share/Syntheon were made by a newer Syntheon.")}}}},
        {QStringLiteral("auth"), {QStringLiteral("AuthDialog"), {{QStringLiteral("message"), QStringLiteral("The administrator prompt was dismissed.")}}}},
        {QStringLiteral("inuse"), {QStringLiteral("InUseDialog"), {}}},
        {QStringLiteral("recovery"), {QStringLiteral("RecoveryNoticeDialog"), {{QStringLiteral("message"), QStringLiteral("The run from 14:02 was interrupted")}}}},
        {QStringLiteral("firstrun"), {QStringLiteral("FirstRunDialog"), {}}},
        {QStringLiteral("authwaiting"), {QStringLiteral("AuthDialog"), {{QStringLiteral("authorising"), true}}}},
        {QStringLiteral("licenses"), {QStringLiteral("LicensesDialog"), {}}},
        {QStringLiteral("removeruntime"), {QStringLiteral("NpuRemoveDialog"), {{QStringLiteral("kind"), QStringLiteral("runtime")}}}},
        {QStringLiteral("removemodels"), {QStringLiteral("NpuRemoveDialog"), {{QStringLiteral("kind"), QStringLiteral("models")}}}},
    };
    const auto it = known.constFind(name);
    QQmlEngine *engine = qmlEngine(m_window);
    if (it == known.constEnd() || !engine || !m_window->contentItem()) {
        qWarning("screenshot tour: unknown dialog '%s'", qPrintable(name));
        return;
    }
    QQmlComponent component(engine, QStringLiteral("Syntheon"), it->first);
    QVariantMap props = it->second;
    props.insert(QStringLiteral("parent"), QVariant::fromValue(static_cast<QObject *>(m_window->contentItem())));
    QObject *dialog = component.createWithInitialProperties(props);
    if (!dialog) {
        qWarning("screenshot tour: %s", qPrintable(component.errorString()));
        return;
    }
    dialog->setParent(this);
    m_dialog = dialog;
    QMetaObject::invokeMethod(dialog, "open");
}

void ScreenshotTour::useMadeUpPc()
{
    SystemInfo info;
    info.machine.hostname = QStringLiteral("example-pc");
    info.cpu.name = qEnvironmentVariable("SYNTHEON_TOUR_CPUNAME", QStringLiteral("Intel(R) Core(TM) Ultra 7 268V"));
    info.cpu.cores = 8;
    info.cpu.threads = 8;
    info.memory.totalBytes = qint64(31.5 * 1024 * 1024 * 1024);
    info.memory.modulesKnown = true;
    for (int i = 0; i < 2; ++i) {
        MemoryModule m;
        m.sizeBytes = qint64(16) * 1024 * 1024 * 1024;
        m.type = QStringLiteral("LPDDR5X");
        info.memory.modules.append(m);
    }
    GpuInfo gpu;
    gpu.name = qEnvironmentVariable("SYNTHEON_TOUR_GPUNAME", QStringLiteral("Intel(R) Arc(TM) 140V GPU"));
    info.gpus.append(gpu);
    NpuInfo npu;
    npu.name = QStringLiteral("Intel(R) AI Boost");
    info.npus.append(npu);
    VolumeInfo vol;
    vol.mount = QStringLiteral("C:");
    vol.totalBytes = 1'000'204'886'016;
    vol.freeBytes = 612'000'000'000;
    vol.bus = QStringLiteral("NVMe");
    vol.kind = QStringLiteral("SSD");
    vol.model = QStringLiteral("Example SSD");
    info.volumes.append(vol);
    info.os.name = QStringLiteral("Windows 11");
    info.battery.present = true;
    info.battery.acOnline = true;
    info.battery.chargePct = 100;
    m_runtime.app().setSystemInfoForTest(info);
    emit m_runtime.app().systemInfoChanged();
}

void ScreenshotTour::askBusy(const QString &state)
{
    struct Fake {
        double now = 0;
    };
    static Fake fake;
    RunController &run = m_runtime.run();
    run.setBusySamplerForTest([] { return BusySample{31.0, -1}; }, [] { return fake.now; });
    const auto go = [this, state, &run] {
        const auto seconds = [&run](int n) {
            for (int i = 0; i < n; ++i) {
                fake.now += 1;
                run.busyTick();
            }
        };
        seconds(10);
        run.requestStart();
        if (state == QLatin1StringView("waiting") || state == QLatin1StringView("gaveup")) {
            run.busyWait();
            if (state == QLatin1StringView("gaveup"))
                seconds(kBusyGiveUpSeconds);
            else
                seconds(2);
        }
    };
    // Readings are dropped while the hardware is being checked, so wait for that to end.
    if (run.probing()) {
        auto *connection = new QMetaObject::Connection;
        *connection = connect(&run, &RunController::probingChanged, this, [&run, go, connection] {
            if (run.probing())
                return;
            QObject::disconnect(*connection);
            delete connection;
            go();
        });
    } else {
        go();
    }
}

QString ScreenshotTour::seedBusyRun()
{
    RunRepository repo(m_runtime.storage().connection());
    RunRecord r;
    r.uuid = QUuid::createUuid();
    r.status = RunStatus::Completed;
    r.startedAt = QDateTime::currentDateTimeUtc().addSecs(-1500);
    r.finishedAt = r.startedAt.addSecs(21 * 60);
    r.appVersion = QStringLiteral(SYNTHEON_DISPLAY_VERSION);
    r.system.machineLabel = QStringLiteral("Example PC");
    BusyReading reading;
    reading.haveCpu = true;
    reading.cpuPercent = 31;
    r.system.data = withBusyRecord({}, reading, true, false, true);
    for (const auto &[id, load, score] : {std::tuple{"cpu", 31.0, 1284.0}, std::tuple{"ram", 4.0, 612.0}, std::tuple{"gpu", 22.0, 1500.0}}) {
        TestResult t;
        t.testId = QLatin1String(id);
        t.status = Status::Ok;
        t.score = score;
        t.formulaVersion = 1;
        t.metrics = {{QStringLiteral("headline"), {}, QStringLiteral("Headline"), score * 3.1, QStringLiteral("points"), Direction::HigherIsBetter, true},
                     {QStringLiteral("background.load"), {}, QStringLiteral("Background load"), load, QStringLiteral("%"), Direction::LowerIsBetter, false}};
        r.tests.append(t);
    }
    r.overall = computeOverall(r.tests, [](const QString &) { return true; });
    repo.saveRun(r);
    m_runtime.history().reload();
    return r.uuid.toString(QUuid::WithoutBraces);
}

// npuVendor ("intel", "qualcomm" or "amd") fills the NPU result the way a testVersion 2 run does: the device, the models, the
// request for the top speed and the CPU use, and for Qualcomm and AMD the decode-only LLM rate. AMD's run has no detect
// workload, so its NPU total is over the other two (Phase 4e).
QString ScreenshotTour::seedPageRun(const QString &kind, int ageMinutes, bool withEarlier, bool oldScoring, double scale,
                                    const QString &npuVendor)
{
    RunRepository repo(m_runtime.storage().connection());
    const SystemSnapshot snapshot = m_runtime.app().systemInfo().toSnapshot();
    // The labels the real tests store for these keys (a metric is never shown under its key).
    static const QHash<QString, QString> labels{
        {QStringLiteral("int.rate"), QStringLiteral("Integer")},
        {QStringLiteral("fp.rate"), QStringLiteral("Floating point")},
        {QStringLiteral("single.mark"), QStringLiteral("Single-thread mark")},
        {QStringLiteral("latency.dram"), QStringLiteral("DRAM latency")},
        {QStringLiteral("bandwidth.read"), QStringLiteral("Read bandwidth")},
        {QStringLiteral("seq1m_q8t1.read"), QStringLiteral("Seq 1M Q8T1 read")},
        {QStringLiteral("seq1m_q8t1.write"), QStringLiteral("Seq 1M Q8T1 write")},
        {QStringLiteral("seq1m_q1t1.read"), QStringLiteral("Seq 1M Q1T1 read")},
        {QStringLiteral("seq1m_q1t1.write"), QStringLiteral("Seq 1M Q1T1 write")},
        {QStringLiteral("rnd4k_q32t1.read_iops"), QStringLiteral("Random 4K Q32T1 read IOPS")},
        {QStringLiteral("rnd4k_q32t1.write_iops"), QStringLiteral("Random 4K Q32T1 write IOPS")},
        {QStringLiteral("rnd4k_q1t1.read_iops"), QStringLiteral("Random 4K Q1T1 read IOPS")},
        {QStringLiteral("rnd4k_q1t1.write_iops"), QStringLiteral("Random 4K Q1T1 write IOPS")},
        {QStringLiteral("mixed.throughput"), QStringLiteral("Mixed throughput")},
        {QStringLiteral("mixed.iops"), QStringLiteral("Mixed IOPS")},
        {QStringLiteral("latency.p50"), QStringLiteral("p50 latency")},
        {QStringLiteral("latency.p99"), QStringLiteral("p99 latency")},
        {QStringLiteral("latency.p999"), QStringLiteral("p99.9 latency")},
        {QStringLiteral("wear.write_gb"), QStringLiteral("Data written")},
        {QStringLiteral("target.kind"), QStringLiteral("Drive kind")},
        {QStringLiteral("gpu.name"), QStringLiteral("GPU")},
        {QStringLiteral("classify.imgs"), QStringLiteral("Classification throughput")},
        {QStringLiteral("detect.imgs"), QStringLiteral("Detection throughput")},
        {QStringLiteral("llm.tps"), QStringLiteral("Generation throughput")},
    };
    const auto labelOf = [](const char *key) { return labels.value(QLatin1String(key), QLatin1String(key)); };
    const auto num = [labelOf](TestResult &t, const char *key, double v, const char *unit, bool headline = false) {
        t.metrics.append({QLatin1String(key), {}, labelOf(key), v, QLatin1String(unit), Direction::HigherIsBetter, headline});
    };
    const auto text = [labelOf](TestResult &t, const char *key, const QString &v) {
        t.metrics.append({QLatin1String(key), {}, labelOf(key), v, {}, Direction::Neutral, false});
    };
    const auto make = [&](double factor, bool full) {
        RunRecord r;
        r.uuid = QUuid::createUuid();
        r.status = RunStatus::Completed;
        r.startedAt = QDateTime::currentDateTimeUtc().addSecs(factor == 1.0 ? -1500 - 60 * ageMinutes : -3 * 86400);
        r.finishedAt = r.startedAt.addSecs(22 * 60);
        r.appVersion = QStringLiteral(SYNTHEON_DISPLAY_VERSION);
        r.system = snapshot;
        if (npuVendor == QLatin1StringView("qualcomm") || npuVendor == QLatin1StringView("amd")) {  // the page names the NPU the run's PC had
            const bool amdPc = npuVendor == QLatin1StringView("amd");
            r.system.data.insert(QStringLiteral("npus"), QJsonArray{QJsonObject{{QStringLiteral("name"), amdPc ? QStringLiteral("AMD Example NPU") : QStringLiteral("Example Hexagon NPU")},
                                                                                  {QStringLiteral("vendor"), amdPc ? QStringLiteral("AMD") : QStringLiteral("Qualcomm")}}});
        }
        const auto test = [&](const char *id, double score, std::initializer_list<std::pair<const char *, double>> subs) {
            TestResult t;
            t.testId = QLatin1String(id);
            t.status = Status::Ok;
            t.score = score * factor * scale;
            if (const ITest *info = m_runtime.run().registry().find(t.testId)) {
                t.testVersion = info->info().testVersion + (oldScoring ? 1 : 0);
                t.formulaVersion = info->info().formulaVersion;
            }
            for (const auto &[sub, f] : subs)
                t.subResults.append({QLatin1String(sub), Status::Ok, {}, score * factor * scale * f});
            return t;
        };
        TestResult cpu = test("cpu", 1284, {{"int", 1.04}, {"fp", 1.0}, {"simd", 1.1}, {"compress", 0.9}, {"crypto", 1.2}, {"sort", 0.95}, {"physics", 0.8}});
        num(cpu, "int.rate", 52400, "MOps/s");
        num(cpu, "fp.rate", 31200, "MOps/s");
        num(cpu, "single.mark", 1352, "points", true);
        TestResult ram = test("ram", 612, {{"latency", 1.05}, {"bandwidth", 0.95}, {"loaded", 0.9}});
        num(ram, "latency.dram", 74.2, "ns", true);
        num(ram, "bandwidth.read", 72.4e0, "GB/s", true);
        TestResult storage = test("storage", 938, {{"seq1m_q8t1", 1.02}, {"seq1m_q1t1", 1.0}, {"rnd4k_q32t1", 0.99}, {"rnd4k_q1t1", 0.96}, {"mixed", 1.06}, {"latency", 1.0}});
        storage.options.insert(QStringLiteral("drive"), QStringLiteral("C:"));
        num(storage, "seq1m_q8t1.read", 7012, "MB/s", true);
        num(storage, "seq1m_q8t1.write", 6850, "MB/s");
        num(storage, "seq1m_q1t1.read", 3908, "MB/s");
        num(storage, "seq1m_q1t1.write", 3745, "MB/s");
        num(storage, "rnd4k_q32t1.read_iops", 82400, "IOPS");
        num(storage, "rnd4k_q32t1.write_iops", 61200, "IOPS");
        num(storage, "rnd4k_q1t1.read_iops", 19400, "IOPS");
        num(storage, "rnd4k_q1t1.write_iops", 18100, "IOPS");
        num(storage, "mixed.throughput", 1110, "MB/s");
        num(storage, "mixed.iops", 86900, "IOPS");
        num(storage, "latency.p50", 64, "µs");
        num(storage, "latency.p99", 210, "µs");
        num(storage, "latency.p999", 1840, "µs");
        num(storage, "wear.write_gb", 190, "GB");
        text(storage, "target.kind", QStringLiteral("SSD"));
        TestResult gpu = test("gpu", 1206, {{"scenes3d", 1.0}, {"native2d", 1.1}, {"fill2d", 0.9}});
        text(gpu, "gpu.name", QStringLiteral("Intel(R) Arc(TM) 140V GPU"));
        TestResult npu = test("npu", 1003, {{"classify", 1.0}, {"detect", 1.05}, {"llm", 0.95}});
        num(npu, "classify.imgs", 1450, "img/s", true);
        num(npu, "detect.imgs", 826, "img/s", true);
        num(npu, "llm.tps", 50.4, "tok/s", true);
        if (!npuVendor.isEmpty()) {
            const bool qc = npuVendor == QLatin1StringView("qualcomm");
            const bool amd = npuVendor == QLatin1StringView("amd");
            const auto str = [&npu](const char *key, const QString &v) {
                npu.metrics.append({QLatin1String(key), {}, QLatin1String(key), v, {}, Direction::Neutral, false});
            };
            str("device.vendor", qc ? QStringLiteral("Qualcomm") : amd ? QStringLiteral("AMD") : QStringLiteral("Intel"));
            str("device.name", qc ? QStringLiteral("Example Hexagon NPU") : amd ? QStringLiteral("AMD Example NPU") : QStringLiteral("Intel(R) AI Boost"));
            str("device.driver", qc ? QStringLiteral("1.0.0.0 (example)") : amd ? QStringLiteral("32.0.20102.4480 (example)") : QStringLiteral("32.0.100.0 (example)"));
            str("device.runtime", qc ? QStringLiteral("Example QNN runtime 2.0") : amd ? QStringLiteral("Ryzen AI 1.9.0 (example)") : QStringLiteral("OpenVINO 2026.0 (example)"));
            str("engine.name", qc ? QStringLiteral("Qualcomm NPU engine") : amd ? QStringLiteral("AMD NPU engine") : QStringLiteral("OpenVINO NPU"));
            str("model.classify", QStringLiteral("example-classifier · INT8"));
            if (!amd)
                str("model.detect", QStringLiteral("example-detector · INT8"));
            str("model.llm", amd ? QStringLiteral("example-llama-1b · INT4") : QStringLiteral("example-llm · INT4"));
            str("models.pack_version", QStringLiteral("example-1"));
            str("npu.perf_request", qc ? QStringLiteral("qualcomm:v81-genie-vote") : amd ? QStringLiteral("amd:pmode-turbo") : QStringLiteral("intel:spin_poll"));
            if (qc || amd)
                str("llm.rate_basis", QStringLiteral("decode"));
            if (amd) {   // no detect: the NPU total is over classify and the LLM, and the result says so
                str("llm.note", QStringLiteral("LLM: Llama 3.2 1B. AMD has no NPU build of the reference model (TinyLlama 1.1B), so this part isn't like for like."));
                npu.metrics.removeIf([](const Metric &m) { return m.key == QLatin1String("detect.imgs"); });
                npu.subResults[1] = {QStringLiteral("detect"), Status::NotAvailable, QStringLiteral("Object detection isn't available on AMD NPUs yet"), std::nullopt};
                str("npu.score_basis", QStringLiteral("2_of_3"));
            }
            npu.metrics.append({QStringLiteral("npu.host_cpu"), {}, QStringLiteral("CPU use (average)"), qc ? 0.4 : 1.1, QStringLiteral("cores"),
                                Direction::Neutral, false});
            npu.testVersion = 2;
        }
        r.tests = {cpu, ram, storage, gpu};
        if (full)
            r.tests.append(npu);
        return r;
    };
    // The earlier run (a little slower on some tests, so the rows have changes), then the one shown.
    if (withEarlier) {
        RunRecord earlier = make(0.97, false);
        earlier.overall = computeOverall(earlier.tests, [](const QString &) { return true; });
        repo.saveRun(earlier);
    }
    RunRecord r = make(1.0, true);
    if (kind == QLatin1StringView("partial")) {
        r.status = RunStatus::Stopped;
        r.tests.resize(2);
        for (const QString &id : {QStringLiteral("storage"), QStringLiteral("gpu"), QStringLiteral("npu")}) {
            TestResult t;
            t.testId = id;
            t.status = id == QLatin1StringView("storage") ? Status::Error : id == QLatin1StringView("gpu") ? Status::Cancelled : Status::NotAvailable;
            t.statusReason = id == QLatin1StringView("storage") ? QStringLiteral("The drive stopped responding.")
                             : id == QLatin1StringView("gpu") ? QStringLiteral("You stopped the run before this test finished.")
                                                              : QStringLiteral("No supported NPU was found on this PC. It isn't counted.");
            r.tests.append(t);
        }
    } else if (kind == QLatin1StringView("subset")) {
        // A CLI run of some sub-tests only (-s): sub-scores, no total.
        r.tests.resize(1);
        r.tests[0].score.reset();
        r.tests[0].options.insert(QString(kSubTestsOptionKey), QStringList{QStringLiteral("single_thread")});
    } else if (kind == QLatin1StringView("nothing")) {
        for (TestResult &t : r.tests) {
            t.score.reset();
            t.subResults.clear();
            t.status = Status::Error;
            t.statusReason = QStringLiteral("The test stopped before it measured anything.");
        }
    } else if (kind == QLatin1StringView("closed")) {
        r.status = RunStatus::Interrupted;
        r.tests.resize(1);
        r.tests[0].score.reset();
        r.tests[0].subResults.clear();
        r.tests[0].status = Status::Interrupted;
        r.tests[0].statusReason = QStringLiteral("Syntheon closed before this test finished");
    } else if (kind == QLatin1StringView("battery")) {
        TestResult t;
        t.testId = QStringLiteral("battery");
        t.status = Status::Ok;
        t.score = 900;
        t.options.insert(QStringLiteral("profile"), QStringLiteral("mixed"));
        t.metrics = {{QStringLiteral("runtime"), {}, QStringLiteral("Battery life"), 402.0, QStringLiteral("min"), Direction::HigherIsBetter, true}};
        r.tests = {t};
    }
    r.overall = computeOverall(r.tests, [](const QString &id) { return id != QLatin1StringView("battery"); });
    if (kind == QLatin1StringView("nothing") || kind == QLatin1StringView("battery") || kind == QLatin1StringView("closed"))
        r.overall.reset();
    if (kind == QLatin1StringView("battery"))
        r.kind = RunKind::Exclusive;
    repo.saveRun(r);
    m_runtime.history().reload();
    return r.uuid.toString(QUuid::WithoutBraces);
}

void ScreenshotTour::seedRuns(int n)
{
    RunRepository repo(m_runtime.storage().connection());
    QStringList ids;
    for (int i = 0; i < n; ++i) {
        RunRecord r;
        r.uuid = QUuid::createUuid();
        r.status = i == 1 ? RunStatus::Stopped : RunStatus::Completed;
        r.startedAt = QDateTime::currentDateTimeUtc().addDays(-(n - i) * 3);
        r.finishedAt = r.startedAt.addSecs(900);
        r.appVersion = QStringLiteral(SYNTHEON_DISPLAY_VERSION);
        r.system.machineLabel = QStringLiteral("Example laptop");
        for (const QString &id : {QStringLiteral("cpu"), QStringLiteral("ram"), QStringLiteral("storage")}) {
            if (i == 1 && id != QLatin1StringView("cpu"))
                continue;
            TestResult t;
            t.testId = id;
            t.status = Status::Ok;
            t.score = (id == QLatin1StringView("cpu") ? 1200.0 : id == QLatin1StringView("ram") ? 600.0 : 900.0) * (1.0 + 0.07 * i);
            t.formulaVersion = (i == 0 && id == QLatin1StringView("storage")) ? 0 : 1;
            t.metrics = {{QStringLiteral("headline"), {}, QStringLiteral("Headline"), *t.score * 3.1, QStringLiteral("points"), Direction::HigherIsBetter, true},
                         {QStringLiteral("latency"), {}, QStringLiteral("Latency"), 80.0 - i * 3, QStringLiteral("ns"), Direction::LowerIsBetter, false}};
            r.tests.append(t);
        }
        r.overall = computeOverall(r.tests, [](const QString &) { return true; });
        repo.saveRun(r);
        ids << r.uuid.toString(QUuid::WithoutBraces);
    }
    m_runtime.history().reload();
    for (const QString &id : ids.mid(ids.size() - qMin(4, int(ids.size()))))
        m_runtime.history().toggleChecked(id);
    m_runtime.compare().setRuns(m_runtime.history().checkedUuids());
}

// Per screenshot, once the section is showing:
//   SYNTHEON_TOUR_LOG=1           opens the Results screen's log dialog
//   SYNTHEON_TOUR_SCROLL=end      scrolls the visible screen to its end
//   SYNTHEON_TOUR_POPUP=<name>    opens the popup of the combo box <name>
void ScreenshotTour::stage()
{
    // From the window: items declared in Main.qml are its QObject children
    // (the content item is only their visual parent).
    QObject *root = m_window;
    if (qEnvironmentVariableIntValue("SYNTHEON_TOUR_LOG") != 0) {
        QObject *log = root->findChild<QObject *>(QStringLiteral("logDialog"));
        if (!log)
            qWarning("screenshot tour: no log dialog on this screen");
        else if (!log->property("opened").toBool())
            QMetaObject::invokeMethod(log, "openLog");
    }
    // SYNTHEON_TOUR_CLEAR=1 asks "Delete all saved runs?" on Settings.
    if (qEnvironmentVariableIntValue("SYNTHEON_TOUR_CLEAR") != 0) {
        if (QObject *button = root->findChild<QObject *>(QStringLiteral("clearHistory")); button && button->property("enabled").toBool())
            QMetaObject::invokeMethod(button, "clicked");
    }
    // SYNTHEON_TOUR_SHEET=1 opens the options sheet from the run bar.
    if (qEnvironmentVariableIntValue("SYNTHEON_TOUR_SHEET") != 0) {
        QObject *sheet = root->findChild<QObject *>(QStringLiteral("optionsSheet"));
        if (QObject *button = root->findChild<QObject *>(QStringLiteral("optionsButton")); button && (!sheet || !sheet->property("visible").toBool()))
            QMetaObject::invokeMethod(button, "clicked");
    }
    if (qEnvironmentVariable("SYNTHEON_TOUR_SCROLL") == QLatin1StringView("end")) {
        for (QQuickItem *f : root->findChildren<QQuickItem *>(QStringLiteral("screenScroll"))) {
            if (!f->isVisible())
                continue;
            const qreal end = f->property("contentHeight").toReal() - f->height();
            qInfo("screenshot tour: scrolling %s to %.0f", qPrintable(f->parentItem() ? f->parentItem()->metaObject()->className() : "?"), end);
            f->setProperty("contentY", qMax<qreal>(0, end));
        }
    }
    if (const QString name = qEnvironmentVariable("SYNTHEON_TOUR_POPUP"); !name.isEmpty()) {
        for (QQuickItem *combo : root->findChildren<QQuickItem *>(name)) {
            if (!combo->isVisible())
                continue;
            if (auto *popup = combo->property("popup").value<QObject *>(); popup && !popup->property("opened").toBool())
                QMetaObject::invokeMethod(popup, "open");
            break;
        }
    }
}

void ScreenshotTour::seedBatteryRun()
{
    RunRepository repo(m_runtime.storage().connection());
    RunRecord r;
    r.uuid = QUuid::createUuid();
    r.status = RunStatus::Completed;
    r.startedAt = QDateTime::currentDateTimeUtc().addSecs(-3600);
    r.finishedAt = r.startedAt.addSecs(402 * 60);
    r.appVersion = QStringLiteral(SYNTHEON_DISPLAY_VERSION);
    r.system.machineLabel = QStringLiteral("Example laptop");
    TestResult t;
    t.testId = QStringLiteral("battery");
    t.status = Status::Ok;
    t.score = 900;
    t.formulaVersion = 0;
    t.options.insert(QStringLiteral("profile"), QStringLiteral("mixed"));
    t.metrics = {{QStringLiteral("runtime"), {}, QStringLiteral("Battery life"), 402.0, QStringLiteral("min"), Direction::HigherIsBetter, true},
                 {QStringLiteral("avg_drain"), {}, QStringLiteral("Average drain"), 12.6, QStringLiteral("W"), Direction::LowerIsBetter, true},
                 {QStringLiteral("health"), {}, QStringLiteral("Battery health"), 94.0, QStringLiteral("%"), Direction::Neutral, true},
                 {QStringLiteral("full_wh"), {}, QStringLiteral("Full-charge capacity"), 84.6, QStringLiteral("Wh"), Direction::HigherIsBetter, false}};
    QVector<QPointF> samples;
    for (int m = 0; m <= 402; m += 6)
        samples.append({double(m), 100.0 - 95.0 * m / 402.0});
    t.series.append({QStringLiteral("drain"), QStringLiteral("Charge over time"), QStringLiteral("Time"), QStringLiteral("min"),
                     QStringLiteral("%"), samples});
    r.tests.append(t);
    r.overall = computeOverall(r.tests, [](const QString &) { return false; });
    repo.saveRun(r);
    m_runtime.history().reload();
}

void ScreenshotTour::step()
{
    const int perSection = 2;  // light, dark
    const int total = int(m_sections.size()) * perSection;
    if (m_index >= total) {
        QCoreApplication::quit();
        return;
    }
    const QString section = m_sections[m_index / perSection];
    const bool dark = (m_index % perSection) == 1;
    m_runtime.app().setSection(section);
    if (section == QLatin1StringView("results")) {
        const QString detail = qEnvironmentVariable("SYNTHEON_TOUR_DETAIL");
        if ((qEnvironmentVariableIntValue("SYNTHEON_TOUR_BUSY_RESULT") != 0 || !qEnvironmentVariable("SYNTHEON_TOUR_RESULTS").isEmpty())
            && !m_busyRunUuid.isEmpty())
            m_runtime.results().openRun(m_busyRunUuid);
        else
            m_runtime.results().openCurrent();
        if (!detail.isEmpty())
            m_runtime.results().showDetail(detail);
    }
    m_runtime.settings().setTheme(dark ? QStringLiteral("dark") : QStringLiteral("light"));
    QTimer::singleShot(250, this, [this] { stage(); });
    QTimer::singleShot(450, this, [this, section, dark] {
        const QImage image = m_window->grabWindow();
        const QString name = QStringLiteral("%1-%2-%3.png")
                                 .arg(m_index / 2 + 1, 2, 10, QLatin1Char('0'))
                                 .arg(section, dark ? QStringLiteral("dark") : QStringLiteral("light"));
        image.save(QDir(m_folder).filePath(name));
        ++m_index;
        step();
    });
}

} // namespace sb
