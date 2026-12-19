// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Who may write where the runtimes live (Phase 4d §4.2, §14). On Windows Syntheon.exe runs elevated, so the
// DLLs it loads must come from a folder that only Administrators and SYSTEM can write: otherwise a program
// the signed-in user runs without elevation could plant one, and it would run with administrator rights.
// So on Windows the runtimes and the Qualcomm compile cache are under %ProgramData%\Syntheon, created with
// an explicit, protected ACL (Administrators and SYSTEM full control, Users read and execute, nothing
// inherited, no write for Users, Authenticated Users, Everyone or CREATOR OWNER), and the owner and ACL are
// verified when the folder is created and again on every load, not trusted from the first time.
//
// The policy (checkSecurity) is plain data in, verdict out, so it is tested everywhere; the Windows calls
// (GetNamedSecurityInfo, CreateDirectory with an explicit descriptor) are behind SecurityHost.

#include <QString>
#include <QStringList>
#include <QVector>

#include <memory>

namespace sb::npu {

struct AceInfo {
    QString sid;          // "S-1-5-32-544"
    quint32 mask = 0;     // the access mask as stored
    bool allow = true;    // false: a deny entry
    bool inheritOnly = false;   // applies to what is made inside, not to this folder itself
};

// What a Windows ACE type is to this check. Only a plain "allow" (type 0) and the deny types are understood;
// every other type (callback, object, compound, ...) could grant access in a way this doesn't read, so it is
// Unknown and the folder is refused.
enum class AceKind { Allow, Deny, Unknown };
AceKind classifyAceType(unsigned type);

struct SecurityInfo {
    QString ownerSid;
    bool daclPresent = false;      // no DACL at all means everyone has full control
    bool daclProtected = false;    // inheritance from the parent is off
    QVector<AceInfo> aces;
};

// The rights that let someone change a folder or what is in it: write data / add file, append / add
// folder, write extended attributes, delete child, write attributes, delete, change the permissions,
// take ownership, and the generic write and all bits an inheritable entry may hold.
constexpr quint32 kWriteRights = 0x00000002 | 0x00000004 | 0x00000010 | 0x00000040 | 0x00000100 | 0x00010000 | 0x00040000 | 0x00080000
                                 | 0x40000000 | 0x10000000;

// The only accounts that may own the folder or have any of kWriteRights on it.
QStringList trustedSids();   // SYSTEM (S-1-5-18) and Administrators (S-1-5-32-544)

// The SID of Windows' TrustedInstaller account, which owns %ProgramFiles% and what the OS puts there. It is
// trusted only where a check says so (the Program Files search), never for the folders Syntheon makes.
QString trustedInstallerSid();

struct SecurityPolicy {
    bool requireProtected = false;        // the folder was created with inheritance off
    bool trustTrustedInstaller = false;   // Program Files: TrustedInstaller may own and write
    // An inherit-only CREATOR OWNER entry (every Program Files subfolder has one) applies to new files, which are
    // owned by whoever makes them; it gives nobody anything on the folder itself.
    bool ignoreInheritOnlyCreatorOwner = false;
};

// "" if the folder is as it should be, else what is wrong, in a line for the log. `requireProtected`: the
// folder was created with inheritance off (the Syntheon and runtimes folders); the folders below them inherit.
// "Users" for the group SIDs that mean "ordinary people on this PC"; empty for any other.
QString wellKnownSidName(const QString &sid);
QString checkSecurity(const SecurityInfo &info, bool requireProtected);
QString checkSecurity(const SecurityInfo &info, const SecurityPolicy &policy);

// The Windows side, behind an interface so it can be faked.
class SecurityHost
{
public:
    virtual ~SecurityHost() = default;
    // Creates `path` (its parent exists) with the explicit ACL above and the owner Administrators. An
    // existing folder is left as it is: it gets verified, never "fixed" (a folder someone else made first
    // is exactly what the check is for). Returns true if it exists afterwards.
    virtual bool createSecure(const QString &path, QString *error) = 0;
    virtual bool read(const QString &path, SecurityInfo *info, QString *error) = 0;
};

// Tests: use this host for the folder checks even when a `root` is given (nullptr = back to normal).
void setSecurityHostForTest(SecurityHost *host);
SecurityHost *securityHostForTest();

// The real one on Windows; nullptr elsewhere (the app doesn't run as root there, and the folder is the person's own).
SecurityHost *systemSecurityHost();

// Makes `path` and verifies it (created if missing). On failure *error says what to tell the person.
bool ensureSecureFolder(SecurityHost &host, const QString &path, bool requireProtected, QString *error);
// Verifies every folder from `top` down to `leaf` (both included). The first `protectedLevels` of them were created
// with inheritance off (Syntheon, then runtimes) and must still be; the ones below inherit. Returns "" if all are
// fine, else the first thing wrong, with the folder's name; *badFolder (if given) is that folder's path.
QString verifyFolderChain(SecurityHost &host, const QString &top, const QString &leaf, int protectedLevels, QString *badFolder = nullptr);

} // namespace sb::npu
