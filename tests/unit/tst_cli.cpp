// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/cli/cli_args.h"
#include "app/cli/cli_runner.h"
#include "core/fs_util.h"
#include "core/safe_output.h"
#include "dir_link.h"
#include "storage/settings_store.h"
#include "storage/storage.h"

#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QFile>
#include <QProcess>
#include <QTemporaryDir>
#include <QTest>

using namespace sb;

namespace {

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
                  const QString &pathPrefix = {})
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
#endif
};

QTEST_MAIN(TestCli)
#include "tst_cli.moc"
