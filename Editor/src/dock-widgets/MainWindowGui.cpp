#include "dock-widgets/MainWindowGui.hpp"
#include "dock-widgets/ConsoleGui.hpp"
#include "dock-widgets/GameViewGui.hpp"
#include "dock-widgets/SceneViewGui.hpp"
#include "utils/NavigationHistory.hpp"
#include "dock-widgets/HierarchyGui.hpp"
#include "dock-widgets/InspectorGui.hpp"
#include "dock-widgets/FileExplorerGui.hpp"
#include "dock-widgets/FolderViewGui.hpp"
#include "dock-widgets/RuntimeBar.hpp"
#include "dock-widgets/MenuBar.hpp"
#include "dock-widgets/AnimatorGui.hpp"
#include "dock-widgets/SpriteEditor.hpp"
#include "dock-widgets/AiChatGui.hpp"
#include "engine/rendering/core/AssetManager.hpp"
#include "Editor.hpp"
#include <QOpenGLWidget>
#include <QStyle>
#include <QToolBar>
#include <QVBoxLayout>
#include "dock-widgets/SceneToolbars.hpp"

MainWindow::MainWindow(QWidget* parent) : QMainWindow(parent){}
MainWindow::~MainWindow() = default;

void MainWindow::Init()
{
    ConsoleGui* console_widget = ConsoleGui::Get();
    GameViewGui* game_view = GameViewGui::Get();
    SceneViewGui* scene_view = SceneViewGui::Get();
    HierarchyGui* hierarchy = HierarchyGui::Get();
    InspectorGui* inspector = InspectorGui::Get();
    FileExplorerGui* file_explorer = FileExplorerGui::Get();
    FolderViewGui* folder_view = FolderViewGui::Get();
    RuntimeBar* runtime_bar = RuntimeBar::Get();
    MenuBar* menu_bar = MenuBar::Get();
    AnimatorGui* animator_gui = AnimatorGui::Get();
    AiChatGui* ai_chat = AiChatGui::Get();

    console_widget->Init();
    game_view->Init();
    scene_view->Init();
    hierarchy->Init();
    inspector->Init();
    file_explorer->Init();
    folder_view->Init();
    runtime_bar->Init();
    menu_bar->Init();
    animator_gui->Init();
    ai_chat->Init();

    setMenuBar(menu_bar);

    std::cout << "All Widgets Initialized" << std::endl;
    
    connect(file_explorer, &FileExplorerGui::RaiseFolderView, this, [this]() {
        folderViewDock->raise();
    });
    connect(folder_view, &FolderViewGui::InspectFileRequested,
            inspector, &InspectorGui::InspectFile);

    viewportArea = new QMainWindow(this);
    viewportArea->setWindowFlags(Qt::Widget);
    viewportArea->setDockNestingEnabled(true);
    viewportArea->setDockOptions(QMainWindow::AllowTabbedDocks | QMainWindow::AllowNestedDocks);

    sceneviewDock = new QDockWidget("Scene", viewportArea);
    sceneviewDock->setObjectName("SceneViewDock");
    auto* sceneContent = new QWidget(sceneviewDock);
    auto* sceneLayout = new QVBoxLayout(sceneContent);
    sceneLayout->setContentsMargins(0, 0, 0, 0);
    sceneLayout->setSpacing(0);
    sceneLayout->addWidget(CreateSceneDockToolbar(sceneContent, scene_view));
    sceneLayout->addWidget(scene_view, 1);
    sceneviewDock->setWidget(sceneContent);
   
    sceneviewDock->setFeatures(QDockWidget::DockWidgetMovable | QDockWidget::DockWidgetFloatable);
    viewportArea->addDockWidget(Qt::LeftDockWidgetArea, sceneviewDock);

    gameviewDock = new QDockWidget("Game", viewportArea);
    gameviewDock->setObjectName("GameViewDock");
    auto* gameContent = new QWidget(gameviewDock);
    auto* gameLayout = new QVBoxLayout(gameContent);
    gameLayout->setContentsMargins(0, 0, 0, 0);
    gameLayout->setSpacing(0);
    gameLayout->addWidget(game_view->CreateToolbar(gameContent));
    gameLayout->addWidget(game_view, 1);
    gameviewDock->setWidget(gameContent);
    gameviewDock->setFeatures(QDockWidget::DockWidgetMovable | QDockWidget::DockWidgetFloatable);
    viewportArea->addDockWidget(Qt::LeftDockWidgetArea, gameviewDock);

    viewportArea->tabifyDockWidget(sceneviewDock, gameviewDock);
    sceneviewDock->raise();

    setCentralWidget(viewportArea);

    // Among tabified docks only the raised one is visible, so this signal is also the
    // "viewport tab changed" signal -- which is why both the frame driver and the
    // navigation history hang off it. RecordCurrent self-filters no-op states and
    // no-ops entirely while the history is applying a Back/Forward.
    connect(sceneviewDock, &QDockWidget::visibilityChanged, this, [this](bool visible) {
        if (visible)                         Editor::Get()->SetFrameDriver(SceneViewGui::Get());
        else if (gameviewDock->isVisible())  Editor::Get()->SetFrameDriver(GameViewGui::Get());
        if (visible)                         NavigationHistory::Get()->RecordCurrent();
    });
    connect(gameviewDock, &QDockWidget::visibilityChanged, this, [this](bool visible) {
        if (visible)                          Editor::Get()->SetFrameDriver(GameViewGui::Get());
        else if (sceneviewDock->isVisible())  Editor::Get()->SetFrameDriver(SceneViewGui::Get());
        if (visible)                          NavigationHistory::Get()->RecordCurrent();
    });

    NavigationHistory::Get()->RegisterViewportDock(sceneviewDock);
    NavigationHistory::Get()->RegisterViewportDock(gameviewDock);

    hierarchyDock = new QDockWidget("Hierarchy", this);
    hierarchyDock->setWidget(hierarchy);
    hierarchyDock->setAllowedAreas(Qt::AllDockWidgetAreas);
    addDockWidget(Qt::LeftDockWidgetArea, hierarchyDock);
    hierarchyDock->setObjectName("HierarchyDock");


    inspectorDock = new QDockWidget("Inspector", this);
    inspectorDock->setWidget(inspector);
    inspectorDock->setAllowedAreas(Qt::AllDockWidgetAreas);
    addDockWidget(Qt::RightDockWidgetArea, inspectorDock);
    inspectorDock->setObjectName("InspectorDock");


    fileExplorerDock = new QDockWidget("File Explorer", this);
    fileExplorerDock->setWidget(file_explorer);
    fileExplorerDock->setAllowedAreas(Qt::AllDockWidgetAreas);
    addDockWidget(Qt::BottomDockWidgetArea, fileExplorerDock);
    fileExplorerDock->setObjectName("FileExplorerDock");

    folderViewDock = new QDockWidget("Folder View", this);
    folderViewDock->setWidget(folder_view);
    folderViewDock->setAllowedAreas(Qt::AllDockWidgetAreas);
    addDockWidget(Qt::BottomDockWidgetArea, folderViewDock);
    folderViewDock->setObjectName("FolderViewDock");

    runtimeBarDock = new QDockWidget("", this);
    runtimeBarDock->setWidget(runtime_bar);
    runtimeBarDock->setAllowedAreas(Qt::TopDockWidgetArea);
    runtimeBarDock->setContentsMargins(0, 0, 0, 0);
    runtimeBarDock->setTitleBarWidget(new QWidget());
    addDockWidget(Qt::TopDockWidgetArea, runtimeBarDock);
    runtimeBarDock->setObjectName("RuntimeBarDock");
    runtimeBarDock->setFeatures(QDockWidget::NoDockWidgetFeatures);
    // The main window reserves a dock separator below the bar; match it above the controls.
    auto runtimeBarMargins = runtime_bar->contentsMargins();
    runtimeBarMargins.setTop(runtimeBarMargins.bottom() +
                             style()->pixelMetric(QStyle::PM_DockWidgetSeparatorExtent, nullptr, this));
    runtime_bar->setContentsMargins(runtimeBarMargins);

    consoleDock = new QDockWidget("Console", this);
    consoleDock->setWidget(console_widget);
    consoleDock->setAllowedAreas(Qt::AllDockWidgetAreas);
    addDockWidget(Qt::BottomDockWidgetArea, consoleDock);
    consoleDock->setObjectName("Console");

    aiAssistantDock = new QDockWidget("AI Assistant", this);
    aiAssistantDock->setWidget(ai_chat);
    aiAssistantDock->setAllowedAreas(Qt::AllDockWidgetAreas);
    aiAssistantDock->setObjectName("AiAssistantDock");
    addDockWidget(Qt::RightDockWidgetArea, aiAssistantDock);
    tabifyDockWidget(inspectorDock, aiAssistantDock);
    inspectorDock->raise();
    menu_bar->AddWindowAction(aiAssistantDock->toggleViewAction());

    tabifyDockWidget(consoleDock, folderViewDock);

    resizeDocks({fileExplorerDock}, {200}, Qt::Vertical);

    setCorner(Qt::BottomRightCorner, Qt::RightDockWidgetArea);
    setCorner(Qt::TopRightCorner, Qt::TopDockWidgetArea);
   
    setDockNestingEnabled(true);
    setDockOptions(QMainWindow::AllowTabbedDocks | QMainWindow::AllowNestedDocks);
    LoadLayout();
    //ClearLayout();
    std::cout << "Main Window Initialized " << std::endl;

}

void MainWindow::PostInit(){
    showMaximized();
    HierarchyGui::Get()->PostInit();
    MenuBar::Get()->PostInit();
    std::cout << "MainWindow Started" << std::endl;
}

void MainWindow::ShowAnimator(){
   
    if (!animatorDock) {
        animatorDock = new QDockWidget("Animator", viewportArea);
        animatorDock->setObjectName("AnimatorDock");
        animatorDock->setWidget(AnimatorGui::Get());
        animatorDock->setFeatures(QDockWidget::DockWidgetMovable |
                                  QDockWidget::DockWidgetFloatable |
                                  QDockWidget::DockWidgetClosable);
        viewportArea->addDockWidget(Qt::LeftDockWidgetArea, animatorDock);
        viewportArea->tabifyDockWidget(sceneviewDock, animatorDock);

        // Created lazily, so it registers here rather than alongside the other two.
        // Registering is idempotent, which is what makes this safe on a dock that is
        // only built the first time the Animator is opened.
        NavigationHistory::Get()->RegisterViewportDock(animatorDock);
        connect(animatorDock, &QDockWidget::visibilityChanged, this, [](bool visible) {
            if (visible) NavigationHistory::Get()->RecordCurrent();
        });
    }
    animatorDock->show();
    animatorDock->raise();
}

void MainWindow::ShowSpriteEditor(Texture2D* texture){
    if (!texture)
        return;

    if (!spriteEditorDock) {
        spriteEditor = new SpriteEditor();
        spriteEditorDock = new QDockWidget("Sprite Editor", viewportArea);
        spriteEditorDock->setObjectName("SpriteEditorDock");
        spriteEditorDock->setWidget(spriteEditor);
        spriteEditorDock->setFeatures(QDockWidget::DockWidgetMovable |
                                      QDockWidget::DockWidgetFloatable |
                                      QDockWidget::DockWidgetClosable);
        viewportArea->addDockWidget(Qt::LeftDockWidgetArea, spriteEditorDock);
        viewportArea->tabifyDockWidget(sceneviewDock, spriteEditorDock);

        NavigationHistory::Get()->RegisterViewportDock(spriteEditorDock);
        connect(spriteEditorDock, &QDockWidget::visibilityChanged, this, [](bool visible) {
            if (visible) NavigationHistory::Get()->RecordCurrent();
        });
    }

    spriteEditor->SetTexture(texture);
    spriteEditorDock->show();
    spriteEditorDock->raise();
}

void MainWindow::UpdateSpriteEditorTexture(Texture2D* texture){
    if (spriteEditor)
        spriteEditor->SetTexture(texture);
}

void MainWindow::SaveLayout()
{
    QSettings settings("Rocklyn", "RockEngineEditor");

    settings.setValue("geometry", saveGeometry());
    settings.setValue("windowState", saveState());
  
    if (viewportArea) settings.setValue("viewportState", viewportArea->saveState());
}

void MainWindow::LoadLayout()
{
    QSettings settings("Rocklyn", "RockEngineEditor");

    restoreGeometry(settings.value("geometry").toByteArray());
    restoreState(settings.value("windowState").toByteArray());
    if (viewportArea) viewportArea->restoreState(settings.value("viewportState").toByteArray());
}

void MainWindow::Shutdown(){
    AiChatGui::Get()->Shutdown();
    SaveLayout();
    //ClearLayout();
}


void MainWindow::ClearLayout()
{
    QSettings settings("Rocklyn", "RockEngineEditor");
    settings.remove("geometry");
    settings.remove("windowState");
    settings.remove("viewportState");
}
