// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/controllers/npu_pack_controller.h"

#include "app/controllers/storage_controller.h"
#include "core/fs_util.h"
#include "storage/settings_store.h"
#include "storage/storage.h"
#include "tests/npu/engine/model_staging.h"
#include "tests/npu/npu_test.h"

#include <QDir>
#include <QMetaObject>
#include <QThread>
#include <QUrl>
#include <QVariantMap>

#include <algorithm>
#include <cmath>

namespace sb {

namespace {

using namespace sb::npu;

QString mbText(qint64 bytes)
{
    return QStringLiteral("%1 MB").arg(std::max<qint64>(1, (bytes + 500000) / 1000000));
}

// The model's name as the screens say it. An id the table doesn't know shows as it is.
QString modelName(const ManifestModel &m)
{
    if (m.id == QLatin1String("resnet50-int8"))
        return QStringLiteral("ResNet-50 (classification)");
    if (m.id == QLatin1String("yolov8n-int8"))
        return QStringLiteral("YOLOv8n (detection)");
    if (m.id == QLatin1String("llm-1b-int4"))
        return QStringLiteral("TinyLlama 1.1B (LLM)");
    return m.id;
}

qint64 modelBytes(const ManifestModel &m)
{
    qint64 n = 0;
    for (const ManifestFile &f : m.files)
        n += f.size;
    return n;
}

QString filesAndSize(const ManifestModel &m)
{
    return QStringLiteral("%1 · %2").arg(m.files.size() == 1 ? QStringLiteral("1 file") : QStringLiteral("%1 files").arg(m.files.size()),
                                         mbText(modelBytes(m)));
}

} // namespace

NpuPackController::NpuPackController(SettingsStore &settings, Storage &storage, StorageController &storageController,
                                     std::function<SystemSnapshot()> snapshot, QObject *parent)
    : QObject(parent), m_settings(settings), m_storage(storage), m_storageController(storageController), m_snapshot(std::move(snapshot))
{
}

NpuPackController::~NpuPackController()
{
    if (m_cancel)
        m_cancel->store(true);
    joinWorker();
    unlockData();
}

// The data folder can't be moved or cleared while the models download or are checked (§14, review finding M1).
void NpuPackController::lockData(const QString &reason)
{
    m_storageController.lock(QStringLiteral("npu-pack"), reason);
    m_dataLocked = true;
}

void NpuPackController::unlockData()
{
    if (!m_dataLocked)
        return;
    m_dataLocked = false;
    m_storageController.unlock(QStringLiteral("npu-pack"));
}

void NpuPackController::joinWorker()
{
    if (!m_thread)
        return;
    m_thread->wait();
    delete m_thread;
    m_thread = nullptr;
}

void NpuPackController::waitForIdle()
{
    joinWorker();
}

QString NpuPackController::dataDir() const
{
    return m_storage.dataDir();
}

QString NpuPackController::source() const
{
    return m_settings.npuPackSource();
}

QString NpuPackController::phase() const
{
    return m_phase;
}

void NpuPackController::setPhase(const QString &phase)
{
    if (m_phase == phase)
        return;
    m_phase = phase;
    emit phaseChanged();
    emit lockedChanged();
}

// --------------------------------------------------------------------------- state

void NpuPackController::setPackForTest(std::optional<Pack> pack, NpuVendor vendor)
{
    m_packForTest = true;
    m_pack = std::move(pack);
    m_vendor = vendor;
    m_vendorId = vendorId(vendor);
    refresh();
}

void NpuPackController::refresh()
{
    if (!m_packForTest) {
        std::optional<Pack> pack;
        NpuVendor found = NpuVendor::Null;
        const NpuVendor vendor = tests::npuPackVendor(m_snapshot ? m_snapshot() : SystemSnapshot{});
        if (const PackPin *pin = packFor(vendor)) {
            pack = loadPack(*pin, nullptr);
            found = vendor;
        }
        m_pack = std::move(pack);
        m_vendor = found;
        m_vendorId = vendorId(found);
    }
    m_total = m_missing = 0;
    m_fileCount = 0;
    if (m_pack) {
        const PackFetcher f(*m_pack, {}, dataDir());
        const PackStatus st = f.quickCheck(m_vendorId);
        m_total = st.totalBytes;
        m_missing = st.missingBytes;
        m_fileCount = 0;
        for (const ManifestModel &m : forVendor(m_pack->manifest, m_vendorId))
            m_fileCount += int(m.files.size());
        m_missingFiles = m_forcedMissing >= 0 ? m_forcedMissing : st.missingFiles;
        // Anything of this pack on disk (a file, or a half-done download) can be removed.
        m_hasLeftovers = m_missingFiles == 0 || st.missingFiles < int(m_fileCount);
        const QDir incoming(QDir(dataDir()).filePath(QStringLiteral("npu-models/.incoming/") + m_pack->tag));
        if (!m_hasLeftovers && incoming.exists())
            m_hasLeftovers = !incoming.entryList(QDir::Files | QDir::NoDotAndDotDot).isEmpty();
    } else {
        m_missingFiles = 0;
        m_hasLeftovers = false;
    }
    emit stateChanged();
}

bool NpuPackController::needsModels()
{
    refresh();
    return m_pack.has_value() && m_missingFiles > 0;
}

QString NpuPackController::sizeText() const
{
    return mbText(m_total);
}

QString NpuPackController::totalText() const
{
    return mbText(m_total);
}

QString NpuPackController::hostText() const
{
    const QString s = source();
    if (s.isEmpty())
        return QStringLiteral("github.com");
    const QUrl u(s);
    // A file:// address with a host is a network share (UNC), never "a folder on this PC".
    if (u.scheme() == QLatin1String("file"))
        return u.host().isEmpty() ? QStringLiteral("a folder on this PC") : QStringLiteral("a network folder (%1)").arg(u.host());
    return u.host().isEmpty() ? QStringLiteral("the download address") : u.host();
}

QString NpuPackController::licensesUrl() const
{
    return QStringLiteral("https://github.com/dakotlyar/syntheon-packs#licenses");
}

QString NpuPackController::sourceText() const
{
    return QStringLiteral("From %1 · checked as they arrive").arg(hostText());
}

QString NpuPackController::doneText() const
{
    return QString::number(m_done / 1000000);
}

double NpuPackController::fraction() const
{
    return m_total > 0 ? std::clamp(double(m_done) / double(m_total), 0.0, 1.0) : 0.0;
}

QString NpuPackController::modelsState() const
{
    if (m_checking)
        return QStringLiteral("checking");
    return m_pack && m_missingFiles == 0 ? QStringLiteral("ready") : QStringLiteral("missing");
}

QString NpuPackController::modelsName() const
{
    if (!m_pack)
        return {};
    return QStringLiteral("%1 pack %2").arg(vendorName(m_vendor), m_pack->manifest.pack_version);
}

QString NpuPackController::modelsInfo() const
{
    return QStringLiteral("%1 · %2").arg(mbText(m_total), m_fileCount == 1 ? QStringLiteral("1 file") : QStringLiteral("%1 files").arg(m_fileCount));
}

bool NpuPackController::locked() const
{
    return m_running || m_setupRunning || m_phase == QLatin1String("downloading") || m_checking;
}

QString NpuPackController::lockedReason() const
{
    if (m_running)
        return QStringLiteral("A test is running");
    if (m_setupRunning)
        return QStringLiteral("The NPU is being set up");
    if (m_phase == QLatin1String("downloading"))
        return QStringLiteral("The NPU models are downloading");
    if (m_checking)
        return QStringLiteral("Checking the model files");
    return {};
}

void NpuPackController::setRunning(bool running)
{
    if (m_running == running)
        return;
    m_running = running;
    emit lockedChanged();
}

void NpuPackController::setSetupRunning(bool running)
{
    if (m_setupRunning == running)
        return;
    m_setupRunning = running;
    emit lockedChanged();
}

QString NpuPackController::address() const
{
    return source();
}

QString NpuPackController::addressShown() const
{
    return QStringLiteral("%1/…/syntheon-packs (default)").arg(QStringLiteral("https://github.com"));
}

void NpuPackController::setStateForTest(const QString &phase, qint64 doneBytes, int missingFiles, double speedMBps)
{
    m_forcedMissing = missingFiles;
    refresh();
    m_done = doneBytes;
    if (phase == QLatin1String("downloading")) {
        updateRows(doneBytes);
        m_speedText = QStringLiteral("%1 MB/s").arg(qRound(speedMBps));
        const double secs = speedMBps > 0 ? double(m_total - doneBytes) / (speedMBps * 1e6) : 0;
        m_timeLeftText = QStringLiteral("about %1 s left").arg(int(std::round(secs / 5.0)) * 5);
        m_fileText = QStringLiteral("File 15 of %1").arg(m_fileCount);
    }
    setPhase(phase);
    emit progressChanged();
}

void NpuPackController::failForTest(FetchError kind, const QString &detail, int status, const QString &extra)
{
    fail(PackFetcher::describeFailure(kind, source(), detail, status, extra));
}

void NpuPackController::clearStateForTest()
{
    m_forcedMissing = -1;
    m_checking = false;
    m_message.clear();
    setPhase(QStringLiteral("idle"));
    refresh();
}

// --------------------------------------------------------------------------- the flow

void NpuPackController::ask()
{
    if (m_phase != QLatin1String("idle"))
        return;
    refresh();
    setPhase(QStringLiteral("asking"));
}

void NpuPackController::answerDownload()
{
    if (m_phase == QLatin1String("asking") || m_phase == QLatin1String("failed"))
        startDownload();
}

void NpuPackController::answerWithout()
{
    if (m_phase != QLatin1String("asking") && m_phase != QLatin1String("failed"))
        return;
    setPhase(QStringLiteral("idle"));
    emit withoutNpu();
}

void NpuPackController::answerCancel()
{
    if (m_phase != QLatin1String("asking") && m_phase != QLatin1String("failed"))
        return;
    setPhase(QStringLiteral("idle"));
    emit dismissed();
}

void NpuPackController::cancelDownload()
{
    if (m_phase == QLatin1String("downloading") && m_cancel)
        m_cancel->store(true);
}

void NpuPackController::buildRows()
{
    m_rows.clear();
    if (!m_pack)
        return;
    for (const ManifestModel &m : forVendor(m_pack->manifest, m_vendorId))
        m_rows.append(QVariantMap{{QStringLiteral("name"), modelName(m)},
                                  {QStringLiteral("state"), QStringLiteral("waiting")},
                                  {QStringLiteral("detail"), filesAndSize(m)}});
}

void NpuPackController::updateRows(qint64 done)
{
    if (!m_pack)
        return;
    QVariantList rows;
    qint64 start = 0;
    bool activeSet = false;
    for (const ManifestModel &m : forVendor(m_pack->manifest, m_vendorId)) {
        const qint64 size = modelBytes(m);
        QString state = QStringLiteral("waiting");
        QString detail = filesAndSize(m);
        if (done >= start + size) {
            state = QStringLiteral("done");
        } else if (!activeSet && done >= start) {
            activeSet = true;
            state = QStringLiteral("active");
            detail = QStringLiteral("%1 of %2").arg((done - start) / 1000000).arg(mbText(size));
        }
        rows.append(QVariantMap{{QStringLiteral("name"), modelName(m)}, {QStringLiteral("state"), state}, {QStringLiteral("detail"), detail}});
        start += size;
    }
    m_rows = rows;
}

void NpuPackController::startDownload()
{
    if (!m_pack)
        return;
    joinWorker();
    lockData(QStringLiteral("The NPU models are downloading."));
    m_cancel = std::make_shared<std::atomic<bool>>(false);
    m_done = 0;
    m_lastDone = 0;
    m_lastMs = 0;
    m_speed = 0;
    m_speedText.clear();
    m_timeLeftText.clear();
    m_fileText = QStringLiteral("File 1 of %1").arg(m_fileCount);
    m_gate.invalidate();
    m_clock.start();
    buildRows();
    if (!m_rows.isEmpty()) {
        QVariantMap first = m_rows.first().toMap();
        first.insert(QStringLiteral("state"), QStringLiteral("active"));
        first.insert(QStringLiteral("detail"), QStringLiteral("0 of %1").arg(first.value(QStringLiteral("detail")).toString().section(QStringLiteral(" · "), 1)));
        m_rows[0] = first;
    }
    setPhase(QStringLiteral("downloading"));
    emit progressChanged();

    const Pack pack = *m_pack;
    const QString src = source();
    const QString cache = dataDir();
    const QString vendor = m_vendorId;
    const int intervalMs = m_progressMs;
    const auto cancel = m_cancel;
    m_thread = QThread::create([this, pack, src, cache, vendor, intervalMs, cancel] {
        PackFetcher fetcher(pack, src, cache);
        fetcher.setProgressIntervalMs(intervalMs);
        const FetchResult r = fetcher.fetch(
            vendor, [cancel] { return cancel->load(); },
            [this](const FetchProgress &p) {
                QMetaObject::invokeMethod(this, [this, p] { onProgress(p); }, Qt::QueuedConnection);
            });
        QMetaObject::invokeMethod(this, [this, r] { onFinished(r); }, Qt::QueuedConnection);
    });
    m_thread->start();
}

void NpuPackController::onProgress(const FetchProgress &p)
{
    if (m_phase != QLatin1String("downloading"))
        return;
    const qint64 now = m_clock.elapsed();
    // At most one change a second on the screen (the refresh's update budget).
    if (m_gate.isValid() && m_gate.elapsed() < m_progressMs)
        return;
    m_gate.start();
    m_done = p.doneBytes;
    if (now > m_lastMs) {
        const double inst = double(p.doneBytes - m_lastDone) * 1000.0 / double(now - m_lastMs);
        m_speed = m_speed <= 0 ? inst : 0.5 * m_speed + 0.5 * inst;
    }
    m_lastDone = p.doneBytes;
    m_lastMs = now;
    if (m_speed > 1000) {
        const double mbps = m_speed / 1e6;
        m_speedText = mbps < 10 ? QStringLiteral("%1 MB/s").arg(mbps, 0, 'f', 1) : QStringLiteral("%1 MB/s").arg(qRound(mbps));
        const double secs = double(p.totalBytes - p.doneBytes) / m_speed;
        m_timeLeftText = secs < 90 ? QStringLiteral("about %1 s left").arg(std::max(5, int(std::round(secs / 5.0)) * 5))
                                   : QStringLiteral("about %1 min left").arg(int(std::round(secs / 60.0)));
    }
    m_fileText = QStringLiteral("File %1 of %2").arg(p.fileIndex).arg(p.fileCount);
    updateRows(p.doneBytes);
    emit progressChanged();
}

void NpuPackController::onFinished(const FetchResult &r)
{
    joinWorker();
    unlockData();
    if (r.ok) {
        m_done = m_total;
        updateRows(m_total);
        setPhase(QStringLiteral("idle"));
        refresh();
        emit downloaded();
        return;
    }
    if (r.kind == FetchError::Cancelled) {
        setPhase(QStringLiteral("idle"));
        refresh();
        emit dismissed();
        return;
    }
    fail(r);
}

void NpuPackController::fail(const FetchResult &r)
{
    const QStringList lines = r.message.split(QLatin1Char('\n'));
    const bool cert = r.kind == FetchError::Certificate;
    m_failureTitle = cert ? QStringLiteral("The server's certificate isn't trusted") : QStringLiteral("The NPU models couldn't be downloaded");
    m_failureLine = cert ? QStringLiteral("Nothing was downloaded.") : lines.value(0);
    QStringList hint = lines.mid(1);
    const bool resumable = r.kind != FetchError::DiskSpace && r.kind != FetchError::Config;
    if (cert)
        hint.append(QStringLiteral("Your IT department can allow it, or you can run without the NPU test."));
    else if (resumable)
        hint.append(QStringLiteral("The other tests don't need the download. Files that finished are kept, so Try again picks up where it stopped."));
    else
        hint.append(QStringLiteral("The other tests don't need the download."));
    m_failureHint = hint.join(QLatin1Char(' '));
    m_failureDetails = redactUrls(r.detail);
    m_failureCanRetry = resumable;
    setPhase(QStringLiteral("failed"));
    emit failureChanged();
    emit logLine(QStringLiteral("NPU models: download failed: %1").arg(redactUrls(r.detail.isEmpty() ? r.message : r.detail)));
}

// --------------------------------------------------------------------------- Settings

void NpuPackController::checkFiles()
{
    if (locked() || !m_pack)
        return;
    joinWorker();
    m_checking = true;
    m_message.clear();
    lockData(QStringLiteral("The NPU model files are being checked."));
    emit stateChanged();
    emit lockedChanged();
    const Pack pack = *m_pack;
    const QString cache = dataDir();
    const QString vendor = m_vendorId;
    m_thread = QThread::create([this, pack, cache, vendor] {
        const PackFetcher fetcher(pack, {}, cache);
        const PackStatus st = fetcher.check(vendor);
        // What each damaged file looked like when it was hashed: only a file still the same is deleted.
        QList<std::pair<QString, std::pair<qint64, QDateTime>>> stamps;
        for (const QString &path : st.damagedPaths) {
            const QFileInfo fi(path);
            stamps.append({path, {fi.size(), fi.lastModified()}});
        }
        QMetaObject::invokeMethod(this, [this, st, stamps] {
            // A damaged file is deleted, so the next Start sees it as missing and asks again.
            int removed = 0;
            for (const auto &[path, stamp] : stamps) {
                const QFileInfo fi(path);
                if (fi.size() == stamp.first && fi.lastModified() == stamp.second && !fs::isLinkOrReparsePoint(path) && QFile::remove(path))
                    ++removed;
            }
            m_checking = false;
            unlockData();
            if (st.complete)
                m_message = QStringLiteral("All %1 files are intact.").arg(m_fileCount);
            else if (removed > 0)
                m_message = QStringLiteral("%1 changed or damaged files were removed. They download again the next time you run the NPU test.")
                                .arg(removed);
            else
                m_message = QStringLiteral("%1 files aren't downloaded yet.").arg(st.missingFiles);
            refresh();
            emit lockedChanged();
        }, Qt::QueuedConnection);
    });
    m_thread->start();
}

void NpuPackController::removeModels()
{
    if (locked() || !m_pack)
        return;
    // Only this pack's own folder (<data>/npu-models/<pack_version>) and its half-done downloads. Nothing is
    // followed through a link: a link on the way is removed as a link, and what it points to is left alone.
    const QString top = QDir(dataDir()).filePath(QStringLiteral("npu-models"));
    const QStringList targets = {top + QLatin1Char('/') + m_pack->manifest.pack_version, top + QStringLiteral("/.incoming/") + m_pack->tag};
    if (fs::isLinkOrReparsePoint(top))
        fs::removeLinkItself(top);
    else
        for (const QString &t : targets) {
            // A link at the pack's folder or the tag's folder goes as a link; the tree below a real folder never follows one.
            if (fs::isLinkOrReparsePoint(t))
                fs::removeLinkItself(t);
            else
                fs::removeTreeNoFollow(t);
        }
    QDir().rmdir(top + QStringLiteral("/.incoming"));
    m_message = QStringLiteral("The models were removed. They download again the next time you run the NPU test.");
    // The engines run from copies of the models in the administrator-only tree (Phase 4d §14.3): this vendor's go too.
    if (m_vendor != NpuVendor::Null) {
        QString why;
        if (!removeStaging(m_machineRoot.isEmpty() ? systemSecurityHost() : securityHostForTest(), m_machineRoot, vendorId(m_vendor), &why))
            m_message = QStringLiteral("The models were removed, but the copies Syntheon keeps for the NPU weren't. %1").arg(why);
    }
    refresh();
}

QString NpuPackController::setAddress(const QString &address)
{
    if (locked())
        return QStringLiteral("The NPU settings are locked right now.");
    QString error;
    if (!validPackSource(address, &error))
        return error;
    if (address.trimmed() == m_settings.npuPackSource())
        return {};
    m_settings.setNpuPackSource(address);
    m_settings.sync();
    emit addressChanged();
    emit stateChanged();
    return {};
}

void NpuPackController::resetAddress()
{
    setAddress({});
}

} // namespace sb
