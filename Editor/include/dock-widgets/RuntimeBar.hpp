#pragma once
#include <QWidget>

class QPushButton;

class RuntimeBar : public QWidget {
    Q_OBJECT

public:
    static RuntimeBar* Get() {
        static RuntimeBar* instance = nullptr;
        if (!instance) {
            instance = new RuntimeBar(nullptr);
        }
        return instance;
    }
    void Init();

    // Editor main thread only; shared by the toolbar and MCP.
    static bool RequestEnterPlayMode();
    static bool RequestExitPlayMode();
    static bool IsTransitioningPlayMode();
    explicit RuntimeBar(QWidget* parent = nullptr);
private:
    ~RuntimeBar() override = default;
    QPushButton* runtimeButton = nullptr;
    QPushButton* pauseButton = nullptr;
    QPushButton* stepButton = nullptr;

    QIcon* playIcon = nullptr;
    QIcon* stopIcon = nullptr;
    QIcon* pauseIcon = nullptr;
    QIcon* stepIcon = nullptr;


};

