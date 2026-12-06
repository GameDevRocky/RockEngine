#include "dock-widgets/AnimatorGui.hpp"
#include "dock-widgets/AnimatorGraphCanvas.hpp"
#include "utils/AssetPickerWidget.hpp"
#include "utils/AssetThumbnails.hpp"
#include "utils/ProperyFactory.hpp"
#include "utils/RefDropFilter.hpp"
#include <QMimeData>
#include <QSignalBlocker>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QGridLayout>
#include <QSplitter>
#include <QScrollArea>
#include <QStackedWidget>
#include <QLabel>
#include <QLineEdit>
#include <QDoubleSpinBox>
#include <QCheckBox>
#include <QComboBox>
#include <QPushButton>
#include <QIcon>
#include <QPainter>
#include <QSlider>
#include <QTimer>
#include <QToolButton>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>
#include "engine/core/Container.hpp"
#include "engine/serialization/Registry.hpp"
#include "engine/core/GameObject.hpp"
#include "engine/core/RuntimeObject.hpp"
#include "engine/components/Animator.hpp"
#include "engine/rendering/core/AssetManager.hpp"
#include "engine/rendering/core/Sprite.hpp"

namespace {
    void clearLayout(QLayout* layout) {
        if (!layout) return;
        QLayoutItem* item;
        while ((item = layout->takeAt(0)) != nullptr) {
            if (QWidget* w = item->widget()) w->deleteLater();
            else if (QLayout* cl = item->layout()) clearLayout(cl);
            delete item;
        }
        // Row stretches are a property of the grid, not of the items, so they
        // survive removal — a stale trailing stretch would otherwise keep pushing
        // the next panel's rows around after a rebuild.
        if (auto* grid = qobject_cast<QGridLayout*>(layout))
            for (int r = 0; r < grid->rowCount(); ++r)
                grid->setRowStretch(r, 0);
    }

    // Sprite ids from a drag payload, in order, dropping any that no longer resolve.
    std::vector<std::string> SpriteFramesFromMime(const QMimeData* mime) {
        std::vector<std::string> ids;
        for (const auto& id : RefDropFilter::SpriteIdsFromMime(mime))
            if (AssetManager::Get().GetSprite(id)) ids.push_back(id);
        return ids;
    }

    class AnimatorFrameViewport : public QWidget {
    public:
        explicit AnimatorFrameViewport(QWidget* parent) : QWidget(parent) {
            setFixedHeight(200);
            setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        }

        void SetFrame(QPixmap pixmap, const QString& message) {
            m_pixmap = std::move(pixmap);
            m_message = message;
            update();
        }

    protected:
        void paintEvent(QPaintEvent*) override {
            QPainter painter(this);
            painter.fillRect(rect(), palette().color(QPalette::Base));
            QColor grid = palette().color(QPalette::Text);
            grid.setAlpha(32);
            painter.setPen(grid);
            constexpr int spacing = 16;
            for (int x = width() / 2 % spacing; x < width(); x += spacing)
                painter.drawLine(x, 0, x, height());
            for (int y = height() / 2 % spacing; y < height(); y += spacing)
                painter.drawLine(0, y, width(), y);
            painter.drawRect(rect().adjusted(0, 0, -1, -1));

            const QRect area = rect().adjusted(8, 8, -8, -8);
            if (area.isEmpty()) return;
            if (m_pixmap.isNull()) {
                painter.setPen(palette().color(QPalette::Text));
                painter.drawText(area, Qt::AlignCenter | Qt::TextWordWrap, m_message);
                return;
            }
            const QSize size = m_pixmap.size().scaled(area.size(), Qt::KeepAspectRatio);
            QRect fitted(QPoint(), size.expandedTo(QSize(1, 1)));
            fitted.moveCenter(area.center());
            painter.drawPixmap(fitted, m_pixmap);
        }

    private:
        QPixmap m_pixmap;
        QString m_message;
    };

    // Editor-only playback. Own a copy of the frame IDs so the timer never needs
    // to touch an Animator or a state that may have been removed or unloaded.
    class AnimatorStatePreview : public QWidget {
    public:
        AnimatorStatePreview() {
            auto* layout = new QVBoxLayout(this);
            layout->setContentsMargins(0, 0, 0, 0);
            layout->setSpacing(4);
            auto* controls = new QHBoxLayout();
            controls->setSpacing(4);
            m_play = new QToolButton(this);
            controls->addWidget(m_play);
            m_timeline = new QSlider(Qt::Horizontal, this);
            m_timeline->setAccessibleName(tr("Preview frame"));
            m_timeline->setPageStep(1);
            m_timeline->setTickPosition(QSlider::TicksBelow);
            controls->addWidget(m_timeline, 1);
            m_frameLabel = new QLabel(this);
            m_frameLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
            controls->addWidget(m_frameLabel);
            layout->addLayout(controls);
            m_viewport = new AnimatorFrameViewport(this);
            layout->addWidget(m_viewport);

            m_timer.setTimerType(Qt::PreciseTimer);
            m_timer.setInterval(8);
            connect(&m_timer, &QTimer::timeout, this, [this] { advance(); });
            connect(m_play, &QToolButton::clicked, this, [this] {
                if (m_timer.isActive()) {
                    setPlaying(false);
                } else if (canPlay()) {
                    if (!m_loop && m_timeline->value() == m_timeline->maximum()) {
                        m_fraction = 0.0;
                        showFrame(0);
                    }
                    setPlaying(true);
                }
            });
            connect(m_timeline, &QSlider::sliderPressed, this, [this] { setPlaying(false); });
            connect(m_timeline, &QSlider::valueChanged, this, [this](int index) {
                setPlaying(false);
                m_fraction = 0.0;
                showFrame(index);
            });
        }

        void SetPlayback(const AnimatorState& state) {
            if (m_timer.isActive()) advance();   // finish elapsed time at the old rate
            const double rate = static_cast<double>(state.frameRate) * state.speed;
            m_rate = state.frameRate > 0.0f && state.speed > 0.0f && std::isfinite(rate)
                ? rate : 0.0;
            m_loop = state.loop;
            updateControls();
        }

        void SetFrames(const std::vector<std::string>& frames) {
            m_frames = frames;
            const int last = std::max(0, static_cast<int>(m_frames.size()) - 1);
            const QSignalBlocker block(m_timeline);
            m_timeline->setRange(0, last);
            m_timeline->setTickInterval(std::max(1, last / 24));
            m_fraction = 0.0;
            m_lastTick = Clock::now();
            m_frameLabel->setMinimumWidth(m_frames.empty() ? 0 :
                m_frameLabel->fontMetrics().horizontalAdvance(tr("Frame %1").arg(last)));
            showFrame(m_timeline->value());
            updateControls();
        }

    protected:
        void hideEvent(QHideEvent* event) override {
            setPlaying(false);
            QWidget::hideEvent(event);
        }

    private:
        using Clock = std::chrono::steady_clock;

        static QIcon playbackIcon(bool playing) {
            QPixmap pixmap(32, 32);
            pixmap.fill(Qt::transparent);
            {
                QPainter painter(&pixmap);
                painter.setRenderHint(QPainter::Antialiasing);
                painter.scale(2.0, 2.0);
                painter.setPen(Qt::NoPen);
                painter.setBrush(Qt::white);
                if (playing) {
                    painter.drawRect(QRectF(4, 3, 3, 10));
                    painter.drawRect(QRectF(9, 3, 3, 10));
                } else {
                    const QPointF triangle[] = {{5, 2}, {13, 8}, {5, 14}};
                    painter.drawPolygon(triangle, 3);
                }
            }
            return QIcon(pixmap);
        }

        bool canPlay() const { return m_frames.size() > 1 && m_rate > 0.0; }

        void updateControls() {
            m_timeline->setEnabled(m_frames.size() > 1);
            if (!canPlay()) m_timer.stop();
            m_play->setEnabled(canPlay());
            const bool playing = m_timer.isActive();
            const QString label = playing ? tr("Pause preview") : tr("Play preview");
            m_play->setIcon(playbackIcon(playing));
            m_play->setAccessibleName(label);
            m_play->setToolTip(label);
        }

        void setPlaying(bool playing) {
            if (playing == m_timer.isActive()) return;
            if (playing) {
                m_lastTick = Clock::now();
                m_timer.start();
            } else {
                m_timer.stop();
            }
            updateControls();
        }

        void advance() {
            const auto now = Clock::now();
            m_fraction += std::chrono::duration<double>(now - m_lastTick).count() * m_rate;
            m_lastTick = now;
            const double steps = std::floor(m_fraction);
            if (steps < 1.0) return;
            m_fraction -= steps;

            const int index = m_timeline->value();
            const int last = m_timeline->maximum();
            // Elapsed time, not timer ticks, drives the index even if a frame renders slowly.
            if (m_loop) {
                const int next = static_cast<int>(std::fmod(index + steps, last + 1.0));
                if (next != index) showFrame(next);
            } else if (steps > last - index) {
                if (index != last) showFrame(last);
                m_fraction = 0.0;
                setPlaying(false);
            } else {
                showFrame(index + static_cast<int>(steps));
            }
        }

        void showFrame(int index) {
            const QSignalBlocker block(m_timeline);
            m_timeline->setValue(index);
            if (m_frames.empty()) {
                m_frameLabel->clear();
                m_viewport->SetFrame({}, tr("No frames to preview"));
                return;
            }
            m_frameLabel->setText(tr("Frame %1").arg(index));
            const auto& id = m_frames[index];
            if (id.empty()) m_viewport->SetFrame({}, tr("No sprite assigned"));
            else m_viewport->SetFrame(AssetThumbnails::forSpritePreview(id), tr("Sprite preview unavailable"));
        }

        QToolButton* m_play = nullptr;
        QSlider* m_timeline = nullptr;
        QLabel* m_frameLabel = nullptr;
        AnimatorFrameViewport* m_viewport = nullptr;
        QTimer m_timer;
        Clock::time_point m_lastTick;
        std::vector<std::string> m_frames;
        double m_rate = 0.0;
        double m_fraction = 0.0;
        bool m_loop = false;
    };

    void AddAnimatorRowColumn(QHBoxLayout* layout, QWidget* widget) {
        // Distribute the available width evenly, regardless of each editor's size hint.
        widget->setSizePolicy(QSizePolicy::Ignored, widget->sizePolicy().verticalPolicy());
        layout->addWidget(widget, 1);
    }

    bool IsNumericParameter(AnimatorParameter::Type type) {
        return type == AnimatorParameter::Type::Float || type == AnimatorParameter::Type::Int;
    }

    AnimatorCondition::Mode DefaultConditionMode(AnimatorParameter::Type type) {
        return IsNumericParameter(type) ? AnimatorCondition::Mode::Greater : AnimatorCondition::Mode::If;
    }

    // Keep the engine's live values and its name-based transition references when
    // applying an edit from the list's authored values.
    void CommitParameters(Animator* anim, const std::vector<AnimatorParameter>& next) {
        if (!anim) return;
        std::vector<std::string> names;
        for (const auto& p : anim->GetParameters()) names.push_back(p.name);

        // The add menu supplies the type; the engine supplies a unique name.
        if (next.size() > names.size()) {
            for (std::size_t i = names.size(); i < next.size(); ++i)
                anim->AddParameter(next[i].name.empty() ? "New Parameter" : next[i].name,
                                   next[i].type);
            return;
        }
        // A removed row shows up as the first index whose name no longer lines up
        // -- or, if every surviving name matches, as the last one.
        if (next.size() < names.size()) {
            std::size_t gone = names.size() - 1;
            for (std::size_t i = 0; i < next.size(); ++i)
                if (next[i].name != names[i]) { gone = i; break; }
            anim->RemoveParameter(names[gone]);
            return;
        }
        std::vector<std::string> nextNames;
        nextNames.reserve(next.size());
        for (const auto& p : next) nextNames.push_back(p.name);
        if (nextNames != names && anim->ReorderParameters(nextNames)) return;

        for (std::size_t i = 0; i < next.size(); ++i) {
            const auto& was = names[i];
            const auto& now = next[i].name;
            auto* p = anim->FindParameter(was);
            if (!p) continue;
            p->defaultValue = next[i].defaultValue;
            if (now != was && !now.empty() && !anim->FindParameter(now))
                anim->RenameParameter(was, now);
        }
    }

    // A parameter row edits the name and default value; its type is chosen on add.
    class AnimatorParameterRowWidget : public PropertyWidget<AnimatorParameter> {
    public:
        AnimatorParameterRowWidget() {
            m_container = new QWidget();
            auto* rl = new QHBoxLayout(m_container);
            rl->setContentsMargins(0, 0, 0, 0);
            rl->setSpacing(3);

            m_name = new QLineEdit(m_container);
            m_name->setPlaceholderText("name");
            AddAnimatorRowColumn(rl, m_name);

            m_valueEditor = new QStackedWidget(m_container);
            m_spin = new QDoubleSpinBox();
            m_spin->setRange(-1e6, 1e6);
            m_valueEditor->addWidget(m_spin);

            auto* checkPage = new QWidget();
            auto* checkLayout = new QHBoxLayout(checkPage);
            checkLayout->setContentsMargins(0, 0, 0, 0);
            m_check = new QCheckBox(checkPage);
            checkLayout->addWidget(m_check, 0, Qt::AlignCenter);
            m_valueEditor->addWidget(checkPage);
            AddAnimatorRowColumn(rl, m_valueEditor);

            // The name commits on editingFinished, not per keystroke: a rename goes
            // through Animator::RenameParameter, which rewrites every condition
            // naming the old parameter, and doing that per keystroke would rename
            // through "s", "sp", "spe" on the way to "speed".
            QObject::connect(m_name, &QLineEdit::editingFinished, m_name,
                             [this]() { publish(); });
            QObject::connect(m_spin, &QDoubleSpinBox::valueChanged, m_spin,
                             [this](double) { publish(); });
            QObject::connect(m_check, &QCheckBox::toggled, m_check,
                             [this](bool) { publish(); });
        }

        QWidget* GetWidget() override { return m_container; }
        bool IsValid() override { return !m_container.isNull(); }

        void SetValue(const AnimatorParameter& v) override {
            m_value = v;
            const QSignalBlocker blockName(m_name), blockSpin(m_spin), blockCheck(m_check);
            m_name->setText(QString::fromStdString(v.name));
            m_spin->setDecimals(v.type == AnimatorParameter::Type::Int ? 0 : 3);
            m_spin->setValue(v.defaultValue);
            m_check->setChecked(v.defaultValue != 0.0f);
            m_valueEditor->setCurrentIndex(numeric() ? 0 : 1);
        }

        AnimatorParameter GetValue() override { return read(); }

    private:
        bool numeric() const { return IsNumericParameter(m_value.type); }

        AnimatorParameter read() const {
            AnimatorParameter p = m_value;   // preserves the runtime `value` field
            p.name = m_name->text().toStdString();
            p.defaultValue = numeric() ? static_cast<float>(m_spin->value())
                                       : (m_check->isChecked() ? 1.0f : 0.0f);
            return p;
        }

        void publish() {
            m_value = read();
            if (onChanged) onChanged(m_value);
        }

        AnimatorParameter m_value;
        QPointer<QWidget> m_container;
        QLineEdit* m_name = nullptr;
        QStackedWidget* m_valueEditor = nullptr;
        QDoubleSpinBox* m_spin = nullptr;
        QCheckBox* m_check = nullptr;
    };

    class AnimatorConditionRowWidget : public PropertyWidget<AnimatorCondition> {
    public:
        explicit AnimatorConditionRowWidget(const std::vector<AnimatorParameter>& parameters) {
            m_container = new QWidget();
            auto* rl = new QHBoxLayout(m_container);
            rl->setContentsMargins(0, 0, 0, 0);
            rl->setSpacing(3);

            m_param = new QComboBox(m_container);
            m_param->setPlaceholderText("Select parameter");
            for (const auto& p : parameters)
                m_param->addItem(QString::fromStdString(p.name), static_cast<int>(p.type));
            AddAnimatorRowColumn(rl, m_param);

            m_mode = new QComboBox(m_container);
            m_mode->setPlaceholderText("Select comparison");
            AddAnimatorRowColumn(rl, m_mode);

            m_valueEditor = new QStackedWidget(m_container);
            m_threshold = new QDoubleSpinBox();
            m_threshold->setRange(-1e6, 1e6);
            m_valueEditor->addWidget(m_threshold);
            m_valueEditor->addWidget(new QWidget());
            AddAnimatorRowColumn(rl, m_valueEditor);

            QObject::connect(m_param, &QComboBox::currentIndexChanged, m_param, [this](int) {
                updateComparisons(m_value.mode, true);
                publish();
            });
            QObject::connect(m_mode, &QComboBox::currentIndexChanged, m_mode, [this](int i) {
                m_threshold->setEnabled(i >= 0);
                publish();
            });
            QObject::connect(m_threshold, &QDoubleSpinBox::valueChanged, m_threshold,
                             [this](double) { publish(); });
        }

        QWidget* GetWidget() override { return m_container; }
        bool IsValid() override { return !m_container.isNull(); }

        void SetValue(const AnimatorCondition& v) override {
            m_value = v;
            const QSignalBlocker blockParam(m_param), blockThreshold(m_threshold);
            const int parameterIndex = v.parameter.empty() && m_param->count() > 0
                ? 0 : m_param->findText(QString::fromStdString(v.parameter));
            m_param->setCurrentIndex(parameterIndex);
            updateComparisons(v.mode, v.parameter.empty());
            m_threshold->setValue(v.threshold);
        }

        AnimatorCondition GetValue() override {
            AnimatorCondition c = m_value;
            if (m_param->currentIndex() >= 0) c.parameter = m_param->currentText().toStdString();
            if (m_mode->currentIndex() >= 0)
                c.mode = static_cast<AnimatorCondition::Mode>(m_mode->currentData().toInt());
            if (m_valueEditor->currentWidget() == m_threshold)
                c.threshold = static_cast<float>(m_threshold->value());
            return c;
        }

    private:
        void updateComparisons(AnimatorCondition::Mode preferred, bool useDefault) {
            using Mode = AnimatorCondition::Mode;
            const QSignalBlocker block(m_mode);
            m_mode->clear();
            const bool hasParameter = m_param->currentIndex() >= 0;
            const auto type = static_cast<AnimatorParameter::Type>(m_param->currentData().toInt());
            const bool numeric = hasParameter && IsNumericParameter(type);
            auto add = [this](const QString& label, Mode mode) {
                m_mode->addItem(label, static_cast<int>(mode));
            };
            if (numeric) {
                add(">", Mode::Greater);
                add("<", Mode::Less);
                add("==", Mode::Equals);
                add("!=", Mode::NotEquals);
            } else if (hasParameter) {
                add("true", Mode::If);
                add("false", Mode::IfNot);
            }
            int index = m_mode->findData(static_cast<int>(preferred));
            if (index < 0 && hasParameter && useDefault)
                index = m_mode->findData(static_cast<int>(DefaultConditionMode(type)));
            m_mode->setCurrentIndex(index);
            m_mode->setEnabled(hasParameter);
            m_threshold->setEnabled(index >= 0);
            m_valueEditor->setCurrentIndex(numeric ? 0 : 1);
        }

        void publish() {
            m_value = GetValue();
            if (onChanged) onChanged(m_value);
        }

        AnimatorCondition m_value;
        QPointer<QWidget> m_container;
        QComboBox* m_param = nullptr;
        QComboBox* m_mode = nullptr;
        QStackedWidget* m_valueEditor = nullptr;
        QDoubleSpinBox* m_threshold = nullptr;
    };
}

// A list reaches its element editor through PropertyFactory::Create<T>, so a list
// of a custom struct registers its row by specializing it -- the same way the
// TileSet and RuntimeBar lists register theirs.
template<>
inline PropertyWidget<AnimatorParameter>* PropertyFactory::Create<AnimatorParameter>(
        const Properties::PropDesc&) {
    return new AnimatorParameterRowWidget();
}

// Condition rows are built through the list's childFactory instead, because each
// one has to be handed the animator's current parameter names. This specialization
// is what lets the branch in appendRow that never runs still link.
template<>
inline PropertyWidget<AnimatorCondition>* PropertyFactory::Create<AnimatorCondition>(
        const Properties::PropDesc&) {
    return new AnimatorConditionRowWidget({});
}

// ─── construction ─────────────────────────────────────────────────────────────

AnimatorGui::AnimatorGui(QWidget* parent) : QWidget(parent) {
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    m_stack = new QStackedWidget(this);
    layout->addWidget(m_stack);

    m_emptyPage = new QWidget(this);
    auto* el = new QVBoxLayout(m_emptyPage);
    auto* lbl = new QLabel("No Animator Selected", m_emptyPage);
    lbl->setAlignment(Qt::AlignCenter);
    lbl->setStyleSheet("color:#808080; font-size:18px;");
    el->addStretch(); el->addWidget(lbl); el->addStretch();
    m_stack->addWidget(m_emptyPage);

    BuildEditPage();
    m_stack->addWidget(m_editPage);

    m_stack->setCurrentWidget(m_emptyPage);
}

void AnimatorGui::BuildEditPage() {
    m_editPage = new QWidget(this);
    auto* v = new QVBoxLayout(m_editPage);
    v->setContentsMargins(4, 4, 4, 4);
    v->setSpacing(4);

    m_editHeader = new QLabel("Animator", m_editPage);
    m_editHeader->setStyleSheet("color:#e0e0e0; font-size:15px; font-weight:bold;");
    v->addWidget(m_editHeader);

    auto* splitter = new QSplitter(Qt::Horizontal, m_editPage);

    // Left: parameters. Grid, not a box, so a parameter's name and its value line
    // up in the same two columns the object Inspector uses.
    auto* paramsScroll = new QScrollArea();
    paramsScroll->setWidgetResizable(true);
    paramsScroll->setMinimumWidth(170);
    auto* paramsContainer = new QWidget();
    m_paramsLayout = new QGridLayout(paramsContainer);
    m_paramsLayout->setContentsMargins(6, 6, 6, 6);
    m_paramsLayout->setHorizontalSpacing(6);
    m_paramsLayout->setVerticalSpacing(4);
    m_paramsLayout->setColumnStretch(0, 1);
    m_paramsLayout->setColumnStretch(1, 1);
    paramsScroll->setWidget(paramsContainer);
    splitter->addWidget(paramsScroll);

    // Center: node canvas.
    m_canvas = new AnimatorGraphCanvas();
    connect(m_canvas, &AnimatorGraphCanvas::stateSelected, this, [this](const QString& n){ ShowStateInspector(n.toStdString()); });
    connect(m_canvas, &AnimatorGraphCanvas::transitionSelected, this, [this](const QString& id){ ShowTransitionInspector(id.toStdString()); });
    connect(m_canvas, &AnimatorGraphCanvas::selectionCleared, this, [this](){ ClearInspector(); });
    splitter->addWidget(m_canvas);

    // Right: selection inspector. Same two-column grid as the object Inspector.
    auto* inspScroll = new QScrollArea();
    inspScroll->setWidgetResizable(true);
    inspScroll->setMinimumWidth(240);
    auto* inspContainer = new QWidget();
    m_inspectorLayout = new QGridLayout(inspContainer);
    m_inspectorLayout->setContentsMargins(6, 6, 6, 6);
    m_inspectorLayout->setHorizontalSpacing(6);
    m_inspectorLayout->setVerticalSpacing(4);
    m_inspectorLayout->setColumnStretch(0, 1);
    m_inspectorLayout->setColumnStretch(1, 1);
    inspScroll->setWidget(inspContainer);
    splitter->addWidget(inspScroll);

    splitter->setStretchFactor(0, 0);
    splitter->setStretchFactor(1, 1);
    splitter->setStretchFactor(2, 0);
    splitter->setSizes({190, 600, 280});
    v->addWidget(splitter, 1);

    ClearInspector();
}

// ─── row helpers (match the object Inspector's grid) ──────────────────────────

void AnimatorGui::AddRow(QGridLayout* grid, int& row, const std::string& label, QWidget* widget) {
    auto* lbl = new QLabel(QString::fromStdString(label));
    auto font = lbl->font();
    font.setBold(true);
    lbl->setFont(font);
    lbl->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    grid->addWidget(lbl, row, 0, Qt::AlignLeft);
    grid->addWidget(widget, row, 1);
    ++row;
}

void AnimatorGui::AddFullRow(QGridLayout* grid, int& row, QWidget* widget) {
    grid->addWidget(widget, row, 0, 1, 2);
    ++row;
}

void AnimatorGui::AddSectionTitle(QGridLayout* grid, int& row, const QString& text, bool spaceAbove) {
    auto* title = new QLabel(text);
    title->setStyleSheet(QString("font-weight:bold; color:#d0d0d0; padding-top:%1px;")
                             .arg(spaceAbove ? 6 : 0));
    AddFullRow(grid, row, title);
}

void AnimatorGui::AddTrailingStretch(QGridLayout* grid, int& row) {
    // A zero-height spacer row that owns all the slack: without it the grid shares
    // extra height between every row and the panel looks loosely spaced.
    grid->setRowStretch(row, 1);
    ++row;
}

// ─── lifecycle / selection following ──────────────────────────────────────────

void AnimatorGui::Init() {
    auto* engine = Engine::Get();
    const QPointer<AnimatorGui> dock(this);
    engine->Subscribe([dock]() {
        if (!dock) return false;
        dock->SubscribeToSelector();
        return true;
    }, Engine::ENTER_PLAY_MODE_EVENT);
    engine->Subscribe([dock]() {
        if (!dock) return false;
        dock->UpdateForSelection();
        return true;
    }, Engine::EXIT_PLAY_MODE_EVENT);
    SubscribeToSelector();
    std::cout << "AnimatorGui Initialized" << std::endl;
}

void AnimatorGui::SubscribeToSelector() {
    const QPointer<AnimatorGui> dock(this);
    selectionManager->Subscribe([dock](std::any) {
        if (!dock) return false;
        dock->UpdateForSelection();
        return true;
    }, SelectionManager::SELECTION_CHANGED_EVENT);
    UpdateForSelection();
}

void AnimatorGui::SyncToSelection() { UpdateForSelection(); }

bool AnimatorGui::IsPlayMode() const {
    Container* c = Engine::Get()->GetActiveContainer();
    return c && c->GetMode() == Container::Mode::Runtime;
}

void AnimatorGui::ClearAnimatorSubscriptions() {
    if (!m_animatorSubs.empty()) {
        Container* active = Engine::Get()->GetActiveContainer();
        Registry* reg = active ? active->FindSystem<Registry>() : nullptr;
        if (Animator* a = reg ? reg->Find<Animator>(m_animatorId) : nullptr)
            for (int id : m_animatorSubs) a->Unsubscribe(id);
    }
    m_animatorSubs.clear();
    m_animatorId.clear();
}

void AnimatorGui::UpdateForSelection() {
    ClearAnimatorSubscriptions();

    GameObject* go = dynamic_cast<GameObject*>(selectionManager->GetSerializable());
    Animator* anim = go ? go->GetComponent<Animator>() : nullptr;
    m_animator = anim;

    if (!anim) {
        if (m_canvas) m_canvas->SetAnimator(nullptr);
        m_stack->setCurrentWidget(m_emptyPage);
        return;
    }

    m_animatorId = anim->GetID();

    // The main window can destroy the dock before engine shutdown notifies its
    // Animator. Observable callbacks don't automatically disconnect with QObject.
    const QPointer<AnimatorGui> dock(this);
    m_animatorSubs.push_back(anim->Subscribe([dock, anim]() {
        if (!dock || dock->m_animator != anim) return false;
        dock->m_animator = nullptr;
        if (dock->m_canvas) dock->m_canvas->SetAnimator(nullptr);
        dock->m_stack->setCurrentWidget(dock->m_emptyPage);
        return false;   // one-shot
    }, RuntimeObject::SHUTDOWN_EVENT));

    // External structural / parameter / state changes -> refresh the relevant UI.
    const auto updateCanvas = [dock, anim]() {
        if (!dock || dock->m_animator != anim) return false;
        if (dock->m_canvas) dock->m_canvas->update();
        return true;
    };
    m_animatorSubs.push_back(anim->Subscribe(updateCanvas, Animator::GRAPH_CHANGED_EVENT));
    m_animatorSubs.push_back(anim->Subscribe([dock, anim]() {
        if (!dock || dock->m_animator != anim) return false;
        QMetaObject::invokeMethod(dock.data(), [dock, anim] {
            if (!dock || dock->m_animator != anim) return;
            dock->RebuildParametersPanel();
            const std::string transitionId = dock->m_inspectorTransitionId;
            if (!transitionId.empty()) dock->ShowTransitionInspector(transitionId);
            if (dock->m_canvas) dock->m_canvas->update();
        }, Qt::QueuedConnection);
        return true;
    }, Animator::PARAMETERS_CHANGED_EVENT));
    m_animatorSubs.push_back(anim->Subscribe(updateCanvas, Animator::STATE_CHANGED_EVENT));

    m_editHeader->setText(QString::fromStdString("Animator — " + (go ? go->GetName() : std::string())));
    if (m_canvas) { m_canvas->SetAnimator(anim); m_canvas->SetEditable(!IsPlayMode()); }
    RebuildParametersPanel();
    ClearInspector();
    m_stack->setCurrentWidget(m_editPage);
}

// ─── parameters panel ─────────────────────────────────────────────────────────

void AnimatorGui::RebuildParametersPanel() {
    if (!m_paramsLayout) return;
    clearLayout(m_paramsLayout);
    m_paramsRow = 0;
    if (!m_animator) return;

    AddSectionTitle(m_paramsLayout, m_paramsRow, "Parameters", false);

    auto params = std::make_unique<ListPropertyWidget<AnimatorParameter>>(Properties::PropDesc());
    params->GetWidget()->setObjectName("AnimatorParametersList");
    using Type = AnimatorParameter::Type;
    params->SetAppendChoices({
        {"Float",   AnimatorParameter{"", Type::Float}},
        {"Int",     AnimatorParameter{"", Type::Int}},
        {"Bool",    AnimatorParameter{"", Type::Bool}},
        {"Trigger", AnimatorParameter{"", Type::Trigger}},
    });
    params->SetValue(m_animator->GetParameters());
    params->onChanged = [this, animator = m_animator, list = params.get()](const std::vector<AnimatorParameter>& v) {
        if (m_animator != animator) return;
        CommitParameters(animator, v);
        // Reflect generated names and rejected renames without rebuilding the rows.
        list->SetValue(animator->GetParameters());
    };
    QWidget* paramsWidget = params->GetWidget();
    new PropertyWidgetHolder(std::move(params), paramsWidget);
    AddFullRow(m_paramsLayout, m_paramsRow, paramsWidget);
    AddTrailingStretch(m_paramsLayout, m_paramsRow);
}

// ─── selection inspector ──────────────────────────────────────────────────────

void AnimatorGui::ClearInspector() {
    m_inspectorState.clear();
    m_inspectorTransitionId.clear();
    if (!m_inspectorLayout) return;
    clearLayout(m_inspectorLayout);
    m_inspectorRow = 0;
    auto* hint = new QLabel("Select a state or transition");
    hint->setStyleSheet("color:#888;");
    hint->setAlignment(Qt::AlignCenter);
    hint->setWordWrap(true);
    AddFullRow(m_inspectorLayout, m_inspectorRow, hint);
    AddTrailingStretch(m_inspectorLayout, m_inspectorRow);
}

void AnimatorGui::ShowStateInspector(const std::string& stateName) {
    m_inspectorState = stateName;
    m_inspectorTransitionId.clear();
    clearLayout(m_inspectorLayout);
    m_inspectorRow = 0;
    if (!m_animator) return;
    AnimatorState* s = m_animator->FindState(stateName);
    if (!s) { m_inspectorState.clear(); return; }

    AddSectionTitle(m_inspectorLayout, m_inspectorRow, "State", false);

    auto* nameEdit = new QLineEdit(QString::fromStdString(s->name));
    connect(nameEdit, &QLineEdit::editingFinished, this, [this, stateName, nameEdit]() {
        const std::string nn = nameEdit->text().toStdString();
        if (!m_animator || nn.empty() || nn == stateName) return;
        m_animator->RenameState(stateName, nn);
        if (m_canvas) m_canvas->SelectState(nn);
        QMetaObject::invokeMethod(this, [this, nn]{ ShowStateInspector(nn); }, Qt::QueuedConnection);
    });
    AddRow(m_inspectorLayout, m_inspectorRow, "Name: ", nameEdit);

    auto* preview = new AnimatorStatePreview();
    preview->SetPlayback(*s);
    preview->SetFrames(s->frames);

    auto* fps = new QDoubleSpinBox();
    fps->setRange(0.0, 240.0);
    fps->setValue(s->frameRate);
    fps->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    connect(fps, &QDoubleSpinBox::valueChanged, preview, [this, stateName, preview](double v) {
        if (auto* st = m_animator ? m_animator->FindState(stateName) : nullptr) {
            st->frameRate = static_cast<float>(v);
            preview->SetPlayback(*st);
        }
    });
    AddRow(m_inspectorLayout, m_inspectorRow, "Frame Rate: ", fps);

    auto* speed = new QDoubleSpinBox();
    speed->setRange(0.0, 100.0);
    speed->setSingleStep(0.1);
    speed->setValue(s->speed);
    speed->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    connect(speed, &QDoubleSpinBox::valueChanged, preview, [this, stateName, preview](double v) {
        if (auto* st = m_animator ? m_animator->FindState(stateName) : nullptr) {
            st->speed = static_cast<float>(v);
            preview->SetPlayback(*st);
        }
    });
    AddRow(m_inspectorLayout, m_inspectorRow, "Speed: ", speed);

    auto* loop = new QCheckBox();
    loop->setChecked(s->loop);
    connect(loop, &QCheckBox::toggled, preview, [this, stateName, preview](bool on) {
        if (auto* st = m_animator ? m_animator->FindState(stateName) : nullptr) {
            st->loop = on;
            preview->SetPlayback(*st);
        }
    });
    AddRow(m_inspectorLayout, m_inspectorRow, "Loop: ", loop);

    // Frames — the one part that earns the full panel width, since each row is
    // itself a label+field pair (the sprite reference widget).
    AddSectionTitle(m_inspectorLayout, m_inspectorRow, "Frames");

    auto frames = std::make_unique<ListPropertyWidget<std::string>>(
        Properties::PropDesc(),
        []() -> PropertyWidget<std::string>* {
            // The widget class the object inspector uses for a SPRITE field, so a
            // frame slot behaves identically to every other asset reference.
            return new ObjectRefPropertyWidget(
                Properties::PropDesc().Tag(Properties::Tags::SPRITE)
                                      .RefType(Properties::Tags::OBJECT_REF));
        });
    frames->ShowRightIndices();
    frames->SetDropDecoder(&SpriteFramesFromMime, "Drag sprites here or use +");
    frames->SetValue(s->frames);
    frames->onChanged = [this, stateName, view = QPointer<AnimatorStatePreview>(preview)](const std::vector<std::string>& v) {
        if (!m_animator) return;
        if (auto* st = m_animator->FindState(stateName)) {
            // Every edit (drop, reorder, remove, or retarget) arrives as a complete list.
            st->frames = v;
            if (view) view->SetFrames(st->frames);
            m_animator->NotifyGraphChanged();
        }
    };
    QWidget* framesWidget = frames->GetWidget();
    new PropertyWidgetHolder(std::move(frames), framesWidget);
    AddFullRow(m_inspectorLayout, m_inspectorRow, framesWidget);

    AddSectionTitle(m_inspectorLayout, m_inspectorRow, "Preview");
    AddFullRow(m_inspectorLayout, m_inspectorRow, preview);
    AddTrailingStretch(m_inspectorLayout, m_inspectorRow);
}

void AnimatorGui::ShowTransitionInspector(const std::string& transitionId) {
    m_inspectorTransitionId = transitionId;
    m_inspectorState.clear();
    clearLayout(m_inspectorLayout);
    m_inspectorRow = 0;
    if (!m_animator) return;
    AnimatorTransition* t = m_animator->FindTransition(transitionId);
    if (!t) { m_inspectorTransitionId.clear(); return; }

    const std::string from = t->fromAnyState ? "Any State" : t->fromState;
    AddSectionTitle(m_inspectorLayout, m_inspectorRow, "Transition", false);

    auto* route = new QLabel(QString::fromStdString(from + "  →  " + t->toState));
    route->setStyleSheet("color:#aaa;");
    route->setWordWrap(true);
    AddFullRow(m_inspectorLayout, m_inspectorRow, route);

    auto* het = new QCheckBox();
    het->setChecked(t->hasExitTime);
    connect(het, &QCheckBox::toggled, this, [this, transitionId](bool on) {
        if (m_animator) if (auto* tr = m_animator->FindTransition(transitionId)) tr->hasExitTime = on;
    });
    AddRow(m_inspectorLayout, m_inspectorRow, "Has Exit Time: ", het);

    auto* exit = new QDoubleSpinBox();
    exit->setRange(0.0, 1.0);
    exit->setSingleStep(0.05);
    exit->setValue(t->exitTime);
    exit->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    connect(exit, &QDoubleSpinBox::valueChanged, this, [this, transitionId](double v) {
        if (m_animator) if (auto* tr = m_animator->FindTransition(transitionId)) tr->exitTime = static_cast<float>(v);
    });
    AddRow(m_inspectorLayout, m_inspectorRow, "Exit Time: ", exit);

    AddSectionTitle(m_inspectorLayout, m_inspectorRow, "Conditions");

    auto conds = std::make_unique<ListPropertyWidget<AnimatorCondition>>(
        Properties::PropDesc(),
        [parameters = m_animator->GetParameters()]() -> PropertyWidget<AnimatorCondition>* {
            return new AnimatorConditionRowWidget(parameters);
        });
    conds->GetWidget()->setObjectName("AnimatorConditionsList");
    conds->SetValue(t->conditions);
    conds->onChanged = [this, transitionId, list = conds.get()](const std::vector<AnimatorCondition>& v) {
        if (!m_animator) return;
        auto* tr = m_animator->FindTransition(transitionId);
        if (!tr) return;
        std::vector<AnimatorCondition> next = v;
        // New clauses start on the first parameter with an operator valid for its type.
        const auto& params = m_animator->GetParameters();
        if (!params.empty()) {
            for (auto& c : next) {
                if (!c.parameter.empty()) continue;
                c.parameter = params.front().name;
                c.mode = DefaultConditionMode(params.front().type);
            }
        }
        list->SetValue(next);
        tr->conditions = std::move(next);
        m_animator->NotifyGraphChanged();
    };
    QWidget* condsWidget = conds->GetWidget();
    new PropertyWidgetHolder(std::move(conds), condsWidget);
    AddFullRow(m_inspectorLayout, m_inspectorRow, condsWidget);

    auto* delT = new QPushButton("Delete Transition");
    connect(delT, &QPushButton::clicked, this, [this, transitionId]() {
        if (m_animator) m_animator->RemoveTransition(transitionId);
        if (m_canvas) m_canvas->ClearSelection();
        QMetaObject::invokeMethod(this, [this]{ ClearInspector(); }, Qt::QueuedConnection);
    });
    AddFullRow(m_inspectorLayout, m_inspectorRow, delT);

    AddTrailingStretch(m_inspectorLayout, m_inspectorRow);
}
