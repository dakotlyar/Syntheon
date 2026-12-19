// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QMap>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QVector>

#include <functional>

class QQuickWindow;

namespace sb {

class AppRuntime;

// Developer tool, not a feature: SYNTHEON_TOUR=<folder> walks the sections in
// light and dark and saves a PNG of the window for each ("01-run-light.png"),
// then quits. Works on the offscreen platform, so no one has to click through
// the app to see that every screen renders. The sections come from
// SYNTHEON_TOUR_SECTIONS (comma separated, default: all).
//
// SYNTHEON_TOUR_GALLERY=1 instead takes the whole set for the README and the checkpoints: every screen and state
// (the Test page with nothing picked, picked, blocked, the options sheet and the busy dialog; the running, held,
// stopped and finished screens; Results in four shapes and a test page; History, Compare with two and three runs, System,
// Settings, the Welcome window and each dialog) at 760x560, 1100x720 and 1280x800, light and dark, named
// "<scene>-<width>x<height>-<light|dark>.png". All of it is made up: an example PC, example numbers.
class ScreenshotTour : public QObject
{
    Q_OBJECT

public:
    ScreenshotTour(QQuickWindow *window, AppRuntime &runtime, QString folder, QObject *parent = nullptr);
    void start();

private:
    QString m_busyRunUuid;
    void step();
    void seedRuns(int n);
    void seedBatteryRun();
    void stage();  // the per-screenshot hooks: log dialog, scroll, popup
    void openDialog(const QString &name);
    void prepare();
    void useMadeUpPc();
    void gallery();
    void galleryScene();
    void galleryShoot();
    void askBusy(const QString &state);
    QString seedBusyRun();
    QString seedPageRun(const QString &kind, int ageMinutes = 0, bool withEarlier = true, bool oldScoring = false, double scale = 1.0,
                         const QString &npuVendor = {});

    QQuickWindow *m_window;
    AppRuntime &m_runtime;
    QString m_folder;
    QStringList m_sections;
    int m_index = 0;

    // The gallery: a scene is how to get the app into a state, and how to leave it again.
    struct Scene {
        QString name;
        std::function<void()> enter;
        std::function<void()> leave;
        int settleMs = 400;
    };
    QVector<Scene> m_scenes;
    QMap<QString, QString> m_seeded;  // made-up runs by kind
    QPointer<QObject> m_dialog;
    int m_scene = 0, m_size = 0, m_theme = 0;
};

} // namespace sb
