#include "dock-widgets/SceneToolbars.hpp"

#include <QCursor>
#include <QElapsedTimer>
#include <QLabel>
#include <QOpenGLWidget>
#include <QTimer>
#include <QEnterEvent>
#include <QGraphicsOpacityEffect>
#include <QSettings>
#include <QComboBox>
#include <QListView>
#include <QListWidget>
#include <QSpinBox>
#include <QPainter>
#include <QSignalBlocker>
#include "dock-widgets/SceneViewGui.hpp"
#include "dock-widgets/GameViewGui.hpp"
#include "engine/rendering/cameras/RenderCamera.hpp"

#include "engine/commands/EditorSettingCommand.hpp"
#include "engine/components/BoxCollider.hpp"
#include "engine/components/CapsuleCollider.hpp"
#include "engine/components/CircleCollider.hpp"
#include "engine/components/ChainCollider.hpp"
#include "engine/components/TileMapCollider.hpp"
#include "engine/components/SpriteRenderer.hpp"
#include "engine/components/TileMapEditor.hpp"
#include "engine/core/GameObject.hpp"
#include "engine/core/UndoSystem.hpp"
#include "engine/rendering/core/GizmoSettings.hpp"
#include "engine/rendering/core/GizmosManager.hpp"
#include "engine/rendering/core/GridSettings.hpp"
#include "engine/rendering/core/AssetManager.hpp"
#include "engine/rendering/core/Sprite.hpp"
#include "engine/serialization/Registry.hpp"
#include "engine/tilemap/TileSet.hpp"
#include "utils/AssetThumbnails.hpp"
#include "utils/TilePaintState.hpp"
#include "engine/utils/EngineUtils.hpp"
#include "utils/IconMaps.h"

#include <QBoxLayout>
#include <QApplication>
#include <QToolBar>
#include <QScrollArea>
#include <QScrollBar>
#include <QWheelEvent>
#include <QWidgetAction>
#include <vector>
#include <QFontDatabase>
#include <QFrame>
#include <QLabel>
#include <QMenu>
#include <QMouseEvent>
#include <QToolButton>
#include <QTimer>
#include <algorithm>

namespace {

constexpr int kDockControlSize = 22;

class SceneToolbarScroll final : public QScrollArea {
public:
    using QScrollArea::QScrollArea;
protected:
    void wheelEvent(QWheelEvent* event) override {
        const QPoint pixels = event->pixelDelta();
        const QPoint angles = event->angleDelta();
        const int delta = !pixels.isNull() ? (pixels.x() ? pixels.x() : pixels.y())
            : (angles.x() ? angles.x() : angles.y()) / 3;
        auto* bar = horizontalScrollBar();
        bar->setValue(bar->value() - delta);
        event->accept();
    }
};

class SceneSectionHandle final : public QLabel {
public:
    explicit SceneSectionHandle(QWidget* section);
protected:
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
private:
    QPoint pressPosition;
    bool dragging = false;
};

class SceneSectionStrip final : public QWidget {
public:
    SceneSectionStrip(QWidget* parent, QWidget* fpsSection, QWidget* dimensions,
                      GameViewToolbar** gameSection);
    void UpdateDrop(QWidget* section, const QPoint& globalPosition, bool commit);
    void ClearDrop() { marker->hide(); }
    SceneTilePalette* palette = nullptr;
private:
    void ApplyOrder();
    QHBoxLayout* row;
    QWidget* marker = nullptr;
    std::vector<QWidget*> sections;
    std::vector<int> order;
    QStringList sectionIds;
    const QString orderKey;
};

SceneSectionHandle::SceneSectionHandle(QWidget* section)
    : QLabel(QStringLiteral("\u283f"), section)
{
    setCursor(Qt::OpenHandCursor);
    setToolTip(QStringLiteral("Drag to reorder this section"));
    setMargin(0);
    setFixedWidth(12);
    setAlignment(Qt::AlignCenter);
    setObjectName(QStringLiteral("SceneToolbarGrip"));
}

void SceneSectionHandle::mousePressEvent(QMouseEvent* event)
{
    if (event->button() != Qt::LeftButton) return;
    dragging = false;
    pressPosition = event->globalPosition().toPoint();
    setCursor(Qt::ClosedHandCursor);
    event->accept();
}

void SceneSectionHandle::mouseMoveEvent(QMouseEvent* event)
{
    if (!(event->buttons() & Qt::LeftButton)) return;
    const QPoint global = event->globalPosition().toPoint();
    dragging = dragging || (global - pressPosition).manhattanLength() >= QApplication::startDragDistance();
    auto* section = parentWidget();
    if (dragging)
        static_cast<SceneSectionStrip*>(section->parentWidget())->UpdateDrop(section, global, false);
    event->accept();
}

void SceneSectionHandle::mouseReleaseEvent(QMouseEvent* event)
{
    if (event->button() != Qt::LeftButton) return;
    setCursor(Qt::OpenHandCursor);
    auto* section = parentWidget();
    auto* strip = static_cast<SceneSectionStrip*>(section->parentWidget());
    if (dragging) strip->UpdateDrop(section, event->globalPosition().toPoint(), true);
    strip->ClearDrop();
    dragging = false;
    event->accept();
}

SceneSectionStrip::SceneSectionStrip(QWidget* parent, QWidget* fpsSection, QWidget* dimensions,
                                     GameViewToolbar** gameSection)
    : QWidget(parent), row(new QHBoxLayout(this)),
      orderKey(gameSection ? QStringLiteral("gameToolbar/sectionOrder")
                           : QStringLiteral("sceneToolbars/sectionOrder"))
{
    row->setContentsMargins(0, 0, 0, 0);
    row->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    row->setSpacing(2);
    row->setSizeConstraint(QLayout::SetMinimumSize);
    marker = new QWidget(this);
    marker->setAttribute(Qt::WA_TransparentForMouseEvents);
    marker->setObjectName(QStringLiteral("SceneToolbarDropIndicator"));
    marker->setAttribute(Qt::WA_StyledBackground);
    marker->hide();
    if (gameSection) {
        *gameSection = new GameViewToolbar(this);
        sections = {*gameSection, fpsSection, dimensions};
        sectionIds = QStringList{QStringLiteral("aspect"), QStringLiteral("fps"),
                                 QStringLiteral("dimensions")};
        order = {0, 1, 2};
    } else {
        palette = new SceneTilePalette(this);
        sections = {new SceneToolsToolbar(this), new SceneViewOptionsToolbar(this), palette,
                    fpsSection, dimensions};
        sectionIds = QStringList{QStringLiteral("tools"), QStringLiteral("viewOptions"),
                                 QStringLiteral("tilePalette"), QStringLiteral("fps"),
                                 QStringLiteral("dimensions")};
        order = {0, 1, 2, 3, 4};
    }

    QSettings settings(QStringLiteral("Rocklyn"), QStringLiteral("RockEngineEditor"));
    auto saved = settings.value(orderKey).toStringList();
    if (!gameSection && saved.size() == 3)
        saved.append(QStringLiteral("fps"));
    if (saved.size() == (gameSection ? 2 : 4))
        saved.append(QStringLiteral("dimensions"));
    if (saved.size() == static_cast<qsizetype>(order.size())) {
        std::vector<int> restored(order.size());
        std::vector<bool> seen(order.size());
        bool valid = true;
        for (qsizetype i = 0; i < saved.size(); ++i) {
            const auto id = sectionIds.indexOf(saved[i]);
            if (id < 0 || seen[id]) { valid = false; break; }
            seen[id] = true;
            restored[i] = static_cast<int>(id);
        }
        if (valid) order = restored;
    }
    ApplyOrder();
}

void SceneSectionStrip::ApplyOrder()
{
    for (auto* section : sections) row->removeWidget(section);
    for (int id : order) row->addWidget(sections[id], 0, Qt::AlignVCenter);
}

void SceneSectionStrip::UpdateDrop(QWidget* section, const QPoint& globalPosition, bool commit)
{
    ClearDrop();
    auto* viewport = parentWidget();
    if (!viewport->rect().contains(viewport->mapFromGlobal(globalPosition))) return;
    const QPoint local = mapFromGlobal(globalPosition);

    // Permute only the visible slots; a hidden palette retains its index.
    std::vector<size_t> slotsInUse;
    std::vector<int> visible;
    for (size_t slot = 0; slot < order.size(); ++slot) {
        if (sections[order[slot]]->isHidden()) continue;
        slotsInUse.push_back(slot);
        visible.push_back(order[slot]);
    }
    const auto source = std::find_if(visible.begin(), visible.end(), [&](int id) {
        return sections[id] == section;
    });
    if (source == visible.end()) return;
    const int moved = *source;
    visible.erase(source);
    const auto destination = std::find_if(visible.begin(), visible.end(), [&](int id) {
        return local.x() < sections[id]->geometry().center().x();
    });
    const int markerX = destination != visible.end() ? sections[*destination]->x() - 1
        : visible.empty() ? section->x() : sections[visible.back()]->geometry().right() + 1;
    visible.insert(destination, moved);
    auto reordered = order;
    for (size_t i = 0; i < visible.size(); ++i) reordered[slotsInUse[i]] = visible[i];
    if (reordered == order) return;
    if (!commit) {
        const QRect clip = rect().intersected(QRect(mapFromParent(viewport->rect().topLeft()), viewport->size()));
        if (clip.width() < 2) return;
        marker->setGeometry(std::clamp(markerX, clip.left(), clip.right() - 1), 1, 2, height() - 2);
        marker->raise();
        marker->show();
        return;
    }
    order = reordered;
    ApplyOrder();

    QStringList saved;
    for (int id : order) saved.append(sectionIds[id]);
    QSettings settings(QStringLiteral("Rocklyn"), QStringLiteral("RockEngineEditor"));
    settings.setValue(orderKey, saved);
}



// Set a checkable button without re-entering its clicked handler.
//
// setChecked() emits toggled() but NOT clicked(), and every button here connects
// to clicked -- which is exactly what stops
// "click -> engine setter -> CHANGED_EVENT -> Refresh -> setChecked" from
// looping. Do not switch these connections to toggled().
void SetChecked(QToolButton* button, bool checked) {
    if (button && button->isChecked() != checked) button->setChecked(checked);
}

void SetTransformOperation(ImGuizmo::OPERATION operation) {
    auto* gizmos = GizmosManager::Get();
    gizmos->SetOperation(operation);
    gizmos->SetEditMode(GizmosManager::EditMode::Transform);
}

// Apply an editor-setting change AND record it for undo.
//
// `apply` is the single source of truth for how the value is written: it is used
// for the change now and stored in the command for undo/redo, so the forward and
// reverse paths cannot drift apart.
//
// Recording happens HERE, at the editor call site, never inside the engine
// mutators themselves -- a script or MCP call that pokes GridSettings must not
// silently land on the user's undo stack.
//
// Undoing calls `apply`, which notifies CHANGED_EVENT, which refreshes the
// toolbar. That does not re-record: the widgets are updated with setChecked /
// SetValue, neither of which emits the clicked/onChanged signal these handlers
// hang off, and UndoSystem::Push additionally no-ops while IsApplying().
// Takes the key and label by value rather than as const char*: some call sites
// compose them per category, and a std::string parameter removes any question
// about a temporary's lifetime reaching into the command that outlives the call.
template <typename ValueT>
void EditSetting(std::string settingKey, std::string text,
                 const std::function<ValueT()>& read,
                 std::function<void(const ValueT&)> apply,
                 ValueT next,
                 bool mergeable = false)
{
    const ValueT prev = read();
    if (prev == next) return;

    apply(next);

    Container* active = Engine::Get()->GetActiveContainer();
    // Null in AppMode::Player, which builds no UndoSystem. The setting still
    // applies; only the history is skipped.
    UndoSystem* undo = active ? active->FindSystem<UndoSystem>() : nullptr;
    if (!undo) return;

    undo->Push(std::make_unique<EditorSettingCommand<ValueT>>(
        std::move(settingKey), prev, next, std::move(apply), std::move(text), mergeable));
}

} // namespace

static QToolBar* CreateDockToolbar(QWidget* parent, QOpenGLWidget* viewport, GameViewToolbar** gameSection)
{
    auto* toolbar = new QToolBar(gameSection ? QStringLiteral("Game") : QStringLiteral("Scene"), parent);
    toolbar->setObjectName(QStringLiteral("SceneDockToolbar"));
    toolbar->setMovable(false);
    toolbar->setFloatable(false);
    toolbar->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    toolbar->setFixedHeight(kDockControlSize);
    auto* scroll = new SceneToolbarScroll(toolbar);
    scroll->setObjectName(QStringLiteral("SceneToolbarRow"));
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setWidgetResizable(true);
    scroll->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
    auto* fpsSection = new QWidget(scroll->viewport());
    auto* fpsLayout = new QHBoxLayout(fpsSection);
    fpsLayout->setContentsMargins(0, 0, 0, 0);
    fpsLayout->setSpacing(1);
    fpsLayout->addWidget(new SceneSectionHandle(fpsSection));
    const auto idleText = QObject::tr("— FPS", "Viewport toolbar, no frames presented");
    class FpsReadout final : public QLabel {
    public:
        FpsReadout(const QString& text, const QString& settingsKey, QWidget* parent)
            : QLabel(text, parent), m_settingsKey(settingsKey) {
            QSettings settings(QStringLiteral("Rocklyn"), QStringLiteral("RockEngineEditor"));
            m_colorByRate = settings.value(m_settingsKey, false).toBool();
            setCursor(Qt::PointingHandCursor);
        }

        void SetRate(double rate) {
            m_rate = rate;
            RefreshColor();
        }

    protected:
        void mouseReleaseEvent(QMouseEvent* event) override {
            if (event->button() == Qt::LeftButton && rect().contains(event->position().toPoint())) {
                m_colorByRate = !m_colorByRate;
                QSettings settings(QStringLiteral("Rocklyn"), QStringLiteral("RockEngineEditor"));
                settings.setValue(m_settingsKey, m_colorByRate);
                RefreshColor();
                event->accept();
                return;
            }
            QLabel::mouseReleaseEvent(event);
        }

    private:
        void RefreshColor() {
            const QString style = !m_colorByRate || m_rate < 0.0 ? QString{}
                : m_rate >= 50.0 ? QStringLiteral("color: #72d68a;")
                : m_rate >= 30.0 ? QStringLiteral("color: #f0cf62;")
                                 : QStringLiteral("color: #ff7777;");
            if (styleSheet() != style) setStyleSheet(style);
        }

        const QString m_settingsKey;
        bool m_colorByRate = false;
        double m_rate = -1.0;
    };
    const auto fpsSettingsKey = gameSection ? QStringLiteral("gameToolbar/fpsColorByRate")
                                           : QStringLiteral("sceneToolbars/fpsColorByRate");
    auto* fps = new FpsReadout(idleText, fpsSettingsKey, fpsSection);
    fpsLayout->addWidget(fps);
    fpsSection->setFixedHeight(kDockControlSize);
    fps->setToolTip(QObject::tr("Viewport frames presented per second. Click to toggle FPS colors."));
    fps->setAlignment(Qt::AlignCenter);
    fps->setFixedWidth(64);
    auto* sampler = new QTimer(fps);
    QObject::connect(viewport, &QOpenGLWidget::frameSwapped, fps, [fps]() {
        if (fps->isVisible()) {
            fps->setProperty("pendingFrames", fps->property("pendingFrames").toInt() + 1);
        }
    });
    QElapsedTimer elapsed;
    elapsed.start();
    QObject::connect(sampler, &QTimer::timeout, fps, [fps, idleText, elapsed]() mutable {
        const auto ms = elapsed.restart();
        const int frames = fps->property("pendingFrames").toInt();
        fps->setProperty("pendingFrames", 0);
        const double rate = frames > 0 && ms > 0 ? frames * 1000.0 / ms : -1.0;
        const auto text = rate >= 0.0 ? QObject::tr("%1 FPS").arg(rate, 0, 'f', 1) : idleText;
        if (fps->text() != text) fps->setText(text);
        fps->SetRate(rate);
    });
    sampler->start(500);

    QWidget* dimensions = nullptr;
    {
        auto* scene = gameSection ? nullptr : static_cast<SceneViewGui*>(viewport);
        auto* game = gameSection ? static_cast<GameViewGui*>(viewport) : nullptr;
        dimensions = new QWidget(scroll->viewport());
        dimensions->setObjectName(QStringLiteral("SceneDimensionsSection"));
        dimensions->setFixedHeight(kDockControlSize);
        auto* layout = new QHBoxLayout(dimensions);
        layout->setContentsMargins(0, 0, 4, 0);
        layout->setSpacing(6);
        layout->addWidget(new SceneSectionHandle(dimensions));
        auto* collapse = new QToolButton(dimensions);
        collapse->setObjectName(QStringLiteral("SceneToolbarCollapse"));
        collapse->setFixedSize(14, kDockControlSize);
        collapse->setFocusPolicy(Qt::NoFocus);
        layout->addWidget(collapse);
        auto* contents = new QWidget(dimensions);
        auto* readouts = new QHBoxLayout(contents);
        readouts->setContentsMargins(0, 0, 0, 0);
        readouts->setSpacing(6);
        layout->addWidget(contents);
        const auto collapsedKey = gameSection ? QStringLiteral("gameToolbar/dimensions/collapsed")
                                              : QStringLiteral("sceneToolbars/dimensions/collapsed");
        const auto applyCollapsed = [collapse, contents](bool collapsed) {
            contents->setVisible(!collapsed);
            collapse->setArrowType(collapsed ? Qt::RightArrow : Qt::LeftArrow);
            const auto text = collapsed ? QObject::tr("Expand Dimensions") : QObject::tr("Collapse Dimensions");
            collapse->setToolTip(text);
            collapse->setAccessibleName(text);
        };
        QSettings settings(QStringLiteral("Rocklyn"), QStringLiteral("RockEngineEditor"));
        applyCollapsed(settings.value(collapsedKey, false).toBool());
        QObject::connect(collapse, &QToolButton::clicked, dimensions, [=] {
            const bool collapsed = !contents->isHidden();
            applyCollapsed(collapsed);
            QSettings settings(QStringLiteral("Rocklyn"), QStringLiteral("RockEngineEditor"));
            settings.setValue(collapsedKey, collapsed);
        });
        const auto addReadout = [&](const QString& tooltip) {
            auto* label = new QLabel(contents);
            label->setToolTip(tooltip);
            readouts->addWidget(label);
            return label;
        };
        auto* width = addReadout(QObject::tr("Viewport width in framebuffer pixels"));
        auto* height = addReadout(QObject::tr("Viewport height in framebuffer pixels"));
        auto* cameraX = addReadout(QObject::tr("Rendering camera X position in world units"));
        auto* cameraY = addReadout(QObject::tr("Rendering camera Y position in world units"));
        const auto refresh = [scene, game, width, height, cameraX, cameraY] {
            const auto update = [](QLabel* label, const QString& text) {
                if (label->text() != text) label->setText(text);
            };
            const auto size = game ? game->FramebufferSize() : scene->FramebufferSize();
            update(width, QStringLiteral("W %1").arg(size.width()));
            update(height, QStringLiteral("H %1").arg(size.height()));
            glm::vec2 position{};
            bool available = false;
            if (game) {
                if (const auto* camera = game->ActiveRenderCamera()) {
                    position = camera->GetPosition();
                    available = true;
                }
            } else {
                available = scene->TryGetCameraWorldPosition(position);
            }
            const auto coordinate = [available](float value) {
                return available ? QString::number(value, 'f', 2) : QStringLiteral("—");
            };
            update(cameraX, QStringLiteral("CX %1").arg(coordinate(position.x)));
            update(cameraY, QStringLiteral("CY %1").arg(coordinate(position.y)));
        };
        QObject::connect(viewport, &QOpenGLWidget::frameSwapped, dimensions, refresh);
        QObject::connect(viewport, &QOpenGLWidget::resized, dimensions, refresh);
        refresh();
    }
    scroll->setWidget(new SceneSectionStrip(scroll->viewport(), fpsSection, dimensions, gameSection));

    // Let the sections scroll without the standard QToolBar overflow extension.
    class FitScroll final : public QObject {
    public:
        explicit FitScroll(QWidget* scroll) : QObject(scroll), scroll(scroll) {}
        bool eventFilter(QObject* watched, QEvent* event) override {
            if (event->type() == QEvent::Resize)
                scroll->setGeometry(static_cast<QWidget*>(watched)->rect());
            return false;
        }
    private:
        QWidget* scroll;
    };
    scroll->setGeometry(toolbar->rect());
    toolbar->installEventFilter(new FitScroll(scroll));
    return toolbar;
}

QToolBar* CreateSceneDockToolbar(QWidget* parent, QOpenGLWidget* viewport)
{
    return CreateDockToolbar(parent, viewport, nullptr);
}

QToolBar* CreateGameDockToolbar(QWidget* parent, QOpenGLWidget* viewport, GameViewToolbar*& section)
{
    return CreateDockToolbar(parent, viewport, &section);
}

// ═════════════════════════════════════════════════════════════════════════════
// SceneOverlayToolbar
// ═════════════════════════════════════════════════════════════════════════════

SceneOverlayToolbar::SceneOverlayToolbar(QWidget* parent, Qt::Orientation orientation,
                                         QString settingsKey, bool movable)
    : QWidget(parent)
    , m_orientation(orientation)
    , m_settingsKey(std::move(settingsKey))
    , m_movable(movable)
{
    setObjectName(QStringLiteral("SceneNativeToolbar"));

    // Fades the whole subtree -- icons, fields and background together. Applying alpha
    // through the stylesheet instead would have to be repeated for every rule and would
    // miss the QToolButton arrows entirely.
    //
    // Starts faded: the bar has not been pointed at yet, and having it snap from opaque
    // to ghost on the first stray mouse movement looks like a glitch.
    const bool embedded = dynamic_cast<SceneSectionStrip*>(parent) != nullptr;
    if (!embedded) {
        m_opacity = new QGraphicsOpacityEffect(this);
        m_opacity->setOpacity(kUnfocusedOpacity);
        setGraphicsEffect(m_opacity);
    }
    if (m_movable) setCursor(Qt::OpenHandCursor);
    setAttribute(Qt::WA_StyledBackground, true);


    const bool horizontal = IsHorizontal();
    const auto direction  = horizontal ? QBoxLayout::LeftToRight : QBoxLayout::TopToBottom;
    const auto alignment  = horizontal ? Qt::AlignVCenter : Qt::AlignHCenter;

    auto* layout = new QBoxLayout(direction, this);
    if (embedded) layout->setContentsMargins(0, 0, 0, 0);
    else layout->setContentsMargins(6, 5, 6, 6);
    layout->setSpacing(embedded ? 1 : 3);
    layout->setAlignment(alignment);
    // Shrink-wrap: the bar is exactly as big as its controls, never stretched.
    layout->setSizeConstraint(QLayout::SetFixedSize);

    // The grab area. Transparent for mouse events so the press falls through to
    // this widget's own handler rather than being eaten by the label.
    // Omitted on a pinned bar, where it would advertise a drag that does nothing.
    if (embedded) {
        layout->addWidget(new SceneSectionHandle(this));
    } else if (m_movable) {
        auto* handle = new QLabel(QString::fromUtf8(horizontal ? "⋮" : "•••"), this);
        handle->setAlignment(Qt::AlignCenter);
        if (horizontal) handle->setFixedWidth(10);
        else            handle->setFixedHeight(14);
        handle->setToolTip(QStringLiteral("Drag toolbar"));
        handle->setAttribute(Qt::WA_TransparentForMouseEvents, true);
        handle->setObjectName(QStringLiteral("SceneToolbarGrip"));
        layout->addWidget(handle);
    }

    m_collapse = new QToolButton(this);
    m_collapse->setObjectName(QStringLiteral("SceneToolbarCollapse"));
    if (embedded)   m_collapse->setFixedSize(14, kDockControlSize);
    else if (horizontal) m_collapse->setFixedSize(18, kControlHeight);
    else            m_collapse->setFixedSize(kIconWidth, 18);
    m_collapse->setFocusPolicy(Qt::NoFocus);
    m_collapse->setCursor(Qt::PointingHandCursor);
    m_collapse->setArrowType(horizontal ? Qt::LeftArrow : Qt::UpArrow);
    m_collapse->setToolTip(QStringLiteral("Collapse toolbar"));
    connect(m_collapse, &QToolButton::clicked, this, [this] { SetCollapsed(!m_collapsed); });
    layout->addWidget(m_collapse, 0, alignment);

    m_contents = new QWidget(this);
    m_contents->setObjectName(QStringLiteral("SceneToolbarContents"));
    m_contents->setAttribute(Qt::WA_StyledBackground, true);
    m_controlsLayout = new QBoxLayout(direction, m_contents);
    m_controlsLayout->setContentsMargins(0, 0, 0, 0);
    m_controlsLayout->setSpacing(embedded ? 1 : 3);
    m_controlsLayout->setAlignment(alignment);
    layout->addWidget(m_contents, 0, alignment);

    const int fontId = QFontDatabase::addApplicationFont(QString::fromStdString(
        EngineUtils::GetAssetPath("Domain/lib/assets/fonts/Font Awesome 7 Free-Solid-900.otf")));
    if (fontId >= 0) {
        const QStringList families = QFontDatabase::applicationFontFamilies(fontId);
        if (!families.empty()) {
            m_iconFont = QFont(families.front());
            m_iconFont.setPixelSize(embedded ? 11 : 14);
        }
    }
}

SceneOverlayToolbar::~SceneOverlayToolbar()
{
    // Only long-lived sources go through SubscribeTo, so these are all still
    // alive here. A dangling capture of `this` in one of their callbacks would
    // otherwise fire after the widget is gone.
    for (auto& [source, id] : m_subs)
        if (source) source->Unsubscribe(id);
    m_subs.clear();
}

void SceneOverlayToolbar::SubscribeTo(Observable* source, Observable::Event event,
                                      std::function<void()> handler)
{
    if (!source) return;
    const int id = source->Subscribe([handler = std::move(handler)]() {
        handler();
        return true;   // false would auto-unsubscribe; see the header.
    }, event);
    m_subs.emplace_back(source, id);
}

QToolButton* SceneOverlayToolbar::AddButton(const char* icon, const char* tooltip)
{
    auto* button = new QToolButton(this);
    button->setCheckable(true);
    if (dynamic_cast<SceneSectionStrip*>(parentWidget()))
        button->setFixedSize(kDockControlSize, kDockControlSize);
    else button->setFixedSize(kIconWidth, kControlHeight);
    button->setFocusPolicy(Qt::NoFocus);
    button->setCursor(Qt::PointingHandCursor);
    button->setFont(m_iconFont);
    button->setText(QString::fromUtf8(icon));
    button->setToolTip(QString::fromUtf8(tooltip));
    m_controlsLayout->addWidget(button, 0, IsHorizontal() ? Qt::AlignVCenter : Qt::AlignHCenter);
    return button;
}


QComboBox* SceneOverlayToolbar::AddComboBox(const char* tooltip, int width)
{
    auto* combo = new QComboBox(m_contents);
    combo->setFocusPolicy(Qt::NoFocus);   // same as every other control here: the
                                          // viewport keeps keyboard focus
    combo->setCursor(Qt::PointingHandCursor);
    combo->setFixedHeight(dynamic_cast<SceneSectionStrip*>(parentWidget()) ? kDockControlSize : kControlHeight);
    if (width > 0) combo->setFixedWidth(width);
    if (tooltip)   combo->setToolTip(QString::fromUtf8(tooltip));

    combo->setView(new QListView(combo));

    m_controlsLayout->addWidget(combo, 0, IsHorizontal() ? Qt::AlignVCenter : Qt::AlignHCenter);
    return combo;
}

void SceneOverlayToolbar::AddControl(QWidget* widget)
{
    m_controlsLayout->addWidget(widget, 0,
        IsHorizontal() ? Qt::AlignVCenter : Qt::AlignHCenter);
}

void SceneOverlayToolbar::AddSeparator()
{
    auto* line = new QFrame(this);
    // A separator runs ACROSS the flow direction: a horizontal bar needs
    // vertical rules between its groups, and vice versa.
    line->setFrameShape(IsHorizontal() ? QFrame::VLine : QFrame::HLine);
    line->setFrameShadow(QFrame::Plain);
    line->setObjectName(QStringLiteral("SceneToolbarSeparator"));
    m_controlsLayout->addWidget(line);
}

void SceneOverlayToolbar::BindFloatProperty(std::function<float()> getter,
                                            std::function<void(float)> setter,
                                            const Properties::PropDesc& desc,
                                            const char* tooltip)
{
    auto property = std::unique_ptr<PropertyWidget<float>>(PropertyFactory::Create<float>(desc));
    QWidget* editor = property->GetWidget();
    editor->setFixedWidth(IsHorizontal() ? kFieldWidthHorizontal : kIconWidth);
    if (dynamic_cast<SceneSectionStrip*>(parentWidget())) editor->setFixedHeight(kDockControlSize);
    editor->setToolTip(QString::fromUtf8(tooltip));

    property->onChanged = [getter, setter](float value) {
        if (getter() != value) setter(value);
    };
    property->SetValue(getter());

    m_controlsLayout->addWidget(editor, 0, IsHorizontal() ? Qt::AlignVCenter : Qt::AlignHCenter);
    m_floatBindings.push_back({ std::move(property), std::move(getter), editor });
}

void SceneOverlayToolbar::Refresh()
{
    for (auto& binding : m_floatBindings) {
        const float value = binding.getter();
        // The focus guard is NOT a leftover from the old per-frame poll: any
        // external write (a script, MCP, the match-snap button) notifies while
        // the user may be part-way through typing a number, and writing the
        // stored value back would eat the keystrokes.
        if (!binding.widget->hasFocus() && binding.property->GetValue() != value)
            binding.property->SetValue(value);
    }
}

void SceneOverlayToolbar::SetCollapsed(bool collapsed)
{
    if (m_collapsed == collapsed) return;
    m_collapsed = collapsed;
    m_contents->setVisible(!collapsed);
    if (IsHorizontal())
        m_collapse->setArrowType(collapsed ? Qt::RightArrow : Qt::LeftArrow);
    else
        m_collapse->setArrowType(collapsed ? Qt::DownArrow : Qt::UpArrow);
    m_collapse->setToolTip(collapsed ? QStringLiteral("Expand toolbar")
                                     : QStringLiteral("Collapse toolbar"));
    layout()->activate();
    adjustSize();
    ClampToParent();
    SavePlacement();
}

void SceneOverlayToolbar::ClampToParent()
{
    QWidget* boundsWidget = parentWidget();
    if (!boundsWidget || dynamic_cast<SceneSectionStrip*>(boundsWidget)) return;

    QPoint target = pos();
    target.setX(std::clamp(target.x(), 0, std::max(0, boundsWidget->width() - width())));
    target.setY(std::clamp(target.y(), 0, std::max(0, boundsWidget->height() - height())));
    move(target);
}

void SceneOverlayToolbar::mousePressEvent(QMouseEvent* event)
{
    if (!m_movable || event->button() != Qt::LeftButton) {
        QWidget::mousePressEvent(event);
        return;
    }

    m_dragging = true;
    m_dragOffset = event->position().toPoint();
    setCursor(Qt::ClosedHandCursor);
    raise();
    event->accept();
}

void SceneOverlayToolbar::mouseMoveEvent(QMouseEvent* event)
{
    if (!m_dragging || !(event->buttons() & Qt::LeftButton)) {
        QWidget::mouseMoveEvent(event);
        return;
    }

    QWidget* boundsWidget = parentWidget();
    if (!boundsWidget) return;

    const QPoint cursorInParent = boundsWidget->mapFromGlobal(event->globalPosition().toPoint());
    move(cursorInParent - m_dragOffset);
    ClampToParent();
    event->accept();
}

void SceneOverlayToolbar::mouseReleaseEvent(QMouseEvent* event)
{
    if (m_dragging && event->button() == Qt::LeftButton) {
        m_dragging = false;
        setCursor(Qt::OpenHandCursor);
        SavePlacement();
        // A drag can finish with the pointer outside the bar, and the leaveEvent that
        // would normally fade it is suppressed while dragging. Settle the state here.
        if (m_opacity)
            m_opacity->setOpacity(underMouse() ? kFocusedOpacity : kUnfocusedOpacity);
        event->accept();
        return;
    }
    QWidget::mouseReleaseEvent(event);
}

void SceneOverlayToolbar::enterEvent(QEnterEvent* event)
{
    if (m_opacity) m_opacity->setOpacity(kFocusedOpacity);
    QWidget::enterEvent(event);
}

void SceneOverlayToolbar::leaveEvent(QEvent* event)
{
    // Two cases where a leave must NOT fade the bar:
    //
    //  - Mid-drag. The pointer routinely travels outside a widget it is dragging, and
    //    the bar going ghost under the cursor while you move it is disorienting.
    //  - The pointer moved onto one of our own children. Qt delivers leaveEvent to this
    //    widget when the cursor crosses into a child button, so without the geometry
    //    check the bar would flicker every time you reached for a control on it.
    if (m_dragging)
        return;
    if (QWidget* host = parentWidget()) {
        if (geometry().contains(host->mapFromGlobal(QCursor::pos())))
            return;
    }

    if (m_opacity) m_opacity->setOpacity(kUnfocusedOpacity);
    QWidget::leaveEvent(event);
}

void SceneOverlayToolbar::SavePlacement() const
{
    if (m_settingsKey.isEmpty()) return;

    // Same organisation/application as MainWindow's layout, so a user clearing editor
    // layout state clears all of it from one place.
    QSettings settings(QStringLiteral("Rocklyn"), QStringLiteral("RockEngineEditor"));
    settings.setValue(QStringLiteral("sceneToolbars/%1/pos").arg(m_settingsKey), pos());
    settings.setValue(QStringLiteral("sceneToolbars/%1/collapsed").arg(m_settingsKey), m_collapsed);
}

void SceneOverlayToolbar::RestorePlacement()
{
    if (m_settingsKey.isEmpty()) return;

    QSettings settings(QStringLiteral("Rocklyn"), QStringLiteral("RockEngineEditor"));

    const QVariant collapsed = settings.value(QStringLiteral("sceneToolbars/%1/collapsed").arg(m_settingsKey));
    if (collapsed.isValid())
        SetCollapsed(collapsed.toBool());   // resizes the bar, so it must precede the move

    const QVariant stored = settings.value(QStringLiteral("sceneToolbars/%1/pos").arg(m_settingsKey));
    if (stored.isValid()) {
        move(stored.toPoint());
        // The viewport may currently be smaller than it was when this was saved (or not
        // laid out yet), which would strand the bar off-screen. The host also re-clamps
        // on every resize, so a zero-size parent here is corrected shortly after.
        ClampToParent();
    }
}

// ═════════════════════════════════════════════════════════════════════════════
// SceneToolsToolbar
// ═════════════════════════════════════════════════════════════════════════════

SceneToolsToolbar::SceneToolsToolbar(QWidget* parent)
    : SceneOverlayToolbar(parent, Qt::Horizontal, QStringLiteral("tools"), /*movable=*/false)
{
    m_hand = AddButton(ICON_FA_HAND, "Hand tool");
    connect(m_hand, &QToolButton::clicked, this, [] {
        SetTransformOperation(ImGuizmo::OPERATION(-1));
    });

    AddSeparator();

    m_universal = AddButton(ICON_FA_ARROWS_TO_DOT, "Universal transform");
    connect(m_universal, &QToolButton::clicked, this, [] {
        SetTransformOperation(ImGuizmo::UNIVERSAL);
    });

    m_translate = AddButton(ICON_FA_ARROWS_UP_DOWN_LEFT_RIGHT, "Move");
    connect(m_translate, &QToolButton::clicked, this, [] {
        SetTransformOperation(ImGuizmo::TRANSLATE);
    });

    m_rotate = AddButton(ICON_FA_ROTATE, "Rotate");
    connect(m_rotate, &QToolButton::clicked, this, [] {
        SetTransformOperation(ImGuizmo::ROTATE);
    });

    m_scale = AddButton(ICON_FA_MAXIMIZE, "Scale");
    connect(m_scale, &QToolButton::clicked, this, [] {
        SetTransformOperation(ImGuizmo::SCALE);
    });

    m_spriteBox = AddButton(ICON_FA_CROP_SIMPLE,
                            "Box edit sprite\nDrag handles to scale, drag inside to move");
    connect(m_spriteBox, &QToolButton::clicked, this, [] {
        auto* gizmos = GizmosManager::Get();
        const bool active = gizmos->GetEditMode() == GizmosManager::EditMode::SpriteBox;
        gizmos->SetEditMode(active ? GizmosManager::EditMode::Transform
                                   : GizmosManager::EditMode::SpriteBox);
    });

    m_collider = AddButton(ICON_FA_DRAW_POLYGON, "Edit collider");
    connect(m_collider, &QToolButton::clicked, this, [] {
        auto* gizmos = GizmosManager::Get();
        const bool active = gizmos->GetEditMode() == GizmosManager::EditMode::Collider;
        gizmos->SetEditMode(active ? GizmosManager::EditMode::Transform
                                   : GizmosManager::EditMode::Collider);
    });

    m_tilemap = AddButton(ICON_FA_PAINTBRUSH, "Paint tile map");
    connect(m_tilemap, &QToolButton::clicked, this, [] {
        auto* gizmos = GizmosManager::Get();
        const bool active = gizmos->GetEditMode() == GizmosManager::EditMode::Tilemap;
        gizmos->SetEditMode(active ? GizmosManager::EditMode::Transform
                                   : GizmosManager::EditMode::Tilemap);
    });

    // The active tool. GizmosManager is process-global (it extends System but is
    // never registered in a Container), so this subscription outlives play mode.
    SubscribeTo(GizmosManager::Get(), GizmosManager::TOOL_CHANGED_EVENT,
                [this] { Refresh(); });

    // The selection, which is NOT process-global. Same shape as
    // InspectorGui::Init, and the asymmetry between enter and exit is deliberate
    // -- see the comments there and on the two handlers below.
    auto* engine = Engine::Get();

    // Entering play mode: the runtime container's SelectionManager is a fresh
    // copy, and Copy(Container*) does not carry subscribers, so subscribe to it.
    SubscribeTo(engine, Engine::ENTER_PLAY_MODE_EVENT, [this] { SubscribeToSelector(); });

    // Exiting play mode: do NOT re-subscribe. The editor SelectionManager still
    // holds the subscription made in the constructor (the editor container
    // outlives play mode), and re-subscribing would stack a duplicate handler
    // every play cycle.
    SubscribeTo(engine, Engine::EXIT_PLAY_MODE_EVENT, [this] {
        // ExitPlayMode() has already deleted the runtime container, so any
        // per-object subscriptions taken during play point at freed objects.
        // Their ~Observable already dropped them; the handles merely dangle.
        // Re-point WITHOUT unsubscribing the old ones -- calling Unsubscribe on
        // a freed object is a use-after-free. This is the ONLY caller that
        // passes false; every other path unsubscribes normally.
        RewireSelectionSubs(/*unsubscribeOld=*/false);
        Refresh();
    });

    SubscribeToSelector();
    Refresh();
}

SceneToolsToolbar::~SceneToolsToolbar()
{
    // Reached on editor shutdown, where the editor container's objects are still
    // alive, so a normal unsubscribe is correct here.
    for (auto& [source, id] : m_objectSubs)
        if (source) source->Unsubscribe(id);
    m_objectSubs.clear();
}

void SceneToolsToolbar::SubscribeToSelector()
{
    if (!m_selection) return;

    // Deliberately NOT routed through SubscribeTo, and this is the one place in
    // this file where that matters.
    //
    // SelectionManager is Container-scoped, so the manager subscribed to on the
    // enter-play path is destroyed again on exit. Recording it for the
    // destructor to unsubscribe would mean calling Unsubscribe on freed memory
    // once per play cycle at shutdown. Nothing leaks by skipping it: a destroyed
    // Observable drops its own subscriber list in ~Observable.
    //
    // Same reasoning, and the same untracked call, as InspectorGui::SubscribeToSelector.
    m_selection->Subscribe([this]() {
        OnSelectionChanged();
        return true;
    }, SelectionManager::SELECTION_CHANGED_EVENT);

    OnSelectionChanged();
}

void SceneToolsToolbar::OnSelectionChanged()
{
    RewireSelectionSubs(/*unsubscribeOld=*/true);
    Refresh();
}

void SceneToolsToolbar::RewireSelectionSubs(bool unsubscribeOld)
{
    if (unsubscribeOld) {
        for (auto& [source, id] : m_objectSubs)
            if (source) source->Unsubscribe(id);
    }
    m_objectSubs.clear();

    if (!m_selection) return;
    auto* object = dynamic_cast<GameObject*>(m_selection->GetSerializable());
    if (!object) return;

    // Adding a collider to the ALREADY-selected object has to make the collider
    // button appear; the selection itself never changed, so SELECTION_CHANGED
    // does not cover it. The old per-frame poll got this for free.
    for (const Observable::Event event : { GameObject::ADD_COMPONENT_EVENT,
                                           GameObject::REMOVE_COMPONENT_EVENT }) {
        const int id = object->Subscribe([this]() {
            Refresh();
            return true;
        }, event);
        m_objectSubs.emplace_back(object, id);
    }
}

void SceneToolsToolbar::Refresh()
{
    SceneOverlayToolbar::Refresh();

    auto* gizmos = GizmosManager::Get();
    const bool transformMode = gizmos->GetEditMode() == GizmosManager::EditMode::Transform;
    const ImGuizmo::OPERATION operation = gizmos->GetOperation();

    // Radio-style exclusivity by hand rather than a QActionGroup: the engine's
    // operation is the single source of truth and exactly one button matches it.
    SetChecked(m_hand,      transformMode && operation == ImGuizmo::OPERATION(-1));
    SetChecked(m_universal, transformMode && operation == ImGuizmo::UNIVERSAL);
    SetChecked(m_translate, transformMode && operation == ImGuizmo::TRANSLATE);
    SetChecked(m_rotate,    transformMode && operation == ImGuizmo::ROTATE);
    SetChecked(m_scale,     transformMode && operation == ImGuizmo::SCALE);

    auto* object = m_selection ? dynamic_cast<GameObject*>(m_selection->GetSerializable())
                               : nullptr;
    const bool hasSprite = object && object->GetComponent<SpriteRenderer>();
    const bool hasCollider = object && (object->GetComponent<BoxCollider>() ||
                                        object->GetComponent<CircleCollider>() ||
                                        object->GetComponent<CapsuleCollider>() ||
                                        object->GetComponent<ChainCollider>() ||
                                        object->GetComponent<TileMapCollider>());
    auto* tileEditor = object ? object->GetComponent<TileMapEditor>() : nullptr;
    const bool hasTilemap = tileEditor &&
        Engine::Get()->GetActiveContainer()->GetMode() == Container::Mode::Editor;
    if (!hasTilemap && gizmos->GetEditMode() == GizmosManager::EditMode::Tilemap)
        gizmos->SetEditMode(GizmosManager::EditMode::Transform);

    // isVisibleTo(this), not isHidden(): Refresh runs once from the constructor,
    // before this widget is ever shown, and isHidden() is true for every
    // not-yet-shown child regardless of what it will do when the parent appears.
    // isVisibleTo answers the question actually being asked -- "would this show
    // if the parent were shown" -- which is well defined before the first show.
    // setVisible itself stays unconditional (it is idempotent); only the
    // relayout is gated.
    const bool sizeChanged = m_spriteBox->isVisibleTo(this) != hasSprite ||
                             m_collider->isVisibleTo(this)  != hasCollider ||
                             m_tilemap->isVisibleTo(this)   != hasTilemap;
    m_spriteBox->setVisible(hasSprite);
    m_collider->setVisible(hasCollider);
    m_tilemap->setVisible(hasTilemap);
    SetChecked(m_spriteBox, gizmos->GetEditMode() == GizmosManager::EditMode::SpriteBox);
    SetChecked(m_collider,  gizmos->GetEditMode() == GizmosManager::EditMode::Collider);
    SetChecked(m_tilemap,   gizmos->GetEditMode() == GizmosManager::EditMode::Tilemap);

    if (auto* strip = dynamic_cast<SceneSectionStrip*>(parentWidget()))
        strip->palette->SetEditor(hasTilemap && gizmos->GetEditMode() == GizmosManager::EditMode::Tilemap
            ? tileEditor->GetID() : std::string{});

    if (sizeChanged) {
        adjustSize();
        ClampToParent();
    }
}

namespace {
QPixmap TilePaletteThumbnail(const std::string& spriteId, bool erase)
{
    if (!erase) return spriteId.empty() ? QPixmap{} : AssetThumbnails::forSpritePreview(spriteId);
    QPixmap icon(42, 42);
    icon.fill(QColor(55, 55, 55));
    QPainter painter(&icon);
    painter.setPen(QPen(QColor(240, 110, 95), 3));
    painter.drawLine(8, 8, 34, 34);
    return icon;
}
}

SceneTilePalette::SceneTilePalette(QWidget* parent)
    : SceneOverlayToolbar(parent, Qt::Horizontal, QStringLiteral("tilePalette"), /*movable=*/false)
{
    setObjectName("SceneTilePalette");

    const int height = dynamic_cast<SceneSectionStrip*>(parent) ? kDockControlSize : kControlHeight;
    m_tilePickerButton = new QToolButton(this);
    m_tilePickerButton->setObjectName("SceneTilePickerButton");
    m_tilePickerButton->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    m_tilePickerButton->setIconSize(QSize(16, 16));
    m_tilePickerButton->setFixedHeight(height);
    m_tilePickerButton->setToolTip("Select tile (None erases)");
    AddControl(m_tilePickerButton);
    connect(m_tilePickerButton, &QToolButton::clicked, this, [this] {
        const auto noneId = std::to_string(EMPTY_TILE_ID);
        std::vector<std::pair<std::string, std::string>> items{{"None", noneId}};
        for (const auto& [id, name, spriteId] : m_tiles)
            items.emplace_back(name, std::to_string(id));
        auto* picker = new AssetPickerWidget(std::move(items),
            [tiles = m_tiles, noneId](const std::string& id) {
                if (id == noneId) return TilePaletteThumbnail({}, true);
                for (const auto& [tileId, name, spriteId] : tiles)
                    if (std::to_string(tileId) == id) return TilePaletteThumbnail(spriteId, false);
                return QPixmap{};
            }, nullptr, m_tilePickerButton);
        picker->setFixedSize(360, 260);
        picker->setCellSize(36);
        picker->setSelectedId(std::to_string(TilePaintState::Get().selectedTileId));
        picker->onSelected = [this](const std::string& id) {
            m_userSelectedTile = true;
            TilePaintState::Get().selectedTileId = QString::fromStdString(id).toUInt();
            m_built = false;
            Refresh();
        };
        picker->showAt(m_tilePickerButton->mapToGlobal(QPoint(0, m_tilePickerButton->height())));
    });

    auto* brushEditor = new QSpinBox(this);
    brushEditor->setObjectName("SceneTileBrushSize");
    brushEditor->setRange(1, 16);
    brushEditor->setValue(TilePaintState::Get().brushSize);
    brushEditor->setFixedHeight(height);
    brushEditor->setToolTip("Paint size (cells)");
    brushEditor->setAccessibleName("Paint size");
    connect(brushEditor, &QSpinBox::valueChanged, this, [](int size) {
        TilePaintState::Get().brushSize = size;
    });
    AddControl(brushEditor);

    m_refreshTimer = new QTimer(this);
    m_refreshTimer->setInterval(250);
    connect(m_refreshTimer, &QTimer::timeout, this, [this] { Refresh(); });
    hide();
}

void SceneTilePalette::SetEditor(const std::string& componentId)
{
    if (m_componentId != componentId) {
        m_componentId = componentId;
        m_tileSetId.clear();
        m_tiles.clear();
        m_built = false;
        m_userSelectedTile = false;
        TilePaintState::Get().componentId = componentId;
        TilePaintState::Get().selectedTileId = EMPTY_TILE_ID;
    }
    setVisible(!componentId.empty());
    if (componentId.empty()) {
        m_refreshTimer->stop();
    } else {
        Refresh();
        m_refreshTimer->start();
        raise();
    }
}

void SceneTilePalette::Refresh()
{
    if (m_componentId.empty()) return;
    auto* container = Engine::Get()->GetActiveContainer();
    auto* registry = container ? container->FindSystem<Registry>() : nullptr;
    auto* editor = registry ? registry->Find<TileMapEditor>(m_componentId) : nullptr;
    TileSet* set = editor ? editor->GetTileSet() : nullptr;
    const std::string setId = set ? set->GetID() : std::string{};
    std::vector<std::tuple<TileId, std::string, std::string>> tiles;
    if (set) {
        for (const auto& [id, tile] : set->GetTiles()) {
            const auto canPreview = [](const std::string& spriteId) {
                auto* sprite = spriteId.empty() ? nullptr : AssetManager::Get().GetSprite(spriteId);
                return sprite && sprite->GetTexture();
            };
            std::string previewSprite;
            if (canPreview(tile.defaultSpriteId)) {
                previewSprite = tile.defaultSpriteId;
            } else {
                for (const auto& rule : tile.autoTileRules) {
                    if (rule.outputType != TileOutputType::Fixed) {
                        const auto candidate = std::find_if(rule.spriteIds.begin(), rule.spriteIds.end(), canPreview);
                        if (candidate != rule.spriteIds.end()) {
                            previewSprite = *candidate;
                            break;
                        }
                    }
                    if (canPreview(rule.spriteId)) {
                        previewSprite = rule.spriteId;
                        break;
                    }
                }
            }
            tiles.emplace_back(id, tile.name, previewSprite);
        }
        std::sort(tiles.begin(), tiles.end());
    }
    if (m_built && m_tileSetId == setId && m_tiles == tiles) return;
    m_built = true;
    m_tileSetId = setId;
    m_tiles = std::move(tiles);

    TileId selected = TilePaintState::Get().selectedTileId;
    if (selected != EMPTY_TILE_ID &&
        std::none_of(m_tiles.begin(), m_tiles.end(), [selected](const auto& tile) {
            return std::get<0>(tile) == selected;
        }))
        selected = EMPTY_TILE_ID;
    if (selected == EMPTY_TILE_ID && !m_userSelectedTile && !m_tiles.empty())
        selected = std::get<0>(m_tiles.front());

    QString label = QStringLiteral("None");
    std::string previewSprite;
    for (const auto& [id, name, spriteId] : m_tiles) {
        if (id != selected) continue;
        label = QString::fromStdString(name);
        previewSprite = spriteId;
        break;
    }
    m_tilePickerButton->setText(label);
    m_tilePickerButton->setIcon(QIcon(TilePaletteThumbnail(previewSprite, selected == EMPTY_TILE_ID)));
    TilePaintState::Get().selectedTileId = selected;
}

// ═════════════════════════════════════════════════════════════════════════════
// SceneViewOptionsToolbar
// ═════════════════════════════════════════════════════════════════════════════

SceneViewOptionsToolbar::SceneViewOptionsToolbar(QWidget* parent)
    : SceneOverlayToolbar(parent, Qt::Horizontal, QStringLiteral("viewOptions"), /*movable=*/false)
{
    m_lighting = AddButton(ICON_FA_LIGHTBULB,
                           "Lighting\nOff renders the Scene view unshaded. The Game view "
                           "and play mode stay lit.");
    connect(m_lighting, &QToolButton::clicked, this, [](bool checked) {
        EditSetting<bool>("sceneview.lighting", "Toggle Scene Lighting",
            [] { return SceneViewGui::Get()->IsSceneLightingEnabled(); },
            [](const bool& v) { SceneViewGui::Get()->SetSceneLightingEnabled(v); },
            checked);
    });

    AddSeparator();

    m_gizmos = AddButton(ICON_FA_EYE,
                         "Gizmos\nShow camera, light, audio and icon overlays. Transform "
                         "gizmos are always shown.");
    connect(m_gizmos, &QToolButton::clicked, this, [](bool checked) {
        EditSetting<bool>("gizmos.enabled", "Toggle Gizmos",
            [] { return GizmoSettings::Get().IsEnabled(); },
            [](const bool& v) { GizmoSettings::Get().SetEnabled(v); },
            checked);
    });

    m_gizmoMenu = AddButton(ICON_FA_CARET_DOWN, "Choose which gizmos are shown");
    m_gizmoMenu->setCheckable(false);
    m_gizmoMenu->setFixedWidth(16);
    connect(m_gizmoMenu, &QToolButton::clicked, this, [this] { ShowGizmoMenu(); });

    AddSeparator();

    m_snap = AddButton(ICON_FA_MAGNET,
                       "Snap\nAlways snap using the increments below; Ctrl snaps one drag.");
    connect(m_snap, &QToolButton::clicked, this, [](bool checked) {
        EditSetting<bool>("grid.snapEnabled", "Toggle Snapping",
            [] { return GridSettings::Get().IsSnapEnabled(); },
            [](const bool& v) { GridSettings::Get().SetSnapEnabled(v); },
            checked);
    });

    m_grid = AddButton(ICON_FA_BORDER_ALL,
                       "Grid visibility\nHiding the grid does not disable snapping.");
    connect(m_grid, &QToolButton::clicked, this, [](bool checked) {
        EditSetting<bool>("grid.visible", "Toggle Grid",
            [] { return GridSettings::Get().IsVisible(); },
            [](const bool& v) { GridSettings::Get().SetVisible(v); },
            checked);
    });

    AddSeparator();

    // The four numeric fields record as MERGEABLE edits: a spinbox fires on every
    // keystroke and every arrow repeat, so typing "4096" would otherwise leave
    // four separate entries ("4", "40", "409", "4096") for one edit.
    BindFloatProperty(
        [] { return GridSettings::Get().GetCellSize(); },
        [](float value) {
            EditSetting<float>("grid.cellSize", "Change Cell Size",
                [] { return GridSettings::Get().GetCellSize(); },
                [](const float& v) { GridSettings::Get().SetCellSize(v); },
                value, /*mergeable=*/true);
        },
        Properties::PropDesc().Tag(Properties::Tags::INT).Range(1.0f, 4096.0f).Step(1.0f),
        "Cell size\nGrid spacing in world units.");

    BindFloatProperty(
        [] { return GridSettings::Get().GetMoveSnap(); },
        [](float value) {
            EditSetting<float>("grid.moveSnap", "Change Move Snap",
                [] { return GridSettings::Get().GetMoveSnap(); },
                [](const float& v) { GridSettings::Get().SetMoveSnap(v); },
                value, /*mergeable=*/true);
        },
        Properties::PropDesc().Tag(Properties::Tags::FLOAT).Range(0.01f, 4096.0f).Step(0.01f),
        "Move snap\nIncrement in world units.");

    BindFloatProperty(
        [] { return GridSettings::Get().GetRotateSnap(); },
        [](float value) {
            EditSetting<float>("grid.rotateSnap", "Change Rotate Snap",
                [] { return GridSettings::Get().GetRotateSnap(); },
                [](const float& v) { GridSettings::Get().SetRotateSnap(v); },
                value, /*mergeable=*/true);
        },
        Properties::PropDesc().Tag(Properties::Tags::INT).Range(1.0f, 180.0f).Step(1.0f),
        "Rotate snap\nIncrement in degrees.");

    BindFloatProperty(
        [] { return GridSettings::Get().GetScaleSnap(); },
        [](float value) {
            EditSetting<float>("grid.scaleSnap", "Change Scale Snap",
                [] { return GridSettings::Get().GetScaleSnap(); },
                [](const float& v) { GridSettings::Get().SetScaleSnap(v); },
                value, /*mergeable=*/true);
        },
        Properties::PropDesc().Tag(Properties::Tags::FLOAT).Range(0.01f, 10.0f).Step(0.01f),
        "Scale snap\nIncrement as a multiplier.");

    m_match = AddButton(ICON_FA_LINK,
                        "Match move snap to cell size\nObjects will land on grid lines.");
    m_match->setCheckable(false);
    connect(m_match, &QToolButton::clicked, this, [] {
        // Recorded as a move-snap edit rather than as "run MatchMoveSnapToCell":
        // undoing has to restore the PREVIOUS move snap, and re-running the match
        // in reverse cannot express that. Not mergeable -- one click, one entry.
        EditSetting<float>("grid.moveSnap", "Match Move Snap To Cell",
            [] { return GridSettings::Get().GetMoveSnap(); },
            [](const float& v) { GridSettings::Get().SetMoveSnap(v); },
            GridSettings::Get().GetCellSize());
    });

    // No selection dependency here, so both sources are process-global singletons
    // that outlive the play-mode swap -- no rewiring, no lifetime hazards.
    SubscribeTo(&GridSettings::Get(),  GridSettings::CHANGED_EVENT,  [this] { Refresh(); });
    SubscribeTo(&GizmoSettings::Get(), GizmoSettings::CHANGED_EVENT, [this] { Refresh(); });

    Refresh();
}

void SceneViewOptionsToolbar::ShowGizmoMenu()
{
    auto& settings = GizmoSettings::Get();

    QMenu menu(this);

    // Built by looping to Count rather than listed here, so adding a category in
    // GizmoSettings shows up without an edit on this side.
    for (int i = 0; i < static_cast<int>(GizmoSettings::Category::Count); ++i) {
        const auto category = static_cast<GizmoSettings::Category>(i);
        QAction* action = menu.addAction(
            QString::fromUtf8(GizmoSettings::CategoryLabel(category)));
        action->setCheckable(true);
        action->setChecked(settings.IsCategoryVisible(category));
        // Greyed rather than hidden when the master toggle is off: the ticks
        // still show which set will come back when it is switched on again.
        action->setEnabled(settings.IsEnabled());
        connect(action, &QAction::toggled, this, [category](bool checked) {
            // The key is per-category so two categories toggled in quick
            // succession can never fold into each other -- though nothing here
            // is mergeable anyway, since each tick is one deliberate action.
            const std::string label = GizmoSettings::CategoryLabel(category);
            EditSetting<bool>("gizmos.category." + label,
                "Toggle " + label + " Gizmos",
                [category] { return GizmoSettings::Get().IsCategoryVisible(category); },
                [category](const bool& v) {
                    GizmoSettings::Get().SetCategoryVisible(category, v);
                },
                checked);
        });
    }

    // This DOES spin a nested QEventLoop, so it is worth being explicit about
    // why the "never exec() a dialog" rule in Editor/CLAUDE.md does not bite.
    //
    // That rule exists because a nested loop keeps firing frameSwapped ->
    // FrameTick -> Engine::Update -> JobSystem::Pump; the hazard is re-entering
    // the pump from INSIDE a job step. This menu opens from an ordinary
    // user click on the Qt event loop, never from within a job, so the pump runs
    // normally rather than re-entrantly -- the same position the existing
    // button-menu idiom in ProperyFactory.hpp occupies.
    //
    // If this ever needs to be opened from inside a job step, switch to
    // QMenu::popup() (non-blocking, needs an owned menu) rather than relaxing
    // the rule.
    menu.exec(mapToGlobal(m_gizmoMenu->geometry().bottomLeft()));
}

void SceneViewOptionsToolbar::Refresh()
{
    SceneOverlayToolbar::Refresh();

    SetChecked(m_lighting, SceneViewGui::Get()->IsSceneLightingEnabled());

    auto& gizmoSettings = GizmoSettings::Get();
    SetChecked(m_gizmos, gizmoSettings.IsEnabled());

    auto& grid = GridSettings::Get();
    SetChecked(m_snap, grid.IsSnapEnabled());
    SetChecked(m_grid, grid.IsVisible());

    // The link button is only meaningful while the two values disagree.
    // isVisibleTo(this) rather than isHidden() -- see the note in
    // SceneToolsToolbar::Refresh. setVisible is unconditional; only the relayout
    // is gated on an actual change.
    const bool showMatch = grid.GetMoveSnap() != grid.GetCellSize();
    const bool sizeChanged = m_match->isVisibleTo(this) != showMatch;
    m_match->setVisible(showMatch);
    if (sizeChanged) {
        adjustSize();
        ClampToParent();
    }
}

// ═════════════════════════════════════════════════════════════════════════════
// GameViewToolbar
// ═════════════════════════════════════════════════════════════════════════════

GameViewToolbar::GameViewToolbar(QWidget* parent)
    // Empty settings key: a pinned bar has no placement worth remembering.
    : SceneOverlayToolbar(parent, Qt::Horizontal, QString(), /*movable=*/false)
{
    m_combo = AddComboBox("Aspect ratio / resolution", 150);

    connect(m_combo, &QComboBox::currentIndexChanged, this, [this](int row) {
        if (!onIndexChanged || row < 0) return;
        const QVariant payload = m_combo->itemData(row);
        if (!payload.isValid()) return;      // a separator row
        onIndexChanged(payload.toInt());
    });
}

void GameViewToolbar::SetItems(const QStringList& labels, int separatorBefore)
{
    QSignalBlocker blocker(m_combo);   // populating must not fire onIndexChanged
    m_combo->clear();

    for (int i = 0; i < labels.size(); ++i) {
        if (i == separatorBefore)
            m_combo->insertSeparator(m_combo->count());
        // The caller's index travels as item data. A separator occupies a row of its
        // own, so past that point row != index and reading currentIndex() would select
        // the wrong preset -- this is what keeps the two from drifting.
        m_combo->addItem(labels.at(i), i);
    }
}

void GameViewToolbar::SetCurrentIndex(int index)
{
    QSignalBlocker blocker(m_combo);
    const int row = m_combo->findData(index);
    if (row >= 0) m_combo->setCurrentIndex(row);
}
