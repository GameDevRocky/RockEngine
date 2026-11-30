#include "utils/StartupSplash.hpp"

#include <QApplication>
#include <QFont>
#include <QPainter>
#include <QPixmap>
#include <QCursor>
#include <QGuiApplication>
#include <QScreen>
#include <thread>

namespace {

constexpr int kW = 460;
constexpr int kH = 260;

// Build the splash without relying on the asset system, which starts later.
QPixmap MakeSplashPixmap() {
    QPixmap px(kW, kH);
    px.fill(QColor(27, 27, 30));

    QPainter p(&px);
    p.setRenderHint(QPainter::Antialiasing);

    p.setPen(QPen(QColor(74, 74, 80), 1));
    p.drawRect(0, 0, kW - 1, kH - 1);

    QFont title = p.font();
    title.setPointSize(26);
    title.setBold(true);
    p.setFont(title);
    p.setPen(QColor(235, 235, 235));
    p.drawText(QRect(32, 60, kW - 64, 44), Qt::AlignLeft | Qt::AlignVCenter, "RockEngine");

    QFont sub = p.font();
    sub.setPointSize(9);
    sub.setBold(false);
    p.setFont(sub);
    p.setPen(QColor(120, 120, 125));
    p.drawText(QRect(32, 104, kW - 64, 20), Qt::AlignLeft | Qt::AlignVCenter, "Editor");
    p.drawText(QRect(32, kH - 54, kW - 64, 20), Qt::AlignLeft | Qt::AlignVCenter, "Starting up");

    return px;
}

} // namespace

StartupSplash* StartupSplash::Get() {
    static StartupSplash* instance = new StartupSplash();
    return instance;
}

StartupSplash::StartupSplash()
    : QSplashScreen(MakeSplashPixmap(), Qt::WindowStaysOnTopHint)
{
}

void StartupSplash::Begin() {
    if (m_active) return;
    m_active = true;
    m_shownAt = std::chrono::steady_clock::now();

    // Place it on the screen the user is actually looking at.
    //
    // QSplashScreen centers on QGuiApplication::primaryScreen() by default, and
    // on a multi-monitor setup that is whichever display Windows calls primary
    // -- not necessarily the one in front of the user. On this machine it landed
    // on the secondary panel, so the splash worked perfectly and was invisible.
    // The cursor is the best available proxy for attention at a point in startup
    // where no window of ours exists yet to inherit a screen from.
    if (QScreen* target = QGuiApplication::screenAt(QCursor::pos())
                            ? QGuiApplication::screenAt(QCursor::pos())
                            : QGuiApplication::primaryScreen()) {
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
    m_active = false;

    // Hold briefly if the load was faster than the eye. Parallelising the
    // texture decode made the boot quick enough that the splash could otherwise
    // appear and vanish inside a couple of frames, which reads as a flicker
    // rather than as a splash screen.
    //
    // This is a real cost -- it delays startup by up to kMinVisibleMs on a fast
    // machine, in exchange for the screen being seen at all. Set kMinVisibleMs
    // to 0 if you would rather have the milliseconds back.
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - m_shownAt).count();
    if (elapsed < kMinVisibleMs) {
        // A sleep, not a nested event loop: nothing may run between here and the
        // editor appearing, and a spinning loop would let a stray paint or input
        // reach half-initialized widgets.
        std::this_thread::sleep_for(std::chrono::milliseconds(kMinVisibleMs - elapsed));
    }

    if (mainWindow) finish(mainWindow);   // waits for the editor to be exposed
    else            close();
}
