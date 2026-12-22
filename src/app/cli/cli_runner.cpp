// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/cli/cli_runner.h"

#include "app/app_runtime.h"
#include "app/busy_sources.h"
#include "app/cli/cli_npu.h"
#include "app/npu_setup_core.h"
#include "app/run_meta.h"
#include "core/busy_monitor.h"
#include "core/itest.h"
#include "core/orchestrator.h"
#include "core/power_inhibitor.h"
#include "core/registry.h"
#include "core/result_rules.h"
#include "core/result_json.h"
#include "core/safe_output.h"
#include "privileged/privileged_ops.h"
#include "storage/legacy_migration.h"
#include "storage/recovery.h"
#include "storage/settings_store.h"
#include "storage/sqlite_run_sink.h"
#include "storage/storage.h"
#include "sysinfo/collector.h"
#include "tests/builtin_tests.h"
#include "tests/npu/models/pack_fetcher.h"
#include "tests/npu/runtime/runtime_installer.h"

#include "syntheon_version.h"

#include <QCoreApplication>
#include <QDir>
#include <QHash>
#include <QJsonObject>
#include <QMap>
#include <QMutex>
#include <QMutexLocker>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QLoggingCategory>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>

#include <algorithm>
#include <atomic>
#include <csignal>
#include <cstdio>
#include <memory>

#ifdef Q_OS_WIN
#include "privileged/win_inproc/windows_inprocess_ops.h"
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <io.h>
#include <windows.h>
#else
#include <unistd.h>
#endif

Q_LOGGING_CATEGORY(lcCli, "syntheon.cli")

namespace sb::cli {

namespace {

std::atomic<bool> g_stopRequested{false};

#ifdef Q_OS_WIN
BOOL WINAPI onConsoleEvent(DWORD)
{
    g_stopRequested = true;
    return TRUE;  // handled: the run stops cleanly; Windows ends the process itself after a close event
}
#else
void onSignal(int)
{
    g_stopRequested = true;
}
#endif

void installStopHandlers()
{
#ifdef Q_OS_WIN
    SetConsoleCtrlHandler(onConsoleEvent, TRUE);
#else
    struct sigaction sa {};
    sa.sa_handler = onSignal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, nullptr);
    sigaction(SIGTERM, &sa, nullptr);
    sigaction(SIGHUP, &sa, nullptr);
#endif
}

bool stderrIsTerminal()
{
#ifdef Q_OS_WIN
    return _isatty(_fileno(stderr)) != 0;
#else
    return isatty(fileno(stderr)) != 0;
#endif
}

void say(const QString &line)
{
    std::fputs(qPrintable(line + QLatin1Char('\n')), stderr);
    std::fflush(stderr);
}

class CliProbeContext : public ProbeContext
{
public:
    CliProbeContext(SystemSnapshot s, PrivilegedOps &ops, QString npuSource, QString cacheRoot)
        : m_system(std::move(s)), m_ops(ops), m_npuSource(std::move(npuSource)), m_cacheRoot(std::move(cacheRoot))
    {
    }
    const SystemSnapshot &system() const override { return m_system; }
    PrivilegedOps &privileged() const override { return m_ops; }
    QString npuPackSource() const override { return m_npuSource; }
    QString npuCacheRoot() const override { return m_cacheRoot; }

private:
    SystemSnapshot m_system;
    PrivilegedOps &m_ops;
    QString m_npuSource, m_cacheRoot;
};

constexpr QLatin1StringView kNoDisplayReason("No display: run the GPU test from a desktop session");

QString statusWord(Status s)
{
    switch (s) {
    case Status::Ok: return QStringLiteral("ok");
    case Status::Partial: return QStringLiteral("partial");
    case Status::NotAvailable: return QStringLiteral("not available");
    case Status::Error: return QStringLiteral("error");
    case Status::Cancelled: return QStringLiteral("stopped");
    case Status::TimedOut: return QStringLiteral("timed out");
    case Status::Interrupted: return QStringLiteral("interrupted");
    case Status::NotRun: return QStringLiteral("not run");
    }
    return {};
}

QString durationWord(qint64 ms)
{
    const qint64 s = ms / 1000;
    if (s >= 3600)
        return QStringLiteral("%1h %2m").arg(s / 3600).arg((s % 3600) / 60);
    if (s >= 60)
        return QStringLiteral("%1m %2s").arg(s / 60).arg(s % 60);
    return QStringLiteral("%1s").arg(s);
}

// ---- --set values

bool parseBool(const QString &v, bool *out)
{
    const QString t = v.toLower();
    if (t == QLatin1StringView("true") || t == QLatin1StringView("1") || t == QLatin1StringView("yes") || t == QLatin1StringView("on")) {
        *out = true;
        return true;
    }
    if (t == QLatin1StringView("false") || t == QLatin1StringView("0") || t == QLatin1StringView("no") || t == QLatin1StringView("off")) {
        *out = false;
        return true;
    }
    return false;
}

// The value for `def` from the typed text, or an error. Membership and ranges are
// checked afterwards by validateOptions() against the probed schema.
QString valueFor(const OptionDef &def, const QString &text, QVariant *out)
{
    switch (def.kind) {
    case OptionKind::Bool: {
        bool b = false;
        if (!parseBool(text, &b))
            return QStringLiteral("%1 wants true or false.").arg(def.key);
        *out = b;
        return {};
    }
    case OptionKind::Number: {
        bool ok = false;
        const double d = text.toDouble(&ok);
        if (!ok)
            return QStringLiteral("%1 wants a number.").arg(def.key);
        *out = d;
        return {};
    }
    case OptionKind::SingleSelect:
    case OptionKind::DynamicSelect:
        *out = text;
        return {};
    case OptionKind::MultiSelect:
        *out = text.split(u',', Qt::SkipEmptyParts);
        return {};
    case OptionKind::Path:
        // Accepted by validateOptions() as any string; an elevated app doesn't take an arbitrary path from the command line.
        return QStringLiteral("%1 can't be set from the command line.").arg(def.key);
    case OptionKind::Info:
        return QStringLiteral("%1 is read-only.").arg(def.key);
    }
    return QStringLiteral("%1 can't be set.").arg(def.key);
}

QString kindWord(OptionKind k)
{
    switch (k) {
    case OptionKind::Bool: return QStringLiteral("true|false");
    case OptionKind::Number: return QStringLiteral("number");
    case OptionKind::MultiSelect: return QStringLiteral("list");
    case OptionKind::SingleSelect:
    case OptionKind::DynamicSelect: return QStringLiteral("one of");
    case OptionKind::Path: return QStringLiteral("path");
    case OptionKind::Info: return QStringLiteral("info");
    }
    return {};
}

// ---- the run

class Runner
{
public:
    Runner(const Args &a, bool noDisplay) : m_a(a), m_noDisplay(noDisplay) {}
    int run();

private:
    struct Slot {
        QString id;
        ITest *test = nullptr;
        Availability availability;
        OptionSchema schema;
        OptionValues values;
        QString droppedReason;  // set: not run, "not available"
        QMap<QString, QString> unavailableSubs;  // named with -s but not runnable here: sub-test -> why
    };

    int usage(const QString &message);
    bool stopRequested() const { return g_stopRequested.load(); }
    void probe(Slot &s);
    PrivilegedOps &ops();
    int list();
    bool openSettings(bool allowMigration);
    int openHistory();
    void collectSystem();
    QString busyCheck(QJsonObject *recordedInto);
    int finish(const Outcome &outcome, const QVector<TestResult> &all);
    // The JSON, to -o (temp file then rename) or to stdout. 0 or the exit code that replaces the run's.
    int writeJson(const RunRecord &run, const QVector<TestResult> &tests, const RunSelection &requested, int exitCode);

    const Args &m_a;
    bool m_noDisplay;
    Registry m_registry;
    std::unique_ptr<QTemporaryDir> m_smokeDir;
    std::unique_ptr<SettingsStore> m_store;
    std::unique_ptr<Storage> m_storage;
    SystemSnapshot m_snapshot;
    UnavailablePrivilegedOps m_unavailable;
#ifdef Q_OS_WIN
    WindowsInProcessOps m_winOps;
#endif
    bool m_isTty = false;
    QMutex m_rawMutex;
    QMap<QString, QVector<RawMetric>> m_raw;  // --raw, from the worker thread
};

PrivilegedOps &Runner::ops()
{
#ifdef Q_OS_WIN
    return m_winOps;  // already elevated (manifest): the same in-process reads as the window
#else
    return m_unavailable;  // the command line never starts pkexec or the helper (design §4.8)
#endif
}

int Runner::usage(const QString &message)
{
    say(QStringLiteral("Syntheon: ") + message);
    say(QStringLiteral("Try --help."));
    return kBadArguments;
}

bool Runner::openSettings(bool allowMigration)
{
    AppRuntime::Options ro = AppRuntime::optionsFromEnvironment();  // developer builds only; a packaged build reads none
    QString ini = ro.settingsFile;
    QString data = ro.dataFolder;
    if (ro.smoke || (ro.noElevation && ro.settingsFile.isEmpty())) {
        m_smokeDir = std::make_unique<QTemporaryDir>();
        if (ini.isEmpty())
            ini = m_smokeDir->filePath(QStringLiteral("settings.ini"));
        if (data.isEmpty())
            data = m_smokeDir->filePath(QStringLiteral("data"));
    }
    if (allowMigration && ini.isEmpty() && data.isEmpty()) {
        SettingsStore probeStore;
        const auto s = legacy::migrateSettings(legacy::settingsFile(), probeStore.fileName(), legacy::defaultDataDir());
        if (s.status == legacy::SettingsStatus::Failed)
            qCWarning(lcCli) << s.error;
    }
    m_store = ini.isEmpty() ? std::make_unique<SettingsStore>() : std::make_unique<SettingsStore>(ini);
    if (!data.isEmpty()) {
        QDir().mkpath(data);
        m_store->setDataLocation(data);
    }
    m_storage = std::make_unique<Storage>(*m_store);
    return true;
}

int Runner::openHistory()
{
    const Storage::OpenResult r = m_storage->open();
    switch (r.status) {
    case Storage::OpenStatus::Ok:
        return kOk;
    case Storage::OpenStatus::InUse:
    case Storage::OpenStatus::LegacyInUse:
        // Another Syntheon (the window, or a second command-line run) has this history. It is never asked to come forward.
        say(QStringLiteral("Syntheon is already running on this history (the window is open, or another run is going). "
                           "Two benchmarks at once spoil both; try again when it's done."));
        return kInUse;
    default:
        say(QStringLiteral("Syntheon can't open its history: ") + r.error);
        return kError;
    }
}

void Runner::collectSystem()
{
    SystemInfo info = sysinfo::collectSystemInfo();
    if (!m_noDisplay)
        sysinfo::addOpenGlInfo(info);
    m_snapshot = info.toSnapshot();
}

void Runner::probe(Slot &s)
{
    const CliProbeContext ctx(m_snapshot, ops(), m_store->npuPackSource(), m_storage->dataDir());
    s.availability = s.test->probe(ctx);
    if (s.id == QLatin1StringView("gpu") && m_noDisplay)
        s.availability = Availability::unavailable(QString(kNoDisplayReason));
    s.schema = effectiveOptionSchema(*s.test, ctx, s.availability);
}

// ---- --list

int Runner::list()
{
    openSettings(false);  // reads the settings; never writes them, never opens the history
    collectSystem();
    registerBuiltinTests(m_registry);
    QStringList lines;
    for (const auto &t : m_registry.tests()) {
        Slot s;
        s.id = t->info().id;
        s.test = t.get();
        if (t->info().comingLater) {
            lines << QStringLiteral("%1  %2: not available: coming in a later version").arg(s.id, -8).arg(t->info().name);
            continue;
        }
        probe(s);
        const QString state = s.availability.state == Availability::State::Unavailable
                                  ? QStringLiteral("not available: ") + s.availability.reason
                              : s.availability.state == Availability::State::Partial
                                  ? QStringLiteral("partly available: ") + s.availability.reason
                                  : QStringLiteral("available");
        lines << QStringLiteral("%1  %2: %3").arg(s.id, -8).arg(t->info().name, state);
        QStringList subs;
        for (const SubTestInfo &st : t->info().subTests) {
            const QString why = s.availability.subTestUnavailable.value(st.id);
            subs << (why.isEmpty() ? st.id : QStringLiteral("%1 (not available: %2)").arg(st.id, why));
        }
        if (!subs.isEmpty())
            lines << QStringLiteral("          sub-tests: ") + subs.join(QStringLiteral(", "));
        for (const OptionDef &d : s.schema.options) {
            if (d.kind == OptionKind::Info || d.kind == OptionKind::Path || d.key == kSubTestsOptionKey)
                continue;
            QString allowed;
            if (d.kind == OptionKind::SingleSelect || d.kind == OptionKind::DynamicSelect || d.kind == OptionKind::MultiSelect) {
                QStringList items;
                for (const OptionItem &i : d.items)
                    items << (i.enabled ? i.value : QStringLiteral("%1 (not available: %2)").arg(i.value, i.disabledReason));
                allowed = QStringLiteral(": ") + items.join(QStringLiteral(", "));
            } else if (d.kind == OptionKind::Number) {
                allowed = QStringLiteral(" %1 to %2").arg(d.minimum).arg(d.maximum);
            }
            lines << QStringLiteral("          option %1.%2 (%3%4), default %5")
                         .arg(s.id, d.key, kindWord(d.kind), allowed, d.defaultValue.toString());
        }
    }
    std::fputs(qPrintable(lines.join(QLatin1Char('\n')) + QLatin1Char('\n')), stdout);
    return kOk;
}

// ---- the busy check (design §4a): the same level as the window, once, never blocks

QString Runner::busyCheck(QJsonObject *systemData)
{
    BusySources sources;
    BusyMonitor monitor;
    monitor.setDiskRule(false);  // only the processor rule: the disk rule needs the picked drive, and a bench run's quiet check is the processor
    for (int i = 0; i <= kBusyCheckSeconds && !stopRequested(); ++i) {
        monitor.addSample(sources.sample(QString()));
        if (i < kBusyCheckSeconds)
            QThread::msleep(1000);
    }
    const BusyReading reading = monitor.reading();
    if (reading.haveCpu)
        *systemData = withBusyRecord(*systemData, reading, reading.busy(), false, reading.busy());
    if (!reading.busy())
        return {};
    return QStringLiteral("the PC is busy (other programs are using %1% of the processor); results may be lower")
        .arg(qRound(reading.cpuPercent));
}

// ---- the end

int Runner::finish(const Outcome &outcome, const QVector<TestResult> &all)
{
    const int code = exitCodeFor(outcome);
    if (!m_a.quiet || code != kOk) {
        say({});
        for (const TestResult &t : all) {
            const ITest *test = m_registry.find(t.testId);
            const QString name = test ? test->info().name : t.testId;
            QString what = statusWord(t.status);
            QString detail;
            if (t.score)
                detail = QStringLiteral("%1 points").arg(qRound(*t.score));
            else if (!t.statusReason.isEmpty())
                detail = t.statusReason;
            say(QStringLiteral("%1  %2  %3  %4")
                    .arg(name, -10)
                    .arg(what, -14)
                    .arg(detail, -28)
                    .arg(t.durationMs > 0 ? durationWord(t.durationMs) : QString()));
            if (const QString own = partialSelectionNote(t); !own.isEmpty())
                say(QStringLiteral("            Note: ") + own);
        }
    }
    return code;
}

int Runner::writeJson(const RunRecord &run, const QVector<TestResult> &tests, const RunSelection &requested, int exitCode)
{
    ResultJson in;
    in.source = QStringLiteral("cli");
    in.run = run;
    in.tests = tests;
    in.testName = [this](const QString &id) {
        const ITest *t = m_registry.find(id);
        return t ? t->info().name : id;
    };
    in.requestedTests = requested.tests;
    in.requestedSubtests = requested.subtests;
    in.includeRaw = m_a.raw;
    {
        QMutexLocker lock(&m_rawMutex);
        in.raw = m_raw;
    }
    in.exitCode = exitCode;
    const QByteArray bytes = resultToJsonBytes(in);
    if (m_a.output.isEmpty()) {
#ifndef Q_OS_WIN
        // This is the final output. Report a closed pipe as a write error rather than dying on SIGPIPE.
        std::signal(SIGPIPE, SIG_IGN);
#endif
        const auto size = size_t(bytes.size());
        const auto written = std::fwrite(bytes.constData(), 1, size, stdout);
        const int flushed = std::fflush(stdout);
        if (written != size || flushed != 0) {
            say(QStringLiteral("Syntheon: couldn't write JSON to stdout."));
            return kCannotWriteOutput;
        }
        return kOk;
    }
    const QString err = fs::writeOutputFile(m_a.output, bytes);
    if (!err.isEmpty()) {
        say(QStringLiteral("Syntheon: ") + err + QStringLiteral(" The run is kept in the history."));
        return kCannotWriteOutput;
    }
    if (!m_a.quiet)
        say(QStringLiteral("Wrote ") + m_a.output);
    return kOk;
}

} // namespace

int exitCodeFor(const Outcome &o)
{
    bool interrupted = o.interrupted || (o.ran && (o.runStatus == RunStatus::Stopped || o.runStatus == RunStatus::Interrupted));
    bool error = false, notAvailable = false;
    for (const TestResult &t : o.tests) {
        switch (t.status) {
        case Status::Ok:
        case Status::Partial:
            if (selectedSubTests(t.options).isEmpty()) {
                if (!t.score)
                    error = true;  // a test that ran and has no score is a fault, never a 0
            } else {
                // Only some sub-tests were asked for: no total, but every one that ran has its sub-score.
                bool any = false;
                for (const SubResult &sub : t.subResults) {
                    if (sub.status == Status::NotRun || sub.status == Status::NotAvailable)
                        continue;
                    any = true;
                    if (sub.status != Status::Ok || !sub.score)
                        error = true;
                }
                if (!any)
                    error = true;
            }
            break;
        case Status::NotAvailable:
            notAvailable = true;
            break;
        case Status::Error:
        case Status::TimedOut:
            error = true;
            break;
        case Status::Cancelled:
        case Status::Interrupted:
        case Status::NotRun:
            interrupted = true;
            break;
        }
    }
    if (interrupted)
        return kInterrupted;
    if (error)
        return kError;
    if (notAvailable || !o.namedUnavailable.isEmpty())
        return kNotAvailable;
    return kOk;
}

int Runner::run()
{
    m_isTty = stderrIsTerminal();
    installStopHandlers();
    if (m_a.list)
        return list();

    // ---- what was asked, checked against the built tests (before anything starts)
    registerBuiltinTests(m_registry);
    QStringList requested;
    if (m_a.allTests) {
        for (const auto &t : m_registry.tests())
            if (!t->info().comingLater)
                requested << t->info().id;
    } else {
        requested = m_a.impliedTests();
    }
    for (const QString &id : std::as_const(requested)) {
        if (!m_registry.find(id))
            return usage(QStringLiteral("There's no test called \"%1\". Tests: %2.").arg(id, m_registry.ids().join(QStringLiteral(", "))));
    }
    for (const QString &st : m_a.subtests) {
        const QString test = st.section(u'.', 0, 0), sub = st.section(u'.', 1);
        const ITest *t = m_registry.find(test);
        bool known = false;
        if (t)
            for (const SubTestInfo &i : t->info().subTests)
                known = known || (i.id == sub && i.runAlone);
        if (!known) {
            QStringList have;
            if (t)
                for (const SubTestInfo &i : t->info().subTests)
                    if (i.runAlone)
                        have << i.id;
            return usage(have.isEmpty() ? QStringLiteral("%1 has no sub-tests that can run alone.").arg(test)
                                        : QStringLiteral("%1 has no sub-test \"%2\" (it has: %3).").arg(test, sub, have.join(QStringLiteral(", "))));
        }
    }
    for (const auto &p : m_a.sets) {
        const QString test = p.first.section(u'.', 0, 0);
        if (!requested.contains(test))
            return usage(QStringLiteral("%1 was set, but %2 isn't one of the tests being run.").arg(p.first, test));
    }
    if (!m_a.output.isEmpty()) {
        const QString problem = fs::checkOutputTarget(m_a.output);
        if (!problem.isEmpty()) {
            say(QStringLiteral("Syntheon: ") + problem);
            return kCannotWriteOutput;
        }
    }

    // ---- the settings and the history. Nothing is opened before the options are known to be fine
    //      (above), and a second Syntheon is refused here (exit 5), without asking it to come forward.
    openSettings(true);
    if (const int code = openHistory(); code != kOk)
        return code;
    // What a cut-short run left behind (a killed run, scratch folders, half-done NPU downloads).
    {
        RecoveryReport report = recoverRuns(m_storage->connection(), m_registry);
        for (const QString &e : std::as_const(report.errors))
            say(QStringLiteral("Syntheon: ") + e);
        npu::PackFetcher::cleanStale(m_storage->dataDir(), npu::currentPackTags());
        npu::cleanStaleRuntimeFolders();
    }
    collectSystem();

    // ---- probe, options, preconditions
    QVector<Slot> picked;
    QVector<TestResult> dropped;
    QStringList errors;
    for (const auto &t : m_registry.tests()) {
        const QString id = t->info().id;
        if (!requested.contains(id))
            continue;
        Slot s;
        s.id = id;
        s.test = t.get();
        if (t->info().comingLater) {
            s.droppedReason = QStringLiteral("coming in a later version");
            picked.append(s);
            continue;
        }
        probe(s);
        QString npuNote;
        if (id == QLatin1StringView("npu")) {
            // -f: install the missing pinned runtime and download the missing pinned model pack, then look again.
            // Without it, what's missing is only said, with the switch that would fetch it.
            const npu::NpuDetect det = npu::detect(m_snapshot);
            if (m_a.npuFetch && !stopRequested()) {
                cli::NpuFetchRequest rq;
                rq.backend = realNpuSetupBackend();
                rq.backend.detect = [this] { return npu::detect(m_snapshot); };
                rq.snapshot = m_snapshot;
                rq.packSource = m_store->npuPackSource();
                rq.cacheRoot = m_storage->dataDir();
                rq.acceptAmd = m_a.acceptAmd;
                rq.acceptQualcomm = m_a.acceptQualcomm;
                rq.cancelled = [this] { return stopRequested(); };
                rq.say = [](const QString &line) { say(line); };
                const cli::NpuFetchOutcome fetched = cli::fetchNpu(rq);
                npuNote = fetched.note;
                if (fetched.ran)
                    probe(s);
            } else if (!m_a.npuFetch && s.availability.state == Availability::State::Unavailable) {
                npuNote = s.availability.reason;
                const QString hint = cli::npuFetchHint(det);
                if (!hint.isEmpty())
                    npuNote += QLatin1Char(' ') + hint;
            }
        }
        if (m_a.npuFetch && !npuNote.isEmpty())
            s.droppedReason = npuNote;  // the fetch was refused or failed: that is the reason, even if the test could start
        else if (s.availability.state == Availability::State::Unavailable)
            s.droppedReason = !npuNote.isEmpty()                    ? npuNote
                              : s.availability.reason.isEmpty() ? QStringLiteral("not available on this PC")
                                                                : s.availability.reason;
        s.values = s.schema.defaults();
        // -s: the sub-tests this test is limited to. One that this PC can't run is recorded as not available
        // (and makes the exit code 3), never silently dropped; none left means the test isn't run.
        QStringList selection;
        for (const QString &st : m_a.subtests)
            if (st.section(u'.', 0, 0) == id)
                selection << st.section(u'.', 1);
        if (!selection.isEmpty()) {
            QStringList usable;
            for (const QString &sub : std::as_const(selection)) {
                const QString why = s.availability.subTestUnavailable.value(sub);
                if (why.isEmpty() || s.availability.state == Availability::State::Unavailable)
                    usable << sub;
                else
                    s.unavailableSubs.insert(sub, why);
            }
            selection = usable;
            if (selection.isEmpty() && s.droppedReason.isEmpty())
                s.droppedReason = s.unavailableSubs.constBegin().value();
            int alone = 0;
            for (const SubTestInfo &i : t->info().subTests)
                alone += i.runAlone ? 1 : 0;
            // Every sub-test named is the whole test: the same run as without -s (and it has its total).
            if (selection.size() == alone)
                selection.clear();
            if (!selection.isEmpty() && s.droppedReason.isEmpty())
                s.values.insert(QString(kSubTestsOptionKey), selection);
            else if (selection.isEmpty() && s.droppedReason.isEmpty() && !s.unavailableSubs.isEmpty())
                s.droppedReason = s.unavailableSubs.constBegin().value();
        }
        for (const auto &p : m_a.sets) {
            if (p.first.section(u'.', 0, 0) != id)
                continue;
            const QString key = p.first.section(u'.', 1);
            const OptionDef *def = s.schema.find(key);
            if (!def || key == kSubTestsOptionKey) {
                QStringList settable;
                for (const OptionDef &d : s.schema.options)
                    if (d.kind != OptionKind::Info && d.kind != OptionKind::Path && d.key != kSubTestsOptionKey)
                        settable << d.key;
                errors << QStringLiteral("%1 has no option \"%2\"%3").arg(t->info().name, key,
                                                                         settable.isEmpty() ? QStringLiteral(".")
                                                                                            : QStringLiteral(" (it has: %1).").arg(settable.join(QStringLiteral(", "))));
                continue;
            }
            QVariant v;
            if (const QString err = valueFor(*def, p.second, &v); !err.isEmpty()) {
                errors << err;
                continue;
            }
            s.values.insert(key, v);
        }
        for (const ValidationError &e : validateOptions(s.schema, s.values).errors)
            errors << QStringLiteral("%1: %2").arg(t->info().name, e.message);
        if (s.droppedReason.isEmpty())
            for (const ValidationError &e : t->validate(s.values).errors)
                errors << QStringLiteral("%1: %2").arg(t->info().name, e.message);
        picked.append(s);
    }
    if (!errors.isEmpty()) {
        for (const QString &e : std::as_const(errors))
            say(QStringLiteral("Syntheon: ") + e);
        say(QStringLiteral("Try --list to see what this PC offers."));
        return kBadArguments;
    }
    if (stopRequested())
        return kInterrupted;

    const RunSelection selection{requested, m_a.subtests};

    // A test whose preconditions aren't met is dropped and recorded as not available, with the
    // precondition's own text; otherwise the orchestrator would refuse the whole plan.
    Plan plan;
    const CliProbeContext ctx(m_snapshot, ops(), m_store->npuPackSource(), m_storage->dataDir());
    for (Slot &s : picked) {
        if (s.droppedReason.isEmpty()) {
            for (const Precondition &p : s.test->preconditions(s.values, ctx)) {
                if (p.state != Precondition::State::NotMet)
                    continue;
                s.droppedReason = p.detail.isEmpty() ? p.label : QStringLiteral("%1 (%2)").arg(p.label, p.detail);
                break;
            }
        }
        if (!s.droppedReason.isEmpty()) {
            TestResult r = TestResult::notAvailable(s.droppedReason);
            for (auto it = s.unavailableSubs.cbegin(); it != s.unavailableSubs.cend(); ++it)
                r.subResults.append({it.key(), Status::NotAvailable, it.value(), {}});
            r.testId = s.id;
            r.testVersion = s.test->info().testVersion;
            r.formulaVersion = s.test->info().formulaVersion;
            dropped.append(r);
            continue;
        }
        plan.append({s.id, s.values});
    }

    // ---- say what is about to happen
    QStringList names;
    for (const Slot &s : picked)
        names << s.test->info().name;
    if (!m_a.quiet)
        say(QStringLiteral("Syntheon %1 · %2 test%3: %4")
                .arg(QStringLiteral(SYNTHEON_DISPLAY_VERSION))
                .arg(picked.size())
                .arg(picked.size() == 1 ? QString() : QStringLiteral("s"))
                .arg(names.join(QStringLiteral(", "))));

    QVector<TestResult> all;
    Outcome outcome;
    outcome.tests = dropped;
    for (const Slot &s : picked)
        if (!s.unavailableSubs.isEmpty())
            outcome.namedUnavailable << s.id;
    // Nothing runs (every test was dropped, or a stop came first): the file still says why.
    const auto noRun = [&](const Outcome &o) {
        const int code = finish(o, dropped);
        if (!m_a.json)
            return code;
        RunRecord rec;
        rec.uuid = QUuid::createUuid();
        rec.status = o.interrupted ? RunStatus::Stopped : RunStatus::Completed;
        rec.startedAt = rec.finishedAt = QDateTime::currentDateTimeUtc();
        rec.appVersion = QStringLiteral(SYNTHEON_DISPLAY_VERSION);
        rec.appBuild = QStringLiteral(SYNTHEON_BUILD_ID);
        rec.system = m_snapshot;
        const int w = writeJson(rec, dropped, selection, code);
        return w != kOk ? w : code;
    };

    if (!plan.isEmpty()) {
        QString busyWarning;
        SystemSnapshot snapshot = m_snapshot;
        busyWarning = busyCheck(&snapshot.data);
        if (!busyWarning.isEmpty())
            say(QStringLiteral("Warning: ") + busyWarning);
        if (stopRequested()) {
            outcome.interrupted = true;
            return noRun(outcome);
        }

        SqliteRunSink sink([this] { return m_storage->dbPath(); });
        const auto inhibitor = createSystemPowerInhibitor();
        Orchestrator::Config config;
        config.privileged = &ops();
        if (m_a.raw)
            config.rawSink = [this](const QString &testId, const QString &key, const QString &unit, const QVector<double> &windows) {
                QMutexLocker lock(&m_rawMutex);
                m_raw[testId].append({key, unit, windows});
            };
        Orchestrator orchestrator(m_registry, sink, *inhibitor, config);

        RunMeta meta = makeRunMeta(snapshot, m_store->npuPackSource(), m_storage->dataDir());
        meta.requested = selection;
        QEventLoop loop;
        RunRecord finished;
        QHash<int, QString> nameAt;
        QStringList planned;
        QElapsedTimer lastLine;
        lastLine.start();
        QString lastText;
        qRegisterMetaType<RunRecord>();
        qRegisterMetaType<TestResult>();
        qRegisterMetaType<ProgressUpdate>();
        qRegisterMetaType<LogLine>();
        QObject::connect(&orchestrator, &Orchestrator::runStarted, &loop, [&](const RunRecord &, const QStringList &ids) { planned = ids; });
        QObject::connect(&orchestrator, &Orchestrator::testStarted, &loop, [&](int index, const QString &id) {
            if (!m_a.quiet)
                say(QStringLiteral("[%1/%2] %3").arg(index + 1).arg(planned.size()).arg(m_registry.find(id)->info().name));
            lastLine.restart();
        });
        QObject::connect(&orchestrator, &Orchestrator::progress, &loop, [&](const ProgressUpdate &u) {
            if (m_a.quiet)
                return;
            // Benchy reads this through a pipe: at most one line every 5 s per test; a terminal gets one a second.
            if (lastLine.elapsed() < (m_isTty ? 1000 : 5000))
                return;
            const QString text = QStringLiteral("      %1  %2%3")
                                     .arg(m_registry.find(u.testId)->info().name, -10)
                                     .arg(qRound(u.fraction * 100), 3)
                                     .arg(u.stage.isEmpty() ? QString() : QStringLiteral("%  ·  ") + u.stage);
            if (text != lastText)
                say(text);
            lastText = text;
            lastLine.restart();
        });
        QObject::connect(&orchestrator, &Orchestrator::logLine, &loop, [&](const LogLine &line) {
            if (line.level == LogLevel::Error)
                say(QStringLiteral("      error: ") + line.message);
        });
        QObject::connect(&orchestrator, &Orchestrator::storageError, &loop,
                         [](const QString &message) { say(QStringLiteral("Syntheon: couldn't write to the history: ") + message); });
        QObject::connect(&orchestrator, &Orchestrator::runFinished, &loop, [&](const RunRecord &run) {
            finished = run;
            loop.quit();
        });
        bool stopSent = false;
        QTimer poll;
        poll.setInterval(100);
        QObject::connect(&poll, &QTimer::timeout, &loop, [&] {
            if (stopRequested() && !stopSent) {
                stopSent = true;
                outcome.interrupted = true;
                say(QStringLiteral("Stopping…"));
                orchestrator.stop();
            }
        });
        poll.start();

        const Orchestrator::StartResult started = orchestrator.start(plan, meta);
        if (!started.ok) {
            for (const QString &e : started.errors)
                say(QStringLiteral("Syntheon: ") + e);
            return kError;
        }
        loop.exec();
        poll.stop();

        outcome.ran = true;
        outcome.runStatus = finished.status;
        // The run's results in canonical order, with the dropped ones in their place.
        for (const auto &t : m_registry.tests()) {
            const QString id = t->info().id;
            const auto ran = std::find_if(finished.tests.begin(), finished.tests.end(), [&](const TestResult &r) { return r.testId == id; });
            if (ran != finished.tests.end())
                all.append(*ran);
            else if (const auto d = std::find_if(dropped.begin(), dropped.end(), [&](const TestResult &r) { return r.testId == id; }); d != dropped.end())
                all.append(*d);
        }
        for (TestResult &t : all) {
            // The model pack isn't there and -f wasn't given: say which switch fetches it.
            if (!m_a.npuFetch && t.testId == QLatin1StringView("npu") && t.status == Status::NotAvailable
                && t.statusReason.contains(QLatin1StringView("model pack isn't downloaded")))
                t.statusReason += QStringLiteral(". Add -f (--npu-fetch) to download it.");
            const auto slot = std::find_if(picked.begin(), picked.end(), [&](const Slot &x) { return x.id == t.testId; });
            if (slot == picked.end() || slot->unavailableSubs.isEmpty())
                continue;
            for (auto it = slot->unavailableSubs.cbegin(); it != slot->unavailableSubs.cend(); ++it) {
                const auto sub = std::find_if(t.subResults.begin(), t.subResults.end(), [&](const SubResult &r) { return r.id == it.key(); });
                if (sub != t.subResults.end()) {
                    sub->status = Status::NotAvailable;
                    sub->reason = it.value();
                } else {
                    t.subResults.append({it.key(), Status::NotAvailable, it.value(), {}});
                }
            }
        }
        outcome.tests.clear();
        outcome.tests = all;
        int code = finish(outcome, all);
        bool written = true;
        if (m_a.json) {
            RunRecord rec = finished;
            rec.tests = all;
            const int w = writeJson(rec, all, selection, code);
            if (w != kOk) {
                written = false;
                code = w;
            }
        }
        // --no-history: the run was in the history while it ran (so a killed run is still recovered);
        // only a run that ended cleanly is removed, and only this process's own run.
        if (m_a.noHistory && written && finished.status == RunStatus::Completed) {
            QString err;
            if (!m_storage->deleteRun(started.runId, &err))
                say(QStringLiteral("Syntheon: couldn't remove the run from the history: ") + err);
        }
        if (orchestrator.state() == Orchestrator::State::Abandoned) {
            std::fflush(stderr);
            std::_Exit(code);  // a test that never returned can't be joined
        }
        return code;
    }

    return noRun(outcome);
}

int run(const Args &args, bool noDisplay)
{
    Runner runner(args, noDisplay);
    return runner.run();
}

} // namespace sb::cli
