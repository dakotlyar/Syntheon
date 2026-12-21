// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/app_runtime.h"
#include "app/cli/cli_args.h"
#include "app/cli/cli_runner.h"
#include "app/fonts.h"
#include "app/process_hardening.h"
#ifdef Q_OS_LINUX
#include "app/self_check.h"
#endif
#ifdef SYNTHEON_DEV_HOOKS
#include "app/screenshot_tour.h"
#endif

#include <QGuiApplication>
#include <QNetworkProxyFactory>
#include <QQmlApplicationEngine>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QtQml>

#include "syntheon_version.h"

#include <cstdio>
#include <cstring>
#include <memory>
#include <optional>
#include <vector>

#ifdef Q_OS_LINUX
#include <unistd.h>
#endif
#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>
#endif

namespace {

std::optional<QStringList> commandLineArguments(int argc, char *argv[])
{
    QStringList args;
#ifdef Q_OS_WIN
    Q_UNUSED(argc)
    Q_UNUSED(argv)
    // The windowed Qt entry point supplies narrow argv; the CRT need not
    // initialise __wargv. Parse the OS command line directly to keep Unicode paths.
    int count = 0;
    wchar_t **wideArgs = CommandLineToArgvW(GetCommandLineW(), &count);
    if (!wideArgs)
        return std::nullopt;
    for (int i = 1; i < count; ++i)
        args << QString::fromWCharArray(wideArgs[i]);
    LocalFree(wideArgs);
#else
    for (int i = 1; i < argc; ++i)
        args << QString::fromLocal8Bit(argv[i]);
#endif
    return args;
}

#ifdef Q_OS_WIN
// A command-line run from a terminal: this is a windowed exe, so it has no console
// of its own. If the standard handles aren't already usable (Benchy hands in pipes,
// which are), join the console of whoever started us. A console is never created,
// and no crash or missing-file dialog may hang an unattended run.
void prepareWindowsCli()
{
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    const HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    const HANDLE err = GetStdHandle(STD_ERROR_HANDLE);
    const bool usable = out && out != INVALID_HANDLE_VALUE && err && err != INVALID_HANDLE_VALUE;
    if (usable)
        return;
    if (AttachConsole(ATTACH_PARENT_PROCESS)) {
        FILE *f = nullptr;
        if (!out || out == INVALID_HANDLE_VALUE)
            freopen_s(&f, "CONOUT$", "w", stdout);
        if (!err || err == INVALID_HANDLE_VALUE)
            freopen_s(&f, "CONOUT$", "w", stderr);
    }
}
#endif

} // namespace

int main(int argc, char *argv[])
{
#ifdef Q_OS_LINUX
    // `Syntheon --syntheon-selfcheck`: read-only, unprivileged, prints PASS/FAIL.
    // (Ahead of everything else, so it works as any user and without a display.)
    if (argc > 1 && std::strcmp(argv[1], "--syntheon-selfcheck") == 0)
        return sb::runSelfCheck(argc, argv);
#endif
    // Any argument at all means a command-line invocation: strictly parsed, and
    // anything unknown is an error (exit 2), so a mis-typed or mis-quoted call never
    // starts a window or runs something else. This is before anything touches data
    // or loads a plugin, so --help and --version touch nothing.
    const auto cliArgs = commandLineArguments(argc, argv);
    if (!cliArgs) {
#ifdef Q_OS_WIN
        prepareWindowsCli();
#endif
        std::fputs("Syntheon: could not read the command line.\n", stderr);
        return sb::cli::kError;
    }
    const bool cliMode = !cliArgs->isEmpty();
    sb::cli::ParseResult parsed;
    if (cliMode) {
#ifdef Q_OS_WIN
        prepareWindowsCli();
#endif
        parsed = sb::cli::parse(*cliArgs);
        if (!parsed.ok()) {
            std::fputs(qPrintable(QStringLiteral("Syntheon: ") + parsed.error + QStringLiteral("\nTry --help.\n")), stderr);
            return sb::cli::kBadArguments;
        }
        if (parsed.args.help) {
            std::fputs(qPrintable(sb::cli::helpText()), stdout);
            return sb::cli::kOk;
        }
        if (parsed.args.version) {
            std::fputs(qPrintable(sb::cli::versionText()), stdout);
            return sb::cli::kOk;
        }
    }
#ifndef SYNTHEON_DEV_HOOKS
    // Syntheon runs elevated: first of all, before Qt (or anything else) loads a
    // library, restrict where DLLs come from (Windows). The exe's own
    // /DEPENDENTLOADFLAG covers the libraries that load before main().
    // PACKAGED builds only: they have every DLL and plugin beside the exe
    // (windeployqt). A development build finds Qt through PATH and its prefix,
    // which these restrictions would break (and a missing DLL at load time makes
    // Windows show a modal dialog, hanging an unattended run).
    sb::hardenDllSearch();
    // A packaged build takes its plugins and QML only from its own folders, never
    // from environment variables a caller set. (A development build keeps them:
    // it runs from a Qt prefix and tests rely on that.)
    sb::scrubQtEnvironment();
    {
        const QString exeDir = sb::executableFolder();
#ifdef Q_OS_WIN
        sb::pinLibraryPaths({exeDir});               // windeployqt layout: plugins next to the exe
#else
        sb::pinLibraryPaths({exeDir + QStringLiteral("/../plugins")});  // the AppDir's usr/plugins (also in qt.conf)
#endif
    }
#endif

#ifdef Q_OS_LINUX
    // P25: never run the GUI as root. A root GUI breaks on Wayland and leaves
    // root-owned history; Syntheon asks for administrator access itself.
    if (geteuid() == 0) {
        if (cliMode) {
            // Before the settings or the history are touched: -l included.
            std::fputs("Syntheon must not be run as root (for example with sudo). Run it as your normal user;\n"
                       "the command line never asks for administrator access (memory module details are skipped).\n",
                       stderr);
            return sb::cli::kRoot;
        }
        std::fputs("Syntheon must not be run as root (for example with sudo). Start it as your normal user;\n"
                   "it asks for administrator access itself when it starts.\n",
                   stderr);
        return 1;
    }
#endif

    // Qt gets a freshly built argv, never the caller's: Qt reads switches such as
    // -platformpluginpath from it, which would load a plugin from any folder into
    // an elevated process. The one thing added is the platform, and only for a
    // command-line run with no display (never through the environment, so the
    // GPU worker and other children don't inherit it).
    bool noDisplay = false;
#ifdef Q_OS_LINUX
    noDisplay = cliMode
                && ((qEnvironmentVariableIsEmpty("DISPLAY") && qEnvironmentVariableIsEmpty("WAYLAND_DISPLAY"))
                    || qgetenv("QT_QPA_PLATFORM").startsWith("offscreen"));
#endif
    static char platformSwitch[] = "-platform";
    static char platformName[] = "offscreen";
    std::vector<char *> qtArgv{argv[0]};
    if (noDisplay) {
        qtArgv.push_back(platformSwitch);
        qtArgv.push_back(platformName);
    }
    int qtArgc = int(qtArgv.size());
    qtArgv.push_back(nullptr);
    QGuiApplication app(qtArgc, qtArgv.data());
    QGuiApplication::setApplicationName(QStringLiteral("Syntheon"));
    QGuiApplication::setApplicationDisplayName(QStringLiteral("Syntheon"));
    // Matches the .desktop file, so Wayland compositors show the right icon.
    QGuiApplication::setDesktopFileName(QStringLiteral("io.github.dakotlyar.Syntheon"));
    QGuiApplication::setApplicationVersion(QStringLiteral(SYNTHEON_DISPLAY_VERSION));

    // The NPU pack download follows the system's proxy settings (Phase 4d §3.3).
    QNetworkProxyFactory::setUseSystemConfiguration(true);

    // No window, no fonts, no QML engine, no history claim through the socket.
    if (cliMode)
        return sb::cli::run(parsed.args, noDisplay);

    sb::loadBundledFonts();
    // P15: Qt Quick Controls Basic, re-skinned in QML.
    QQuickStyle::setStyle(QStringLiteral("Basic"));

    sb::AppRuntime runtime(sb::AppRuntime::optionsFromEnvironment());
    // One Syntheon per history: a second launch asks the first to come to the
    // front and leaves quietly (exit code 0). This is before the window and
    // before the administrator prompt.
    if (!runtime.claimInstance())
        return runtime.redirectedToRunningInstance() ? 0 : 1;
    QObject::connect(&runtime.app(), &sb::AppController::quitRequested, &app, &QCoreApplication::quit);
    runtime.registerQml();

    QQmlApplicationEngine engine;
    QObject::connect(
        &engine, &QQmlApplicationEngine::objectCreationFailed, &app,
        [] { QCoreApplication::exit(1); }, Qt::QueuedConnection);
    engine.loadFromModule("Syntheon", "Main");
    runtime.start();

    // A second launch asks us to come to the front. Wayland may refuse to
    // raise a window it didn't focus itself; alert() (attention request) is the
    // portable fallback, so both are done.
    QObject::connect(&runtime.instance(), &sb::SingleInstance::focusRequested, &app, [&engine](const QString &) {
        if (engine.rootObjects().isEmpty())
            return;
        auto *w = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        if (!w)
            return;
        if (w->windowStates() & Qt::WindowMinimized)
            w->showNormal();
        else
            w->show();
        w->raise();
        w->requestActivate();
        w->alert(0);
    });

#ifdef SYNTHEON_DEV_HOOKS
    // Developer tool: SYNTHEON_TOUR=<folder> saves a screenshot of every screen.
    const QString tourFolder = qEnvironmentVariable("SYNTHEON_TOUR");
    std::unique_ptr<sb::ScreenshotTour> tour;
    if (!tourFolder.isEmpty() && !engine.rootObjects().isEmpty()) {
        tour = std::make_unique<sb::ScreenshotTour>(qobject_cast<QQuickWindow *>(engine.rootObjects().first()), runtime,
                                                    tourFolder);
        tour->start();
    }
#endif

    return QGuiApplication::exec();
}
