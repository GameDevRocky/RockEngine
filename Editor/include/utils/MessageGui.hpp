#pragma once
#include <QWidget>
#include <string>
#include <iostream>
#include <QLabel>
#include "utils/EditorUtils.hpp"

#include "engine/debug/Message.hpp"  // Assuming this defines your Message struct

class ConsoleGui;
class QMouseEvent;

class MessageGui : public QWidget{

public:
    explicit MessageGui(ConsoleGui* parent = nullptr, Message* msg = nullptr);
    ConsoleGui* c_parent;

protected:
    void mouseReleaseEvent(QMouseEvent* event) override;

private:
    void Update();
    Message* msg;
    QLabel* count;
    QLabel* text;
    std::string fullPath;

};