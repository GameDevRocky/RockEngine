#pragma once
#include <QSplashScreen>

// Logo splash shown during initialization and faded out on the Qt event loop.
class StartupSplash : public QSplashScreen {
    Q_OBJECT
public:
    static StartupSplash* Get();

    // Show the splash immediately before MainWindow::PostInit().
    void Begin(const QString& logoPath);

    // Fade out the logo, then reveal the initialized main window.
    void End(QWidget* mainWindow);

private:
    StartupSplash();

    bool m_active = false;
};
