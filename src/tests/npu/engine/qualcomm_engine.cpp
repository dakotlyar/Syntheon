// SPDX-License-Identifier: GPL-3.0-or-later
#include "tests/npu/engine/qualcomm_engine.h"

#include "tests/npu/detect/detect.h"
#include "tests/npu/engine/amd_cache.h"
#include "tests/npu/engine/qualcomm_cache.h"
#include "tests/npu/runtime/runtime_pins.h"
#include "tests/npu/worker/cache_rules.h"
#include "tests/npu/worker/protocol.h"

#include <QCoreApplication>
#include <QFile>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QLoggingCategory>
#include <QProcess>

#include <map>
#include <string>

namespace sb::npu {

Q_LOGGING_CATEGORY(lcQualcomm, "syntheon.npu.qualcomm")

namespace {

namespace w = sb::npu::worker;

QString fromStd(const std::string &s) { return QString::fromUtf8(s.data(), qsizetype(s.size())); }
std::string toStd(const QString &s) { return s.toStdString(); }
std::string nativePath(const QString &p) { return toStd(QDir::toNativeSeparators(p)); }

class QualcommEngine final : public INpuEngine
{
public:
    explicit QualcommEngine(QualcommEngineConfig c) : m_c(std::move(c)) {}
    ~QualcommEngine() override { shutdown(); }

    QString backendName() const override { return m_c.amd ? QStringLiteral("amd-npu") : QStringLiteral("qualcomm-npu"); }
    QString runtimeVersion() const override { return m_version; }
    QString llmRateBasis() const override { return QStringLiteral("decode"); }
    QString perfRequest() const override { return m_perfRequest; }
    QString notAvailableReason() const override { return m_notAvailable; }
    void setContext(const EngineContext &context) override { m_context = context; }

    bool init(const LoadedModel &, QString *error) override
    {
        shutdown();
        m_notAvailable.clear();
        if (m_c.amd)
            return initAmd(error);
        const auto llm = m_context.models.find(QStringLiteral("llm"));
        const auto classify = m_context.models.find(QStringLiteral("classify"));
        const auto detect = m_context.models.find(QStringLiteral("detect"));
        if (llm == m_context.models.end() || classify == m_context.models.end() || detect == m_context.models.end())
            return fail(QStringLiteral("the Qualcomm engine wasn't given its three models"), error);

        // This chip's generation. An unknown Snapdragon is "isn't supported yet", never a guess.
        const int arch = worker::hexagonArchForSoc(toStd(m_context.deviceName));
        if (arch < 0) {
            m_notAvailable = QStringLiteral("This Snapdragon isn't supported yet.");
            return fail(m_notAvailable, error);
        }
        m_arch = arch;

        if (m_c.runtimeDigest.isEmpty())
            return fail(QStringLiteral("the Qualcomm runtime's files aren't listed, so its compile cache can't be named"), error);

        // The compile cache folder: administrator-only on Windows, made and verified before anything is written to it.
        QString why;
        if (!prepareQualcommCacheFolder(m_c.security, m_c.root, &why))
            return fail(why, error);

        // Each model's cache key comes from the manifest's pins, never from a read of the data folder's files.
        for (const char *id : {"classify", "detect"}) {
            const LoadedModel &m = m_context.models.at(QString::fromLatin1(id));
            const QString digest = qualcommModelDigest(m);
            if (digest.isEmpty())
                return fail(QStringLiteral("the %1 model's files aren't pinned, so its compile cache can't be named").arg(QString::fromLatin1(id)), error);
            m_modelDigest[QString::fromLatin1(id)] = digest;
        }

        // The worker is elevated and parses its inputs, so it is only ever given COPIES in the administrator-only tree: each model's
        // files are copied from the data folder, hashed there against the manifest's pins, and re-hashed on every start (S1).
        m_staged.clear();
        stage(QStringLiteral("Checking the models"));
        QStringList keepDirs;
        for (const char *id : {"classify", "detect", "llm"}) {
            const StagedModel st = stageQualcommModel(m_c.security, m_c.root, m_context.models.at(QString::fromLatin1(id)), m_context.cancelled);
            if (st.stopped)
                return fail(QStringLiteral("stopped"), error);
            if (!st.ok)
                return fail(QStringLiteral("The %1 model can't be set up: %2").arg(QString::fromLatin1(id), st.error), error);
            m_staged[QString::fromLatin1(id)] = st.model;
            keepDirs << st.model.dir;
        }
        pruneQualcommStaging(m_c.root, keepDirs);
        stage(QStringLiteral("Loading the engine"));

        if (!startWorker(error))
            return false;

        w::Object init;
        init["cmd"] = w::Value::ofString("init");
        init["runtime_dir"] = w::Value::ofString(nativePath(m_c.runtimeDir));
        init["geniex_dir"] = w::Value::ofString(nativePath(m_c.geniexDir));
        init["llm_model"] = w::Value::ofString(nativePath(m_staged.value(QStringLiteral("llm")).path));
        init["arch"] = w::Value::ofNumber(arch);
        if (!send(init, error))
            return false;
        w::Object reply;
        if (!await(&reply, m_c.initTimeoutMs, m_context.cancelled, error))
            return cancelledNow() ? failStopped(error) : false;
        if (w::getString(reply, "ev") != "ready")
            return fail(QStringLiteral("the Qualcomm worker answered init with %1").arg(fromStd(w::getString(reply, "ev"))), error);
        m_perfRequest = fromStd(w::getString(reply, "perf_request"));
        m_ortVersion = fromStd(w::getString(reply, "ort_version"));
        m_providerVersion = fromStd(w::getString(reply, "provider_version"));
        m_version = QStringLiteral("ONNX Runtime %1 · QNN %2").arg(m_ortVersion, m_providerVersion);
        if (const QString genie = fromStd(w::getString(reply, "geniex_version")); !genie.isEmpty())
            m_version += QStringLiteral(" · GenieX %1").arg(genie);
        m_ready = true;

        // The keys of the two models now in use; every other file in the cache folder is out of date.
        QStringList keep;
        for (const char *id : {"classify", "detect"}) {
            m_cachePath[QString::fromLatin1(id)] = qualcommCacheFile(keyFor(QString::fromLatin1(id)), m_c.root);
            keep << keyFor(QString::fromLatin1(id));
        }
        const int pruned = pruneQualcommCache(m_c.root, keep);
        if (pruned > 0)
            qCInfo(lcQualcomm).noquote() << QStringLiteral("Removed %1 out-of-date NPU compile cache file(s)").arg(pruned);
        return true;
    }

    bool runWindow(const QString &workload, const LoadedModel &, Inference &out, QString *error,
                   const std::function<bool()> &cancelled) override
    {
        out = Inference{};
        if (!m_ready || !m_proc)
            return fail(m_lastFailure.isEmpty() ? QStringLiteral("the Qualcomm engine isn't running") : m_lastFailure, error);
        if (m_c.amd)
            return runAmdWindow(workload, 5.0, out, error, cancelled);

        w::Object cmd;
        cmd["cmd"] = w::Value::ofString("window");
        cmd["workload"] = w::Value::ofString(toStd(workload));
        cmd["seconds"] = w::Value::ofNumber(5.0);
        // Only the administrator-only copy is ever named to the worker, whatever model the caller holds (S1). Its folder's
        // permissions are checked now, with the cache's, not trusted from when it was made.
        const auto staged = m_staged.constFind(workload);
        if (staged == m_staged.constEnd())
            return fail(QStringLiteral("no model copy is set up for %1").arg(workload), error);
        if (const QString problem = verifyQualcommStageFolder(m_c.security, m_c.root, staged.value()); !problem.isEmpty())
            return fail(QStringLiteral("Syntheon's NPU model folder has the wrong permissions, so it isn't used. %1").arg(problem), error);
        cmd["model"] = w::Value::ofString(nativePath(staged->path));
        cmd["check_dir"] = w::Value::ofString(nativePath(staged->dir));
        if (workload == QLatin1String("classify") || workload == QLatin1String("detect")) {
            const QString cache = m_cachePath.value(workload);
            if (cache.isEmpty())
                return fail(QStringLiteral("no compile cache is set up for %1").arg(workload), error);
            // Code is about to be loaded from the cache folder: its permissions are checked now, not trusted from when it
            // was made (N2). A cache file that is a link is never used.
            const QString problem = verifyQualcommCacheFolder(m_c.security, m_c.root);
            if (!problem.isEmpty())
                return fail(QStringLiteral("Syntheon's NPU cache folder has the wrong permissions, so it isn't used. %1").arg(problem), error);
            cmd["cache"] = w::Value::ofString(nativePath(cache));
        }
        if (!send(cmd, error))
            return false;
        w::Object reply;
        if (!await(&reply, int(5000) + m_c.windowSlackMs, cancelled, error))
            return cancelled && cancelled();   // a Stop that ended the wait is a clean break
        const std::string ev = w::getString(reply, "ev");
        if (ev != "result")
            return fail(QStringLiteral("the Qualcomm worker answered a window with %1").arg(fromStd(ev)), error);
        out.units = std::int64_t(w::getNumber(reply, "units"));
        out.seconds = w::getNumber(reply, "seconds");
        out.valid = std::int64_t(w::getNumber(reply, "valid"));
        out.ttftSeconds = w::getNumber(reply, "ttft_ms") / 1000.0;
        out.cpuCores = w::getNumber(reply, "cpu_cores", 0.0);
        return true;
    }

private:
    // ---- the AMD path (Phase 4e)

    bool initAmd(QString *error)
    {
        const auto classify = m_context.models.find(QStringLiteral("classify"));
        const auto llm = m_context.models.find(QStringLiteral("llm"));
        if (classify == m_context.models.end())
            return fail(QStringLiteral("the AMD engine wasn't given its classify model"), error);
        if (m_c.runtimeDigest.isEmpty())
            return fail(QStringLiteral("the AMD runtime's files aren't listed, so its compile cache can't be named"), error);
        const QString modelDigest = qualcommModelDigest(classify->second);
        if (modelDigest.isEmpty())
            return fail(QStringLiteral("the classify model's files aren't pinned, so its compile cache can't be named"), error);
        QString why;
        if (!prepareAmdCacheFolder(m_c.security, m_c.root, &why))
            return fail(why, error);

        // The worker is elevated and parses its inputs, so it is only given COPIES in the administrator-only tree (as Qualcomm's).
        // The classify model and, when the test runs the LLM, the LLM's folder. The setup's check starts it on the classify model alone:
        // the LLM's 1.9 GB aren't copied to see that the NPU answers.
        m_staged.clear();
        stage(QStringLiteral("Checking the models"));
        QStringList keepDirs;
        for (const char *id : {"classify", "llm"}) {
            const auto it = m_context.models.find(QString::fromLatin1(id));
            if (it == m_context.models.end())
                continue;
            const StagedModel st = stageAmdModel(m_c.security, m_c.root, it->second, m_context.cancelled);
            if (st.stopped)
                return fail(QStringLiteral("stopped"), error);
            if (!st.ok)
                return fail(QStringLiteral("The %1 model can't be set up: %2").arg(QString::fromLatin1(id), st.error), error);
            m_staged[QString::fromLatin1(id)] = st.model;
            keepDirs << st.model.dir;
        }
        pruneAmdStaging(m_c.root, keepDirs);
        stage(QStringLiteral("Loading the engine"));

        if (!startWorker(error))
            return false;
        w::Object init;
        init["cmd"] = w::Value::ofString("init");
        init["vendor"] = w::Value::ofString("amd");
        init["runtime_dir"] = w::Value::ofString(nativePath(m_c.runtimeDir));
        if (llm != m_context.models.end())
        {
            init["llm_model"] = w::Value::ofString(nativePath(m_staged.value(QStringLiteral("llm")).dir));
            // The model's zero-byte files, which the worker checks are in the copy before it opens the folder.
            init["llm_required"] = w::Value::ofString(toStd(llm->second.emptyFiles.join(QLatin1Char('|'))));
        }
        if (!send(init, error))
            return false;
        w::Object reply;
        if (!await(&reply, m_c.initTimeoutMs, m_context.cancelled, error))
            return cancelledNow() ? failStopped(error) : false;
        if (w::getString(reply, "ev") != "ready")
            return fail(QStringLiteral("the AMD worker answered init with %1").arg(fromStd(w::getString(reply, "ev"))), error);
        m_ortVersion = fromStd(w::getString(reply, "ort_version"));
        m_version = QStringLiteral("Ryzen AI %1 · ONNX Runtime %2").arg(m_c.runtimeVersion, m_ortVersion);
        m_ready = true;

        AmdCacheKeyInputs in;
        in.pciId = m_context.pciId;
        in.deviceName = m_context.deviceName;
        in.driverVersion = m_context.driverVersion;
        in.ortVersion = m_ortVersion;
        in.runtimeId = QStringLiteral("ryzenai-") + m_c.runtimeVersion;
        in.runtimeDigest = m_c.runtimeDigest;
        in.modelDigest = modelDigest;
        m_amdKey = amdCacheKey(in);
        const int pruned = pruneAmdCache(m_c.root, {m_amdKey});
        if (pruned > 0)
            qCInfo(lcQualcomm).noquote() << QStringLiteral("Removed %1 out-of-date NPU compile cache entr(ies)").arg(pruned);

        if (llm == m_context.models.end()) {
            // The setup's "Check the NPU": one short window compiles the model the first time (up to a minute on Windows), checks the
            // placement and the known answer, so a problem shows here and not in the first test.
            stage(QStringLiteral("Preparing the NPU, up to a minute"));
            Inference warm;
            QString problem;
            if (!runAmdWindow(QStringLiteral("classify"), 1.0, warm, &problem, m_context.cancelled))
                return cancelledNow() ? failStopped(error) : fail(problem, error);
            return true;
        }

        if (!m_c.requestPowerMode) {
            m_perfRequest = QStringLiteral("amd:pmode-default");
            return true;
        }
        // Best speed: asked for after the NPU opened and before the first measured window, put back by shutdown() on every way out.
        // Without it the test is N/A, never a slower run.
        const CommandRunner runner = m_c.commandRunner ? m_c.commandRunner : realCommandRunner();
        m_power = std::make_unique<AmdPowerMode>(runner, m_c.xrtSmiPath, m_c.powerMarkerPath, m_c.security);
        QString problem, detail;
        if (!m_power->requestTurbo(&problem, &detail)) {
            qCWarning(lcQualcomm).noquote() << QStringLiteral("AMD NPU power mode: %1").arg(detail);
            m_notAvailable = problem;
            m_power.reset();
            return fail(problem, error);
        }
        m_perfRequest = QStringLiteral("amd:pmode-turbo");
        return true;
    }

    bool runAmdWindow(const QString &workload, double seconds, Inference &out, QString *error, const std::function<bool()> &cancelled)
    {
        w::Object cmd;
        cmd["cmd"] = w::Value::ofString("window");
        cmd["workload"] = w::Value::ofString(toStd(workload));
        cmd["seconds"] = w::Value::ofNumber(seconds);
        const auto staged = m_staged.constFind(workload);
        if (staged == m_staged.constEnd())
            return fail(QStringLiteral("no model copy is set up for %1").arg(workload), error);
        if (const QString problem = verifyAmdStageFolder(m_c.security, m_c.root, staged.value()); !problem.isEmpty())
            return fail(QStringLiteral("Syntheon's NPU model folder has the wrong permissions, so it isn't used. %1").arg(problem), error);
        if (workload == QLatin1String("classify")) {
            // The provider's compiled output is loaded from the cache folder: its permissions are checked now, not trusted from when made.
            if (const QString problem = verifyAmdCacheFolder(m_c.security, m_c.root); !problem.isEmpty())
                return fail(QStringLiteral("Syntheon's NPU cache folder has the wrong permissions, so it isn't used. %1").arg(problem), error);
            cmd["model"] = w::Value::ofString(nativePath(staged->path));
            cmd["cache"] = w::Value::ofString(nativePath(amdCacheDir(m_c.root)));
            cmd["cache_key"] = w::Value::ofString(toStd(m_amdKey));
        } else {
            cmd["model"] = w::Value::ofString(nativePath(staged->dir));   // the LLM is opened as a folder
        }
        cmd["check_dir"] = w::Value::ofString(nativePath(staged->dir));
        if (!send(cmd, error))
            return false;
        w::Object reply;
        if (!await(&reply, int(seconds * 1000.0) + m_c.windowSlackMs, cancelled, error))
            return cancelled && cancelled();   // a Stop that ended the wait is a clean break
        const std::string ev = w::getString(reply, "ev");
        if (ev != "result")
            return fail(QStringLiteral("the AMD worker answered a window with %1").arg(fromStd(ev)), error);
        out.units = std::int64_t(w::getNumber(reply, "units"));
        out.seconds = w::getNumber(reply, "seconds");
        out.valid = std::int64_t(w::getNumber(reply, "valid"));
        out.ttftSeconds = w::getNumber(reply, "ttft_ms") / 1000.0;
        out.cpuCores = w::getNumber(reply, "cpu_cores", 0.0);
        return true;
    }

    void stage(const QString &text) const
    {
        if (m_context.onStage)
            m_context.onStage(text);
    }
    bool cancelledNow() const { return m_context.cancelled && m_context.cancelled(); }
    bool failStopped(QString *error) { return fail(QStringLiteral("stopped"), error); }

    bool fail(const QString &text, QString *error)
    {
        // The driver is the same for both vendors; its messages are written for Qualcomm's and say AMD's name here.
        const QString message = m_c.amd ? QString(text).replace(QLatin1String("Qualcomm"), QLatin1String("AMD")) : text;
        m_lastFailure = message;
        if (error)
            *error = message;
        return false;
    }

    QString keyFor(const QString &workload) const
    {
        QualcommCacheKeyInputs in;
        in.arch = m_arch;
        in.socName = m_context.deviceName;
        in.driverVersion = m_context.driverVersion;
        in.ortVersion = m_ortVersion;
        in.providerVersion = m_providerVersion;
        in.qairtVersion = kQualcommQairtVersion;
        in.runtimeDigest = m_c.runtimeDigest;
        in.modelDigest = m_modelDigest.value(workload);
        return qualcommCacheKey(in);
    }

    bool startWorker(QString *error)
    {
        if (m_c.workerPath.isEmpty() || !QFileInfo(m_c.workerPath).isFile())
            return fail(QStringLiteral("The Qualcomm NPU worker (syntheon-npu-worker) is missing next to Syntheon"), error);
        m_proc = std::make_unique<QProcess>();
        m_proc->setProgram(m_c.workerPath);
        m_proc->setArguments(m_c.workerArguments);
        m_proc->setProcessEnvironment(m_c.environment);
        // The runtime's own folder, never whatever folder Syntheon was started from: a library asked for by name with no
        // path can't be found in a folder a user can write.
        if (!m_c.runtimeDir.isEmpty() && QFileInfo(m_c.runtimeDir).isDir())
            m_proc->setWorkingDirectory(m_c.runtimeDir);
        m_proc->setProcessChannelMode(QProcess::SeparateChannels);
        m_proc->start(QIODevice::ReadWrite);
        if (!m_proc->waitForStarted(15000)) {
            const QString why = m_proc->errorString();
            m_proc.reset();
            return fail(QStringLiteral("The Qualcomm NPU worker couldn't be started: %1").arg(why), error);
        }
        return true;
    }

    void shutdown()
    {
        if (m_power) {
            if (!m_power->restore())
                qCWarning(lcQualcomm).noquote() << "The AMD NPU's power mode couldn't be put back now; it is tried again at the next start";
            m_power.reset();
        }
        if (!m_proc)
            return;
        if (m_proc->state() == QProcess::Running) {
            w::Object quit;
            quit["cmd"] = w::Value::ofString("quit");
            m_proc->write(QByteArray::fromStdString(w::encodeLine(quit)) + '\n');
            if (!m_proc->waitForFinished(m_c.stopGraceMs)) {
                m_proc->kill();
                m_proc->waitForFinished(5000);
            }
        }
        m_proc.reset();
        m_ready = false;
        m_stdout.clear();
    }

    bool send(const w::Object &o, QString *error)
    {
        if (!m_proc || m_proc->state() != QProcess::Running)
            return fail(exitText(), error);
        const QByteArray line = QByteArray::fromStdString(w::encodeLine(o)) + '\n';
        if (m_proc->write(line) != line.size() || !m_proc->waitForBytesWritten(5000))
            return fail(QStringLiteral("couldn't write to the Qualcomm worker"), error);
        return true;
    }

    // Keeps the worker's stderr from filling (a full pipe would block it): it is its own log, at Debug.
    void drainStderr()
    {
        const QByteArray text = m_proc->readAllStandardError();
        if (!text.isEmpty())
            qCDebug(lcQualcomm).noquote() << "worker:" << QString::fromUtf8(text).trimmed();
    }

    QString exitText()
    {
        if (!m_proc)
            return m_lastFailure.isEmpty() ? QStringLiteral("The Qualcomm runtime isn't running") : m_lastFailure;
        return qualcommWorkerExitText(m_proc->exitCode(), m_proc->exitStatus() == QProcess::CrashExit);
    }

    // Reads until one protocol message arrives. Noise lines go to the log. An `error` event is the answer too, turned into
    // a failure here (with its N/A flag). False when there is no answer: the worker ended, sent a line that starts with the
    // prefix and isn't valid, took too long, or the person pressed Stop and the worker didn't answer in time.
    bool await(w::Object *out, int timeoutMs, const std::function<bool()> &cancelled, QString *error)
    {
        QElapsedTimer total;
        total.start();
        int noiseLines = 0;
        bool stopSent = false;
        QElapsedTimer sinceStop;
        for (;;) {
            // A complete line already buffered?
            for (;;) {
                const qsizetype nl = m_stdout.indexOf('\n');
                if (nl < 0)
                    break;
                const QByteArray line = m_stdout.left(nl);
                m_stdout.remove(0, nl + 1);
                const w::ParsedLine p = w::parseLine(std::string_view(line.constData(), size_t(line.size())));
                if (p.kind == w::LineKind::Noise) {
                    // The NPU driver, ONNX Runtime and GenieX write their own lines to the worker's stdout (hundreds in a window
                    // for GenieX): they go to the log at Debug, the first few of each wait, and are counted after that.
                    if (!line.trimmed().isEmpty() && ++noiseLines <= 20)
                        qCDebug(lcQualcomm).noquote() << "driver:" << QString::fromUtf8(line).trimmed();
                    continue;
                }
                if (p.kind == w::LineKind::Malformed) {
                    // Never guess what a broken protocol line meant: the run fails.
                    killWorker();
                    return fail(QStringLiteral("The Qualcomm runtime sent a line Syntheon couldn't read (%1)").arg(fromStd(p.problem)), error);
                }
                if (w::getString(p.message, "ev") == "error") {
                    const QString text = fromStd(w::getString(p.message, "message"));
                    if (w::getBool(p.message, "na"))
                        m_notAvailable = text;
                    return fail(text, error);
                }
                if (noiseLines > 20)
                    qCDebug(lcQualcomm).noquote() << QStringLiteral("driver: ... and %1 more lines").arg(noiseLines - 20);
                *out = p.message;
                return true;
            }
            if (m_stdout.size() > int(w::kMaxLine)) {
                killWorker();
                return fail(QStringLiteral("The Qualcomm runtime sent a line that is too long"), error);
            }
            if (!m_proc || m_proc->state() != QProcess::Running) {
                // Whatever it wrote before it ended is still to be read.
                if (m_proc) {
                    m_stdout += m_proc->readAllStandardOutput();
                    drainStderr();
                    if (m_stdout.contains('\n'))
                        continue;
                }
                return fail(exitText(), error);
            }
            if (cancelled && cancelled() && !stopSent) {
                w::Object stop;
                stop["cmd"] = w::Value::ofString("stop");
                m_proc->write(QByteArray::fromStdString(w::encodeLine(stop)) + '\n');
                m_proc->waitForBytesWritten(500);
                stopSent = true;
                sinceStop.start();
            }
            if (stopSent && sinceStop.elapsed() > m_c.stopGraceMs) {
                killWorker();
                return fail(QStringLiteral("stopped"), error);   // the caller turns a Stop into a clean break
            }
            if (total.elapsed() > timeoutMs) {
                killWorker();
                return fail(QStringLiteral("The Qualcomm runtime stopped responding"), error);
            }
            if (m_proc->waitForReadyRead(25))
                m_stdout += m_proc->readAllStandardOutput();
            else
                m_proc->waitForFinished(0);   // lets QProcess notice that the worker has ended
            drainStderr();
        }
    }

    void killWorker()
    {
        if (m_proc && m_proc->state() != QProcess::NotRunning) {
            m_proc->kill();
            m_proc->waitForFinished(5000);
        }
        m_ready = false;
    }

    QualcommEngineConfig m_c;
    EngineContext m_context;
    std::unique_ptr<QProcess> m_proc;
    QByteArray m_stdout;
    QString m_version, m_ortVersion, m_providerVersion, m_notAvailable, m_lastFailure;
    int m_arch = -1;
    QString m_perfRequest;
    bool m_ready = false;
    QMap<QString, QString> m_modelDigest;
    QMap<QString, LoadedModel> m_staged;   // by workload: the copies in the administrator-only tree
    QMap<QString, QString> m_cachePath;
    // AMD
    std::unique_ptr<AmdPowerMode> m_power;
    QString m_amdKey;
};

} // namespace

std::unique_ptr<INpuEngine> makeQualcommEngine(const QualcommEngineConfig &config)
{
    return std::make_unique<QualcommEngine>(config);
}

QString qualcommWorkerPath()
{
#if defined(Q_OS_WIN)
    const QString name = QStringLiteral("syntheon-npu-worker.exe");
#else
    const QString name = QStringLiteral("syntheon-npu-worker");
#endif
    const QDir dir(QCoreApplication::applicationDirPath());
    for (const QString &candidate : {dir.filePath(name), dir.filePath(QStringLiteral("../libexec/") + name)}) {
        const QFileInfo fi(candidate);
        if (fi.isFile() && fi.isExecutable())
            return fi.canonicalFilePath();
    }
    return {};
}

QProcessEnvironment qualcommWorkerEnvironment()
{
    const QProcessEnvironment parent = QProcessEnvironment::systemEnvironment();
    QProcessEnvironment env;
#if defined(Q_OS_WIN)
    // What a Windows process needs to start at all and what the drivers use for their own caches. No PATH of Syntheon's,
    // no QT_* variables, no folder of the runtime: PATH is System32 alone.
    for (const char *name : {"SystemRoot", "windir", "SystemDrive", "TEMP", "TMP", "COMSPEC", "LOCALAPPDATA", "APPDATA", "USERPROFILE",
                             "PROGRAMDATA", "ProgramFiles", "ProgramW6432", "CommonProgramFiles", "NUMBER_OF_PROCESSORS",
                             "PROCESSOR_ARCHITECTURE"}) {
        if (parent.contains(QLatin1StringView(name)))
            env.insert(QString::fromLatin1(name), parent.value(QLatin1StringView(name)));
    }
    const QString root = parent.value(QStringLiteral("SystemRoot"), QStringLiteral("C:\\Windows"));
    env.insert(QStringLiteral("PATH"), root + QStringLiteral("\\System32"));
#else
    for (const char *name : {"HOME", "LANG", "TMPDIR"}) {
        if (parent.contains(QLatin1StringView(name)))
            env.insert(QString::fromLatin1(name), parent.value(QLatin1StringView(name)));
    }
#endif
    return env;
}

QString qualcommWorkerExitText(int exitCode, bool crashed)
{
    // Windows reports a crash as an NTSTATUS in the high range (0xC0000005 access violation, 0xC0000409 stack buffer
    // overrun); Qt shows it as a negative int. The worker's own exits are small numbers.
    const quint32 code = quint32(exitCode);
    if (crashed || code >= 0xC0000000u)
        return QStringLiteral("The Qualcomm runtime stopped unexpectedly (0x%1)").arg(QString::number(code, 16).toUpper().rightJustified(8, QLatin1Char('0')));
    switch (exitCode) {
    case 0:
        return QStringLiteral("The Qualcomm runtime closed before it answered");
    case 1:
        return QStringLiteral("The Qualcomm runtime reported a failure and closed");
    case 2:
        return QStringLiteral("The Qualcomm runtime and Syntheon didn't understand each other (a protocol error)");
    case 3:
        return QStringLiteral("The Qualcomm runtime lost its connection to Syntheon");
    default:
        return QStringLiteral("The Qualcomm runtime stopped unexpectedly (exit code %1)").arg(exitCode);
    }
}

QString amdNcursesCompatFolder(const QString &root)
{
#if defined(Q_OS_LINUX)
    // AMD's provider is linked to libncurses.so.6. A distribution that ships only the wide build (libncursesw.so.6, the same ABI) gets a
    // link under the plain name in a folder of Syntheon's own, on the worker's library path. Not in the pinned runtime's folder: that
    // holds exactly the pinned files. Nothing is made when the system has the plain library, or has neither.
    const auto have = [&](const char *name) {
        for (const char *dir : {"/usr/lib/x86_64-linux-gnu/", "/usr/lib64/", "/usr/lib/", "/lib/x86_64-linux-gnu/", "/lib64/", "/lib/"})
            if (QFileInfo::exists(root + QLatin1String(dir) + QLatin1String(name)))
                return root + QLatin1String(dir) + QLatin1String(name);
        return QString();
    };
    if (!have("libncurses.so.6").isEmpty())
        return {};
    const QString wide = have("libncursesw.so.6");
    if (wide.isEmpty())
        return {};
    const QString folder = runtimesRoot(root) + QStringLiteral("/.compat/amd");
    const QString link = folder + QStringLiteral("/libncurses.so.6");
    if (QFileInfo(link).symLinkTarget() != QFileInfo(wide).canonicalFilePath()) {
        QDir().mkpath(folder);
        QFile::remove(link);
        if (!QFile::link(QFileInfo(wide).canonicalFilePath(), link))
            return {};
    }
    return folder;
#else
    Q_UNUSED(root);
    return {};
#endif
}

QProcessEnvironment amdLinuxWorkerEnvironment(const QString &runtimePath, const QString &ncursesFolder, QProcessEnvironment base)
{
    const QString engine = QDir::cleanPath(runtimePath);
    const QString xrtRoot = QDir::cleanPath(runtimePath + QStringLiteral("/../xrt"));
    QString libPath = engine + QLatin1Char(':') + xrtRoot + QStringLiteral("/lib");
    if (!ncursesFolder.isEmpty())
        libPath += QLatin1Char(':') + ncursesFolder;
    base.insert(QStringLiteral("LD_LIBRARY_PATH"), libPath);
    base.insert(QStringLiteral("XILINX_XRT"), xrtRoot);
    return base;
}

// ---- the real worker, for makeEngine(Amd) (Phase 4e) and makeEngine(Qualcomm)

std::unique_ptr<INpuEngine> makeAmdEngineForRuntime(const QString &runtimePath, QString *error);
std::unique_ptr<INpuEngine> makeAmdEngineForRuntime(const QString &runtimePath, QString *error)
{
    QualcommEngineConfig c;
    c.amd = true;
    c.workerPath = qualcommWorkerPath();
    if (c.workerPath.isEmpty()) {
        if (error)
            *error = QStringLiteral("The AMD NPU worker (syntheon-npu-worker) is missing next to Syntheon");
        return {};
    }
    // The pinned runtime keeps everything in <install>/ryzenai.
    c.runtimeDir = runtimePath;
    c.security = systemSecurityHost();
    const RuntimePin *pin = currentRuntimePin(NpuVendor::Amd);
    c.runtimeDigest = amdRuntimeDigest(pin);
    c.runtimeVersion = pin ? pin->version : QString();
    c.environment = qualcommWorkerEnvironment();
    c.commandRunner = realCommandRunner();
    c.xrtSmiPath = amdXrtSmiPath();
    c.powerMarkerPath = amdPowerMarkerPath();
#if !defined(Q_OS_WIN)
    // Linux: the worker's libraries are found through LD_LIBRARY_PATH, which the loader reads when the process starts: the engine's
    // folder and XRT's (both inside the pinned folder), and the folder with the libncurses link when this PC needs one.
    c.requestPowerMode = false;
    c.environment = amdLinuxWorkerEnvironment(runtimePath, amdNcursesCompatFolder(), c.environment);
#endif
    return makeQualcommEngine(c);
}

// ---- the real worker, for makeEngine(Qualcomm)

std::unique_ptr<INpuEngine> makeQualcommEngineForRuntime(const QString &runtimePath, QString *error);
std::unique_ptr<INpuEngine> makeQualcommEngineForRuntime(const QString &runtimePath, QString *error)
{
    QualcommEngineConfig c;
    c.workerPath = qualcommWorkerPath();
    if (c.workerPath.isEmpty()) {
        if (error)
            *error = QStringLiteral("The Qualcomm NPU worker (syntheon-npu-worker) is missing next to Syntheon");
        return {};
    }
    c.runtimeDir = runtimePath;
    // The pinned runtime keeps the engine's libraries in <install>/qnn and GenieX's in <install>/geniex/lib.
    c.geniexDir = QDir::cleanPath(runtimePath + QStringLiteral("/../geniex/lib"));
    c.security = systemSecurityHost();
    c.runtimeDigest = qualcommRuntimeDigest(currentRuntimePin(NpuVendor::Qualcomm));
    c.environment = qualcommWorkerEnvironment();
    return makeQualcommEngine(c);
}

} // namespace sb::npu
