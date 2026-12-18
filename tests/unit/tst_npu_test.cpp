// SPDX-License-Identifier: GPL-3.0-or-later
// The assembled NPU test (Phase 4c design §13–§15): a whole run through a fake
// RunContext with the null engine (SYNTHEON_NPU_FAKE_VENDOR=null) against a
// file:// model-pack manifest in a temp dir, so the whole loop — detect →
// download → load → three workloads → score — runs end-to-end in milliseconds
// with no NPU and no network (P-VENDOR, P-NET, P-HOME). Also: a NoNpu snapshot
// → NotAvailable; cancel mid-run → Cancelled; a tampered manifest → fail closed.
#include "tests/npu/npu_test.h"
#include "tests/npu/formula_v1.h"
#include "tests/npu/detect/detect.h"
#include "tests/npu/ids.h"
#include "tests/npu/workloads/workloads.h"

#include <QCborMap>
#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QTest>
#include <QUrl>

#include <atomic>
#include <chrono>
#include <mutex>

using namespace sb;
using namespace sb::tests;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

namespace {

// §14/§15.1: the small FakeRunContext (the tst_ram_test / tst_storage_test
// analogue), plus the NPU model-pack base-URL / cache-root overrides so the
// assembled test points the downloader at a file:// fixture instead of Settings.
class FakeRunContext : public RunContext
{
public:
    void progress(double fraction, const QString &stage) override
    {
        std::lock_guard lock(m_mutex);
        if (!m_progress.isEmpty() && fraction + 1e-9 < m_progress.last().first)
            m_backwards = true;
        m_progress.append({fraction, stage});
        if (!m_cancelOn.isEmpty() && stage.startsWith(m_cancelOn) && !m_cancel) {
            m_cancelAt = Clock::now();
            m_cancel = true;
        }
    }
    void log(LogLevel, const QString &message) override
    {
        std::lock_guard lock(m_mutex);
        m_logs.append(message);
    }
    void setPart(const QString &part) override
    {
        std::lock_guard lock(m_mutex);
        m_parts.append(part);
    }
    void live(const LiveValue &v) override
    {
        std::lock_guard lock(m_mutex);
        m_live.append(v);
    }
    QVector<LiveValue> liveValues() const
    {
        std::lock_guard lock(m_mutex);
        return m_live;
    }
    bool cancelled() const override { return m_cancel.load(); }
    void subTestBegin(const QString &id) override
    {
        std::lock_guard lock(m_mutex);
        m_subTests.append(id + QStringLiteral(":begin"));
    }
    void subTestEnd(const QString &id, Status status) override
    {
        std::lock_guard lock(m_mutex);
        m_subTests.append(id + QStringLiteral(":") + toKey(status));
    }
    void checkpoint(const QCborMap &) override {}
    QString scratchDir() override { return {}; }
    const SystemSnapshot &system() const override { return m_system; }
    PrivilegedOps &privileged() override { return m_priv; }
    QString npuModelsBaseUrl() const override { return m_baseUrl; }
    QString npuCacheRoot() const override { return m_cacheRoot; }
    QString npuManifestPin() const override { return m_manifestPin; }

    void setSystem(const SystemSnapshot &s) { m_system = s; }
    void setNpuModelsBaseUrl(const QString &url) { m_baseUrl = url; }
    void setNpuCacheRoot(const QString &root) { m_cacheRoot = root; }
    void setNpuManifestPin(const QString &pin) { m_manifestPin = pin; }
    void cancelOn(const QString &stage) { m_cancelOn = stage; }
    Clock::time_point cancelAt() const { return m_cancelAt.load(); }
    bool wentBackwards() const { return m_backwards; }

private:
    mutable std::mutex m_mutex;
    QVector<LiveValue> m_live;
    QList<QPair<double, QString>> m_progress;
    QStringList m_logs;
    QStringList m_subTests;
    QStringList m_parts;
    std::atomic<bool> m_cancel{false};
    std::atomic<Clock::time_point> m_cancelAt{};
    QString m_cancelOn;
    QString m_baseUrl;
    QString m_cacheRoot;
    QString m_manifestPin;
    bool m_backwards = false;
    SystemSnapshot m_system;
    UnavailablePrivilegedOps m_priv;
};

// A tiny deterministic file body.
QByteArray bytes(int seed, int n = 8)
{
    QByteArray b;
    b.reserve(n);
    for (int i = 0; i < n; ++i)
        b.append(char((i * 31 + seed) & 0xFF));
    return b;
}

QByteArray sha256Hex(const QByteArray &b)
{
    return QCryptographicHash::hash(b, QCryptographicHash::Sha256).toHex();
}

// The three workload models a well-formed pack lists, in `kModels`.
struct ModelFix {
    const char *id;
    const char *workload;   // classify | detect | llm
    const char *precision;  // INT8 | INT4
    int seed;
};
const ModelFix kModels[] = {
    {"resnet50-int8", "classify", "INT8", 1},
    {"yolov8n-int8", "detect", "INT8", 2},
    {"llm-1b-int4", "llm", "INT4", 3},
};

// Writes a fake "server" under `fixture`: `npu-models/manifest.json` plus one
// file per model, all vendor "intel". With `tamper` the served file bytes don't
// match the declared SHA256, so the downloader must fail closed (P-NET).
// `*manifestPin` (optional) receives the SHA-256 of the written manifest bytes,
// so NpuTest's RunContext can pin it (the fixture pack, not the calibrated one).
// Returns false on any write failure.
bool writeServer(QTemporaryDir &fixture, bool tamper = false, QString *manifestPin = nullptr)
{
    const QString root = QDir(fixture.path()).filePath(QStringLiteral("npu-models"));
    QJsonArray models;
    for (const ModelFix &m : kModels) {
        const QByteArray good = bytes(m.seed);
        const QString rel = QStringLiteral("intel/%1/%2/1/model.bin").arg(QLatin1StringView(m.workload), QLatin1StringView(m.id));
        const QJsonObject file{{QStringLiteral("path"), rel},
                               {QStringLiteral("size"), good.size()},
                               {QStringLiteral("sha256"), QString::fromLatin1(sha256Hex(good))}};
        const QJsonObject model{{QStringLiteral("id"), QLatin1StringView(m.id)},
                                {QStringLiteral("vendor"), QStringLiteral("intel")},
                                {QStringLiteral("workload"), QLatin1StringView(m.workload)},
                                {QStringLiteral("precision"), QLatin1StringView(m.precision)},
                                {QStringLiteral("files"), QJsonArray{file}}};
        models.append(model);
    }
    const QJsonObject manifest{{QStringLiteral("schema"), 1},
                               {QStringLiteral("pack_version"), QStringLiteral("1")},
                               {QStringLiteral("models"), models}};
    QFile mf(root + QStringLiteral("/manifest.json"));
    if (!QDir().mkpath(root) || !mf.open(QIODevice::WriteOnly))
        return false;
    const QByteArray manifestBytes = QJsonDocument(manifest).toJson(QJsonDocument::Compact);
    mf.write(manifestBytes);
    mf.close();
    if (manifestPin)
        *manifestPin = QString::fromLatin1(sha256Hex(manifestBytes));

    for (const ModelFix &m : kModels) {
        const QByteArray served = tamper ? bytes(m.seed + 100) : bytes(m.seed);
        const QString path = root + QStringLiteral("/1/intel/%1/%2/1/model.bin").arg(QLatin1StringView(m.workload), QLatin1StringView(m.id));
        if (!QDir().mkpath(QFileInfo(path).absolutePath()))
            return false;
        QFile f(path);
        if (!f.open(QIODevice::WriteOnly))
            return false;
        f.write(served);
        f.close();
    }
    return true;
}

double num(const TestResult &r, const char *key)
{
    const Metric *m = r.metric(QLatin1StringView(key));
    return m && m->isNumeric() ? std::get<double>(m->value) : std::nan("");
}

} // namespace

class TestNpuTest : public QObject
{
    Q_OBJECT

private slots:
    void identity()
    {
        NpuTest t;
        QCOMPARE(t.info().id, QStringLiteral("npu"));
        QCOMPARE(t.info().name, QStringLiteral("NPU"));
        QCOMPARE(t.info().colorToken, QStringLiteral("t-npu"));
        QCOMPARE(t.info().testVersion, 1);
        QCOMPARE(t.info().formulaVersion, 1);   // task-19 calibrated anchors (NPU anchor machine)
        QStringList subs;
        for (const SubTestInfo &s : t.info().subTests) {
            subs << s.id;
            QVERIFY(!s.userSelectable);   // D15: all three, none selectable
        }
        QCOMPARE(subs, (QStringList{QStringLiteral("classify"), QStringLiteral("detect"), QStringLiteral("llm")}));
        QCOMPARE(t.estimate({}), std::chrono::seconds(130));
        QCOMPARE(t.timeLimit({}), std::chrono::seconds(320));
    }

    // The null-engine end-to-end run: detect → download → load → 3 workloads →
    // score, all through the fake manifest (§13, §15).
    void nullEngineEndToEnd()
    {
        qputenv("SYNTHEON_NPU_FAKE_VENDOR", "null");
        qputenv("SYNTHEON_NPU_FAKE_SEED", "42");
        const auto restore = qScopeGuard([] {
            qunsetenv("SYNTHEON_NPU_FAKE_VENDOR");
            qunsetenv("SYNTHEON_NPU_FAKE_SEED");
        });

        QTemporaryDir server;
        QTemporaryDir cache;
        QVERIFY(server.isValid());
        QVERIFY(cache.isValid());
        QString manifestPin;
        QVERIFY(writeServer(server, false, &manifestPin));

        NpuTest t;
        FakeRunContext ctx;
        ctx.setNpuModelsBaseUrl(QUrl::fromLocalFile(server.path() + QLatin1Char('/')).toString());
        ctx.setNpuCacheRoot(cache.path());
        ctx.setNpuManifestPin(manifestPin);
        const TestResult r = t.run(ctx, {});
        for (const Metric &m : r.metrics)
            QVERIFY2(!m.label.isEmpty() && m.label != m.key, qPrintable(m.key + QStringLiteral(" has label '") + m.label + QLatin1Char('\'')));

        QVERIFY2(r.status == Status::Ok, qPrintable(r.statusReason));
        QCOMPARE(r.subResults.size(), 3);
        for (const SubResult &s : r.subResults)
            QCOMPARE(s.status, Status::Ok);
        QVERIFY(r.metric(QStringLiteral("classify.imgs")));
        QVERIFY(r.metric(QStringLiteral("detect.imgs")));
        QVERIFY(r.metric(QStringLiteral("llm.tps")));
        QVERIFY(r.metric(QStringLiteral("llm.ttft")));
        QVERIFY(num(r, "classify.imgs") > 0.0);
        QVERIFY(num(r, "detect.imgs") > 0.0);
        QVERIFY(num(r, "llm.tps") > 0.0);
        // The model + device neutrals are present for the Detail page.
        QVERIFY(r.metric(QStringLiteral("device.vendor")));
        QVERIFY(r.metric(QStringLiteral("engine.name")));
        QVERIFY(r.metric(QStringLiteral("model.classify")));
        QVERIFY(r.metric(QStringLiteral("models.pack_version")));
        // score() gives a total against the task-19 calibrated anchors
        // (NPU anchor machine, formulaVersion 1) — the fixture's near-1.0 throughputs
        // land well below 1,000, so only presence is asserted.
        const ScoreBreakdown b = t.score(r);
        QVERIFY(b.total.has_value());
        QVERIFY(b.subScores.size() == 3);
        QVERIFY(!ctx.wentBackwards());
        // Live: the three headline medians, each the stored one.
        QStringList sent;
        for (const LiveValue &v : ctx.liveValues()) {
            QCOMPARE(v.value, num(r, v.key.toLatin1().constData()));
            QCOMPARE(v.unit, r.metric(v.key)->unit);
            QVERIFY(!v.x);
            sent << v.key;
        }
        QCOMPARE(sent, (QStringList{QStringLiteral("classify.imgs"), QStringLiteral("detect.imgs"), QStringLiteral("llm.tps")}));
    }

    // Production path (§15): a real RunContext leaves npuManifestPin() empty,
    // so NpuTest falls back to the compile-in calibratedManifestSha256() —
    // the frozen pack_version "2" pin. The fixture manifest hashes to something
    // else, so the downloader must refuse it as NotAvailable, never run against
    // an uncalibrated pack.
    void emptyPinUsesCalibratedFallback()
    {
        qputenv("SYNTHEON_NPU_FAKE_VENDOR", "null");
        const auto restore = qScopeGuard([] { qunsetenv("SYNTHEON_NPU_FAKE_VENDOR"); });

        QTemporaryDir server;
        QTemporaryDir cache;
        QVERIFY(server.isValid());
        QVERIFY(cache.isValid());
        QVERIFY(writeServer(server, false, nullptr));

        NpuTest t;
        FakeRunContext ctx;
        ctx.setNpuModelsBaseUrl(QUrl::fromLocalFile(server.path() + QLatin1Char('/')).toString());
        ctx.setNpuCacheRoot(cache.path());
        // Deliberately no setNpuManifestPin(): the calibrated default applies.
        const TestResult r = t.run(ctx, {});

        QCOMPARE(r.status, Status::NotAvailable);
        QVERIFY2(r.statusReason.contains(QLatin1StringView("model pack")), qPrintable(r.statusReason));
    }

    void noNpuIsNotAvailable()
    {
        // No FAKE_VENDOR and an empty snapshot (no npus[]) → NoNpu → NotAvailable
        // with the §3.3 taxonomy string.
        NpuTest t;
        FakeRunContext ctx;
        const TestResult r = t.run(ctx, {});
        QCOMPARE(r.status, Status::NotAvailable);
        QCOMPARE(r.statusReason, QStringLiteral("No supported NPU found on this machine"));
    }

    void stubbedVendorIsNotAvailableBeforeDownload()
    {
        // AMD detected (driver bound) but no engine yet: N/A with the distinct
        // reason, and nothing is downloaded (no base URL is even configured, so
        // reaching the download step would give the "model pack" reason instead).
        QJsonObject npu;
        npu.insert(QStringLiteral("name"), QStringLiteral("AMD XDNA NPU"));
        npu.insert(QStringLiteral("vendor"), QStringLiteral("AMD"));
        npu.insert(QStringLiteral("driver"), QStringLiteral("amdxdna"));
        SystemSnapshot snap;
        snap.data.insert(QStringLiteral("npus"), QJsonArray{npu});

        NpuTest t;
        FakeRunContext ctx;
        ctx.setSystem(snap);
        QTemporaryDir cache;
        ctx.setNpuCacheRoot(cache.path());
        const TestResult r = t.run(ctx, {});
        QCOMPARE(r.status, Status::NotAvailable);
        QVERIFY2(r.statusReason.contains(QLatin1StringView("aren't supported yet")), qPrintable(r.statusReason));
        QVERIFY(QDir(cache.path()).isEmpty());
        QVERIFY(sb::npu::engineNotYetSupported(sb::npu::NpuVendor::Qualcomm));
        QVERIFY(!sb::npu::engineNotYetSupported(sb::npu::NpuVendor::Intel));
    }

    void cancelMidRun()
    {
        qputenv("SYNTHEON_NPU_FAKE_VENDOR", "null");
        const auto restore = qScopeGuard([] { qunsetenv("SYNTHEON_NPU_FAKE_VENDOR"); });

        QTemporaryDir server;
        QTemporaryDir cache;
        QVERIFY(server.isValid());
        QVERIFY(cache.isValid());
        QString manifestPin;
        QVERIFY(writeServer(server, false, &manifestPin));

        NpuTest t;
        FakeRunContext ctx;
        ctx.setNpuModelsBaseUrl(QUrl::fromLocalFile(server.path() + QLatin1Char('/')).toString());
        ctx.setNpuCacheRoot(cache.path());
        ctx.setNpuManifestPin(manifestPin);
        ctx.cancelOn(QStringLiteral("Detect · window 2 of 3"));

        const TestResult r = t.run(ctx, {});

        QCOMPARE(r.status, Status::Cancelled);
        QVERIFY(ctx.cancelAt() != Clock::time_point{});
        const double ms = std::chrono::duration<double, std::milli>(Clock::now() - ctx.cancelAt()).count();
        QVERIFY2(ms < 250, qPrintable(QStringLiteral("Stop took %1 ms").arg(ms, 0, 'f', 1)));
    }

    void tamperedManifestFailsClosed()
    {
        qputenv("SYNTHEON_NPU_FAKE_VENDOR", "null");
        const auto restore = qScopeGuard([] { qunsetenv("SYNTHEON_NPU_FAKE_VENDOR"); });

        QTemporaryDir server;
        QTemporaryDir cache;
        QVERIFY(server.isValid());
        QVERIFY(cache.isValid());
        QString manifestPin;
        QVERIFY(writeServer(server, /*tamper=*/true, &manifestPin));

        NpuTest t;
        FakeRunContext ctx;
        ctx.setNpuModelsBaseUrl(QUrl::fromLocalFile(server.path() + QLatin1Char('/')).toString());
        ctx.setNpuCacheRoot(cache.path());
        ctx.setNpuManifestPin(manifestPin);
        const TestResult r = t.run(ctx, {});

        // The SHA256 mismatch aborts the download → model_missing N/A, never a
        // run against an unverified model (P-NET / §15).
        QCOMPARE(r.status, Status::NotAvailable);
        QVERIFY2(r.statusReason.contains(QLatin1StringView("model pack")), qPrintable(r.statusReason));
    }

    // A Stop that lands INSIDE runWindow — the engine breaks early and
    // returns true with a truncated but valid span (the OpenVINO contract) — must
    // surface as Cancelled, never an Ok that commits the truncated window as a
    // score (silent-wrong EC-P10).
    void midWindowStopIsCancelled()
    {
        std::atomic<bool> stopped{false};
        struct MidWindowEngine : sb::npu::INpuEngine
        {
            QString backendName() const override { return QStringLiteral("mid"); }
            QString runtimeVersion() const override { return {}; }
            bool init(const sb::npu::LoadedModel &, QString *) override { return true; }
            bool runWindow(const QString &, const sb::npu::LoadedModel &, sb::npu::Inference &out, QString *,
                           const std::function<bool()> &) override
            {
                ++windows;
                if (windows == 3) {   // the Stop lands during the final window
                    stopped->store(true);
                    out.seconds = 0.2;   // truncated
                    out.units = 1;
                    out.valid = 1;
                    return true;         // clean break, not a failure
                }
                out.seconds = 5.0;
                out.units = 500;
                out.valid = 500;
                return true;
            }
            int windows = 0;
            std::atomic<bool> *stopped = nullptr;
        };
        MidWindowEngine engine;
        engine.stopped = &stopped;
        const sb::npu::LoadedModel model;
        const sb::npu::workloads::WorkloadResult wr =
            sb::npu::workloads::runWindows(QStringLiteral("llm"), engine, model, [&] { return stopped.load(); });
        QCOMPARE(wr.status, sb::npu::workloads::WorkloadStatus::Cancelled);
        QCOMPARE(engine.windows, 3);
    }

    // The correctness sentinel must run on EVERY window — a driver that
    // resets after window 0 (windows 1–2 return valid==0, units==0, seconds==0)
    // is an Error, never an Ok with a median of 0.0 and no total.
    void zeroValidWindowIsError()
    {
        struct GarbageEngine : sb::npu::INpuEngine
        {
            QString backendName() const override { return QStringLiteral("garbage"); }
            QString runtimeVersion() const override { return {}; }
            bool init(const sb::npu::LoadedModel &, QString *) override { return true; }
            bool runWindow(const QString &, const sb::npu::LoadedModel &, sb::npu::Inference &out, QString *,
                           const std::function<bool()> &) override
            {
                ++windows;
                if (windows == 1) {   // window 0 is fine…
                    out.seconds = 5.0;
                    out.units = 500;
                    out.valid = 500;
                } else {              // …then the driver resets to zero output
                    out.seconds = 0.0;
                    out.units = 0;
                    out.valid = 0;
                }
                return true;
            }
            int windows = 0;
        };
        GarbageEngine engine;
        const sb::npu::LoadedModel model;
        const sb::npu::workloads::WorkloadResult wr =
            sb::npu::workloads::runWindows(QStringLiteral("classify"), engine, model, nullptr);
        QCOMPARE(wr.status, sb::npu::workloads::WorkloadStatus::Error);
        QVERIFY(!wr.error.isEmpty());
    }
};

QTEST_GUILESS_MAIN(TestNpuTest)
#include "tst_npu_test.moc"
