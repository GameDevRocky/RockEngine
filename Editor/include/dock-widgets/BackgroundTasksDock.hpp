#pragma once

#include <QWidget>

#include <memory>

class QPushButton;

class BackgroundTasksDock final : public QWidget {
public:
    static QPushButton* CreateButton(QWidget* parent);
    ~BackgroundTasksDock() override;

private:
    explicit BackgroundTasksDock(QPushButton* anchor);
    void ShowAt();
    void Refresh(bool updateList);

    struct Ui;
    std::unique_ptr<Ui> ui;
};
