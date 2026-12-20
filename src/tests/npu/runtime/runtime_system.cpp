// SPDX-License-Identifier: GPL-3.0-or-later
// The system side of the runtime installer: tar by absolute path, and the Visual C++ runtime's
// check, signature check and elevated launch on Windows. Tests use fakes of these (the real ones
// are only run by the manual checks).
#include "tests/npu/runtime/runtime_installer.h"
#include "tests/npu/runtime/deb_archive.h"

#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QProcessEnvironment>

#include <thread>

#if defined(Q_OS_WIN)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
// wintrust.h and softpub.h need windows.h first.
#include <softpub.h>
#include <wincrypt.h>
#include <wintrust.h>
#include <shellapi.h>
#endif

namespace sb::npu {

namespace {

// ---------------------------------------------------------------- tar

class SystemArchiver : public Archiver
{
public:
    // `zipTar`: a tar that reads zip files too (bsdtar; Windows' own tar.exe is one). Off Windows the system's
    // tar is usually GNU tar, which doesn't, and only the .tar.gz builds are used there; this is for a check by hand.
    SystemArchiver(QString tar, QString zipTar) : m_tar(std::move(tar)), m_zipTar(std::move(zipTar)) {}

    bool list(const QString &archive, const QString &format, QStringList *names, QString *error, const CancelFn &cancelled) override
    {
        QByteArray out;
        if (!run(program(format), {QStringLiteral("-tf"), archive}, &out, error, cancelled))
            return false;
        names->clear();
        for (const QByteArray &line : out.split('\n')) {
            QString n = QString::fromUtf8(line).trimmed();
            if (n.endsWith(QLatin1Char('\r')))
                n.chop(1);
            if (!n.isEmpty())
                names->append(n);
        }
        return true;
    }

    bool extract(const QString &archive, const QString &format, const QString &into, const QStringList &members, QString *error,
                 const CancelFn &cancelled) override
    {
        // Only the listed members; never -P (absolute names), and the owner and permissions of the archive aren't applied.
        QStringList args = {QStringLiteral("-xf"), archive, QStringLiteral("-C"), into, QStringLiteral("--no-same-owner"), QStringLiteral("--")};
        args << members;
        return run(program(format), args, nullptr, error, cancelled);
    }

private:
    QString program(const QString &format) const { return format == QLatin1String("zip") && !m_zipTar.isEmpty() ? m_zipTar : m_tar; }

    bool run(const QString &tar, const QStringList &args, QByteArray *out, QString *error, const CancelFn &cancelled)
    {
        QProcess p;
        // A clean environment: nothing from the person's session (TAR_OPTIONS, a TAPE variable) reaches tar.
        QProcessEnvironment env;
#if defined(Q_OS_WIN)
        env.insert(QStringLiteral("SystemRoot"), qEnvironmentVariable("SystemRoot"));
#endif
        p.setProcessEnvironment(env);
        p.setProgram(tar);
        p.setArguments(args);
        p.setProcessChannelMode(QProcess::SeparateChannels);
        p.start();
        if (!p.waitForStarted(10000)) {
            if (error)
                *error = QStringLiteral("couldn't start %1: %2").arg(tar, p.errorString());
            return false;
        }
        QByteArray collected;
        QElapsedTimer t;
        t.start();
        while (!p.waitForFinished(100)) {
            if (out)
                collected += p.readAllStandardOutput();
            if (cancelled && cancelled()) {
                p.kill();
                p.waitForFinished(5000);
                if (error)
                    *error = QStringLiteral("cancelled");
                return false;
            }
            if (t.elapsed() > 30 * 60 * 1000) {   // a runtime unpacks in seconds; this is only a backstop
                p.kill();
                p.waitForFinished(5000);
                if (error)
                    *error = QStringLiteral("tar took too long");
                return false;
            }
        }
        if (out) {
            collected += p.readAllStandardOutput();
            *out = collected;
        }
        if (p.exitStatus() != QProcess::NormalExit || p.exitCode() != 0) {
            if (error)
                *error = QStringLiteral("tar failed (%1): %2").arg(p.exitCode()).arg(QString::fromUtf8(p.readAllStandardError().left(2000)).trimmed());
            return false;
        }
        return true;
    }

    QString m_tar, m_zipTar;
};

#if defined(Q_OS_WIN)

QString lastError(const char *what)
{
    return QStringLiteral("%1 failed (Win32 error %2)").arg(QLatin1String(what)).arg(GetLastError());
}

class WinHeldFile : public HeldFile
{
public:
    explicit WinHeldFile(HANDLE h) : m_h(h) {}
    ~WinHeldFile() override { CloseHandle(m_h); }
    HANDLE handle() const { return m_h; }

    QByteArray sha256Hex(const CancelFn &cancelled) override
    {
        if (SetFilePointer(m_h, 0, nullptr, FILE_BEGIN) == INVALID_SET_FILE_POINTER)
            return {};
        QCryptographicHash h(QCryptographicHash::Sha256);
        QByteArray buf(256 * 1024, Qt::Uninitialized);
        for (;;) {
            DWORD n = 0;
            if (!ReadFile(m_h, buf.data(), DWORD(buf.size()), &n, nullptr))
                return {};
            if (n == 0)
                break;
            h.addData(QByteArrayView(buf.constData(), qsizetype(n)));
            if (cancelled && cancelled())
                return {};
        }
        return h.result().toHex();
    }

private:
    HANDLE m_h;
};

class WinVcHost : public VcHost
{
public:
    bool present(const QString &) override
    {
        // The three DLLs the vendors' libraries import. Loaded as data files from System32: nothing is run.
        for (const wchar_t *name : {L"msvcp140.dll", L"msvcp140_1.dll", L"vcruntime140.dll"}) {
            HMODULE m = LoadLibraryExW(name, nullptr, LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_SEARCH_SYSTEM32);
            if (!m)
                return false;
            FreeLibrary(m);
        }
        return true;
    }

    std::unique_ptr<HeldFile> hold(const QString &path, QString *error) override
    {
        const QString native = QDir::toNativeSeparators(path);
        // Read access only, and nobody else may write or delete it while it is held.
        HANDLE h = CreateFileW(reinterpret_cast<const wchar_t *>(native.utf16()), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                               FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            if (error)
                *error = lastError("opening the installer");
            return nullptr;
        }
        return std::make_unique<WinHeldFile>(h);
    }

    bool verifySignature(HeldFile &file, const QString &path, const QString &signer, QString *error) override
    {
        const QString native = QDir::toNativeSeparators(path);
        WINTRUST_FILE_INFO fileInfo{};
        fileInfo.cbStruct = sizeof(fileInfo);
        fileInfo.pcwszFilePath = reinterpret_cast<const wchar_t *>(native.utf16());
        fileInfo.hFile = static_cast<WinHeldFile &>(file).handle();
        GUID action = WINTRUST_ACTION_GENERIC_VERIFY_V2;
        WINTRUST_DATA data{};
        data.cbStruct = sizeof(data);
        data.dwUIChoice = WTD_UI_NONE;
        data.fdwRevocationChecks = WTD_REVOKE_NONE;   // offline-friendly; the chain, the hash and the signer are checked
        data.dwUnionChoice = WTD_CHOICE_FILE;
        data.pFile = &fileInfo;
        data.dwStateAction = WTD_STATEACTION_VERIFY;
        const LONG status = WinVerifyTrust(nullptr, &action, &data);
        data.dwStateAction = WTD_STATEACTION_CLOSE;
        WinVerifyTrust(nullptr, &action, &data);
        if (status != ERROR_SUCCESS) {
            if (error)
                *error = QStringLiteral("WinVerifyTrust returned 0x%1").arg(quint32(status), 0, 16);
            return false;
        }
        // Valid is not enough: it must be signed by who it says it is.
        HCERTSTORE store = nullptr;
        HCRYPTMSG msg = nullptr;
        DWORD enc = 0, content = 0, format = 0;
        if (!CryptQueryObject(CERT_QUERY_OBJECT_FILE, native.utf16(), CERT_QUERY_CONTENT_FLAG_PKCS7_SIGNED_EMBED,
                              CERT_QUERY_FORMAT_FLAG_BINARY, 0, &enc, &content, &format, &store, &msg, nullptr)) {
            if (error)
                *error = lastError("reading the signature");
            return false;
        }
        bool ok = false;
        DWORD signerInfoSize = 0;
        if (CryptMsgGetParam(msg, CMSG_SIGNER_INFO_PARAM, 0, nullptr, &signerInfoSize)) {
            QByteArray buf(int(signerInfoSize), Qt::Uninitialized);
            auto *info = reinterpret_cast<CMSG_SIGNER_INFO *>(buf.data());
            if (CryptMsgGetParam(msg, CMSG_SIGNER_INFO_PARAM, 0, info, &signerInfoSize)) {
                CERT_INFO ci{};
                ci.Issuer = info->Issuer;
                ci.SerialNumber = info->SerialNumber;
                PCCERT_CONTEXT cert = CertFindCertificateInStore(store, X509_ASN_ENCODING | PKCS_7_ASN_ENCODING, 0, CERT_FIND_SUBJECT_CERT, &ci, nullptr);
                if (cert) {
                    wchar_t name[256] = {};
                    CertGetNameStringW(cert, CERT_NAME_SIMPLE_DISPLAY_TYPE, 0, nullptr, name, 255);
                    ok = QString::fromWCharArray(name) == signer;
                    if (!ok && error)
                        *error = QStringLiteral("signed by '%1', not '%2'").arg(QString::fromWCharArray(name), signer);
                    CertFreeCertificateContext(cert);
                }
            }
        }
        if (!ok && error && error->isEmpty())
            *error = QStringLiteral("no signer found");
        if (msg)
            CryptMsgClose(msg);
        if (store)
            CertCloseStore(store, 0);
        return ok;
    }

    bool launchElevated(const QString &path, const QStringList &arguments, const CancelFn &cancelled, int *exitCode, QString *error) override
    {
        const QString native = QDir::toNativeSeparators(path);
        const QString params = arguments.join(QLatin1Char(' '));   // fixed arguments, no spaces, no quoting needed
        SHELLEXECUTEINFOW sei{};
        sei.cbSize = sizeof(sei);
        sei.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
        sei.lpVerb = L"runas";
        sei.lpFile = reinterpret_cast<const wchar_t *>(native.utf16());
        sei.lpParameters = reinterpret_cast<const wchar_t *>(params.utf16());
        sei.nShow = SW_HIDE;
        if (!ShellExecuteExW(&sei)) {
            const DWORD e = GetLastError();
            if (exitCode)
                *exitCode = int(e);
            if (error)
                *error = QStringLiteral("the administrator prompt returned Win32 error %1").arg(e);
            return false;
        }
        for (;;) {
            if (WaitForSingleObject(sei.hProcess, 200) == WAIT_OBJECT_0)
                break;
            if (cancelled && cancelled()) {
                // The installer runs with the person's say-so; waiting for it is all that is cancelled. It is left to
                // finish, and its folder (the installer is held open in it) is removed when it exits. If Syntheon is
                // closed first, the next start removes it (cleanStaleRuntimeFolders).
                const HANDLE process = sei.hProcess;
                const QString dir = QFileInfo(path).absolutePath();
                std::thread([process, dir] {
                    WaitForSingleObject(process, INFINITE);
                    CloseHandle(process);
                    QDir(dir).removeRecursively();
                }).detach();
                if (error)
                    *error = QStringLiteral("cancelled");
                return false;
            }
        }
        DWORD code = 0;
        GetExitCodeProcess(sei.hProcess, &code);
        CloseHandle(sei.hProcess);
        if (exitCode)
            *exitCode = int(code);
        return true;
    }
};

#else

class PlainVcHost : public VcHost
{
public:
    bool present(const QString &) override { return true; }   // nothing to install off Windows
    std::unique_ptr<HeldFile> hold(const QString &, QString *error) override
    {
        if (error)
            *error = QStringLiteral("not available on this system");
        return nullptr;
    }
    bool verifySignature(HeldFile &, const QString &, const QString &, QString *error) override
    {
        if (error)
            *error = QStringLiteral("not available on this system");
        return false;
    }
    bool launchElevated(const QString &, const QStringList &, const CancelFn &, int *, QString *error) override
    {
        if (error)
            *error = QStringLiteral("not available on this system");
        return false;
    }
};

#endif

} // namespace

std::unique_ptr<Archiver> makeSystemArchiver()
{
#if defined(Q_OS_WIN)
    wchar_t dir[MAX_PATH] = {};
    const UINT n = GetSystemDirectoryW(dir, MAX_PATH);
    if (n == 0 || n >= MAX_PATH)
        return nullptr;
    const QString tar = QString::fromWCharArray(dir, int(n)) + QStringLiteral("\\tar.exe");
    return QFileInfo::exists(tar) ? std::make_unique<SystemArchiver>(tar, QString()) : nullptr;
#else
    for (const char *p : {"/usr/bin/tar", "/bin/tar"})
        if (QFileInfo::exists(QLatin1String(p)))
            // "deb" and "debzip" (AMD's Linux downloads) are read by the deb archiver; the other formats go to the plain tar.
            return makeDebArchiver(std::make_unique<SystemArchiver>(QLatin1String(p), QFileInfo::exists(QStringLiteral("/usr/bin/bsdtar")) ? QStringLiteral("/usr/bin/bsdtar") : QString()),
                                   findDebTools());
    return nullptr;
#endif
}

std::unique_ptr<VcHost> makeSystemVcHost()
{
#if defined(Q_OS_WIN)
    return std::make_unique<WinVcHost>();
#else
    return std::make_unique<PlainVcHost>();
#endif
}

} // namespace sb::npu
