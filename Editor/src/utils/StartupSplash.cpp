#include "utils/StartupSplash.hpp"

#include <QApplication>
#include <QPointer>
#include <QPropertyAnimation>
#include <QPixmap>
#include <QCursor>
#include <QGuiApplication>
#include <QScreen>
#include <QDebug>

StartupSplash* StartupSplash::Get() {
    static StartupSplash* instance = new StartupSplash();
    return instance;
}

StartupSplash::StartupSplash()
    : QSplashScreen(QPixmap(), Qt::WindowStaysOnTopHint)
{
    setAttribute(Qt::WA_TransparentForMouseEvents);
}

void StartupSplash::Begin(const QString& logoPath) {
    if (m_active) return;
    const QPixmap logo(logoPath);
    if (logo.isNull()) {
        qWarning() << "Unable to load startup logo:" << logoPath;
        return;
    }

    m_active = true;
    setWindowOpacity(1.0);
    QScreen* target = QGuiApplication::screenAt(QCursor::pos());
    if (!target) target = QGuiApplication::primaryScreen();
    const QSize bounds = target ? target->availableGeometry().size() * 0.8 : QSize(500, 500);
    setPixmap(logo.size().boundedTo(bounds) == logo.size()
        ? logo : logo.scaled(bounds, Qt::KeepAspectRatio, Qt::SmoothTransformation));

    // Place it on the screen the user is actually looking at.
    //
    // QSplashScreen centers on QGuiApplication::primaryScreen() by default, and
    // on a multi-monitor setup that is whichever display Windows calls primary
    // -- not necessarily the one in front of the user. On this machine it landed
    // on the secondary panel, so the splash worked perfectly and was invisible.
    // The cursor is the best available proxy for attention at a point in startup
    // where no window of ours exists yet to inherit a screen from.
    if (target) {
        const QRect avail = target->availableGeometry();
        move(avail.center() - QPoint(width() / 2, height() / 2));
    }

    show();
    raise();

    // One processEvents, here and ONLY here. show() posts the events that get
    // the window mapped and first painted by the platform, and with no event
    // loop running yet nothing would ever deliver them -- the splash would exist
    // and never appear. This is the documented Qt splash pattern.
    //
    // Safe at this point precisely because it is before MainWindow::PostInit:
    // no GL widget has been realized, so there is no initializeGL for a
    // re-entrant paint to land in.
    QApplication::processEvents();
    repaint();
}

void StartupSplash::End(QWidget* mainWindow) {
    if (!m_active) return;

    auto* fade = new QPropertyAnimation(this, "windowOpacity", this);
    fade->setDuration(400);
    fade->setStartValue(1.0);
    fade->setEndValue(0.0);
    fade->setEasingCurve(QEasingCurve::InOutQuad);
    connect(fade, &QPropertyAnimation::finished, this,
            [this, window = QPointer<QWidget>(mainWindow)] {
        m_active = false;
        hide();
        if (window) {
            window->setWindowOpacity(1.0);
            window->activateWindow();
        }
    });
    fade->start(QAbstractAnimation::DeleteWhenStopped);
}
