#include <pybind11/pybind11.h>
#include <pybind11/gil.h>
#include <pybind11/embed.h> 
#include "dock-widgets/RuntimeBar.hpp"
#include "dock-widgets/BackgroundTasksDock.hpp"
#include "dock-widgets/InspectorGui.hpp"
#include "engine/core/PhysicsLayerManager.hpp"
#include <QLineEdit>
#include <QSignalBlocker>
#include <QUuid>
#include <array>
#include "engine/core/PhysicsSystem.hpp"
#include <QGridLayout>
#include <QHBoxLayout>
#include <QPushButton>
#include <QSizePolicy>
#include <QLabel>
#include <QSaveFile>
#include <QScreen>
#include <QScrollArea>
#include <QPainter>
#include <QPixmap>
#include <QVBoxLayout>
#include <memory>
#include "utils/ProperyFactory.hpp"
#include "engine/core/TagManager.hpp"
#include "engine/core/LayerManager.hpp"
#include <yaml-cpp/yaml.h>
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
class CollisionLayerRow final : public PropertyWidget<CollisionLayer> {
public:
    CollisionLayerRow() : edit(new QLineEdit()) {
        QObject::connect(edit, &QLineEdit::textEdited, edit, [this](const QString& text) {
            value.name = text.toStdString();
            if (onChanged) onChanged(value);
        });
    }
    QWidget* GetWidget() override { return edit; }
    bool IsValid() override { return !edit.isNull(); }
    CollisionLayer GetValue() override { return value; }
    void SetValue(const CollisionLayer& layer) override {
        value = layer;
        if (!edit) return;
        const QSignalBlocker blocker(edit.data());
        edit->setReadOnly(layer.id == PhysicsLayerManager::DefaultId);
        edit->setText(QString::fromStdString(layer.name));
    }
private:
    QPointer<QLineEdit> edit;
    CollisionLayer value;
};
}

template<>
inline PropertyWidget<CollisionLayer>* PropertyFactory::Create<CollisionLayer>(const Properties::PropDesc&) {
    return new CollisionLayerRow();
}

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

enum class DefinitionKind { Tags, SortingLayers, CollisionLayers };

class DefinitionsPopup final : public QWidget {
public:
    DefinitionsPopup(QPushButton* anchor, DefinitionKind kind, const QString& title)
        : QWidget(anchor, Qt::Popup), anchor(anchor), kind(kind) {
        setAccessibleName(title);
        auto* layout = new QVBoxLayout(this);
        auto* heading = new QLabel(title, this);
        auto headingFont = heading->font();
        headingFont.setBold(true);
        heading->setFont(headingFont);
        layout->addWidget(heading);
        QWidget* listWidget = nullptr;
        if (kind == DefinitionKind::CollisionLayers) {
            collisionList = std::make_unique<ListPropertyWidget<CollisionLayer>>(Properties::PropDesc(), nullptr, true, false);
            collisionList->ShowRightIndices(1);
            listWidget = collisionList->GetWidget();
        } else {
            list = std::make_unique<ListPropertyWidget<std::string>>(Properties::PropDesc(), nullptr, true, false);
            listWidget = list->GetWidget();
        }
        auto* scroll = new QScrollArea(this);
        scroll->setWidgetResizable(true);
        auto* contents = new QWidget(scroll);
        auto* rows = new QVBoxLayout(contents);
        rows->setContentsMargins(0, 0, 0, 0);
        rows->addWidget(listWidget);
        rows->addStretch();
        scroll->setWidget(contents);
        layout->addWidget(scroll, 1);
        status = new QLabel(this);
        status->setWordWrap(true);
        status->hide();
        layout->addWidget(status);
        auto* apply = new QPushButton(tr("Apply"), this);
        layout->addWidget(apply);
        connect(apply, &QPushButton::clicked, this, [this] { Save(); });
    }

    void Open() {
        auto* world = EditableWorld();
        if (!world || !anchor->screen()) return;
        if (collisionList) {
            const auto* physicsLayers = world->FindSystem<PhysicsLayerManager>();
            if (!physicsLayers) return;
            collisionList->SetValue(physicsLayers->GetConfig().layers);
        } else if (kind == DefinitionKind::SortingLayers) {
            const auto* sorting = world->FindSystem<LayerManager>();
            if (!sorting) return;
            list->SetValue(sorting->GetLayerNames());
        } else {
            const auto* tags = world->FindSystem<TagManager>();
            if (!tags) return;
            list->SetValue(tags->GetTags());
        }
        status->hide();
        const QRect available = anchor->screen()->availableGeometry();
        QPoint top = anchor->mapToGlobal(QPoint(0, anchor->height()));
        const int width = std::min(300, available.width());
        const int height = std::min(320, available.bottom() + 1 - top.y());
        if (height <= 0) return;
        setFixedSize(width, height);
        top.setX(std::clamp(top.x(), available.left(), available.right() + 1 - width));
        move(top);
        show();
    }

private:
    static Container* EditableWorld() {
        auto* engine = Engine::Get();
        auto* editor = engine->GetEditorContainer();
        return !playModeTransitionInFlight && engine->GetActiveContainer() == editor ? editor : nullptr;
    }

    void Error(const QString& message) {
        status->setText(message);
        status->show();
    }

    bool WriteConfig(const YAML::Node& config, const char* path) {
        const auto bytes = QByteArray::fromStdString(YAML::Dump(config) + "\n");
        QSaveFile file(QString::fromStdString(GetAssetPath(path)));
        if (file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.commit()) return true;
        Error(tr("Could not save: %1").arg(file.errorString()));
        return false;
    }

    void Save() {
        auto* world = EditableWorld();
        if (!world) { hide(); return; }
        if (collisionList) {
            auto* manager = world->FindSystem<PhysicsLayerManager>();
            if (!manager) return;
            CollisionLayerConfig candidate;
            candidate.layers = collisionList->GetValue();
            if (candidate.layers.size() > PhysicsLayerManager::MaxLayers) {
                Error(tr("There can be at most 64 collision layers."));
                return;
            }
            std::array<bool, PhysicsLayerManager::MaxLayers> used{};
            for (const auto& layer : candidate.layers)
                if (!layer.id.empty()) used[layer.bit] = true;
            for (auto& layer : candidate.layers) {
                layer.name = QString::fromStdString(layer.name).trimmed().toStdString();
                if (!layer.id.empty()) continue;
                const auto slot = std::find(used.begin(), used.end(), false);
                layer.bit = static_cast<int>(slot - used.begin());
                *slot = true;
                layer.id = QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString();
            }
            if (candidate.layers == manager->GetConfig().layers) { hide(); return; }
            const auto error = PhysicsLayerManager::Validate(candidate);
            if (!error.empty()) { Error(QString::fromStdString(error)); return; }
            if (!WriteConfig(PhysicsLayerManager::Serialize(candidate), PhysicsLayerManager::ConfigPath)) return;
            manager->SetConfig(std::move(candidate));
            if (auto* physics = world->FindSystem<PhysicsSystem>()) physics->QueueAllColliderFilterUpdates();
            InspectorGui::Get()->RequestRebuild();
            hide();
            return;
        }
        const bool layers = kind == DefinitionKind::SortingLayers;
        auto* tags = world->FindSystem<TagManager>();
        auto* sorting = world->FindSystem<LayerManager>();
        if (layers ? !sorting : !tags) { hide(); return; }
        auto values = list->GetValue();
        const auto current = layers ? sorting->GetLayerNames() : tags->GetTags();
        if (values == current) { hide(); return; }
        YAML::Node entries(YAML::NodeType::Sequence);
        for (std::size_t i = 0; i < values.size(); ++i) {
            auto& name = values[i];
            name = QString::fromStdString(name).trimmed().toStdString();
            if (name.empty() || std::find(values.begin(), values.begin() + i, name) != values.begin() + i) {
                Error(tr("Names must be nonempty and unique."));
                return;
            }
            if (layers) {
                YAML::Node entry;
                entry["name"] = name;
                entry["priority"] = static_cast<int>(i);
                entries.push_back(entry);
            } else {
                entries.push_back(name);
            }
        }
        YAML::Node config;
        config[layers ? "SortingLayers" : "Tags"] = entries;
        if (!WriteConfig(config, layers ? "Domain/lib/configs/SortingLayerConfig.config"
                                        : "Domain/lib/configs/TagConfig.config")) return;
        if (layers) sorting->Init();
        else tags->Init();
        hide();
    }

    QPushButton* anchor;
    DefinitionKind kind;
    std::unique_ptr<ListPropertyWidget<CollisionLayer>> collisionList;
    std::unique_ptr<ListPropertyWidget<std::string>> list;
    QLabel* status;
};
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
    left->setProperty("runtimeBarAuxiliary", true);
    right->setProperty("runtimeBarAuxiliary", true);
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

    rightLayout->addStretch(1);
    for (auto kind : {DefinitionKind::Tags, DefinitionKind::SortingLayers, DefinitionKind::CollisionLayers}) {
        const bool sorting = kind == DefinitionKind::SortingLayers;
        const bool collision = kind == DefinitionKind::CollisionLayers;
        const QString title = collision ? tr("Collision Layers") : sorting ? tr("Sorting Layers") : tr("Tags");
        // Collision Layers reuses the Sorting Layers artwork so the two read as the
        // same kind of list; only the tint distinguishes them.
        const char* icon = (collision || sorting) ? "layers_icon.png" : "tag_icon.png";
        auto* button = new QPushButton(right);
        QPixmap glyph(GetAssetPath(std::string("Domain/lib/assets/icons/") + icon).c_str());
        if (collision && !glyph.isNull()) {
            // SourceIn keeps the glyph's own alpha as the mask, so the recolour
            // follows the shape instead of filling the whole square.
            QPainter painter(&glyph);
            painter.setCompositionMode(QPainter::CompositionMode_SourceIn);
            painter.fillRect(glyph.rect(), QColor(0x5c, 0xd6, 0x6b));
        }
        button->setIcon(QIcon(glyph));
        button->setIconSize(QSize(14, 14));
        button->setAccessibleName(title);
        button->setObjectName(QStringLiteral("RuntimeBarDefinitionsButton"));
        button->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
        button->setToolTip(collision ? tr("Edit Collision Layers in Edit mode")
                                    : sorting ? tr("Edit Sorting Layers in Edit mode") : tr("Edit Tags in Edit mode"));
        auto* popup = new DefinitionsPopup(button, kind, title);
        connect(button, &QPushButton::clicked, popup, [popup] { popup->Open(); });
        rightLayout->addWidget(button, 0, Qt::AlignRight | Qt::AlignVCenter);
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
