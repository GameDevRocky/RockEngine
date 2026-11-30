#include <pybind11/pybind11.h>
#include <pybind11/gil.h>
#include <pybind11/embed.h> 
#include "dock-widgets/RuntimeBar.hpp"
#include "dock-widgets/BackgroundTasksDock.hpp"
#include <QGridLayout>
#include <QHBoxLayout>
#include <QPushButton>
#include <QSizePolicy>
#include "Engine.hpp"
#include "dock-widgets/MainWindowGui.hpp"
#include "dock-widgets/GameViewGui.hpp"
#include "engine/utils/EngineUtils.hpp"
#include "engine/jobs/JobSystem.hpp"

#include <algorithm>
#include <utility>

using namespace EngineUtils;


namespace py = pybind11;

namespace {

class RuntimeBarLayout final : public QGridLayout {
public:
    RuntimeBarLayout(QWidget* bar, QWidget* left, QWidget* controls, QWidget* right)
        : QGridLayout(bar), left(left), right(right) {
        setContentsMargins(0, 0, 0, 0);
        setHorizontalSpacing(4);
        // Ignore the side widgets' individual width hints so both columns get equal space.
        left->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        right->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        setColumnStretch(0, 1);
        setColumnStretch(2, 1);
        addWidget(left, 0, 0);
        addWidget(controls, 0, 1, Qt::AlignCenter);
        addWidget(right, 0, 2);
    }

    QSize minimumSize() const override {
        auto size = QGridLayout::minimumSize();
        // Reserve enough space on both sides for the wider section, even at minimum width.
        size.rwidth() += 2 * std::max(left->minimumSizeHint().width(), right->minimumSizeHint().width());
        return size;
    }

    QSize sizeHint() const override {
        auto size = QGridLayout::sizeHint();
        size.rwidth() += 2 * std::max(left->sizeHint().width(), right->sizeHint().width());
        return size.expandedTo(minimumSize());
    }

private:
    QWidget* left;
    QWidget* right;
};

// Shared by toolbar clicks and MCP requests, all on the editor main thread.
// Jobs don't capture the toolbar, so they don't depend on the widget lifetime.
bool playModeTransitionInFlight = false;

bool RequestPlayMode(bool entering) {
    auto* engine = Engine::Get();
    auto* expectedWorld = entering ? engine->GetEditorContainer() : engine->GetRuntimeContainer();
    if (playModeTransitionInFlight || !expectedWorld || engine->GetActiveContainer() != expectedWorld)
        return false;

    JobDesc desc;
    desc.title = entering ? "Entering play mode" : "Exiting play mode";
    desc.mainStep = [entering](JobProgressSink& sink) {
        sink.Report(-1.0f, entering ? "Copying world" : "Tearing down runtime world");
        if (entering)
            Engine::Get()->EnterPlayMode();
        else
            Engine::Get()->ExitPlayMode();
        return false;
    };
    desc.onFinished = [](bool, const std::string&) {
        playModeTransitionInFlight = false;
    };

    playModeTransitionInFlight = JobSystem::Get().Submit(std::move(desc)) != 0;
    return playModeTransitionInFlight;
}

} // namespace

bool RuntimeBar::RequestEnterPlayMode() {
    return RequestPlayMode(true);
}

bool RuntimeBar::RequestExitPlayMode() {
    return RequestPlayMode(false);
}

bool RuntimeBar::IsTransitioningPlayMode() {
    return playModeTransitionInFlight;
}

void RuntimeBar::Init() {
    setObjectName("RuntimeBar");
    setContentsMargins(0, 1, 0, 1);
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);

    auto* left = new QWidget(this);
    auto* controls = new QWidget(this);
    auto* right = new QWidget(this);
    const auto createSection = [](QWidget* parent, int spacing, Qt::Alignment alignment) {
        auto* section = new QHBoxLayout(parent);
        section->setContentsMargins(0, 0, 0, 0);
        section->setSpacing(spacing);
        section->setAlignment(alignment);
        return section;
    };
    createSection(left, 4, Qt::AlignLeft);
    auto* controlsLayout = createSection(controls, 2, Qt::AlignCenter);
    auto* rightLayout = createSection(right, 4, Qt::AlignRight);
    new RuntimeBarLayout(this, left, controls, right);
    
    playIcon = new QIcon(GetAssetPath("Domain/lib/assets/icons/play_icon.png").c_str());
    stopIcon = new QIcon(GetAssetPath("Domain/lib/assets/icons/stop_icon.png").c_str());
    runtimeButton = new QPushButton("", this);
    runtimeButton->setIcon(*playIcon);
    connect(runtimeButton, &QPushButton::clicked, [this]() {
        // No py::gil_scoped_acquire here any more. It used to wrap the whole
        // handler, but the transition is now deferred to a job, so the scope
        // would close before any Python ran -- leaving a lock that looked
        // load-bearing and wasn't. The code that actually needs the GIL
        // (ScriptComponent::InstantiateScript) takes it itself.
        auto* container = Engine::Get()->GetActiveContainer();
        if (!container) return;

        // Both requests are no-ops while a transition is already in flight, so
        // a double-click can't deep-copy the world twice.
        if (container->GetMode() == Container::Mode::Editor)
            RequestEnterPlayMode();
        else if (container->GetMode() == Container::Mode::Runtime)
            RequestExitPlayMode();
    });

    // The button now follows the engine rather than the click: the transition
    // happens a frame or two after the press, so flipping the icon inline would
    // show "stop" during a period when the game hasn't started yet.
    Engine::Get()->Subscribe([this]() {
        runtimeButton->setIcon(*stopIcon);
        // Bring the Game viewport to the front (raise() surfaces it whether
        // it's tabbed behind the Scene view or floating in its own window).
        MainWindow::Get()->gameviewDock->show();
        MainWindow::Get()->gameviewDock->raise();
        GameViewGui::Get()->setFocus();
        return true;
    }, Engine::ENTER_PLAY_MODE_EVENT);

    Engine::Get()->Subscribe([this]() {
        runtimeButton->setIcon(*playIcon);
        return true;
    }, Engine::EXIT_PLAY_MODE_EVENT);
    
    pauseIcon = new QIcon(GetAssetPath("Domain/lib/assets/icons/pause_icon.png").c_str());
    pauseButton = new QPushButton("", this);
    pauseButton->setIcon(*pauseIcon);
    pauseButton->setEnabled(false);
    connect(pauseButton, &QPushButton::clicked, [this]() {
        py::gil_scoped_acquire gil;
        if (Engine::Get()->IsPaused()){
            Engine::Get()->ResumeMode();
            pauseButton->setIcon(*pauseIcon);
        }
        else {
            Engine::Get()->PauseMode();
            pauseButton->setIcon(*playIcon);   // show resume glyph while paused
        }
    });

    stepIcon = new QIcon(GetAssetPath("Domain/lib/assets/icons/FastForwardIcon.png").c_str());
    stepButton = new QPushButton("", this);
    stepButton->setIcon(*stepIcon);
    stepButton->setEnabled(false);
    connect(stepButton, &QPushButton::clicked, [this]() {
        py::gil_scoped_acquire gil;
        if (!Engine::Get()->IsPaused()){        // auto-pause a running game (Unity-style)
            Engine::Get()->PauseMode();
            pauseButton->setIcon(*playIcon);
        }
        Engine::Get()->StepFrame();
    });

    runtimeButton->setStyleSheet(QStringLiteral(
        "padding: 0px;"
        "border-top-left-radius: 7px;"
        "border-bottom-left-radius: 7px;"
        "border-top-right-radius: 0px;"
        "border-bottom-right-radius: 0px;"));
    pauseButton->setStyleSheet(QStringLiteral(
        "padding: 0px;"
        "border-radius: 0px;"));
    stepButton->setStyleSheet(QStringLiteral(
        "padding: 0px;"
        "border-top-left-radius: 0px;"
        "border-bottom-left-radius: 0px;"
        "border-top-right-radius: 7px;"
        "border-bottom-right-radius: 7px;"));

    for (auto* button : {runtimeButton, pauseButton, stepButton}) {
        button->setFixedSize(48, 22);
        button->setIconSize(QSize(14, 14));
        controlsLayout->addWidget(button);
    }

    rightLayout->addWidget(BackgroundTasksDock::CreateButton(right), 0, Qt::AlignVCenter);

    // Pause/Step are only meaningful in play mode: enable on enter, disable + reset on exit.
    Engine::Get()->Subscribe([this]() {
        pauseButton->setEnabled(true);
        stepButton->setEnabled(true);
        return true;
    }, Engine::ENTER_PLAY_MODE_EVENT);
    Engine::Get()->Subscribe([this]() {
        pauseButton->setEnabled(false);
        stepButton->setEnabled(false);
        pauseButton->setIcon(*pauseIcon);
        return true;
    }, Engine::EXIT_PLAY_MODE_EVENT);

    std::cout << "RuntimeBar Initialized" << std::endl;
}

RuntimeBar::RuntimeBar(QWidget* parent) : QWidget(parent) {

}
