// SPDX-License-Identifier: GPL-3.0-or-later
// The NPU engine layer (Phase 4c design §4, §13–§15): the null engine is
// deterministic + sane (fixed fake seconds, realistic per-workload units,
// valid == units), and the real-vendor shims fail cleanly — makeEngine returns
// null for a missing runtime, and a present-but-unloadable/damaged runtime is a
// shim whose init() returns false with a clear error, all without any vendor
// SDK on the build box (P-VENDOR). The real inference loop is §16 validation.
#include "tests/npu/engine/engine.h"
#include "tests/npu/engine/engine_dlopen.h"
#include "tests/npu/engine/genai_runtime.h"
#include "tests/npu/engine/model_staging.h"
#include "tests/npu/engine/spin_poll.h"
#include "tests/npu/workloads/workloads.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QTest>

using namespace sb::npu;

namespace {

LoadedModel modelFor(const QString &name)
{
    // Mirrors the §5.1 population in npu_test.cpp: `path` is the model file,
    // `dir` its cache directory (the parent of the first manifest file's path).
    LoadedModel m;
    m.name = name;
    m.precision = QStringLiteral("INT8");
    m.path = QStringLiteral("/fakes/models/") + name;
    m.dir = QFileInfo(m.path).absolutePath();
    return m;
}

bool sane(const Inference &inference)
{
    return inference.seconds > 0.0 && inference.units > 0 && inference.valid == inference.units;
}

// The per-platform GenAI C-API module name the engine probes (engine_openvino.cpp
// genAiCModuleName); the tests mirror it so the fixture layouts are realistic.
QString genAiName()
{
#if defined(Q_OS_WIN)
    return QStringLiteral("openvino_genai_c.dll");
#else
    return QStringLiteral("libopenvino_genai_c.so");
#endif
}

// Writes an empty file so the probe's existence check passes (the file content
// is irrelevant — the probe never reads it).
void touchFile(const QString &path)
{
    QFile f(path);
    QVERIFY2(f.open(QIODevice::WriteOnly), qPrintable(QStringLiteral("cannot create %1").arg(path)));
    f.close();
}

// A fake engine whose llm window reports EOS-on-step-1 (one token, then EOS —
// the §5.3 floor is not met): runWindows must turn it into an Error, never a
// scored rate.
class EosOnStepOneEngine final : public INpuEngine
{
public:
    QString backendName() const override { return QStringLiteral("fake-eos1"); }
    QString runtimeVersion() const override { return {}; }
    bool init(const LoadedModel &, QString *) override { return true; }
    bool runWindow(const QString &, const LoadedModel &, Inference &out, QString *,
                   const std::function<bool()> &) override
    {
        out.seconds = 1.0;
        out.units = 1;      // one token generated...
        out.valid = 0;      // ...then EOS on step 1 → below the §5.3 floor
        out.ttftSeconds = 0.2;
        return true;
    }
};

} // namespace

class TestNpuEngine : public QObject
{
    Q_OBJECT

private slots:
    // Intel's start-and-poll feeding (§15.2 K6): start once, poll until done, never the synchronous call.
    void spinPollStartsThenPollsUntilDone()
    {
        using namespace sb::npu;
        int starts = 0, polls = 0;
        const auto giveUp = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        const SpinPoll r = spinPollInfer([&] { ++starts; return kOvOk; },
                                         [&] { return ++polls < 4 ? kOvResultNotReady : kOvOk; }, giveUp);
        QCOMPARE(r, SpinPoll::Done);
        QCOMPARE(starts, 1);
        QCOMPARE(polls, 4);
    }

    void spinPollFailsOnAnyOtherStatus()
    {
        using namespace sb::npu;
        const auto giveUp = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        QCOMPARE(spinPollInfer([] { return -1; }, [] { return kOvOk; }, giveUp), SpinPoll::Failed);   // start failed: never polled
        int polls = 0;
        QCOMPARE(spinPollInfer([] { return kOvOk; }, [&] { ++polls; return polls < 3 ? kOvResultNotReady : -1; }, giveUp), SpinPoll::Failed);
        QCOMPARE(polls, 3);   // ended at the error, didn't keep spinning
    }

    void spinPollGivesUpAtTheDeadline()
    {
        using namespace sb::npu;
        const auto giveUp = std::chrono::steady_clock::now() + std::chrono::milliseconds(50);
        QCOMPARE(spinPollInfer([] { return kOvOk; }, [] { return kOvResultNotReady; }, giveUp), SpinPoll::TimedOut);
    }

    void nullEngineBackendAndVersion()
    {
        auto engine = nullEngine();
        QVERIFY(engine);
        QCOMPARE(engine->backendName(), QStringLiteral("null"));
    }

    void nullEngineDeterministic()
    {
        // Two fresh null engines, same model, same seed → bit-identical windows
        // in the same order (std::mt19937's raw output is portable across the
        // supported platforms, so this holds on all of them).
        auto a = nullEngine();
        auto b = nullEngine();
        QString err;
        QVERIFY(a->init(modelFor(QStringLiteral("resnet50-int8")), &err));
        QVERIFY(b->init(modelFor(QStringLiteral("resnet50-int8")), &err));

        const char *workloads[] = {"classify", "detect", "llm"};
        for (const char *w : workloads) {
            for (int i = 0; i < 3; ++i) {
                Inference ia, ib;
                QVERIFY(a->runWindow(QString::fromLatin1(w), {}, ia, &err));
                QVERIFY(b->runWindow(QString::fromLatin1(w), {}, ib, &err));
                QCOMPARE(ia.seconds, ib.seconds);
                QCOMPARE(ia.units, ib.units);
                QCOMPARE(ia.valid, ib.valid);
            }
        }
    }

    void nullEngineSanePerWorkload()
    {
        auto engine = nullEngine();
        QString err;
        QVERIFY(engine->init(modelFor(QStringLiteral("any")), &err));

        struct Expect {
            const char *workload;
            std::int64_t minUnits;   // a realistic 5 s window floor
        };
        const Expect expects[] = {
            {"classify", 5000},   // ResNet-50 INT8: thousands of images/s
            {"detect", 3000},     // YOLOv8n INT8
            {"llm", 100},         // ~1.5 B INT4 generation
        };
        for (const Expect &e : expects) {
            Inference out;
            QVERIFY(engine->runWindow(QString::fromLatin1(e.workload), {}, out, &err));
            QCOMPARE(out.seconds, 5.0);        // the fixed fake window
            QVERIFY2(out.units >= e.minUnits, qPrintable(QStringLiteral("%1 units too low: %2")
                                                             .arg(QString::fromLatin1(e.workload))
                                                             .arg(out.units)));
            QCOMPARE(out.valid, out.units);    // every synthetic inference passes the sentinel
        }
    }

    void makeEngineNullReturnsNullEngine()
    {
        QString err;
        auto engine = makeEngine(EngineVendor::Null, QString(), &err);
        QVERIFY(engine);
        QCOMPARE(engine->backendName(), QStringLiteral("null"));
    }

    void makeEngineMissingPathFails()
    {
        QString err;
        QVERIFY(!makeEngine(EngineVendor::Intel, QString(), &err));
        QVERIFY(!err.isEmpty());

        err.clear();
        QVERIFY(!makeEngine(EngineVendor::Amd, QString(), &err));
        QVERIFY(!err.isEmpty());
    }

    void openVinoMissingRuntimeFailsClean()
    {
        // A present-looking path whose runtime isn't loadable: makeEngine returns
        // the shim (the caller knows a runtime *path* was resolved), and init()
        // fails cleanly with a clear error — nothing throws, nothing crashes.
        QString err;
        auto engine = makeEngine(EngineVendor::Intel, QStringLiteral("/nonexistent/openvino"), &err);
        QVERIFY2(engine.get(), qPrintable(err));
        QCOMPARE(engine->backendName(), QStringLiteral("openvino-npu"));
        QVERIFY(!engine->init(modelFor(QStringLiteral("resnet50-int8")), &err));
        QVERIFY(!err.isEmpty());
    }

    // ---- Phase 4d §14.3 S4: Intel's engine reads copies in the administrator-only tree. OpenVINO isn't here, so what shows is what comes before
    // the libraries load: the copies are made and hashed (and named on the page), a model that isn't the pinned one stops the start, and
    // without the switch (Linux, which isn't elevated) nothing is copied.
    static PinnedFile pinnedFile(const QString &name, const QByteArray &content)
    {
        return {name, content.size(), QString::fromLatin1(QCryptographicHash::hash(content, QCryptographicHash::Sha256).toHex())};
    }

    // The intel-2 shape in small: a classify IR pair, a detect IR pair and an LLM folder with its tokenizers and configs.
    LoadedModel intelModel(const QString &dataDir, const QString &id, const QStringList &names)
    {
        LoadedModel m;
        m.name = id;
        m.dir = dataDir + QLatin1Char('/') + id;
        QDir().mkpath(m.dir);
        for (const QString &n : names) {
            const QByteArray content = (id + QLatin1Char(':') + n).toUtf8() + QByteArray(64, 'x');
            QFile f(m.dir + QLatin1Char('/') + n);
            if (!f.open(QIODevice::WriteOnly)) {
                QTest::qFail(qPrintable(QStringLiteral("cannot create ") + f.fileName()), __FILE__, __LINE__);
                return m;
            }
            f.write(content);
            m.files.append(pinnedFile(n, content));
        }
        m.path = m.dir + QLatin1Char('/') + names.first();
        return m;
    }

    EngineContext intelContext(const QString &dataDir, const QString &machineRoot, bool stage)
    {
        EngineContext c;
        c.models[QStringLiteral("classify")] = intelModel(dataDir, QStringLiteral("resnet50-int8"), {QStringLiteral("resnet50.xml"), QStringLiteral("resnet50.bin")});
        c.models[QStringLiteral("detect")] = intelModel(dataDir, QStringLiteral("yolov8n-int8"), {QStringLiteral("yolov8n.xml"), QStringLiteral("yolov8n.bin")});
        c.models[QStringLiteral("llm")] = intelModel(dataDir, QStringLiteral("llm-1b-int4"),
                                                      {QStringLiteral("openvino_model.xml"), QStringLiteral("openvino_model.bin"), QStringLiteral("openvino_tokenizer.xml"),
                                                       QStringLiteral("openvino_tokenizer.bin"), QStringLiteral("openvino_detokenizer.xml"), QStringLiteral("openvino_detokenizer.bin"),
                                                       QStringLiteral("openvino_config.json"), QStringLiteral("config.json"), QStringLiteral("generation_config.json"),
                                                       QStringLiteral("tokenizer.json"), QStringLiteral("tokenizer_config.json"), QStringLiteral("chat_template.jinja")});
        c.stageModels = stage;
        c.machineRoot = machineRoot;
        return c;
    }

    void intelEngineCopiesEveryFileOpenVinoReadsBeforeItLoadsAnything()
    {
        QTemporaryDir data, machine;
        EngineContext ctx = intelContext(data.path(), machine.path(), true);
        QStringList stages;
        ctx.onStage = [&](const QString &s) { stages << s; };
        QString err;
        auto engine = makeEngine(EngineVendor::Intel, QStringLiteral("/nonexistent/openvino"), &err);
        QVERIFY2(engine.get(), qPrintable(err));
        engine->setContext(ctx);
        QVERIFY(!engine->init(ctx.models.at(QStringLiteral("classify")), &err));   // OpenVINO isn't here: the libraries don't load
        QVERIFY2(!err.contains(QLatin1String("can't be set up")), qPrintable(err));
        QCOMPARE(stages, (QStringList{QStringLiteral("Checking the models"), QStringLiteral("Loading the engine")}));
        int files = 0;
        for (const auto &[id, m] : ctx.models) {
            const QString copy = stagingDir(QStringLiteral("intel"), m, machine.path());
            QVERIFY2(copy.startsWith(stagingRoot(QStringLiteral("intel"), machine.path()) + QLatin1Char('/')), qPrintable(copy));
            for (const PinnedFile &f : m.files) {
                QFile a(m.dir + QLatin1Char('/') + f.name), b(copy + QLatin1Char('/') + f.name);
                QVERIFY2(a.open(QIODevice::ReadOnly) && b.open(QIODevice::ReadOnly), qPrintable(f.name));
                QCOMPARE(b.readAll(), a.readAll());   // byte for byte the same file
                ++files;
            }
        }
        QCOMPARE(files, 16);   // intel-2's sixteen files
    }

    void intelEngineWithoutTheSwitchReadsTheDataFolderAndCopiesNothing()
    {
        QTemporaryDir data, machine;
        EngineContext ctx = intelContext(data.path(), machine.path(), false);
        QStringList stages;
        ctx.onStage = [&](const QString &s) { stages << s; };
        QString err;
        auto engine = makeEngine(EngineVendor::Intel, QStringLiteral("/nonexistent/openvino"), &err);
        engine->setContext(ctx);
        QVERIFY(!engine->init(ctx.models.at(QStringLiteral("classify")), &err));
        QVERIFY(stages.isEmpty());
        QVERIFY(!QFileInfo::exists(stagingRoot(QStringLiteral("intel"), machine.path())));
    }

    void intelEngineRefusesAModelThatIsNotThePinnedFileAndStopsBeforeLoadingAnything()
    {
        QTemporaryDir data, machine;
        EngineContext ctx = intelContext(data.path(), machine.path(), true);
        QFile f(ctx.models.at(QStringLiteral("llm")).dir + QStringLiteral("/tokenizer.json"));
        QVERIFY(f.open(QIODevice::ReadWrite));
        f.write("Z");   // same size, other bytes
        f.close();
        QStringList stages;
        ctx.onStage = [&](const QString &s) { stages << s; };
        QString err;
        auto engine = makeEngine(EngineVendor::Intel, QStringLiteral("/nonexistent/openvino"), &err);
        engine->setContext(ctx);
        QVERIFY(!engine->init(ctx.models.at(QStringLiteral("classify")), &err));
        QVERIFY2(err.contains(QLatin1String("llm model can't be set up")) && err.contains(QLatin1String("has changed")), qPrintable(err));
        QCOMPARE(stages, QStringList{QStringLiteral("Checking the models")});   // never "Loading the engine"
    }

    void intelEngineStopDuringTheCopyEndsTheStart()
    {
        QTemporaryDir data, machine;
        EngineContext ctx = intelContext(data.path(), machine.path(), true);
        ctx.cancelled = [] { return true; };
        QString err;
        auto engine = makeEngine(EngineVendor::Intel, QStringLiteral("/nonexistent/openvino"), &err);
        engine->setContext(ctx);
        QVERIFY(!engine->init(ctx.models.at(QStringLiteral("classify")), &err));
        QCOMPARE(err, QStringLiteral("stopped"));
    }

    void intelCopiesAreOfTheirOwnVendorAndOldPinsArePruned()
    {
        QTemporaryDir data, machine;
        EngineContext ctx = intelContext(data.path(), machine.path(), true);
        const QString old = stagingRoot(QStringLiteral("intel"), machine.path()) + QStringLiteral("/resnet50-int8-0123456789abcdef");
        QVERIFY(QDir().mkpath(old));
        QVERIFY(QDir().mkpath(stagingRoot(QStringLiteral("qualcomm"), machine.path()) + QStringLiteral("/other-0123456789abcdef")));
        QString err;
        auto engine = makeEngine(EngineVendor::Intel, QStringLiteral("/nonexistent/openvino"), &err);
        engine->setContext(ctx);
        QVERIFY(!engine->init(ctx.models.at(QStringLiteral("classify")), &err));
        QVERIFY(!QFileInfo::exists(old));   // an older pin's folder went
        QVERIFY(QFileInfo::exists(stagingRoot(QStringLiteral("qualcomm"), machine.path()) + QStringLiteral("/other-0123456789abcdef")));   // another vendor's stays
        QString why;
        QVERIFY(removeStaging(nullptr, machine.path(), QStringLiteral("intel"), &why));
        QVERIFY(!QFileInfo::exists(stagingRoot(QStringLiteral("intel"), machine.path())));
        QVERIFY(QFileInfo::exists(stagingRoot(QStringLiteral("qualcomm"), machine.path())));
    }

    // AMD's engine is the worker's (Phase 4e) and runs on Windows x64 only; anywhere else makeEngine says so.
    void amdPlatformGate()
    {
        QString err;
#if defined(SYNTHEON_NPU_AMD_AVAILABLE)
        // Windows x64: the engine is made when the worker is next to this test (CI builds it there), and then it can't start without a
        // runtime; when the worker isn't there it says which one is missing. Either way nothing is loaded from the path.
        auto engine = makeEngine(EngineVendor::Amd, QStringLiteral("C:/nonexistent/ryzenai"), &err);
        if (engine) {
            QCOMPARE(engine->backendName(), QStringLiteral("amd-npu"));
            QVERIFY(!engine->init({}, &err));
        } else {
            QVERIFY2(err.contains(QLatin1String("AMD NPU worker")), qPrintable(err));
        }
#else
        QVERIFY(!makeEngine(EngineVendor::Amd, QStringLiteral("/nonexistent/ryzenai"), &err));
        QVERIFY2(err.contains(QLatin1String("only on Windows")), qPrintable(err));
#endif
    }

    void qualcommPlatformGate()
    {
        // QNN runs only on Windows-on-ARM (N4). Everywhere else makeEngine
        // reports it unsupported; on a Windows-on-ARM build it returns the shim
        // (whose init() then fails cleanly with no runtime — not exercised here).
        QString err;
#if !defined(SYNTHEON_NPU_QNN_AVAILABLE)
        auto engine = makeEngine(EngineVendor::Qualcomm, QStringLiteral("/qaart"), &err);
        QVERIFY(!engine);
        QVERIFY(err.contains(QLatin1StringView("Windows on ARM64")));
#else
        auto engine = makeEngine(EngineVendor::Qualcomm, QStringLiteral("/qaart"), &err);
        QVERIFY2(engine.get(), qPrintable(err));
        QCOMPARE(engine->backendName(), QStringLiteral("qnn"));
        QVERIFY(!engine->init(modelFor(QStringLiteral("llm-1b-int4")), &err));
        QVERIFY(!err.isEmpty());
#endif
    }

    void loadedModelCarriesDir()
    {
        // §5.1: LoadedModel gains `dir` (the per-model cache directory) alongside
        // `path`, populated by npu_test.cpp as the parent of the manifest file.
        const LoadedModel m = modelFor(QStringLiteral("llm-1b-int4"));
        // `dir` is the cache directory of the model file — the absolute parent
        // of `path`. Compare against the computed value (not a hardcoded POSIX
        // string): QFileInfo::absolutePath() prepends the drive letter on
        // Windows, so "/fakes/models" only holds there for a literal path.
        QCOMPARE(m.dir, QFileInfo(m.path).absolutePath());
        QCOMPARE(m.path, QStringLiteral("/fakes/models/llm-1b-int4"));
        // The null engine accepts the 4-member model and still runs "llm".
        auto engine = nullEngine();
        QString err;
        QVERIFY(engine->init(m, &err));
        Inference out;
        QVERIFY(engine->runWindow(QStringLiteral("llm"), m, out, &err));
        QVERIFY(sane(out));
    }

    void nullEngineIgnoresModelPathExistence()
    {
        // The null engine never touches disk: init() succeeds regardless of the
        // (fake) model path — that's the whole point of the CI/dev fake.
        auto engine = nullEngine();
        QString err;
        QVERIFY(engine->init(modelFor(QStringLiteral("does-not-exist")), &err));
        Inference out;
        QVERIFY(engine->runWindow(QStringLiteral("classify"), {}, out, &err));
        QVERIFY(sane(out));
    }

    // L3: exercise the dlopen/LoadLibrary shim against a REAL system library so
    // the hardened DLL-search path (LoadLibraryExW + LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR)
    // and resolve<F>() actually run on windows-x64 CI before any vendor hardware.
    void realSystemLibraryLoadsAndResolves()
    {
#if defined(Q_OS_WIN)
        // The shim normalises paths to absolute; kernel32.dll needs its full
        // System32 path (a bare name would become $CWD/kernel32.dll and miss).
        const QString lib = QDir(qEnvironmentVariable("SystemRoot"))
                                .filePath(QStringLiteral("System32/kernel32.dll"));
        using Fn = std::uint32_t(__stdcall *)(void);
        const char *sym = "GetCurrentProcessId";
#else
        const QString lib = QStringLiteral("libm.so.6");
        using Fn = double (*)(double);
        const char *sym = "cos";
#endif
        QString err;
        engine_internal::Library library(lib, &err);
        QVERIFY2(library.isOpen(), qPrintable(err));
        const Fn fn = engine_internal::resolve<Fn>(library, sym, &err);
        QVERIFY2(fn != nullptr, qPrintable(err));
    }

    // The GenAI second-runtime probe (DD-1 §5.4): genAiRuntimeFile resolves the
    // unversioned file first, then a `name.*` SONAME (pip wheels keep only the
    // versioned .so). Mirrors the engine's runtimeFile() loop-verify.
    void genAiRuntimeFilePreferUnversioned()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString flat = QDir(dir.path()).filePath(genAiName());
        touchFile(flat);
        QCOMPARE(genAiRuntimeFile(dir.path(), genAiName()), flat);
        // A SONAME-only dir still resolves (the versioned file the wheel ships).
        QTemporaryDir sonameDir;
        QVERIFY(sonameDir.isValid());
#if defined(Q_OS_WIN)
        // Windows DLLs are unversioned; the SONAME case is a Linux/pip concern.
        QCOMPARE(genAiRuntimeFile(sonameDir.path(), genAiName()), QString());
#else
        touchFile(QDir(sonameDir.path()).filePath(genAiName() + QStringLiteral(".2641")));
        QCOMPARE(genAiRuntimeFile(sonameDir.path(), genAiName()),
                 QDir(sonameDir.path()).filePath(genAiName() + QStringLiteral(".2641")));
#endif
        // An empty/missing dir resolves to "" — never a bogus path.
        QCOMPARE(genAiRuntimeFile(QDir::tempPath() + QStringLiteral("/definitely-not-a-dir"),
                                  genAiName()),
                 QString());
    }

    // findGenAiModule: the REAL layouts (2026.4.1 SDK, C-API rewrite) —
    // runtimePath is the dir beside openvino.dll; the engine probes the C-DLL
    // name (openvino_genai_c) flat there (the SDK runtime archive layout), or
    // a <site-packages>/openvino_genai/ sibling (flat or lib/). The
    // openvino_tokenizers sub-probes are GONE: the engine no longer probes
    // tokenizers (GenAI resolves them internally from its own install).
    void findGenAiModulePipSiblingLayout()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString openvinoLibs = dir.path() + QStringLiteral("/site-packages/openvino/libs");
        const QString genaiPkg = dir.path() + QStringLiteral("/site-packages/openvino_genai");
        QVERIFY(QDir().mkpath(openvinoLibs));
        QVERIFY(QDir().mkpath(genaiPkg));

        // openvino_genai keeps its module FLAT in the package dir.
        const QString genaiFlat = QDir(genaiPkg).filePath(genAiName());
        touchFile(genaiFlat);
        QCOMPARE(findGenAiModule(openvinoLibs, QStringLiteral("openvino_genai"), genAiName()), genaiFlat);
        // ...but a lib/ subdir variant is probed too (a toolkit-style package).
        QVERIFY(QDir().mkpath(genaiPkg + QStringLiteral("/lib")));
        const QString genaiLib = QDir(genaiPkg + QStringLiteral("/lib")).filePath(genAiName());
        touchFile(genaiLib);
        QCOMPARE(findGenAiModule(openvinoLibs, QStringLiteral("openvino_genai"), genAiName()), genaiLib);

        // A package that is not installed resolves to "" — never a guessed path.
        // Probed with the C-DLL name BEFORE the flat-wins file below is created:
        // the flat runtime-dir check is name-based, so that file would shadow
        // the missing-package probe (the engine no longer probes tokenizers).
        QCOMPARE(findGenAiModule(openvinoLibs, QStringLiteral("openvino_quantizer"), genAiName()), QString());

        // The flat layout (SDK archive: genai_c sits beside openvino.dll)
        // wins even when a pip sibling also exists.
        const QString flat = QDir(openvinoLibs).filePath(genAiName());
        touchFile(flat);
        QCOMPARE(findGenAiModule(openvinoLibs, QStringLiteral("openvino_genai"), genAiName()), flat);
    }

    // The null engine's llm path is untouched by the GenAI flip (the LLM window
    // contract — units/seconds/ttft/valid — is the same for every engine).
    void nullEngineLlmWindowContract()
    {
        auto engine = nullEngine();
        QString err;
        QVERIFY(engine->init(modelFor(QStringLiteral("llm-1b-int4")), &err));
        Inference out;
        QVERIFY(engine->runWindow(QStringLiteral("llm"), modelFor(QStringLiteral("llm-1b-int4")), out, &err));
        QVERIFY(sane(out));
        QVERIFY(out.ttftSeconds > 0.0);   // the LLM window reports a first-token time
    }

    // §5.3 correctness sentinel through the workload layer: a window
    // whose engine reports EOS-on-step-1 (units=1, valid=0) must be an Error —
    // a "tokens > 0 but garbage rate" is never scored.
    void llmEosOnStepOneIsError()
    {
        EosOnStepOneEngine engine;
        const sb::npu::workloads::WorkloadResult wr =
            sb::npu::workloads::runWindows(QStringLiteral("llm"), engine, modelFor(QStringLiteral("llm-1b-int4")), {});
        QCOMPARE(wr.status, sb::npu::workloads::WorkloadStatus::Error);
        QVERIFY(!wr.error.isEmpty());
    }
};

QTEST_GUILESS_MAIN(TestNpuEngine)
#include "tst_npu_engine.moc"
