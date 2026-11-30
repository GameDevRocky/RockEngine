#pragma once
#include <QSplashScreen>
#include <chrono>

// A static splash shown while the editor initializes, before the event loop runs.
class StartupSplash : public QSplashScreen {
    Q_OBJECT
public:
    static StartupSplash* Get();

    // Show the splash immediately before MainWindow::PostInit().
    void Begin();

    // Close when the main window is exposed. Safe if Begin() never ran.
    void End(QWidget* mainWindow);

private:
    StartupSplash();

    // Minimum time the splash stays up, so a fast boot doesn't reduce it to a
    // flicker. Costs up to this much startup time on a machine that loads
    // quicker than this; set to 0 to disable.
    static constexpr int kMinVisibleMs = 700;

    bool m_active = false;
    std::chrono::steady_clock::time_point m_shownAt{};
};
