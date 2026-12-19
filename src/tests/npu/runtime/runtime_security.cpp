// SPDX-License-Identifier: GPL-3.0-or-later
#include "tests/npu/runtime/runtime_security.h"

#include <QDir>
#include <QFileInfo>

#if defined(Q_OS_WIN)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <aclapi.h>
#include <sddl.h>
#endif

namespace sb::npu {

QStringList trustedSids()
{
    return {QStringLiteral("S-1-5-18"), QStringLiteral("S-1-5-32-544")};
}

QString trustedInstallerSid()
{
    return QStringLiteral("S-1-5-80-956008885-3418522649-1831038044-1853292631-2271478464");
}

AceKind classifyAceType(unsigned type)
{
    switch (type) {
    case 0x00:   // ACCESS_ALLOWED_ACE_TYPE
        return AceKind::Allow;
    case 0x01:   // ACCESS_DENIED_ACE_TYPE
    case 0x06:   // ACCESS_DENIED_OBJECT_ACE_TYPE
    case 0x0A:   // ACCESS_DENIED_CALLBACK_ACE_TYPE
    case 0x0C:   // ACCESS_DENIED_CALLBACK_OBJECT_ACE_TYPE
        return AceKind::Deny;
    default:     // allowed-object (5), compound (4), callback (9), callback-object (0x0B), anything new
        return AceKind::Unknown;
    }
}

QString wellKnownSidName(const QString &sid)
{
    if (sid == QLatin1String("S-1-5-32-545"))
        return QStringLiteral("Users");
    if (sid == QLatin1String("S-1-5-11"))
        return QStringLiteral("Authenticated Users");
    if (sid == QLatin1String("S-1-1-0"))
        return QStringLiteral("Everyone");
    if (sid == QLatin1String("S-1-3-0"))
        return QStringLiteral("Creator Owner");
    return {};
}

QString checkSecurity(const SecurityInfo &info, bool requireProtected)
{
    SecurityPolicy p;
    p.requireProtected = requireProtected;
    return checkSecurity(info, p);
}

QString checkSecurity(const SecurityInfo &info, const SecurityPolicy &policy)
{
    const bool requireProtected = policy.requireProtected;
    QStringList trusted = trustedSids();
    if (policy.trustTrustedInstaller)
        trusted << trustedInstallerSid();
    if (!trusted.contains(info.ownerSid))
        return QStringLiteral("owned by %1, not by Administrators or SYSTEM").arg(info.ownerSid.isEmpty() ? QStringLiteral("(unknown)") : info.ownerSid);
    if (!info.daclPresent)
        return QStringLiteral("has no access list, so everyone can change it");
    // Who can write comes first: it is the real danger. A folder that merely inherits its permissions is only a problem
    // when inheriting is what lets others write to it, or when nothing else is wrong with it (then that is the reason).
    for (const AceInfo &a : info.aces) {
        if (!a.allow)
            continue;   // a deny entry only narrows access
        if (policy.ignoreInheritOnlyCreatorOwner && a.inheritOnly && a.sid == QLatin1String("S-1-3-0"))
            continue;
        if ((a.mask & kWriteRights) && !trusted.contains(a.sid)) {
            const QString who = wellKnownSidName(a.sid);
            return QStringLiteral("%1 can write to it%2").arg(who.isEmpty() ? a.sid : QStringLiteral("%1 (%2)").arg(who, a.sid),
                                                              requireProtected && !info.daclProtected ? QStringLiteral(" (it takes its permissions from its parent folder)") : QString());
        }
    }
    if (requireProtected && !info.daclProtected)
        return QStringLiteral("takes its permissions from its parent folder, so they can change when that folder's do");
    return {};
}

bool ensureSecureFolder(SecurityHost &host, const QString &path, bool requireProtected, QString *error)
{
    const auto fail = [&](const QString &why) {
        if (error)
            *error = QStringLiteral("The folder %1 can't be used: %2.").arg(QDir::toNativeSeparators(path), why);
        return false;
    };
    QString err;
    if (!host.createSecure(path, &err))
        return fail(err.isEmpty() ? QStringLiteral("it couldn't be created") : err);
    SecurityInfo info;
    if (!host.read(path, &info, &err))
        return fail(err.isEmpty() ? QStringLiteral("its permissions couldn't be read") : err);
    const QString why = checkSecurity(info, requireProtected);
    if (!why.isEmpty())
        // The verdicts read "<folder> <verdict>"; the ones that start with a group ("Users (...) can write to it") stand alone here.
        return fail(QStringLiteral("%1%2. Remove it as an administrator, and Syntheon will make it again")
                        .arg(why.contains(QLatin1String(" can write to it")) ? QString() : QStringLiteral("it "), why));
    return true;
}

QString verifyFolderChain(SecurityHost &host, const QString &top, const QString &leaf, int protectedLevels, QString *badFolder)
{
    const QString t = QDir::cleanPath(top), l = QDir::cleanPath(leaf);
    // The folder that was created protected, and each folder from it down to the leaf.
    QStringList chain;
    for (QString cur = l;; cur = QFileInfo(cur).absolutePath()) {
        chain.prepend(cur);
        if (cur == t || QFileInfo(cur).absolutePath() == cur)
            break;
    }
    for (int i = 0; i < chain.size(); ++i) {
        SecurityInfo info;
        QString err;
        if (badFolder)
            *badFolder = chain.at(i);
        if (!host.read(chain.at(i), &info, &err))
            return QStringLiteral("%1: %2").arg(chain.at(i), err.isEmpty() ? QStringLiteral("its permissions couldn't be read") : err);
        const QString why = checkSecurity(info, i < protectedLevels);
        if (!why.isEmpty())
            return QStringLiteral("%1 %2").arg(chain.at(i), why);
    }
    if (badFolder)
        badFolder->clear();
    return {};
}

#if defined(Q_OS_WIN)

namespace {

QString sidText(PSID sid)
{
    wchar_t *s = nullptr;
    if (!sid || !ConvertSidToStringSidW(sid, &s))
        return {};
    const QString out = QString::fromWCharArray(s);
    LocalFree(s);
    return out;
}

class WinSecurityHost : public SecurityHost
{
public:
    bool createSecure(const QString &path, QString *error) override
    {
        // Owner Administrators, group SYSTEM; the list is protected (P) and auto-inherited (AI): Administrators and SYSTEM
        // full control, Users (BU) read and execute (0x1200a9), all inherited by what is made inside. Nobody else.
        static const wchar_t kSddl[] = L"O:BAG:SYD:PAI(A;OICI;FA;;;BA)(A;OICI;FA;;;SY)(A;OICI;0x1200a9;;;BU)";
        PSECURITY_DESCRIPTOR sd = nullptr;
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(kSddl, SDDL_REVISION_1, &sd, nullptr)) {
            if (error)
                *error = QStringLiteral("couldn't build the folder's permissions (Win32 error %1)").arg(GetLastError());
            return false;
        }
        SECURITY_ATTRIBUTES sa{};
        sa.nLength = sizeof(sa);
        sa.lpSecurityDescriptor = sd;
        sa.bInheritHandle = FALSE;
        const QString native = QDir::toNativeSeparators(path);
        const BOOL ok = CreateDirectoryW(reinterpret_cast<const wchar_t *>(native.utf16()), &sa);
        const DWORD e = ok ? 0 : GetLastError();
        LocalFree(sd);
        if (ok || e == ERROR_ALREADY_EXISTS)
            return true;   // an existing folder is verified by the caller, never changed here
        if (error)
            *error = QStringLiteral("it couldn't be created (Win32 error %1)").arg(e);
        return false;
    }

    bool read(const QString &path, SecurityInfo *info, QString *error) override
    {
        const QString native = QDir::toNativeSeparators(path);
        PSID owner = nullptr;
        PACL dacl = nullptr;
        PSECURITY_DESCRIPTOR sd = nullptr;
        const DWORD rc = GetNamedSecurityInfoW(reinterpret_cast<const wchar_t *>(native.utf16()), SE_FILE_OBJECT,
                                               OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION, &owner, nullptr, &dacl, nullptr, &sd);
        if (rc != ERROR_SUCCESS) {
            if (error)
                *error = QStringLiteral("its permissions couldn't be read (Win32 error %1)").arg(rc);
            return false;
        }
        *info = {};
        info->ownerSid = sidText(owner);
        SECURITY_DESCRIPTOR_CONTROL control = 0;
        DWORD revision = 0;
        if (GetSecurityDescriptorControl(sd, &control, &revision))
            info->daclProtected = (control & SE_DACL_PROTECTED) != 0;
        info->daclPresent = dacl != nullptr;   // a NULL DACL grants everyone everything
        if (dacl) {
            ACL_SIZE_INFORMATION size{};
            if (GetAclInformation(dacl, &size, sizeof(size), AclSizeInformation)) {
                for (DWORD i = 0; i < size.AceCount; ++i) {
                    void *ace = nullptr;
                    if (!GetAce(dacl, i, &ace))
                        continue;
                    const auto *header = static_cast<ACE_HEADER *>(ace);
                    const bool inheritOnly = (header->AceFlags & INHERIT_ONLY_ACE) != 0;
                    switch (classifyAceType(header->AceType)) {
                    case AceKind::Allow: {
                        const auto *a = static_cast<ACCESS_ALLOWED_ACE *>(ace);
                        info->aces.append({sidText(reinterpret_cast<PSID>(const_cast<DWORD *>(&a->SidStart))), a->Mask, true, inheritOnly});
                        break;
                    }
                    case AceKind::Deny:
                        break;   // a deny entry only narrows access; the ones this check cares about are allows
                    case AceKind::Unknown:
                        // An entry this check doesn't read could grant anything: a grant to an unknown account, refused.
                        info->aces.append({QStringLiteral("(unreadable entry, type %1)").arg(unsigned(header->AceType)), 0xFFFFFFFFu, true, false});
                        break;
                    }
                }
            }
        }
        LocalFree(sd);
        return true;
    }
};

} // namespace

static SecurityHost *g_testHost = nullptr;
void setSecurityHostForTest(SecurityHost *host) { g_testHost = host; }
SecurityHost *securityHostForTest() { return g_testHost; }

SecurityHost *systemSecurityHost()
{
    static WinSecurityHost host;
    return &host;
}

#else

static SecurityHost *g_testHost = nullptr;
void setSecurityHostForTest(SecurityHost *host) { g_testHost = host; }
SecurityHost *securityHostForTest() { return g_testHost; }

SecurityHost *systemSecurityHost()
{
    return nullptr;
}

#endif

} // namespace sb::npu
