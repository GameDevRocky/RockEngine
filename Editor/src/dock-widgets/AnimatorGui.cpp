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
#include <QMenu>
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

    // Parameters are the one list here that cannot be committed by assigning the
    // vector. `value` on a parameter is live runtime state, and a rename has to
    // travel through Animator::RenameParameter so every condition naming the old
    // parameter follows it. So this walks the two lists together and routes each
    // difference through the component's own API.
    void CommitParameters(Animator* anim, const std::vector<AnimatorParameter>& next) {
        if (!anim) return;
        std::vector<std::string> names;
        for (const auto& p : anim->GetParameters()) names.push_back(p.name);

        // An appended row arrives default-constructed and unnamed.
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
        for (std::size_t i = 0; i < next.size(); ++i) {
            const std::string& was = names[i];
            const std::string& now = next[i].name;
            if (now != was && !now.empty()) anim->RenameParameter(was, now);
            // No notification for a type or default-value edit, deliberately: it
            // would queue a panel rebuild and pull the row out from under the spin
            // box being dragged. A rename notifies from inside RenameParameter.
            if (auto* p = anim->FindParameter(now.empty() ? was : now)) {
                p->type = next[i].type;
                p->defaultValue = next[i].defaultValue;
            }
        }
    }

    // One parameter as a single list element: name, type, default value. The type
    // used to be fixed at creation by a menu hanging off a "+ Parameter" button; as
    // a combo box in the row it is simply another editable field, which is what let
    // that button go away rather than merely move.
    class AnimatorParameterRowWidget : public PropertyWidget<AnimatorParameter> {
    public:
        AnimatorParameterRowWidget() {
            m_container = new QWidget();
            auto* rl = new QHBoxLayout(m_container);
            rl->setContentsMargins(0, 0, 0, 0);
            rl->setSpacing(3);

            m_name = new QLineEdit(m_container);
            m_name->setPlaceholderText("name");
            rl->addWidget(m_name, 1);

            m_type = new QComboBox(m_container);
            m_type->addItems({ "Float", "Int", "Bool", "Trigger" });
            rl->addWidget(m_type);

            m_spin = new QDoubleSpinBox(m_container);
            m_spin->setRange(-1e6, 1e6);
            m_spin->setFixedWidth(70);
            rl->addWidget(m_spin);

            m_check = new QCheckBox(m_container);
            rl->addWidget(m_check);

            // The name commits on editingFinished, not per keystroke: a rename goes
            // through Animator::RenameParameter, which rewrites every condition
            // naming the old parameter, and doing that per keystroke would rename
            // through "s", "sp", "spe" on the way to "speed".
            QObject::connect(m_name, &QLineEdit::editingFinished, m_name,
                             [this]() { publish(); });
            QObject::connect(m_type, &QComboBox::currentIndexChanged, m_type,
                             [this](int) { applyType(); publish(); });
            QObject::connect(m_spin, &QDoubleSpinBox::valueChanged, m_spin,
                             [this](double) { publish(); });
            QObject::connect(m_check, &QCheckBox::toggled, m_check,
                             [this](bool) { publish(); });
        }

        QWidget* GetWidget() override { return m_container; }
        bool IsValid() override { return !m_container.isNull(); }

        void SetValue(const AnimatorParameter& v) override {
            m_value = v;
            QSignalBlocker b1(m_name), b2(m_type), b3(m_spin), b4(m_check);
            m_name->setText(QString::fromStdString(v.name));
            m_type->setCurrentIndex(static_cast<int>(v.type));
            m_spin->setValue(v.defaultValue);
            m_check->setChecked(v.defaultValue != 0.0f);
            applyType();
        }

        AnimatorParameter GetValue() override { return read(); }

    private:
        AnimatorParameter::Type type() const {
            return static_cast<AnimatorParameter::Type>(m_type->currentIndex());
        }
        bool numeric() const {
            return type() == AnimatorParameter::Type::Float
                || type() == AnimatorParameter::Type::Int;
        }

        // Float/Int get the spin box, Bool/Trigger the checkbox -- one value cell
        // either way, so the rows stay aligned down the panel.
        void applyType() {
            m_spin->setDecimals(type() == AnimatorParameter::Type::Int ? 0 : 3);
            m_spin->setVisible(numeric());
            m_check->setVisible(!numeric());
        }

        AnimatorParameter read() const {
            AnimatorParameter p = m_value;   // preserves the runtime `value` field
            p.name = m_name->text().toStdString();
            p.type = type();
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
        QComboBox* m_type = nullptr;
        QDoubleSpinBox* m_spin = nullptr;
        QCheckBox* m_check = nullptr;
    };

    // One condition as a single list element: which parameter, how it is compared,
    // and to what. The choices are read when the row is built, so a row always
    // offers exactly the parameters the animator currently has.
    class AnimatorConditionRowWidget : public PropertyWidget<AnimatorCondition> {
    public:
        explicit AnimatorConditionRowWidget(const QStringList& parameterNames) {
            m_container = new QWidget();
            auto* rl = new QHBoxLayout(m_container);
            rl->setContentsMargins(0, 0, 0, 0);
            rl->setSpacing(2);

            m_param = new QComboBox(m_container);
            m_param->addItems(parameterNames);
            rl->addWidget(m_param, 1);

            m_mode = new QComboBox(m_container);
            m_mode->addItems({ ">", "<", "==", "!=", "true", "false" });
            rl->addWidget(m_mode);

            m_threshold = new QDoubleSpinBox(m_container);
            m_threshold->setRange(-1e6, 1e6);
            m_threshold->setFixedWidth(60);
            rl->addWidget(m_threshold);

            QObject::connect(m_param, &QComboBox::currentTextChanged, m_param,
                             [this](const QString&) { publish(); });
            QObject::connect(m_mode, &QComboBox::currentIndexChanged, m_mode,
                             [this](int) { publish(); });
            QObject::connect(m_threshold, &QDoubleSpinBox::valueChanged, m_threshold,
                             [this](double) { publish(); });
        }

        QWidget* GetWidget() override { return m_container; }
        bool IsValid() override { return !m_container.isNull(); }

        void SetValue(const AnimatorCondition& v) override {
            QSignalBlocker b1(m_param), b2(m_mode), b3(m_threshold);
            // An appended row names nothing yet; show the first parameter so it
            // reads as a real clause instead of a blank one.
            if (v.parameter.empty()) m_param->setCurrentIndex(0);
            else m_param->setCurrentText(QString::fromStdString(v.parameter));
            m_mode->setCurrentIndex(static_cast<int>(v.mode));
            m_threshold->setValue(v.threshold);
        }

        AnimatorCondition GetValue() override {
            AnimatorCondition c;
            c.parameter = m_param->currentText().toStdString();
            c.mode = static_cast<AnimatorCondition::Mode>(m_mode->currentIndex());
            c.threshold = static_cast<float>(m_threshold->value());
            return c;
        }

    private:
        void publish() { if (onChanged) onChanged(GetValue()); }

        QPointer<QWidget> m_container;
        QComboBox* m_param = nullptr;
        QComboBox* m_mode = nullptr;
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
    return new AnimatorConditionRowWidget(QStringList{});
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
    engine->Subscribe([this]() { SubscribeToSelector(); return true; }, Engine::ENTER_PLAY_MODE_EVENT);
    engine->Subscribe([this]() { UpdateForSelection();  return true; }, Engine::EXIT_PLAY_MODE_EVENT);
    SubscribeToSelector();
    std::cout << "AnimatorGui Initialized" << std::endl;
}

void AnimatorGui::SubscribeToSelector() {
    selectionManager->Subscribe([this](std::any) { UpdateForSelection(); return true; },
                                SelectionManager::SELECTION_CHANGED_EVENT);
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

    // Shutdown -> back to the empty state.
    m_animatorSubs.push_back(anim->Subscribe([this]() {
        m_animator = nullptr;
        if (m_canvas) m_canvas->SetAnimator(nullptr);
        m_stack->setCurrentWidget(m_emptyPage);
        return false;   // one-shot
    }, RuntimeObject::SHUTDOWN_EVENT));

    // External structural / parameter / state changes -> refresh the relevant UI.
    m_animatorSubs.push_back(anim->Subscribe([this]() {
        if (m_canvas) m_canvas->update();
        return true;
    }, Animator::GRAPH_CHANGED_EVENT));
    m_animatorSubs.push_back(anim->Subscribe([this]() {
        QMetaObject::invokeMethod(this, [this]{ RebuildParametersPanel(); if (m_canvas) m_canvas->update(); }, Qt::QueuedConnection);
        return true;
    }, Animator::PARAMETERS_CHANGED_EVENT));
    m_animatorSubs.push_back(anim->Subscribe([this]() {
        if (m_canvas) m_canvas->update();   // highlight the live current state in play
        return true;
    }, Animator::STATE_CHANGED_EVENT));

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

    auto params = std::make_unique<ListPropertyWidget<AnimatorParameter>>(
        // Rows come from the Create<AnimatorParameter> specialization above. Not
        // draggable: parameter order carries no meaning, and there is no engine call
        // that reorders them while preserving each one's live value and the
        // conditions that name it.
        Properties::PropDesc(), nullptr, false);
    params->SetValue(m_animator->GetParameters());
    params->onChanged = [this](const std::vector<AnimatorParameter>& v) {
        CommitParameters(m_animator, v);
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

    auto* fps = new QDoubleSpinBox();
    fps->setRange(0.0, 240.0);
    fps->setValue(s->frameRate);
    fps->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    connect(fps, &QDoubleSpinBox::valueChanged, this, [this, stateName](double v) {
        if (m_animator) if (auto* st = m_animator->FindState(stateName)) st->frameRate = static_cast<float>(v);
    });
    AddRow(m_inspectorLayout, m_inspectorRow, "Frame Rate: ", fps);

    auto* speed = new QDoubleSpinBox();
    speed->setRange(0.0, 100.0);
    speed->setSingleStep(0.1);
    speed->setValue(s->speed);
    speed->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    connect(speed, &QDoubleSpinBox::valueChanged, this, [this, stateName](double v) {
        if (m_animator) if (auto* st = m_animator->FindState(stateName)) st->speed = static_cast<float>(v);
    });
    AddRow(m_inspectorLayout, m_inspectorRow, "Speed: ", speed);

    auto* loop = new QCheckBox();
    loop->setChecked(s->loop);
    connect(loop, &QCheckBox::toggled, this, [this, stateName](bool on) {
        if (m_animator) if (auto* st = m_animator->FindState(stateName)) st->loop = on;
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
    // Frames arrive by dragging sprites in, never from an add button: appending a
    // default-constructed element would add an empty slot, not a frame.
    frames->SetAppendEnabled(false);
    frames->SetDropDecoder(&SpriteFramesFromMime, "Drag sprites here");
    frames->SetValue(s->frames);
    frames->onChanged = [this, stateName](const std::vector<std::string>& v) {
        if (!m_animator) return;
        if (auto* st = m_animator->FindState(stateName)) {
            // The list owns the order, so every edit -- drop, reorder, remove,
            // retarget one slot -- arrives as the finished vector. Assigning it is
            // precisely what the component's own frame mutators do.
            st->frames = v;
            m_animator->NotifyGraphChanged();
        }
    };
    QWidget* framesWidget = frames->GetWidget();
    new PropertyWidgetHolder(std::move(frames), framesWidget);
    AddFullRow(m_inspectorLayout, m_inspectorRow, framesWidget);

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

    QStringList paramNames;
    for (const auto& p : m_animator->GetParameters()) paramNames << QString::fromStdString(p.name);

    auto conds = std::make_unique<ListPropertyWidget<AnimatorCondition>>(
        Properties::PropDesc(),
        [paramNames]() -> PropertyWidget<AnimatorCondition>* {
            return new AnimatorConditionRowWidget(paramNames);
        });
    conds->SetValue(t->conditions);
    conds->onChanged = [this, transitionId](const std::vector<AnimatorCondition>& v) {
        if (!m_animator) return;
        auto* tr = m_animator->FindTransition(transitionId);
        if (!tr) return;
        std::vector<AnimatorCondition> next = v;
        // An appended row is default-constructed and so names no parameter; point it
        // at the first one, which is what the old "Add Condition" button did.
        const auto& params = m_animator->GetParameters();
        if (!params.empty())
            for (auto& c : next)
                if (c.parameter.empty()) c.parameter = params.front().name;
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
