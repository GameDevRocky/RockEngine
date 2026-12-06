#include <QAction>
#include <QComboBox>
#include <QMenu>
#include <QPushButton>
#include <QStackedWidget>
#include <QTest>
#include <gtest/gtest.h>

#include "EditorSceneFixture.hpp"
#include "dock-widgets/AnimatorGui.hpp"
#include "dock-widgets/AnimatorGraphCanvas.hpp"
#include "dock-widgets/InspectorGui.hpp"
#include "engine/components/Animator.hpp"
#include "engine/core/GameObject.hpp"
#include "engine/core/SelectionManager.hpp"

class InspectorLifecycleTest : public EditorSceneTest {};

TEST_F(InspectorLifecycleTest, SelectedObjectSceneUnloadDoesNotUseFreedSubscriptions) {
    auto* inspector = InspectorGui::Get();
    inspector->Init();

    auto* object = new GameObject();
    scene->AddGameObject(object);
    auto* selection = editorContainer->FindSystem<SelectionManager>();
    ASSERT_NE(selection, nullptr);
    selection->Select(object->GetID());
    QTRY_VERIFY_WITH_TIMEOUT(!inspector->findChildren<ObjectHeader*>().empty(), 500);

    const std::string sceneId = scene->GetID();
    sceneManager->UnloadSceneNow(sceneId);
    scene = nullptr;
    registry->FlushPendingShutdowns();

    EXPECT_TRUE(selection->GetSelectedId().empty());
    QTRY_VERIFY_WITH_TIMEOUT(inspector->findChildren<ObjectHeader*>().empty(), 500);
}

using AnimatorLifecycleTest = EditorSceneTest;

TEST_F(AnimatorLifecycleTest, ParameterAddMenusAndConditionRemoveControls) {
    auto* object = new GameObject();
    scene->AddGameObject(object);
    auto* animator = new Animator();
    animator->AddState("Idle");
    animator->AddState("Run");
    auto* transition = animator->AddTransition("Idle", "Run");
    ASSERT_NE(transition, nullptr);
    object->AddComponent(animator);
    auto* selection = editorContainer->FindSystem<SelectionManager>();
    ASSERT_NE(selection, nullptr);

    QWidget window;
    auto* dock = AnimatorGui::Get();
    dock->setParent(&window);
    dock->Init();
    selection->Select(object->GetID());
    auto* parameters = dock->findChild<QWidget*>("AnimatorParametersList");
    ASSERT_NE(parameters, nullptr);
    using Type = AnimatorParameter::Type;
    for (const auto& option : {std::make_pair("ListAddButton", Type::Bool),
                               std::make_pair("ListAppendButton", Type::Trigger)}) {
        auto* button = parameters->findChild<QPushButton*>(option.first);
        ASSERT_NE(button, nullptr);
        const auto oldCount = animator->GetParameters().size();
        button->click();
        auto* menu = button->findChild<QMenu*>("ListAppendMenu");
        ASSERT_NE(menu, nullptr);
        ASSERT_EQ(menu->actions().size(), 4);
        EXPECT_EQ(animator->GetParameters().size(), oldCount);
        auto* action = menu->actions().at(static_cast<int>(option.second));
        EXPECT_EQ(action->text(), option.second == Type::Bool ? "Bool" : "Trigger");
        action->trigger();
        menu->close();
        ASSERT_EQ(animator->GetParameters().size(), oldCount + 1);
        EXPECT_EQ(animator->GetParameters().back().type, option.second);
    }
    EXPECT_TRUE(parameters->findChildren<QComboBox*>().isEmpty());

    auto* canvas = dock->findChild<AnimatorGraphCanvas*>();
    ASSERT_NE(canvas, nullptr);
    transition->conditions.push_back({animator->GetParameters().front().name,
                                      AnimatorCondition::Mode::If, 0.0f});
    // A canvas click updates the highlight, then emits this signal to open the inspector.
    canvas->SelectTransition(transition->id);
    emit canvas->transitionSelected(QString::fromStdString(transition->id));
    auto* conditions = dock->findChild<QWidget*>("AnimatorConditionsList");
    ASSERT_NE(conditions, nullptr);
    EXPECT_NE(conditions->findChild<QPushButton*>("ListRemoveButton"), nullptr);
    auto* removeLast = conditions->findChild<QPushButton*>("ListRemoveLastButton");
    ASSERT_NE(removeLast, nullptr);
    EXPECT_TRUE(removeLast->isEnabled());
    removeLast->click();
    EXPECT_TRUE(transition->conditions.empty());
}

TEST_F(AnimatorLifecycleTest, DestroyingDockBeforeSelectedAnimatorIsSafe) {
    auto* object = new GameObject();
    scene->AddGameObject(object);
    auto* animator = new Animator();
    animator->AddState("Idle");
    object->AddComponent(animator);
    auto* selection = editorContainer->FindSystem<SelectionManager>();
    ASSERT_NE(selection, nullptr);

    {
        QWidget window;
        auto* dock = AnimatorGui::Get();
        dock->setParent(&window);
        dock->Init();
        selection->Select(object->GetID());
        auto* pages = dock->findChild<QStackedWidget*>();
        ASSERT_NE(pages, nullptr);
        ASSERT_EQ(pages->currentIndex(), 1);  // the Animator edit page
        animator->NotifyParametersChanged(); // also leave a queued refresh pending
    }

    // Match editor shutdown: the UI is gone before the engine destroys the scene.
    animator->NotifyGraphChanged();
    sceneManager->UnloadSceneNow(scene->GetID());
    scene = nullptr;
    registry->FlushPendingShutdowns();
    EXPECT_TRUE(selection->GetSelectedId().empty());
}
