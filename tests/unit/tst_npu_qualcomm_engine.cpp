// SPDX-License-Identifier: GPL-3.0-or-later
// The Qualcomm engine in the app (Phase 4d §5.1) against a fake worker: protocol lines with the NPU driver's noise mixed in,
// a truncated line, a crash and its exit code, the N/A init error, Stop, and the compile cache's name, folder checks and
// pruning end to end. The real worker, ONNX Runtime and GenieX only run on the laptops.
#include "tests/npu/engine/engine.h"
#include "tests/npu/engine/qualcomm_cache.h"
#include "tests/npu/engine/qualcomm_engine.h"

#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QTest>

#include <atomic>

using namespace sb::npu;

namespace {

const QString kSoc = QStringLiteral("Snapdragon(R) X Elite - X1E78100 - Qualcomm(R) Hexagon(TM) NPU");

bool writeFile(const QString &path, const QByteArray &data)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly))
        return false;
    f.write(data);
    return true;
}

class FakeSecurity : public SecurityHost
{
public:
    QMap<QString, SecurityInfo> info;
    static SecurityInfo good(bool isProtected)
    {
        SecurityInfo i;
        i.ownerSid = QStringLiteral("S-1-5-32-544");
        i.daclPresent = true;
        i.daclProtected = isProtected;
        i.aces = {{QStringLiteral("S-1-5-32-544"), 0x1f01ff, true}, {QStringLiteral("S-1-5-18"), 0x1f01ff, true}, {QStringLiteral("S-1-5-32-545"), 0x1200a9, true}};
        return i;
    }
    bool createSecure(const QString &path, QString *) override
    {
        QDir().mkpath(path);
        if (!info.contains(QDir::cleanPath(path)))
            info.insert(QDir::cleanPath(path), good(true));
        return true;
    }
    bool read(const QString &path, SecurityInfo *out, QString *error) override
    {
        const QString p = QDir::cleanPath(path);
        if (!QFileInfo::exists(p)) {
            *error = QStringLiteral("not there");
            return false;
        }
        *out = info.contains(p) ? info.value(p) : good(false);
        return true;
    }
};

} // namespace

class TestNpuQualcommEngine : public QObject
{
    Q_OBJECT

    QTemporaryDir m_root;      // the per-machine folders' base
    QTemporaryDir m_models;    // the three models' folders
    QString m_log, m_paths, m_cwdFile;

    // A model in the data folder: its file(s), pinned as a manifest would (bare names, sizes, SHA-256).
    static PinnedFile pinned(const QString &name, const QByteArray &content)
    {
        return {name, content.size(), QString::fromLatin1(QCryptographicHash::hash(content, QCryptographicHash::Sha256).toHex())};
    }

    LoadedModel model(const QString &id, const QByteArray &content)
    {
        LoadedModel m;
        m.name = id;
        m.dir = m_models.filePath(id);
        const QString first = id == QLatin1String("llm") ? QStringLiteral("model.gguf") : QStringLiteral("model.onnx");
        m.path = m.dir + QLatin1Char('/') + first;
        writeFile(m.path, content);
        writeFile(m.dir + QStringLiteral("/check.json"), "{}");
        m.files = {pinned(first, content), pinned(QStringLiteral("check.json"), "{}")};
        return m;
    }

    EngineContext context(const QString &soc = kSoc)
    {
        EngineContext c;
        c.deviceName = soc;
        c.driverVersion = QStringLiteral("30.0.219.1000");
        c.models[QStringLiteral("classify")] = model(QStringLiteral("classify"), "resnet");
        c.models[QStringLiteral("detect")] = model(QStringLiteral("detect"), "yolo");
        c.models[QStringLiteral("llm")] = model(QStringLiteral("llm"), "tinyllama");
        return c;
    }

    QualcommEngineConfig config(const QString &mode)
    {
        QualcommEngineConfig c;
        c.workerPath = QStringLiteral(SB_FAKE_NPUWORKER);
        c.workerArguments = {mode};
        c.runtimeDir = QStringLiteral("/runtime/qnn");
        c.geniexDir = QStringLiteral("/runtime/geniex/lib");
        c.root = m_root.path();
        c.runtimeDigest = QStringLiteral("runtime-digest");
        c.environment = QProcessEnvironment::systemEnvironment();
        c.environment.insert(QStringLiteral("FAKE_NPU_LOG"), m_log);
        c.environment.insert(QStringLiteral("FAKE_NPU_PATHS"), m_paths);
        c.environment.insert(QStringLiteral("FAKE_NPU_CWD"), m_cwdFile);
        c.stopGraceMs = 400;
        c.initTimeoutMs = 20000;
        c.windowSlackMs = 20000;
        return c;
    }

    // The key the engine must have named a cache file with.
    QString expectedKey(const EngineContext &ctx, const QString &workload)
    {
        QualcommCacheKeyInputs in;
        in.arch = 73;
        in.socName = ctx.deviceName;
        in.driverVersion = ctx.driverVersion;
        in.ortVersion = QStringLiteral("1.30.0");
        in.providerVersion = QStringLiteral("2.9.0");
        in.qairtVersion = kQualcommQairtVersion;
        in.runtimeDigest = QStringLiteral("runtime-digest");
        in.modelDigest = qualcommModelDigest(ctx.models.at(workload));
        return qualcommCacheKey(in);
    }

    QStringList commandsReceived() const
    {
        QFile f(m_log);
        if (!f.open(QIODevice::ReadOnly))
            return {};
        // The worker writes the log in text mode, so on Windows a line ends "\r\n".
        return QString::fromUtf8(f.readAll()).remove(QLatin1Char('\r')).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    }

private slots:
    void init()
    {
        QVERIFY(m_root.isValid());
        QVERIFY(m_models.isValid());
        m_log = m_root.filePath(QStringLiteral("commands.log"));
        QFile::remove(m_log);
        m_paths = m_root.filePath(QStringLiteral("paths.log"));
        m_cwdFile = m_root.filePath(QStringLiteral("cwd.txt"));
        QFile::remove(m_paths);
        QFile::remove(m_cwdFile);
        QDir(qualcommStageRoot(m_root.path())).removeRecursively();
        QDir(qualcommCacheDir(m_root.path())).removeRecursively();
    }

    void aRunWithNoiseOnTheLine()
    {
        const EngineContext ctx = context();
        auto engine = makeQualcommEngine(config(QStringLiteral("ok")));
        engine->setContext(ctx);
        QString error;
        QVERIFY2(engine->init(ctx.models.at(QStringLiteral("classify")), &error), qPrintable(error));
        QCOMPARE(engine->backendName(), QStringLiteral("qualcomm-npu"));
        QCOMPARE(engine->runtimeVersion(), QStringLiteral("ONNX Runtime 1.30.0 · QNN 2.9.0"));
        QCOMPARE(engine->llmRateBasis(), QStringLiteral("decode"));
        QVERIFY(engine->notAvailableReason().isEmpty());
        QVERIFY(!engine->perfRequest().isEmpty());   // what the worker asked the NPU for, from its ready line

        Inference r;
        QVERIFY2(engine->runWindow(QStringLiteral("classify"), ctx.models.at(QStringLiteral("classify")), r, &error), qPrintable(error));
        QCOMPARE(r.units, std::int64_t(2500));
        QCOMPARE(r.seconds, 5.0);
        QCOMPARE(r.valid, std::int64_t(2500));
        QVERIFY2(engine->runWindow(QStringLiteral("detect"), ctx.models.at(QStringLiteral("detect")), r, &error), qPrintable(error));
        QCOMPARE(r.units, std::int64_t(1300));
        QVERIFY2(engine->runWindow(QStringLiteral("llm"), ctx.models.at(QStringLiteral("llm")), r, &error), qPrintable(error));
        QCOMPARE(r.units, std::int64_t(380));
        QCOMPARE(r.seconds, 4.97);
        QVERIFY(std::abs(r.ttftSeconds - 0.0351) < 1e-9);
    }

    void theCacheFileIsNamedForItsKey()
    {
        const EngineContext ctx = context();
        auto engine = makeQualcommEngine(config(QStringLiteral("ok")));
        engine->setContext(ctx);
        QString error;
        QVERIFY2(engine->init({}, &error), qPrintable(error));
        Inference r;
        QVERIFY(engine->runWindow(QStringLiteral("classify"), ctx.models.at(QStringLiteral("classify")), r, &error));
        QVERIFY(engine->runWindow(QStringLiteral("detect"), ctx.models.at(QStringLiteral("detect")), r, &error));
        // The fake worker writes the cache path it was given, as a compile would.
        const QString c = qualcommCacheFile(expectedKey(ctx, QStringLiteral("classify")), m_root.path());
        const QString d = qualcommCacheFile(expectedKey(ctx, QStringLiteral("detect")), m_root.path());
        QVERIFY(c != d);
        QVERIFY2(QFileInfo(c).isFile(), qPrintable(c));
        QVERIFY2(QFileInfo(d).isFile(), qPrintable(d));
        QCOMPARE(QDir(qualcommCacheDir(m_root.path())).entryList(QDir::Files).size(), 2);
    }

    void theKeyChangesWhenTheDriverOrTheModelDoes()
    {
        EngineContext ctx = context();
        const QString before = expectedKey(ctx, QStringLiteral("classify"));
        ctx.driverVersion = QStringLiteral("30.0.228.10000");
        QVERIFY(expectedKey(ctx, QStringLiteral("classify")) != before);
        // The key follows the manifest's pins, not what is on the disk: the file is changed, the key is not, and a new pin is.
        ctx = context();
        QVERIFY(writeFile(ctx.models.at(QStringLiteral("classify")).path, "resnet, swapped"));
        QCOMPARE(expectedKey(ctx, QStringLiteral("classify")), before);
        ctx.models[QStringLiteral("classify")].files[0].sha256 = QString(64, QLatin1Char('a'));
        QVERIFY(expectedKey(ctx, QStringLiteral("classify")) != before);
    }

    void outOfDateCacheFilesAreRemoved()
    {
        const EngineContext ctx = context();
        const QString dir = qualcommCacheDir(m_root.path());
        QVERIFY(writeFile(dir + QStringLiteral("/0123old.onnx"), "an older driver's"));
        QVERIFY(writeFile(dir + QStringLiteral("/half.onnx.tmp"), "cut short"));
        const QString keep = qualcommCacheFile(expectedKey(ctx, QStringLiteral("classify")), m_root.path());
        QVERIFY(writeFile(keep, "this chip's, from an earlier run"));
        auto engine = makeQualcommEngine(config(QStringLiteral("ok")));
        engine->setContext(ctx);
        QString error;
        QVERIFY2(engine->init({}, &error), qPrintable(error));
        QVERIFY(!QFileInfo::exists(dir + QStringLiteral("/0123old.onnx")));
        QVERIFY(!QFileInfo::exists(dir + QStringLiteral("/half.onnx.tmp")));
        QVERIFY(QFileInfo::exists(keep));
    }

    void aLineCutInTheMiddleFailsTheRun()
    {
        for (const char *mode : {"truncated", "truncated-eof"}) {
            const EngineContext ctx = context();
            auto engine = makeQualcommEngine(config(QString::fromLatin1(mode)));
            engine->setContext(ctx);
            QString error;
            QVERIFY2(engine->init({}, &error), qPrintable(error));
            Inference r;
            QElapsedTimer t;
            t.start();
            QVERIFY(!engine->runWindow(QStringLiteral("classify"), ctx.models.at(QStringLiteral("classify")), r, &error));
            QVERIFY2(t.elapsed() < 10000, mode);   // never waits out the worker's 30 s sleep
            QVERIFY2(!error.isEmpty(), mode);
            QCOMPARE(r.units, std::int64_t(0));
            // A run that failed is over: asking again doesn't quietly start something else.
            QVERIFY(!engine->runWindow(QStringLiteral("classify"), ctx.models.at(QStringLiteral("classify")), r, &error));
        }
    }

    void aLineWithThePrefixThatIsNotJsonFailsTheRun()
    {
        const EngineContext ctx = context();
        auto engine = makeQualcommEngine(config(QStringLiteral("garbage")));
        engine->setContext(ctx);
        QString error;
        QVERIFY2(engine->init({}, &error), qPrintable(error));
        Inference r;
        QVERIFY(!engine->runWindow(QStringLiteral("classify"), ctx.models.at(QStringLiteral("classify")), r, &error));
        QVERIFY2(error.contains(QLatin1String("couldn't read")), qPrintable(error));
    }

    void anEventNobodyAskedForFailsTheRun()
    {
        const EngineContext ctx = context();
        auto engine = makeQualcommEngine(config(QStringLiteral("unknown")));
        engine->setContext(ctx);
        QString error;
        QVERIFY2(engine->init({}, &error), qPrintable(error));
        Inference r;
        QVERIFY(!engine->runWindow(QStringLiteral("classify"), ctx.models.at(QStringLiteral("classify")), r, &error));
        QVERIFY2(error.contains(QLatin1String("wat")), qPrintable(error));
    }

    void aWorkerThatEndsGivesItsExitCode()
    {
        {
            const EngineContext ctx = context();
            auto engine = makeQualcommEngine(config(QStringLiteral("exit3")));
            engine->setContext(ctx);
            QString error;
            QVERIFY2(engine->init({}, &error), qPrintable(error));
            Inference r;
            QVERIFY(!engine->runWindow(QStringLiteral("classify"), ctx.models.at(QStringLiteral("classify")), r, &error));
            QCOMPARE(error, qualcommWorkerExitText(3, false));
        }
        {
            const EngineContext ctx = context();
            auto engine = makeQualcommEngine(config(QStringLiteral("crash")));
            engine->setContext(ctx);
            QString error;
            QVERIFY2(engine->init({}, &error), qPrintable(error));
            Inference r;
            QVERIFY(!engine->runWindow(QStringLiteral("classify"), ctx.models.at(QStringLiteral("classify")), r, &error));
            QVERIFY2(error.startsWith(QLatin1String("The Qualcomm runtime stopped unexpectedly")), qPrintable(error));
        }
    }

    void anNaAtInitIsTheEnginesOwnReason()
    {
        const EngineContext ctx = context();
        auto engine = makeQualcommEngine(config(QStringLiteral("init-na")));
        engine->setContext(ctx);
        QString error;
        QVERIFY(!engine->init({}, &error));
        QVERIFY2(engine->notAvailableReason().contains(QLatin1String("signed-in desktop session")), qPrintable(engine->notAvailableReason()));
        QCOMPARE(error, engine->notAvailableReason());
        // A plain failure at init isn't an N/A.
        auto failing = makeQualcommEngine(config(QStringLiteral("init-fail")));
        failing->setContext(ctx);
        QVERIFY(!failing->init({}, &error));
        QVERIFY(failing->notAvailableReason().isEmpty());
        QVERIFY(!error.isEmpty());
    }

    void anUnknownSnapdragonIsNotGuessed()
    {
        EngineContext ctx = context(QStringLiteral("Snapdragon 8cx Gen 3"));
        auto engine = makeQualcommEngine(config(QStringLiteral("ok")));
        engine->setContext(ctx);
        QString error;
        QVERIFY(!engine->init({}, &error));
        QCOMPARE(engine->notAvailableReason(), QStringLiteral("This Snapdragon isn't supported yet."));
        QVERIFY2(commandsReceived().isEmpty(), "no worker should have been asked anything");
    }

    void withoutItsThreeModelsOrADigestItFailsClosed()
    {
        QString error;
        {
            auto engine = makeQualcommEngine(config(QStringLiteral("ok")));
            QVERIFY(!engine->init({}, &error));   // no setContext: no models
        }
        {
            QualcommEngineConfig c = config(QStringLiteral("ok"));
            c.runtimeDigest.clear();
            auto engine = makeQualcommEngine(c);
            engine->setContext(context());
            QVERIFY(!engine->init({}, &error));
            QVERIFY(error.contains(QLatin1String("compile cache")));
        }
        {
            QualcommEngineConfig c = config(QStringLiteral("ok"));
            c.workerPath = m_root.filePath(QStringLiteral("no-such-worker"));
            auto engine = makeQualcommEngine(c);
            engine->setContext(context());
            QVERIFY(!engine->init({}, &error));
            QVERIFY(error.contains(QLatin1String("missing")));
        }
    }

    void stopEndsAWindowAtOnce()
    {
        const EngineContext ctx = context();
        auto engine = makeQualcommEngine(config(QStringLiteral("slow")));
        engine->setContext(ctx);
        QString error;
        QVERIFY2(engine->init({}, &error), qPrintable(error));
        QElapsedTimer t;
        t.start();
        Inference r;
        const bool ok = engine->runWindow(QStringLiteral("classify"), ctx.models.at(QStringLiteral("classify")), r, &error,
                                          [&] { return t.elapsed() > 150; });
        QVERIFY2(ok, qPrintable(error));   // a clean break, not a failure
        QVERIFY2(t.elapsed() < 3000, qPrintable(QString::number(t.elapsed())));
        QVERIFY(commandsReceived().contains(QStringLiteral("stop ")));
    }

    void aWorkerThatIgnoresStopIsKilled()
    {
        const EngineContext ctx = context();
        auto engine = makeQualcommEngine(config(QStringLiteral("ignore-stop")));
        engine->setContext(ctx);
        QString error;
        QVERIFY2(engine->init({}, &error), qPrintable(error));
        QElapsedTimer t;
        t.start();
        Inference r;
        const bool ok = engine->runWindow(QStringLiteral("classify"), ctx.models.at(QStringLiteral("classify")), r, &error,
                                          [&] { return t.elapsed() > 100; });
        QVERIFY2(ok, qPrintable(error));   // Stop is a clean break even when the worker had to be killed
        QVERIFY2(t.elapsed() < 5000, qPrintable(QString::number(t.elapsed())));
    }

    void theCacheFolderIsCheckedBeforeEveryWindow()
    {
        const EngineContext ctx = context();
        FakeSecurity host;
        QualcommEngineConfig c = config(QStringLiteral("ok"));
        c.security = &host;
        auto engine = makeQualcommEngine(c);
        engine->setContext(ctx);
        QString error;
        QVERIFY2(engine->init({}, &error), qPrintable(error));
        Inference r;
        QVERIFY2(engine->runWindow(QStringLiteral("classify"), ctx.models.at(QStringLiteral("classify")), r, &error), qPrintable(error));
        const int windowsBefore = commandsReceived().filter(QStringLiteral("window ")).size();
        QCOMPARE(windowsBefore, 1);
        // After that someone makes the folder writable for everyone: the next window is refused, and nothing is sent.
        SecurityInfo loose = FakeSecurity::good(false);
        loose.aces << AceInfo{QStringLiteral("S-1-1-0"), 0x1f01ff, true};   // Everyone: full control
        host.info[QDir::cleanPath(qualcommCacheDir(m_root.path()))] = loose;
        QVERIFY(!engine->runWindow(QStringLiteral("detect"), ctx.models.at(QStringLiteral("detect")), r, &error));
        QVERIFY2(error.contains(QLatin1String("wrong permissions")), qPrintable(error));
        QCOMPARE(commandsReceived().filter(QStringLiteral("window ")).size(), windowsBefore);
        // The LLM loads no cache, and the vision models are the ones that are checked.
    }

    void aCacheFolderWithWrongPermissionsStopsTheEngineAtInit()
    {
        const EngineContext ctx = context();
        FakeSecurity host;
        QualcommEngineConfig c = config(QStringLiteral("ok"));
        c.security = &host;
        QString why;
        QVERIFY(prepareQualcommCacheFolder(&host, m_root.path(), &why));
        SecurityInfo foreign = FakeSecurity::good(true);
        foreign.ownerSid = QStringLiteral("S-1-5-21-1-2-3-1001");   // a standard user made it first
        host.info[QDir::cleanPath(machineNpuCacheRoot(m_root.path()))] = foreign;
        auto engine = makeQualcommEngine(c);
        engine->setContext(ctx);
        QString error;
        QVERIFY(!engine->init({}, &error));
        QVERIFY2(error.contains(QLatin1String("can't be used")) || error.contains(QLatin1String("wrong permissions")), qPrintable(error));
        QVERIFY2(commandsReceived().isEmpty(), "the worker must not even be started");
    }

    void unfinishedDriverTextDoesNotSwallowTheAnswer()
    {
        // The driver's line has no newline; the worker's framed line starts with one, so the answer is still a line of its own.
        const EngineContext ctx = context();
        auto engine = makeQualcommEngine(config(QStringLiteral("partial")));
        engine->setContext(ctx);
        QString error;
        QVERIFY2(engine->init({}, &error), qPrintable(error));
        Inference r;
        QVERIFY2(engine->runWindow(QStringLiteral("classify"), ctx.models.at(QStringLiteral("classify")), r, &error), qPrintable(error));
        QCOMPARE(r.units, std::int64_t(2500));
    }

    void theWorkerOnlyEverSeesTheCopies()
    {
        const EngineContext ctx = context();
        auto engine = makeQualcommEngine(config(QStringLiteral("ok")));
        engine->setContext(ctx);
        QString error;
        QVERIFY2(engine->init({}, &error), qPrintable(error));
        Inference r;
        // Whatever model the caller passes in (here the user's own), the worker is told about the copy.
        for (const QString &w : {QStringLiteral("classify"), QStringLiteral("detect"), QStringLiteral("llm")})
            QVERIFY2(engine->runWindow(w, ctx.models.at(w), r, &error), qPrintable(error));
        QFile f(m_paths);
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QStringList lines = QString::fromUtf8(f.readAll()).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
        QVERIFY(lines.size() >= 7);   // llm_model, then model and check_dir for each of three windows
        const QString stage = QDir::toNativeSeparators(qualcommStageRoot(m_root.path()));
        for (const QString &l : lines) {
            const QString value = l.section(QLatin1Char('='), 1);
            QVERIFY2(QDir::fromNativeSeparators(value).startsWith(QDir::fromNativeSeparators(stage) + QLatin1Char('/')), qPrintable(l));
            QVERIFY2(!value.contains(m_models.path()), qPrintable(l));
        }
    }

    void aModelSwappedAfterTheCheckNeverReachesTheWorkerOrTheKey()
    {
        const EngineContext ctx = context();
        // The user's file is swapped (same size) before the engine starts: it is refused, not compiled and not cached under the real key.
        QVERIFY(writeFile(ctx.models.at(QStringLiteral("classify")).path, "RESNET"));
        auto engine = makeQualcommEngine(config(QStringLiteral("ok")));
        engine->setContext(ctx);
        QString error;
        QVERIFY(!engine->init({}, &error));
        QVERIFY2(error.contains(QLatin1String("has changed")), qPrintable(error));
        QVERIFY2(commandsReceived().isEmpty(), "the worker must not even be started");
        QVERIFY(QDir(qualcommCacheDir(m_root.path())).entryList(QDir::Files).isEmpty());
        // Swapped after the copy was made: the worker still gets the pinned bytes.
        const EngineContext good = context();
        auto engine2 = makeQualcommEngine(config(QStringLiteral("ok")));
        engine2->setContext(good);
        QVERIFY2(engine2->init({}, &error), qPrintable(error));
        QVERIFY(writeFile(good.models.at(QStringLiteral("classify")).path, "RESNET"));
        Inference r;
        QVERIFY2(engine2->runWindow(QStringLiteral("classify"), good.models.at(QStringLiteral("classify")), r, &error), qPrintable(error));
        const StagedModel st = stageQualcommModel(nullptr, m_root.path(), good.models.at(QStringLiteral("classify")));
        QFile f(st.model.dir + QStringLiteral("/model.onnx"));
        QVERIFY(f.open(QIODevice::ReadOnly));
        QCOMPARE(f.readAll(), QByteArray("resnet"));
    }

    void theCopyAndHashStepIsNamedBeforeTheWorkerStarts()
    {
        // F1: copying and hashing the models can take a while on a slow disk; the page says so instead of "Loading the engine".
        EngineContext ctx = context();
        QStringList stages;
        QStringList commandsAtFirstStage;
        ctx.onStage = [&](const QString &s) {
            if (stages.isEmpty())
                commandsAtFirstStage = commandsReceived();
            stages << s;
        };
        auto engine = makeQualcommEngine(config(QStringLiteral("ok")));
        engine->setContext(ctx);
        QString error;
        QVERIFY2(engine->init({}, &error), qPrintable(error));
        QCOMPARE(stages, (QStringList{QStringLiteral("Checking the models"), QStringLiteral("Loading the engine")}));
        QVERIFY(commandsAtFirstStage.isEmpty());   // named before any worker was asked anything
        // A model that fails its check never gets as far as "Loading the engine".
        stages.clear();
        QVERIFY(writeFile(ctx.models.at(QStringLiteral("detect")).path, "YOLO"));
        QDir(qualcommStageRoot(m_root.path())).removeRecursively();
        auto again = makeQualcommEngine(config(QStringLiteral("ok")));
        again->setContext(ctx);
        QVERIFY(!again->init({}, &error));
        QCOMPARE(stages, QStringList{QStringLiteral("Checking the models")});
    }

    void theWorkerRunsInTheRuntimeFolder()
    {
        QTemporaryDir runtime;
        QualcommEngineConfig c = config(QStringLiteral("ok"));
        c.runtimeDir = runtime.path();
        const EngineContext ctx = context();
        auto engine = makeQualcommEngine(c);
        engine->setContext(ctx);
        QString error;
        QVERIFY2(engine->init({}, &error), qPrintable(error));
        QFile f(m_cwdFile);
        QVERIFY(f.open(QIODevice::ReadOnly));
        QCOMPARE(QFileInfo(QString::fromUtf8(f.readAll())).canonicalFilePath(), QFileInfo(runtime.path()).canonicalFilePath());
    }

    void stopDuringInitEndsItAtOnce()
    {
        // The worker never answers init and ignores Stop: the engine kills it and says it was stopped.
        EngineContext ctx = context();
        QElapsedTimer t;
        t.start();
        ctx.cancelled = [&] { return t.elapsed() > 150; };
        auto engine = makeQualcommEngine(config(QStringLiteral("slow-init")));
        engine->setContext(ctx);
        QString error;
        QVERIFY(!engine->init({}, &error));
        QVERIFY2(t.elapsed() < 6000, qPrintable(QString::number(t.elapsed())));
        QCOMPARE(error, QStringLiteral("stopped"));
        QVERIFY(engine->notAvailableReason().isEmpty());
    }

    void stopBeforeTheWorkerStartsEndsTheCopy()
    {
        EngineContext ctx = context();
        ctx.cancelled = [] { return true; };
        auto engine = makeQualcommEngine(config(QStringLiteral("ok")));
        engine->setContext(ctx);
        QString error;
        QVERIFY(!engine->init({}, &error));
        QCOMPARE(error, QStringLiteral("stopped"));
        QVERIFY2(commandsReceived().isEmpty(), "no worker is started after Stop");
    }

    void lotsOfNoiseDoesNotHideTheAnswer()
    {
        const EngineContext ctx = context();
        auto engine = makeQualcommEngine(config(QStringLiteral("noisy")));
        engine->setContext(ctx);
        QString error;
        QVERIFY2(engine->init({}, &error), qPrintable(error));
        Inference r;
        QVERIFY2(engine->runWindow(QStringLiteral("detect"), ctx.models.at(QStringLiteral("detect")), r, &error), qPrintable(error));
        QCOMPARE(r.units, std::int64_t(1300));
    }
};

QTEST_GUILESS_MAIN(TestNpuQualcommEngine)
#include "tst_npu_qualcomm_engine.moc"
