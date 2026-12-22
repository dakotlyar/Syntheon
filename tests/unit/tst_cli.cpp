// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/app_runtime.h"
#include "app/cli/cli_args.h"
#include "app/cli/cli_npu.h"
#include "app/cli/cli_runner.h"
#include "app/models/options_model.h"
#include "core/fs_util.h"
#include "core/itest.h"
#include "core/result_rules.h"
#include "core/safe_output.h"
#include "dir_link.h"
#include "storage/run_repository.h"
#include "storage/settings_store.h"
#include "storage/storage.h"
#include "tests/common/stub_clock.h"
#include "tests/cpu/crypto_client.h"
#include "tests/gpu/client/gpu_client.h"

#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QFile>
#include <QProcess>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTest>

using namespace sb;

namespace {

// A test with two sub-tests that can run alone; its score has a total and two sub-scores.
class TwoPartTest : public ITest
{
public:
    TwoPartTest()
    {
        m_info.id = QStringLiteral("two");
        m_info.name = QStringLiteral("Two");
        m_info.subTests = {{QStringLiteral("a"), QStringLiteral("A"), false, true, true}, {QStringLiteral("b"), QStringLiteral("B"), false, true, true}};
    }
    const TestInfo &info() const override { return m_info; }
    Availability probe(const ProbeContext &) const override { return {}; }
    OptionSchema options(const ProbeContext &, const Availability &) const override { return {}; }
    std::chrono::seconds estimate(const OptionValues &) const override { return std::chrono::seconds(1); }
    std::chrono::seconds timeLimit(const OptionValues &) const override { return std::chrono::seconds(0); }
    TestResult run(RunContext &, const OptionValues &) override { return {}; }
    ScoreBreakdown score(const TestResult &) const override
    {
        ScoreBreakdown b;
        b.total = 1000.0;
        b.subScores = {{QStringLiteral("a"), 900.0}, {QStringLiteral("b"), 1100.0}};
        return b;
    }

private:
    TestInfo m_info;
};

class NoProbe : public ProbeContext
{
public:
    const SystemSnapshot &system() const override { return m_s; }
    PrivilegedOps &privileged() const override
    {
        static UnavailablePrivilegedOps ops;
        return ops;
    }

private:
    SystemSnapshot m_s;
};

cli::ParseResult parse(const QString &line)
{
    return cli::parse(line.isEmpty() ? QStringList() : line.split(u' '));
}

QByteArray slurp(const QString &path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

} // namespace

class TestCli : public QObject
{
    Q_OBJECT

private slots:
    void parserAcceptsTheDocumentedForms()
    {
        auto r = parse(QStringLiteral("-c -t cpu ram -j -o results.json"));
        QVERIFY2(r.ok(), qPrintable(r.error));
        QCOMPARE(r.args.tests, (QStringList{QStringLiteral("cpu"), QStringLiteral("ram")}));
        QCOMPARE(r.args.output, QStringLiteral("results.json"));

        r = parse(QStringLiteral("-c -t cpu,ram --json"));  // the old comma form
        QVERIFY2(r.ok(), qPrintable(r.error));
        QCOMPARE(r.args.tests.size(), 2);

        r = parse(QStringLiteral("-c -t storage -s storage.rnd4k_q1t1 -p storage.drive=/mnt/data -n"));
        QVERIFY2(r.ok(), qPrintable(r.error));
        QCOMPARE(r.args.sets.size(), 1);
        QCOMPARE(r.args.sets[0].second, QStringLiteral("/mnt/data"));
        QVERIFY(r.args.noHistory);

        r = parse(QStringLiteral("-c -t npu -f -A -Q -j -o npu.json"));
        QVERIFY2(r.ok(), qPrintable(r.error));
        QVERIFY(r.args.acceptAmd && r.args.acceptQualcomm && r.args.npuFetch);

        r = parse(QStringLiteral("-cjq -t all"));  // a cluster of switches without values
        QVERIFY2(r.ok(), qPrintable(r.error));
        QVERIFY(r.args.allTests && r.args.json && r.args.quiet);

        QVERIFY(parse(QStringLiteral("-l")).ok());
        QVERIFY(parse(QStringLiteral("-h")).args.help);
        QVERIFY(parse(QStringLiteral("-V")).args.version);
    }

    void parserFailsClosed_data()
    {
        QTest::addColumn<QString>("line");
        QTest::newRow("no -c") << "-t cpu";
        QTest::newRow("no tests") << "-c";
        QTest::newRow("unknown switch") << "-c -t cpu --frobnicate";
        QTest::newRow("a Qt switch") << "-c -t cpu -platformpluginpath /tmp";
        QTest::newRow("stray positional") << "-c cpu";
        QTest::newRow("-o twice") << "-c -t cpu -j -o a.json -o b.json";
        QTest::newRow("-j twice") << "-c -t cpu -j -j";
        QTest::newRow("-t twice") << "-c -t cpu -t ram";
        QTest::newRow("same test twice") << "-c -t cpu cpu";
        QTest::newRow("-o without a value") << "-c -t cpu -j -o";
        QTest::newRow("-o swallowing a switch") << "-c -t cpu -j -o -n";
        QTest::newRow("-o without -j") << "-c -t cpu -o a.json";
        QTest::newRow("-r without -j") << "-c -t cpu -r";
        QTest::newRow("-A without -f") << "-c -t npu -A";
        QTest::newRow("-Q without -f") << "-c -t npu -Q";
        QTest::newRow("--set subtests") << "-c -t cpu -p cpu.subtests=int";
        QTest::newRow("--set with no equals") << "-c -t cpu -p storage.drive";
        QTest::newRow("--set key without a test") << "-c -t cpu -p drive=/";
        QTest::newRow("same option twice") << "-c -t storage -p storage.file_size=1g -p storage.file_size=4g";
        QTest::newRow("bad sub-test") << "-c -t cpu -s int";
        QTest::newRow("all and a name") << "-c -t all cpu";
        QTest::newRow("-l with a test") << "-l -t cpu";
        QTest::newRow("-h with more") << "-h -c";
        QTest::newRow("a bare dash") << "-c -t cpu -";
    }
    void parserFailsClosed()
    {
        QFETCH(QString, line);
        QVERIFY2(!parse(line).ok(), qPrintable(line));
    }

    void exitCodePrecedenceAndNoScoreIsNeverZero()
    {
        auto scored = [](Status s) {
            TestResult t;
            t.status = s;
            t.score = 100.0;
            return t;
        };
        cli::Outcome o;
        o.ran = true;
        o.tests = {scored(Status::Ok)};
        QCOMPARE(cli::exitCodeFor(o), int(cli::kOk));
        o.tests.append(TestResult::notAvailable(QStringLiteral("no NPU")));
        QCOMPARE(cli::exitCodeFor(o), int(cli::kNotAvailable));
        o.tests.append(TestResult::error(QStringLiteral("broke")));
        QCOMPARE(cli::exitCodeFor(o), int(cli::kError));
        o.runStatus = RunStatus::Stopped;
        QCOMPARE(cli::exitCodeFor(o), int(cli::kInterrupted));

        cli::Outcome silent;  // finished "ok" but nothing scored: a fault, never 0
        silent.ran = true;
        TestResult noScore;
        noScore.status = Status::Ok;
        silent.tests = {noScore};
        QCOMPARE(cli::exitCodeFor(silent), int(cli::kError));

        cli::Outcome timedOut;
        timedOut.ran = true;
        timedOut.tests = {TestResult::withStatus(Status::TimedOut)};
        QCOMPARE(cli::exitCodeFor(timedOut), int(cli::kError));
    }

    void aSubTestSelectionIsAHiddenOptionAndWithholdsTheTotal()
    {
        TwoPartTest test;
        const NoProbe ctx;
        const OptionSchema schema = effectiveOptionSchema(test, ctx, Availability::available());
        const OptionDef *sel = schema.find(QString(kSubTestsOptionKey));
        QVERIFY(sel && sel->hidden);
        QCOMPARE(sel->items.size(), 2);
        // The window's values never carry it, and its option model never draws it.
        QVERIFY(!schema.defaults().contains(QString(kSubTestsOptionKey)));
        OptionValues values;
        OptionsModel model(schema, &values);
        model.setSchema(schema);
        QCOMPARE(model.rowCount(), 0);

        TestResult full;
        full.status = Status::Ok;
        full.options = {};
        applyResultRules(test, full, nullptr);
        QCOMPARE(full.score.value_or(-1), 1000.0);  // the whole test keeps its total

        TestResult some;
        some.status = Status::Ok;
        some.options.insert(QString(kSubTestsOptionKey), QStringList{QStringLiteral("a")});
        some.subResults = {{QStringLiteral("a"), Status::Ok, {}, {}}, {QStringLiteral("b"), Status::NotRun, QStringLiteral("not selected"), {}}};
        applyResultRules(test, some, nullptr);
        QVERIFY(!some.score.has_value());                                // no total
        QCOMPARE(some.subResults[0].score.value_or(-1), 900.0);         // the sub-score is kept

        // An unavailable sub-test can't be picked.
        Availability partly;
        partly.state = Availability::State::Partial;
        partly.subTestUnavailable.insert(QStringLiteral("b"), QStringLiteral("no worker"));
        const OptionSchema narrow = effectiveOptionSchema(test, ctx, partly);
        OptionValues pick{{QString(kSubTestsOptionKey), QStringList{QStringLiteral("b")}}};
        QVERIFY(!validateOptions(narrow, pick).ok());
    }

    // `-f`: what the command line does about a missing NPU runtime, against a fake installer (never a real one).
    void fetchNpuAsksForTheLicenceAndNeverInstallsWithoutIt()
    {
        QTemporaryDir cache;
        for (const auto vendor : {npu::NpuVendor::Amd, npu::NpuVendor::Qualcomm}) {
            int installs = 0;
            npu::RuntimePin pin;
            pin.vendor = vendor;
            pin.arch = QStringLiteral("x86_64");
            cli::NpuFetchRequest rq;
            rq.backend.detect = [vendor] {
                npu::NpuDetect d;
                d.vendor = vendor;
                d.reason = npu::NaReason::RuntimeMissing;
                return d;
            };
            rq.backend.pinFor = [&pin](npu::NpuVendor) { return &pin; };
            rq.backend.vcMissing = [](const QString &) { return false; };
            rq.backend.install = [&installs](const npu::RuntimePin &, bool, const npu::CancelFn &,
                                             const std::function<void(const npu::InstallProgress &)> &) {
                ++installs;
                npu::InstallResult r;
                r.ok = true;
                r.filesInstalled = true;
                return r;
            };
            rq.backend.models = [](const npu::Pack &, const QString &, const QString &, const QString &, const npu::CancelFn &,
                                   const std::function<void(const npu::FetchProgress &)> &) {
                npu::FetchResult r;
                r.ok = true;
                return r;
            };
            rq.backend.check = [](npu::NpuVendor, const npu::CancelFn &) { return QString(); };
            rq.cacheRoot = cache.path();
            // The other vendor's switch doesn't count.
            (vendor == npu::NpuVendor::Amd ? rq.acceptQualcomm : rq.acceptAmd) = true;
            const cli::NpuFetchOutcome refused = cli::fetchNpu(rq);
            QVERIFY2(refused.note.contains(vendor == npu::NpuVendor::Amd ? QStringLiteral("-A") : QStringLiteral("-Q")), qPrintable(refused.note));
            QCOMPARE(installs, 0);
            QVERIFY(!refused.ran);
            if (vendor == npu::NpuVendor::Qualcomm)
                QVERIFY2(refused.note.contains(QStringLiteral("Qualcomm_LICENSE.pdf")) && !refused.note.contains(QStringLiteral("onnxruntime")), qPrintable(refused.note));
            // Its own switch: installed, checked, nothing to say.
            (vendor == npu::NpuVendor::Amd ? rq.acceptAmd : rq.acceptQualcomm) = true;
            const cli::NpuFetchOutcome done = cli::fetchNpu(rq);
            QCOMPARE(installs, 1);
            QVERIFY2(done.note.isEmpty(), qPrintable(done.note));
            QVERIFY(done.ran);
        }
    }

    void fetchNpuReportsAFailedInstallAndNeverTheLinuxRootCommandItself()
    {
        QTemporaryDir cache;
        npu::RuntimePin pin;
        pin.vendor = npu::NpuVendor::Intel;
        pin.arch = QStringLiteral("x86_64");
        int installs = 0;
        cli::NpuFetchRequest rq;
        rq.backend.pinFor = [&pin](npu::NpuVendor) { return &pin; };
        rq.backend.vcMissing = [](const QString &) { return false; };
        rq.backend.install = [&installs](const npu::RuntimePin &, bool, const npu::CancelFn &, const std::function<void(const npu::InstallProgress &)> &) {
            ++installs;
            npu::InstallResult r;
            r.kind = npu::InstallError::Download;
            r.message = QStringLiteral("Couldn't download https://user:secret@example.org/x?token=abc");
            return r;
        };
        rq.cacheRoot = cache.path();
        rq.backend.detect = [] {
            npu::NpuDetect d;
            d.vendor = npu::NpuVendor::Intel;
            d.reason = npu::NaReason::RuntimeMissing;
            return d;
        };
        const cli::NpuFetchOutcome failed = cli::fetchNpu(rq);
        QCOMPARE(installs, 1);
        QVERIFY(failed.note.contains(QStringLiteral("Couldn't download")));
        QVERIFY2(!failed.note.contains(QStringLiteral("secret")) && !failed.note.contains(QStringLiteral("token")), qPrintable(failed.note));

        // Linux AMD's memlock limit: the text carries the one root command, and nothing is installed or run.
        installs = 0;
        rq.backend.detect = [] {
            npu::NpuDetect d;
            d.vendor = npu::NpuVendor::Amd;
            d.reason = npu::NaReason::MemlockTooLow;
            return d;
        };
        const cli::NpuFetchOutcome lock = cli::fetchNpu(rq);
        QVERIFY(lock.note.contains(npu::memlockCommand(QStringLiteral("$USER"))));
        QCOMPARE(installs, 0);
        // A driver or device-access problem is the person's to fix: nothing to add, nothing run.
        rq.backend.detect = [] {
            npu::NpuDetect d;
            d.vendor = npu::NpuVendor::Intel;
            d.reason = npu::NaReason::DriverMissing;
            return d;
        };
        QVERIFY(cli::fetchNpu(rq).note.isEmpty());
        QCOMPARE(installs, 0);
    }

    // `-f` with a planted link in the machine's runtime folder is refused, and nothing is installed through it.
    // The real RuntimeInstaller runs here, but with a fake archiver and a download address that is never opened.
    void fetchNpuRefusesALinkInTheRuntimeFolderAndInstallsNothing()  // EC-P5 (+2 security) -> 7
    {
        struct CountingArchiver : npu::Archiver {
            int calls = 0;
            bool list(const QString &, const QString &, QStringList *, QString *, const npu::CancelFn &) override { ++calls; return false; }
            bool extract(const QString &, const QString &, const QString &, const QStringList &, QString *, const npu::CancelFn &) override { ++calls; return false; }
        };
        QTemporaryDir root, elsewhere;
        QVERIFY(root.isValid() && elsewhere.isValid());
        npu::RuntimePin pin;
        pin.vendor = npu::NpuVendor::Intel;
        pin.os = QStringLiteral("linux");
        pin.arch = QStringLiteral("x86_64");
        pin.id = QStringLiteral("linkrt");
        pin.version = QStringLiteral("1.0");
        pin.engineDir = QStringLiteral("lib");
        pin.archives = {{QStringLiteral("a.tar.gz"), QStringLiteral("https://example.invalid/a.tar.gz"), QStringLiteral("tgz"), QString(64, QLatin1Char('0')), 100}};
        pin.files = {{0, QStringLiteral("a/x"), QStringLiteral("lib/x"), QString(64, QLatin1Char('1')), 10}};
        // The planted link: the vendor's folder under the machine's runtimes folder is a link to somewhere else.
        QVERIFY(QDir().mkpath(npu::runtimesRoot(root.path())));
        if (!sb::testing::makeDirLink(elsewhere.path(), npu::runtimesRoot(root.path()) + QStringLiteral("/intel")))
            QSKIP("this platform won't make a link here");

        CountingArchiver tar;
        int downloads = 0, models = 0;
        cli::NpuFetchRequest rq;
        rq.backend.root = root.path();
        rq.backend.pinFor = [&pin](npu::NpuVendor) { return &pin; };
        rq.backend.vcMissing = [](const QString &) { return false; };
        rq.backend.detect = [&] {
            npu::NpuDetect d;
            d.vendor = npu::NpuVendor::Intel;
            d.reason = npu::checkInstalledRuntime(pin, root.path(), false).state == npu::RuntimeState::Ready ? npu::NaReason::None : npu::NaReason::RuntimeDamaged;
            return d;
        };
        rq.backend.install = [&](const npu::RuntimePin &p, bool vcOnly, const npu::CancelFn &c, const std::function<void(const npu::InstallProgress &)> &prog) {
            npu::InstallOptions o;
            o.root = root.path();
            o.archiver = &tar;
            o.urlFor = [&downloads](const npu::RuntimeArchive &) { ++downloads; return QUrl::fromLocalFile(QStringLiteral("/nonexistent/never-opened")); };
            npu::RuntimeInstaller installer(p, o);
            return vcOnly ? installer.installVcRuntime(c, prog) : installer.install(c, prog);
        };
        rq.backend.models = [&models](const npu::Pack &, const QString &, const QString &, const QString &, const npu::CancelFn &,
                                      const std::function<void(const npu::FetchProgress &)> &) {
            ++models;
            return npu::FetchResult{};
        };
        rq.backend.check = [](npu::NpuVendor, const npu::CancelFn &) { return QString(); };
        rq.cacheRoot = root.filePath(QStringLiteral("cache"));
        const cli::NpuFetchOutcome out = cli::fetchNpu(rq);
        QVERIFY2(!out.note.isEmpty(), "a refused install must say why");
        QVERIFY(QDir(elsewhere.path()).isEmpty());   // nothing was written through the link
        QCOMPARE(downloads, 0);
        QCOMPARE(tar.calls, 0);
        QCOMPARE(models, 0);                          // and the run stopped before the model pack
    }

    // The same for a planted link at the model cache (npu-cache) folder, with the real model fetcher on a
    // `file://` source that doesn't exist (so no network contact is possible either way).
    void fetchNpuRefusesALinkAtTheModelCacheAndWritesNothingThroughIt()  // EC-P5 (+2 security) -> 7
    {
        QTemporaryDir base, elsewhere;
        QVERIFY(base.isValid() && elsewhere.isValid());
        const QString cache = base.filePath(QStringLiteral("data"));
        QVERIFY(QDir().mkpath(cache));
        if (!sb::testing::makeDirLink(elsewhere.path(), cache + QStringLiteral("/npu-models")))
            QSKIP("this platform won't make a link here");
        npu::RuntimePin pin;
        pin.vendor = npu::NpuVendor::Amd;
        pin.arch = QStringLiteral("x86_64");
        cli::NpuFetchRequest rq;
        rq.backend = realNpuSetupBackend();           // the real model fetcher; install and check stay fake
        rq.backend.pinFor = [&pin](npu::NpuVendor) { return &pin; };
        rq.backend.vcMissing = [](const QString &) { return false; };
        rq.backend.detect = [] {
            npu::NpuDetect d;
            d.vendor = npu::NpuVendor::Amd;
            d.reason = npu::NaReason::None;           // the runtime is in; only the model pack is missing
            return d;
        };
        int installs = 0;
        rq.backend.install = [&installs](const npu::RuntimePin &, bool, const npu::CancelFn &, const std::function<void(const npu::InstallProgress &)> &) {
            ++installs;
            return npu::InstallResult{};
        };
        rq.backend.check = [](npu::NpuVendor, const npu::CancelFn &) { return QString(); };
        rq.cacheRoot = cache;
        rq.packSource = QStringLiteral("file:///nonexistent-pack-source");
        rq.acceptAmd = true;
        const cli::NpuFetchOutcome out = cli::fetchNpu(rq);
        QVERIFY2(!out.note.isEmpty(), "a refused model download must say why");
        QVERIFY(QDir(elsewhere.path()).isEmpty());
        QCOMPARE(installs, 0);
    }

    void aPartialStorageResultSaysItWasMeasuredOnItsOwn()
    {
        TestResult storage;
        storage.testId = QStringLiteral("storage");
        QVERIFY(partialSelectionNote(storage).isEmpty());  // a full run: no note
        storage.options.insert(QString(kSubTestsOptionKey), QStringList{QStringLiteral("rnd4k_q1t1")});
        QVERIFY(partialSelectionNote(storage).contains(QStringLiteral("isn't comparable")));
        TestResult cpu = storage;
        cpu.testId = QStringLiteral("cpu");
        QVERIFY(partialSelectionNote(cpu).isEmpty());
    }

    void outputFileIsNeverWrittenThroughALink()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString victim = dir.filePath(QStringLiteral("victim"));
        QFile v(victim);
        QVERIFY(v.open(QIODevice::WriteOnly));
        v.write("precious");
        v.close();

        // A symlinked target: refused, and the victim is untouched.
        const QString link = dir.filePath(QStringLiteral("out.json"));
        if (!QFile::link(victim, link))
            QSKIP("this platform won't make a link here");
        if (!fs::isLinkOrReparsePoint(link))
            QSKIP("not a real link on this platform");
        QVERIFY(!fs::checkOutputTarget(link).isEmpty());
        QVERIFY(!fs::writeOutputFile(link, "overwritten").isEmpty());
        QCOMPARE(slurp(victim), QByteArray("precious"));

        // A linked folder: refused.
        QVERIFY(QDir().mkdir(dir.filePath(QStringLiteral("real"))));
        const QString dirLink = dir.filePath(QStringLiteral("linked"));
        if (testing::makeDirLink(dir.filePath(QStringLiteral("real")), dirLink))
            QVERIFY(!fs::checkOutputTarget(dirLink + QStringLiteral("/out.json")).isEmpty());
    }

    void outputFileIsWrittenThroughATempAndRenamed()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString out = dir.filePath(QStringLiteral("out.json"));
        QVERIFY2(fs::checkOutputTarget(out).isEmpty(), qPrintable(fs::checkOutputTarget(out)));
        QVERIFY(!QFileInfo::exists(out));  // the check never creates the target, nor leaves a probe
        QCOMPARE(QDir(dir.path()).entryList(QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot).size(), 0);

        QVERIFY2(fs::writeOutputFile(out, "{\"a\":1}").isEmpty(), "first write");
        QCOMPARE(slurp(out), QByteArray("{\"a\":1}"));
        QVERIFY2(fs::writeOutputFile(out, "{\"a\":2}").isEmpty(), "overwriting a regular file is fine");
        QCOMPARE(slurp(out), QByteArray("{\"a\":2}"));
        QCOMPARE(QDir(dir.path()).entryList(QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot).size(), 1);  // no temp left

        QVERIFY(!fs::checkOutputTarget(dir.filePath(QStringLiteral("missing/out.json"))).isEmpty());
        QVERIFY(!fs::checkOutputTarget(dir.path()).isEmpty());  // a folder is not an output file
    }

#if defined(SYNTHEON_EXE) && !defined(Q_OS_WIN)
private:
    // Runs the real executable the way Benchy does: no terminal, nothing on stdin.
    struct Result {
        int code = -1;
        QString out, err;
    };
    Result runExe(const QStringList &args, const QString &dataDir, const QString &ini, const QStringList &extraEnv = {},
                  const QString &pathPrefix = {}, const QString &stdoutFile = {})
    {
        QProcess p;
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.insert(QStringLiteral("QT_QPA_PLATFORM"), QStringLiteral("offscreen"));
        env.remove(QStringLiteral("DISPLAY"));
        env.remove(QStringLiteral("WAYLAND_DISPLAY"));
        env.insert(QStringLiteral("SYNTHEON_NO_ELEVATION"), QStringLiteral("1"));
        env.insert(QStringLiteral("SYNTHEON_DATA_DIR"), dataDir);
        env.insert(QStringLiteral("SYNTHEON_SETTINGS_FILE"), ini);
        if (!pathPrefix.isEmpty())
            env.insert(QStringLiteral("PATH"), pathPrefix + QLatin1Char(':') + env.value(QStringLiteral("PATH")));
        for (const QString &e : extraEnv)
            env.insert(e.section(u'=', 0, 0), e.section(u'=', 1));
        p.setProcessEnvironment(env);
        p.setStandardInputFile(QProcess::nullDevice());
        if (!stdoutFile.isEmpty())
            p.setStandardOutputFile(stdoutFile);
        p.start(QStringLiteral(SYNTHEON_EXE), args);
        Result r;
        if (!p.waitForFinished(120000)) {
            p.kill();
            return r;
        }
        r.code = p.exitCode();
        r.out = QString::fromLocal8Bit(p.readAllStandardOutput());
        r.err = QString::fromLocal8Bit(p.readAllStandardError());
        return r;
    }

private slots:
    void exeBadArgumentsAndInfoSwitchesTouchNoData()
    {
        QTemporaryDir dir;
        const QString data = dir.filePath(QStringLiteral("data")), ini = dir.filePath(QStringLiteral("s.ini"));
        QCOMPARE(runExe({QStringLiteral("-V")}, data, ini).code, 0);
        QCOMPARE(runExe({QStringLiteral("-h")}, data, ini).code, 0);
        QCOMPARE(runExe({QStringLiteral("-c"), QStringLiteral("-t"), QStringLiteral("bogus")}, data, ini).code, int(cli::kBadArguments));
        QCOMPARE(runExe({QStringLiteral("--platformpluginpath"), QStringLiteral("/tmp")}, data, ini).code, int(cli::kBadArguments));
        QCOMPARE(runExe({QStringLiteral("-t"), QStringLiteral("cpu")}, data, ini).code, int(cli::kBadArguments));
        QVERIFY2(!QFileInfo::exists(data), "bad arguments and --help/--version must not create the history");
    }

    void exeRefusesASecondRunOnTheSameHistory()
    {
        QTemporaryDir dir;
        const QString data = dir.filePath(QStringLiteral("data")), ini = dir.filePath(QStringLiteral("s.ini"));
        SettingsStore store(ini);
        QDir().mkpath(data);
        store.setDataLocation(data);
        Storage holder(store);  // the "window" that has the history open
        QVERIFY(holder.open().ok());
        const Result r = runExe({QStringLiteral("-c"), QStringLiteral("-t"), QStringLiteral("ai")}, data, ini);
        QCOMPARE(r.code, int(cli::kInUse));
    }

    void exeNeverReachesPkexecAndRunsNothingThatNeedsAScreen()
    {
        QTemporaryDir dir;
        // A fake pkexec that leaves a marker if anything ever starts it.
        const QString bin = dir.filePath(QStringLiteral("bin"));
        QVERIFY(QDir().mkpath(bin));
        const QString marker = dir.filePath(QStringLiteral("pkexec-was-run"));
        QFile fake(bin + QStringLiteral("/pkexec"));
        QVERIFY(fake.open(QIODevice::WriteOnly));
        fake.write("#!/bin/sh\ntouch '" + marker.toLocal8Bit() + "'\nexit 1\n");
        fake.close();
        fake.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);

        const Result r = runExe({QStringLiteral("-c"), QStringLiteral("-t"), QStringLiteral("ai"), QStringLiteral("npu"), QStringLiteral("-n")},
                                dir.filePath(QStringLiteral("data")), dir.filePath(QStringLiteral("s.ini")), {}, bin);
        QCOMPARE(r.code, int(cli::kNotAvailable));  // nothing was available to run: exit 3, no prompt, no hang
        QVERIFY(!QFileInfo::exists(marker));
        QVERIFY2(r.err.contains(QStringLiteral("not available")), qPrintable(r.err));
    }

    void exeRamRunNeverReachesPkexecAndSaysModuleDetailsWereNotRead()  // EC-P5 (+2 security) -> 7
    {
        QTemporaryDir dir;
        const QString bin = dir.filePath(QStringLiteral("bin"));
        QVERIFY(QDir().mkpath(bin));
        const QString marker = dir.filePath(QStringLiteral("pkexec-was-run"));
        QFile fake(bin + QStringLiteral("/pkexec"));
        QVERIFY(fake.open(QIODevice::WriteOnly));
        fake.write("#!/bin/sh\ntouch '" + marker.toLocal8Bit() + "'\nexit 1\n");
        fake.close();
        fake.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
        const QString out = dir.filePath(QStringLiteral("o.json"));
        // RAM is the test that wants the privileged SMBIOS read for the module list.
        const Result r = runExe({QStringLiteral("-c"), QStringLiteral("-t"), QStringLiteral("ram"), QStringLiteral("-s"), QStringLiteral("ram.latency"),
                                 QStringLiteral("-n"), QStringLiteral("-q"), QStringLiteral("-j"), QStringLiteral("-o"), out},
                                dir.filePath(QStringLiteral("data")), dir.filePath(QStringLiteral("s.ini")), {QStringLiteral("SYNTHEON_SMOKE=1")}, bin);
        QVERIFY2(r.code == 0 || r.code == int(cli::kNotAvailable), qPrintable(QString::number(r.code) + r.err));
        QVERIFY2(!QFileInfo::exists(marker), "the command line must never start pkexec");
        const QJsonObject mem = QJsonDocument::fromJson(slurp(out)).object().value(QStringLiteral("system")).toObject().value(QStringLiteral("memory")).toObject();
        QVERIFY(mem.contains(QStringLiteral("modules_known")));
        // Module details come from udev or are not read: never from the privileged helper's SMBIOS read.
        QVERIFY2(mem.value(QStringLiteral("modules_source")).toString() != QStringLiteral("smbios"), "SMBIOS needs the helper");
        if (mem.value(QStringLiteral("modules")).toArray().isEmpty())
            QVERIFY(!mem.value(QStringLiteral("modules_known")).toBool());   // "not read", not an empty list claimed as known
    }

    void exeRunsOneSubTestAloneWithItsScoreAndNoTotal()
    {
        QTemporaryDir dir;
        const QString data = dir.filePath(QStringLiteral("data")), ini = dir.filePath(QStringLiteral("s.ini"));
        const QStringList smoke{QStringLiteral("SYNTHEON_SMOKE=1")};
        // A sub-test that doesn't exist is a bad argument, before anything starts.
        QCOMPARE(runExe({QStringLiteral("-c"), QStringLiteral("-s"), QStringLiteral("cpu.nope")}, data, ini).code, int(cli::kBadArguments));
        // On its own: exit 0, the sub-score, no total, the others "not selected", and no `subtests` key leaks into history options of a full run.
        const QString out = dir.filePath(QStringLiteral("o.json"));
        const Result r = runExe({QStringLiteral("-c"), QStringLiteral("-s"), QStringLiteral("cpu.int"), QStringLiteral("-n"), QStringLiteral("-q"),
                                 QStringLiteral("-j"), QStringLiteral("-o"), out}, data, ini, smoke);
        QVERIFY2(r.code == 0, qPrintable(QString::number(r.code) + r.err));
        QJsonParseError pe;
        const QJsonDocument doc = QJsonDocument::fromJson(slurp(out), &pe);
        QCOMPARE(pe.error, QJsonParseError::NoError);
        const QJsonObject cpu = doc.object().value(QStringLiteral("tests")).toArray().at(0).toObject();
        QCOMPARE(cpu.value(QStringLiteral("id")).toString(), QStringLiteral("cpu"));
        QVERIFY(cpu.value(QStringLiteral("score")).isNull());
        QCOMPARE(cpu.value(QStringLiteral("scoreComplete")).toBool(), false);
        const QJsonObject subs = cpu.value(QStringLiteral("subtests")).toObject();
        QVERIFY(subs.value(QStringLiteral("int")).toObject().value(QStringLiteral("score")).toDouble() > 0);
        QCOMPARE(subs.value(QStringLiteral("fp")).toObject().value(QStringLiteral("status")).toString(), QStringLiteral("not_run"));
        QCOMPARE(cpu.value(QStringLiteral("selection")).toArray().size(), 1);
        QVERIFY(cpu.value(QStringLiteral("note")).isNull());  // only Storage carries the "measured on its own" note
        // Named, but not there on this PC: not available, exit 3.
        QCOMPARE(runExe({QStringLiteral("-c"), QStringLiteral("-s"), QStringLiteral("npu.detect"), QStringLiteral("-q")}, data, ini, smoke).code,
                 int(cli::kNotAvailable));
    }

    void cliPersistsUnavailableSelectionsForHistoryExport()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString data = dir.filePath(QStringLiteral("data")), ini = dir.filePath(QStringLiteral("s.ini"));
        const QString cliPath = dir.filePath(QStringLiteral("cli.json"));
        const auto parsed = cli::parse({QStringLiteral("-c"), QStringLiteral("-t"), QStringLiteral("gpu"), QStringLiteral("cpu"),
                                        QStringLiteral("-s"), QStringLiteral("cpu.crypto"), QStringLiteral("gpu.scenes3d"),
                                        QStringLiteral("-q"), QStringLiteral("-j"), QStringLiteral("-o"), cliPath});
        QVERIFY2(parsed.ok(), qPrintable(parsed.error));
        const QByteArray oldData = qgetenv("SYNTHEON_DATA_DIR"), oldIni = qgetenv("SYNTHEON_SETTINGS_FILE");
        const auto restore = qScopeGuard([&] {
            qputenv("SYNTHEON_DATA_DIR", oldData);
            qputenv("SYNTHEON_SETTINGS_FILE", oldIni);
            cpu::CryptoClient::setWorkerForTests({});
            gpu::GpuClient::setWorkerForTests({});
            tests::setStubTimeScale(-1.0);
        });
        qputenv("SYNTHEON_DATA_DIR", data.toUtf8());
        qputenv("SYNTHEON_SETTINGS_FILE", ini.toUtf8());
        // Run the real CLI runner with dev hooks: CPU's probe drops the only named part
        // when its worker is missing; the GPU worker returns fake measurements.
        cpu::CryptoClient::setWorkerForTests(dir.filePath(QStringLiteral("missing-worker")));
        gpu::GpuClient::setWorkerForTests(QStringLiteral(SB_FAKE_GPUWORKER), {QStringLiteral("ok")});
        tests::setStubTimeScale(0.02);
        QCOMPARE(cli::run(parsed.args, /*noDisplay=*/false), int(cli::kNotAvailable));
        const QJsonObject cli = QJsonDocument::fromJson(slurp(cliPath)).object();
        const QJsonObject cliRun = cli.value(QStringLiteral("run")).toObject();
        const QJsonObject requested = cliRun.value(QStringLiteral("requested")).toObject();
        QCOMPARE(requested.value(QStringLiteral("tests")).toArray(), (QJsonArray{QStringLiteral("gpu"), QStringLiteral("cpu")}));
        QCOMPARE(requested.value(QStringLiteral("subtests")).toArray(),
                 (QJsonArray{QStringLiteral("cpu.crypto"), QStringLiteral("gpu.scenes3d")}));
        const QJsonArray cliTests = cli.value(QStringLiteral("tests")).toArray();
        QCOMPARE(cliTests.size(), 2);
        const QJsonObject cpu = cliTests.at(0).toObject(), gpu = cliTests.at(1).toObject();
        QCOMPARE(cpu.value(QStringLiteral("id")).toString(), QStringLiteral("cpu"));
        QCOMPARE(cpu.value(QStringLiteral("status")).toString(), QStringLiteral("not_available"));
        QCOMPARE(gpu.value(QStringLiteral("id")).toString(), QStringLiteral("gpu"));
        const auto scenesScore = [](const QJsonObject &test) {
            return test.value(QStringLiteral("subtests")).toObject().value(QStringLiteral("scenes3d")).toObject().value(QStringLiteral("score"));
        };
        QVERIFY(scenesScore(gpu).toDouble() > 0);
        QVERIFY(gpu.value(QStringLiteral("score")).isNull());

        AppRuntime::Options options;
        options.noElevation = true;
        options.dataFolder = data;
        options.settingsFile = ini;
        AppRuntime rt(options);
        rt.storageController().open();
        QVERIFY(rt.storage().isOpen());
        HistoryModel &history = rt.history();
        history.reload();
        QCOMPARE(history.rowCount(), 1);
        const QString id = history.data(history.index(0), HistoryModel::UuidRole).toString();
        QCOMPARE(id, cliRun.value(QStringLiteral("id")).toString());
        QVERIFY(rt.results().openFromHistory(id));
        const QString path = dir.filePath(QStringLiteral("history.json"));
        const QVariantMap outcome = rt.results().exportJson(QUrl::fromLocalFile(path));
        QVERIFY2(outcome.value(QStringLiteral("ok")).toBool(), qPrintable(outcome.value(QStringLiteral("text")).toString()));

        const QJsonObject exported = QJsonDocument::fromJson(slurp(path)).object();
        const QJsonObject exportedRun = exported.value(QStringLiteral("run")).toObject();
        QCOMPARE(exportedRun.value(QStringLiteral("requested")).toObject(), requested);
        QCOMPARE(exportedRun.value(QStringLiteral("source")).toString(), QStringLiteral("gui"));
        QVERIFY(!exportedRun.contains(QStringLiteral("exitCode")));
        const QJsonArray exportedTests = exported.value(QStringLiteral("tests")).toArray();
        QCOMPARE(exportedTests.size(), 1);  // no History row was made for the dropped CPU
        const QJsonObject exportedGpu = exportedTests.at(0).toObject();
        QCOMPARE(exportedGpu.value(QStringLiteral("id")).toString(), QStringLiteral("gpu"));
        QCOMPARE(scenesScore(exportedGpu), scenesScore(gpu));
        QCOMPARE(exportedGpu.value(QStringLiteral("score")), gpu.value(QStringLiteral("score")));
    }

    void exeWritesJsonToStdoutOrFileAndRefusesALinkedOutput()
    {
        QTemporaryDir dir;
        const QString data = dir.filePath(QStringLiteral("data")), ini = dir.filePath(QStringLiteral("s.ini"));
        // To the screen: stdout holds only the JSON, the human lines went to stderr.
        const Result r = runExe({QStringLiteral("-c"), QStringLiteral("-t"), QStringLiteral("ai"), QStringLiteral("-j"), QStringLiteral("-q")}, data, ini);
        QCOMPARE(r.code, int(cli::kNotAvailable));
        QJsonParseError pe;
        const QJsonDocument doc = QJsonDocument::fromJson(r.out.toUtf8(), &pe);
        QVERIFY2(pe.error == QJsonParseError::NoError, qPrintable(pe.errorString() + r.out.left(200)));
        const QJsonObject test = doc.object().value(QStringLiteral("tests")).toArray().at(0).toObject();
        QCOMPARE(test.value(QStringLiteral("status")).toString(), QStringLiteral("not_available"));
        QVERIFY(test.value(QStringLiteral("score")).isNull());
        QCOMPARE(doc.object().value(QStringLiteral("run")).toObject().value(QStringLiteral("exitCode")).toInt(), int(cli::kNotAvailable));

        // To a file.
        const QString out = dir.filePath(QStringLiteral("out.json"));
        QCOMPARE(runExe({QStringLiteral("-c"), QStringLiteral("-t"), QStringLiteral("ai"), QStringLiteral("-j"), QStringLiteral("-o"), out, QStringLiteral("-q")}, data, ini).code,
                 int(cli::kNotAvailable));
        QVERIFY(QFileInfo(out).size() > 100);

        // A linked output path is refused before anything runs: exit 6, victim untouched.
        const QString victim = dir.filePath(QStringLiteral("victim"));
        QFile v(victim);
        QVERIFY(v.open(QIODevice::WriteOnly));
        v.write("precious");
        v.close();
        const QString link = dir.filePath(QStringLiteral("link.json"));
        QVERIFY(QFile::link(victim, link));
        QCOMPARE(runExe({QStringLiteral("-c"), QStringLiteral("-t"), QStringLiteral("ai"), QStringLiteral("-j"), QStringLiteral("-o"), link}, data, ini).code,
                 int(cli::kCannotWriteOutput));
        QCOMPARE(slurp(victim), QByteArray("precious"));
    }

    void exeKeepsHistoryWhenJsonStdoutFails()  // EC-P5 (+2 lost result) -> 7
    {
        const QString full = QStringLiteral("/dev/full");
        if (!QFileInfo::exists(full))
            QSKIP("no /dev/full to force a stdout write failure");
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString data = dir.filePath(QStringLiteral("data")), ini = dir.filePath(QStringLiteral("s.ini"));
        const Result r = runExe({QStringLiteral("-c"), QStringLiteral("-s"), QStringLiteral("cpu.int"),
                                 QStringLiteral("-j"), QStringLiteral("-n"), QStringLiteral("-q")},
                                data, ini, {QStringLiteral("SYNTHEON_SMOKE=1")}, {}, full);
        QCOMPARE(r.code, int(cli::kCannotWriteOutput));
        QVERIFY2(r.err.contains(QStringLiteral("couldn't write JSON to stdout")), qPrintable(r.err));

        SettingsStore store(ini);
        store.setDataLocation(data);
        Storage history(store);
        QVERIFY(history.open().ok());
        const auto runs = RunRepository(history.connection()).listRuns(0, 2);
        QCOMPARE(runs.size(), 1);
        QCOMPARE(runs.first().status, RunStatus::Completed);
    }
#endif
};

QTEST_MAIN(TestCli)
#include "tst_cli.moc"
