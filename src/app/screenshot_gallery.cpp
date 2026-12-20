// SPDX-License-Identifier: GPL-3.0-or-later
// The gallery mode of the screenshot tour (SYNTHEON_TOUR_GALLERY=1): every screen and state, three window sizes, light and dark.
// A developer tool, built only with the developer hooks. Everything it shows is made up.
#include "app/screenshot_tour.h"

#include "app/app_runtime.h"
#include "app/controllers/app_controller.h"
#include "app/controllers/compare_controller.h"
#include "app/controllers/npu_setup_controller.h"
#include "app/controllers/results_controller.h"
#include "app/controllers/run_controller.h"
#include "app/controllers/settings_controller.h"
#include "app/models/history_model.h"
#include "core/busy_monitor.h"
#include "tests/npu/models/pack_fetcher.h"
#include "tests/common/stub_clock.h"

#include <QCoreApplication>
#include <QDir>
#include <QImage>
#include <QQuickWindow>
#include <QTimer>

namespace sb {

namespace {

constexpr int kSizes[][2] = {{760, 560}, {1100, 720}, {1280, 800}};

} // namespace

void ScreenshotTour::gallery()
{
    useMadeUpPc();
    BatteryInfo b;
    b.present = true;
    b.acOnline = true;
    b.chargePct = 100;
    m_runtime.app().setPowerForTest(b);
    // The runs the scenes show: an older one with another scoring, a stopped one, a Battery one, one closed during its
    // run, and a full one (each is saved without an "earlier" twin so History shows exactly these five).
    m_seeded[QStringLiteral("old")] = seedPageRun(QStringLiteral("full"), 4000, false, true);
    m_seeded[QStringLiteral("closed")] = seedPageRun(QStringLiteral("closed"), 3000, false, false);
    m_seeded[QStringLiteral("battery")] = seedPageRun(QStringLiteral("battery"), 2000, false, false);
    m_seeded[QStringLiteral("partial")] = seedPageRun(QStringLiteral("partial"), 1000, false, false);
    m_seeded[QStringLiteral("prev")] = seedPageRun(QStringLiteral("full"), 6000, false, false, 0.94);  // the run before, a little slower
    m_seeded[QStringLiteral("full")] = seedPageRun(QStringLiteral("full"), 0, false, false);
    m_seeded[QStringLiteral("nothing")] = seedPageRun(QStringLiteral("nothing"), 500, false, false);
    m_runtime.history().reload();

    RunController &run = m_runtime.run();
    AppController &app = m_runtime.app();
    // The made-up PC has a GPU and an NPU, so the Test page offers them (the machine this runs on may have neither).
    // Probing sets availability again when it finishes, so the override is applied again then.
    const auto offerEverything = [&run] {
        for (const char *id : {"gpu", "npu"})
            run.selection().setAvailability(QLatin1String(id), Availability::available());
    };
    offerEverything();
    connect(&run, &RunController::probingChanged, this, offerEverything);
    // The NPU model pack: the real Intel one (what the Download dialog sizes), its state forced for the pictures.
    NpuPackController &npu = run.npuPack();
    npu.setPackForTest(npu::loadPack(*npu::packFor(npu::NpuVendor::Intel), nullptr), npu::NpuVendor::Intel);
    // The NPU runtime setup (Phase 4d §4): made-up runtime pins, the controller put in each state with no installer.
    NpuSetupController &setup = m_runtime.npuSetup();
    static const QVector<npu::RuntimePin> samplePins = NpuSetupController::samplePinsForTest();
    {
        NpuSetupController::Backend b;
        b.pinFor = [](npu::NpuVendor v) -> const npu::RuntimePin * {
            for (const npu::RuntimePin &p : samplePins)
                if (p.vendor == v)
                    return &p;
            return nullptr;
        };
        b.vcMissing = [](const QString &arch) { return arch == QLatin1String("arm64"); };
        setup.setBackendForTest(b);
    }
    // The model scenes show a PC whose runtime is installed (the machine this runs on may not have it).
    const auto npuPicks = [&run, &setup] {
        setup.setScenarioForTest(QStringLiteral("ready"), npu::NpuVendor::Intel, 412);
        run.clearSelection();
        for (const char *id : {"cpu", "ram", "npu"}) run.toggle(QLatin1String(id));
    };
    const auto npuOver = [&run, &npu, &setup] {
        setup.clearScenarioForTest();
        npu.clearStateForTest();
        run.clearSelection();
    };
    const auto setupOn = [&setup](const char *scenario, npu::NpuVendor vendor = npu::NpuVendor::Intel, double doneMb = 412) {
        return [&setup, scenario, vendor, doneMb] { setup.setScenarioForTest(QLatin1String(scenario), vendor, doneMb); };
    };
    const auto setupOver = [&setup, &npu, &run] {
        setup.clearScenarioForTest();
        npu.clearStateForTest();
        run.clearSelection();
    };
    const auto setupPicks = [&run](bool withNpu) {
        run.clearSelection();
        for (const char *id : {"cpu", "ram", "storage", "gpu"}) run.toggle(QLatin1String(id));
        if (withNpu) run.toggle(QStringLiteral("npu"));
    };
    const auto section = [&app](const char *s) { return [&app, s] { app.setSection(QLatin1String(s)); }; };
    const auto openRun = [this](const char *kind, const char *detail = "") {
        return [this, kind, detail] {
            m_runtime.app().setSection(QStringLiteral("results"));
            m_runtime.results().openRun(m_seeded.value(QLatin1String(kind)));
            if (*detail)
                m_runtime.results().showDetail(QLatin1String(detail));
        };
    };
    const auto leaveResults = [this] { m_runtime.results().closeDetail(); };
    const auto none = [] {};
    const auto clearPicks = [&run] { run.clearSelection(); };
    // The busy check on a made-up PC at 31%.
    static double fakeNow = 0;
    const auto busy = [&run](const char *state) {
        return [&run, state] {
            run.setBusySamplerForTest([] { return BusySample{31.0, -1}; }, [] { return fakeNow; });
            run.toggle(QStringLiteral("cpu"));
            run.toggle(QStringLiteral("ram"));
            for (int i = 0; i < 10; ++i) {
                fakeNow += 1;
                run.busyTick();
            }
            run.requestStart();
            const QString s = QLatin1String(state);
            if (s != QLatin1StringView("busy"))
                run.busyWait();
            if (s == QLatin1StringView("gaveup")) {
                for (int i = 0; i < kBusyGiveUpSeconds; ++i) {
                    fakeNow += 1;
                    run.busyTick();
                }
            }
        };
    };
    const auto leaveBusy = [&run, clearPicks] {
        run.busyCancel();
        run.setBusySamplerForTest(nullptr, nullptr);
        clearPicks();
    };
    const auto dialog = [this](const char *name) { return [this, name] { openDialog(QLatin1String(name)); }; };
    const auto closeDialog = [this] {
        if (m_dialog) {
            QMetaObject::invokeMethod(m_dialog, "close");
            m_dialog->deleteLater();
        }
    };

    m_scenes = {
        {QStringLiteral("test-nothing-picked"), [=, &app] { app.setSection(QStringLiteral("run")); clearPicks(); }, none},
        {QStringLiteral("test-picked"), [&run, offerEverything] {
             offerEverything();
             run.clearSelection();
             // The GPU is offered but not picked: the machine this runs on has none, so Start would be blocked by its empty choice.
             for (const char *id : {"cpu", "ram", "storage", "npu"}) run.toggle(QLatin1String(id));
         }, clearPicks},
        // Battery runs alone, and on AC power it can't start: Start is blocked, and the reason is written above the bar.
        {QStringLiteral("test-blocked"), [&run] { run.clearSelection(); run.toggle(QStringLiteral("battery")); }, clearPicks, 900},
        {QStringLiteral("options-sheet"), [&run, this] {
             run.clearSelection();
             for (const char *id : {"cpu", "ram", "storage"}) run.toggle(QLatin1String(id));
             run.setActiveTab(QStringLiteral("storage"));
             if (QObject *button = m_window->findChild<QObject *>(QStringLiteral("optionsButton")))
                 QMetaObject::invokeMethod(button, "clicked");
         }, [this, clearPicks] {
             if (QObject *done = m_window->findChild<QObject *>(QStringLiteral("sheetDone")))
                 QMetaObject::invokeMethod(done, "clicked");
             clearPicks();
         }, 700},
        {QStringLiteral("busy-dialog"), busy("busy"), leaveBusy, 700},
        {QStringLiteral("busy-waiting"), busy("waiting"), leaveBusy, 700},
        {QStringLiteral("busy-gave-up"), busy("gaveup"), leaveBusy, 700},
        // The NPU models (Phase 4d): the ask, the download on the running screen, two failures, the Settings rows.
        {QStringLiteral("npu-ask"), [=, &app, &run] {
             app.setSection(QStringLiteral("run"));
             npuPicks();
             for (const char *id : {"storage"}) run.toggle(QLatin1String(id));
             run.requestStart();
         }, [=, &npu] { npu.answerCancel(); npuOver(); }, 700},
        {QStringLiteral("npu-downloading"), [=, &npu] {
             npuPicks();
             npu.setStateForTest(QStringLiteral("downloading"), 214000000, 16, 18);
         }, [=, &app, &npu] { npuOver(); app.setSection(QStringLiteral("run")); }, 700},
        {QStringLiteral("npu-failed-offline"), [=, &app, &npu] {
             app.setSection(QStringLiteral("run"));
             npuPicks();
             npu.failForTest(npu::FetchError::Offline, QStringLiteral("HostNotFoundError · release-assets.githubusercontent.com"));
         }, [=, &npu] { npu.answerCancel(); npuOver(); }, 700},
        {QStringLiteral("npu-failed-certificate"), [=, &app, &npu] {
             app.setSection(QStringLiteral("run"));
             npuPicks();
             npu.failForTest(npu::FetchError::Certificate, QStringLiteral("SslHandshakeFailedError · github.com"));
         }, [=, &npu] { npu.answerCancel(); npuOver(); }, 700},
        {QStringLiteral("settings-npu"), [=, &app, &npu, &setup] {
             npu.setStateForTest(QStringLiteral("idle"), 0, 0);
             setup.setScenarioForTest(QStringLiteral("ready"), npu::NpuVendor::Intel, 412);
             app.setSection(QStringLiteral("settings"));
         }, [=, &npu] { npuOver(); }, 500},
        {QStringLiteral("settings-npu-locked"), [=, &app, &npu, &setup] {
             npu.setStateForTest(QStringLiteral("idle"), 0, 0);
             npu.setRunning(true);
             setup.setScenarioForTest(QStringLiteral("ready"), npu::NpuVendor::Intel, 412);
             app.setSection(QStringLiteral("settings"));
         }, [=, &npu] { npu.setRunning(false); npuOver(); }, 500},
        // --- the NPU runtime setup (Phase 4d batch 4) ---
        {QStringLiteral("setup-notice"), [=, &app] { app.setSection(QStringLiteral("run")); setupPicks(false); setupOn("missing")(); },
         setupOver, 700},
        {QStringLiteral("setup-notice-picked"), [=, &app, &run] {
             app.setSection(QStringLiteral("run"));
             run.clearSelection();
             for (const char *id : {"cpu", "npu"}) run.toggle(QLatin1String(id));
             setupOn("missing")();
         }, setupOver, 700},
        {QStringLiteral("setup-notice-damaged"), [=, &app] { app.setSection(QStringLiteral("run")); setupPicks(false); setupOn("damaged")(); },
         setupOver, 700},
        {QStringLiteral("setup-card-models-on-start"), [=, &app, &npu] {
             app.setSection(QStringLiteral("run"));
             setupPicks(true);
             setupOn("ready")();
             npu.setStateForTest(QStringLiteral("idle"), 0, 16);
         }, setupOver, 700},
        {QStringLiteral("setup-card-ready"), [=, &app, &npu] {
             app.setSection(QStringLiteral("run"));
             setupPicks(true);
             setupOn("ready")();
             npu.setStateForTest(QStringLiteral("idle"), 0, 0);
         }, setupOver, 700},
        {QStringLiteral("setup-welcome-intel"), [=, this, &app] { app.setSection(QStringLiteral("run")); setupOn("missing")(); openDialog(QStringLiteral("firstrun")); },
         [=, this] { closeDialog(); setupOver(); }, 700},
        {QStringLiteral("setup-welcome-qualcomm"), [=, this, &app] {
             app.setSection(QStringLiteral("run"));
             setupOn("missing", npu::NpuVendor::Qualcomm)();
             openDialog(QStringLiteral("firstrun"));
         }, [=, this] { closeDialog(); setupOver(); }, 700},
        {QStringLiteral("setup-welcome-amd"), [=, this, &app] {
             app.setSection(QStringLiteral("run"));
             setupOn("missing", npu::NpuVendor::Amd)();
             openDialog(QStringLiteral("firstrun"));
         }, [=, this] { closeDialog(); setupOver(); }, 700},
        {QStringLiteral("setup-notice-amd"), [=, &app] { app.setSection(QStringLiteral("run")); setupPicks(false); setupOn("missing", npu::NpuVendor::Amd)(); },
         setupOver, 700},
        {QStringLiteral("setup-dialog-running-amd"), [=, &app] {
             app.setSection(QStringLiteral("run"));
             setupPicks(false);
             setupOn("running", npu::NpuVendor::Amd, 800)();
         }, setupOver, 700},
        {QStringLiteral("setup-dialog-checking-amd"), [=, &app] {
             app.setSection(QStringLiteral("run"));
             setupPicks(false);
             setupOn("checking", npu::NpuVendor::Amd)();
         }, setupOver, 700},
        {QStringLiteral("setup-dialog-running"), [=, &app] { app.setSection(QStringLiteral("run")); setupPicks(false); setupOn("running")(); },
         setupOver, 700},
        {QStringLiteral("setup-dialog-running-qualcomm"), [=, &app] {
             app.setSection(QStringLiteral("run"));
             setupPicks(false);
             setupOn("running", npu::NpuVendor::Qualcomm, 300)();
         }, setupOver, 700},
        {QStringLiteral("setup-dialog-done"), [=, &app] { app.setSection(QStringLiteral("run")); setupPicks(false); setupOn("done")(); },
         setupOver, 700},
        {QStringLiteral("setup-dialog-vc-refused"), [=, &app] {
             app.setSection(QStringLiteral("run"));
             setupPicks(false);
             setupOn("vc-refused", npu::NpuVendor::Qualcomm)();
         }, setupOver, 700},
        {QStringLiteral("setup-dialog-sha-mismatch"), [=, &app] {
             app.setSection(QStringLiteral("run"));
             setupPicks(false);
             setupOn("sha-mismatch", npu::NpuVendor::Qualcomm)();
         }, setupOver, 700},
        {QStringLiteral("setup-dialog-check-failed"), [=, &app] { app.setSection(QStringLiteral("run")); setupPicks(false); setupOn("check-failed")(); },
         setupOver, 700},
        // Running in the background: the Notice has the progress, Start is off and says why.
        {QStringLiteral("setup-background"), [=, &app, &setup] {
             app.setSection(QStringLiteral("run"));
             setupPicks(true);
             setupOn("background")();
             Q_UNUSED(setup);
         }, setupOver, 700},
        {QStringLiteral("setup-settings-runtime"), [=, &app, &npu] {
             npu.setStateForTest(QStringLiteral("idle"), 0, 0);
             setupOn("ready")();
             app.setSection(QStringLiteral("settings"));
         }, setupOver, 600},
        // Remove asks first (Settings, NPU rows).
        {QStringLiteral("setup-remove-confirm-runtime"), [=, this, &app, &npu] {
             npu.setStateForTest(QStringLiteral("idle"), 0, 0);
             setupOn("ready")();
             app.setSection(QStringLiteral("settings"));
             openDialog(QStringLiteral("removeruntime"));
         }, [=, this] { closeDialog(); setupOver(); }, 700},
        {QStringLiteral("setup-remove-confirm-models"), [=, this, &app, &npu] {
             npu.setStateForTest(QStringLiteral("idle"), 0, 0);
             setupOn("ready")();
             app.setSection(QStringLiteral("settings"));
             openDialog(QStringLiteral("removemodels"));
         }, [=, this] { closeDialog(); setupOver(); }, 700},
        {QStringLiteral("setup-settings-runtime-missing"), [=, &app, &npu] {
             npu.setStateForTest(QStringLiteral("idle"), 0, 16);
             setupOn("missing")();
             app.setSection(QStringLiteral("settings"));
         }, setupOver, 600},
        {QStringLiteral("setup-settings-runtime-unsafe"), [=, &app, &npu] {
             npu.setStateForTest(QStringLiteral("idle"), 0, 16);
             setupOn("unsafe")();
             app.setSection(QStringLiteral("settings"));
         }, setupOver, 600},
        {QStringLiteral("setup-settings-runtime-locked"), [=, &app, &npu] {
             npu.setStateForTest(QStringLiteral("idle"), 0, 0);
             setupOn("background")();
             app.setSection(QStringLiteral("settings"));
         }, setupOver, 600},
        {QStringLiteral("setup-linux-driver"), [=, &app, &setup] {
             app.setSection(QStringLiteral("run"));
             setupPicks(false);
             setupOn("driver")();
             setup.showHostHelp();
         }, [=, &setup] { setup.closeHostDialog(); setupOver(); }, 700},
        {QStringLiteral("setup-linux-access"), [=, &app, &setup] {
             app.setSection(QStringLiteral("run"));
             setupPicks(false);
             setupOn("access")();
             setup.showHostHelp();
         }, [=, &setup] { setup.closeHostDialog(); setupOver(); }, 700},
        {QStringLiteral("welcome"), dialog("firstrun"), closeDialog, 600},
        {QStringLiteral("results"), openRun("full"), leaveResults},
        {QStringLiteral("results-partial"), openRun("partial"), leaveResults},
        {QStringLiteral("results-nothing-scored"), openRun("nothing"), leaveResults},
        {QStringLiteral("results-battery"), openRun("battery"), leaveResults},
        {QStringLiteral("results-cpu"), openRun("full", "cpu"), leaveResults},
        {QStringLiteral("results-storage"), openRun("full", "storage"), leaveResults},
        {QStringLiteral("history"), section("history"), none},
        {QStringLiteral("compare-two"), [this] {
             m_runtime.compare().setRuns({m_seeded.value(QStringLiteral("full")), m_seeded.value(QStringLiteral("prev"))});
             m_runtime.app().setSection(QStringLiteral("compare"));
         }, none},
        {QStringLiteral("compare-three"), [this] {
             m_runtime.compare().setRuns({m_seeded.value(QStringLiteral("full")), m_seeded.value(QStringLiteral("partial")), m_seeded.value(QStringLiteral("prev"))});
             m_runtime.app().setSection(QStringLiteral("compare"));
         }, none},
        // The NPU result page of test version 2 (Phase 4d §15): the request for the top speed and the CPU use; Qualcomm's LLM
        // rate says "decode only". Seeded here, after History and Compare, so they keep their five runs.
        {QStringLiteral("results-npu-intel"), [=, this] {
             m_seeded[QStringLiteral("npu-intel")] = seedPageRun(QStringLiteral("full"), 0, false, false, 1.0, QStringLiteral("intel"));
             openRun("npu-intel", "npu")();
         }, leaveResults, 600},
        {QStringLiteral("results-npu-qualcomm"), [=, this] {
             m_seeded[QStringLiteral("npu-qualcomm")] = seedPageRun(QStringLiteral("full"), 0, false, false, 1.0, QStringLiteral("qualcomm"));
             openRun("npu-qualcomm", "npu")();
         }, leaveResults, 600},
        {QStringLiteral("results-npu-amd"), [=, this] {
             m_seeded[QStringLiteral("npu-amd")] = seedPageRun(QStringLiteral("full"), 0, false, false, 1.0, QStringLiteral("amd"));
             openRun("npu-amd", "npu")();
         }, leaveResults, 600},
        {QStringLiteral("system"), section("system"), none},
        {QStringLiteral("settings"), section("settings"), none},
        {QStringLiteral("dialog-administrator-approval"), [=, &app] { app.setSection(QStringLiteral("run")); dialog("authwaiting")(); }, closeDialog, 600},
        {QStringLiteral("dialog-administrator-refused"), dialog("auth"), closeDialog, 600},
        {QStringLiteral("dialog-already-open"), dialog("inuse"), closeDialog, 600},
        {QStringLiteral("dialog-run-cut-short"), dialog("recovery"), closeDialog, 600},
        {QStringLiteral("dialog-saved-runs-unavailable"), dialog("storage"), closeDialog, 600},
        {QStringLiteral("dialog-saved-runs-newer"), dialog("newer"), closeDialog, 600},
        {QStringLiteral("dialog-licenses"), dialog("licenses"), closeDialog, 600},
        // The running screen: a stub test at real speed, then held (the GPU's own window), then stopped, then a quick one to the end.
        // The real CPU test, shortened (its numbers mean nothing then), long enough to have drawn the clock chart.
        {QStringLiteral("running"), [&run] {
             tests::setStubTimeScale(0.12);
             run.clearSelection();
             run.toggle(QStringLiteral("cpu"));
             run.start();
         }, [&run] { run.stop(); }, 14000},
        {QStringLiteral("running-held"), [&run] {
             // The CPU run above is still stopping: start the next one a moment later.
             QTimer::singleShot(2500, &run, [&run] {
                 tests::setStubTimeScale(1.0);
                 run.clearSelection();
                 run.toggle(QStringLiteral("ai"));
                 run.start();
                 QTimer::singleShot(700, &run, [&run] {
                     ProgressUpdate u;
                     u.index = 0;
                     u.testId = QStringLiteral("ai");
                     u.fraction = 0.3;
                     u.stage = QStringLiteral("Running in its own window");
                     u.part = QStringLiteral("Shading · Vulkan");
                     emit run.orchestrator().interfaceHold(0, true);
                     emit run.orchestrator().progress(u);
                 });
             });
         }, [&run] { emit run.orchestrator().interfaceHold(0, false); }, 5000},
        {QStringLiteral("stopped"), [&run] { run.stop(); }, none, 3500},
        {QStringLiteral("finished"), [&run] {
             tests::setStubTimeScale(0.02);
             run.clearSelection();
             run.toggle(QStringLiteral("ai"));
             run.start();
         }, none, 4000},
    };
    // SYNTHEON_TOUR_SCENES=npu-,settings-npu: only the scenes whose names start with one of these.
    if (const QStringList only = qEnvironmentVariable("SYNTHEON_TOUR_SCENES").split(QLatin1Char(','), Qt::SkipEmptyParts); !only.isEmpty()) {
        QList<Scene> kept;
        for (const Scene &scene : std::as_const(m_scenes))
            for (const QString &prefix : only)
                if (scene.name.startsWith(prefix)) {
                    kept.append(scene);
                    break;
                }
        m_scenes = kept;
    }
    m_scene = 0;
    m_size = 0;
    m_theme = 0;
    QDir().mkpath(m_folder);
    QTimer::singleShot(800, this, &ScreenshotTour::galleryScene);
}

// Enters the scene, lets it settle, then takes it at every size and theme.
void ScreenshotTour::galleryScene()
{
    if (m_scene >= m_scenes.size()) {
        QCoreApplication::quit();
        return;
    }
    const Scene &scene = m_scenes[m_scene];
    m_size = 0;
    m_theme = 0;
    if (scene.enter)
        scene.enter();
    QTimer::singleShot(scene.settleMs, this, &ScreenshotTour::galleryShoot);
}

void ScreenshotTour::galleryShoot()
{
    const int w = kSizes[m_size][0], h = kSizes[m_size][1];
    const bool dark = m_theme == 1;
    if (m_window->width() != w || m_window->height() != h)
        m_window->resize(w, h);
    m_runtime.settings().setTheme(dark ? QStringLiteral("dark") : QStringLiteral("light"));
    QTimer::singleShot(m_window->width() != w || m_window->height() != h ? 450 : 250, this, [this, w, h, dark] {
        const QImage image = m_window->grabWindow();
        const QString name = QStringLiteral("%1-%2x%3-%4.png").arg(m_scenes[m_scene].name).arg(w).arg(h).arg(dark ? QStringLiteral("dark") : QStringLiteral("light"));
        image.save(QDir(m_folder).filePath(name));
        if (++m_theme > 1) {
            m_theme = 0;
            if (++m_size >= 3) {
                if (m_scenes[m_scene].leave)
                    m_scenes[m_scene].leave();
                ++m_scene;
                QTimer::singleShot(250, this, &ScreenshotTour::galleryScene);
                return;
            }
        }
        galleryShoot();
    });
}

} // namespace sb
