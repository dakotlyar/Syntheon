// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The AMD NPU's power mode (Phase 4e §5). Out of the box the driver runs the NPU in "Default", which is well under the chip's
// best (spike: LLM +34%, INT8 CNN +24% in turbo). So before the first measured window the app asks for "turbo" with
// `xrt-smi configure --pmode turbo`, and puts the original mode back when the test ends, on every way it can end.
//
//  - Who: the app (the elevated parent), not the worker, so a worker crash can't skip the restore.
//  - How: %SystemRoot%\System32\AMD\xrt-smi.exe by absolute path (an administrator-only folder), fixed arguments, 10 s limit.
//    `examine --report platform` reads the mode ("Power Mode : X"), `configure --pmode <mode>` sets it, and it is read back.
//  - Crash safety: before changing anything a marker file {original mode, time} is written into an administrator-only folder
//    (%ProgramData%\Syntheon\npu-state\amd-pmode.json). It is deleted after the restore. At app start, if it is there, the
//    recorded mode is put back first (restoreLeftoverAmdPowerMode). If Syntheon is never opened again, the NPU stays in turbo,
//    which costs only power.
//  - If the mode can't be read or set, the NPU test is N/A: it is never a slower run.
//
// Qt only. The command is run through a CommandRunner so every test fakes it: no test ever runs the real xrt-smi.

#include "tests/npu/runtime/runtime_security.h"

#include <QProcess>
#include <QString>
#include <QStringList>

#include <functional>

namespace sb::npu {

struct CommandResult {
    bool started = false;     // the program ran (false: it wasn't found or couldn't start)
    bool timedOut = false;    // killed after the time limit
    int exitCode = -1;
    QString output;           // stdout and stderr together
};
using CommandRunner = std::function<CommandResult(const QString &program, const QStringList &arguments, int timeoutMs)>;

// How the real tool is started, apart from starting it (so a test can see it without running anything): the program and arguments as
// given, the same allow-listed environment the NPU worker gets (no PATH of ours, no QT_* variables, nothing a user's own programs set up
// for a library search), and the tool's own folder (<System32>\AMD) as the working directory, so nothing is looked for in whatever folder
// Syntheon was started from.
void configureToolProcess(QProcess &process, const QString &program, const QStringList &arguments);

// The real one: no shell, configureToolProcess()'s setup, the process killed at the limit.
CommandRunner realCommandRunner();

// <System32>/AMD/xrt-smi.exe on Windows ("" elsewhere). `root` (tests) replaces the Windows folder.
QString amdXrtSmiPath(const QString &root = {});
// <syntheonBase>/npu-state/amd-pmode.json
QString amdPowerMarkerPath(const QString &root = {});

// The mode in `xrt-smi examine --report platform`'s text ("Default", "Turbo"): the first "Power Mode : <word>" line, ANSI colour
// codes ignored. "" if there is no such line.
QString parsePowerMode(const QString &examineOutput);
// Only these are ever put on a command line.
bool isKnownPowerMode(const QString &mode);

class AmdPowerMode
{
public:
    // `host` makes the marker's folder administrator-only (null: no permission model, tests and Linux).
    AmdPowerMode(CommandRunner run, QString xrtSmi, QString markerPath, SecurityHost *host = nullptr);
    ~AmdPowerMode();   // restores

    // Reads the current mode, writes the marker, sets turbo and reads it back. False and *error (one sentence) if any step failed;
    // the mode is then put back as far as it can be. `detail` (if given) gets what the tool said, for the log.
    bool requestTurbo(QString *error, QString *detail = nullptr);
    // Puts the recorded mode back and deletes the marker. Safe to call again and when nothing was changed. False if the original
    // couldn't be put back (the marker stays, so the next launch tries again).
    bool restore();
    bool turboOn() const { return m_changed; }
    QString originalMode() const { return m_original; }

private:
    CommandRunner m_run;
    QString m_xrt, m_marker;
    SecurityHost *m_host;
    QString m_original;
    bool m_changed = false;
};

// At app start: if the marker is there, put its mode back and delete it. Returns "" when there was nothing to do or it worked, else
// the sentence for the log. `host` as above. Never run a test before this.
QString restoreLeftoverAmdPowerMode(const CommandRunner &run, const QString &xrtSmi, const QString &markerPath);

} // namespace sb::npu
