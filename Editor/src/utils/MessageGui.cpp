#include "utils/MessageGui.hpp"
#include <limits>
#include <QMouseEvent>
#include <QPainter>
#include <QStyle>
#include "dock-widgets/ConsoleGui.hpp"
#include "utils/EditorUtils.hpp"
#include "engine/utils/EngineUtils.hpp"

namespace
{
class WordWrapLabel final : public QLabel
{
public:
    explicit WordWrapLabel(QWidget* parent = nullptr) : QLabel(parent) {}

    bool hasHeightForWidth() const override { return true; }

    int heightForWidth(int width) const override
    {
        const QMargins margins = contentsMargins();
        const int textWidth = qMax(0, width - margins.left() - margins.right());
        const QRect bounds = fontMetrics().boundingRect(
            QRect(0, 0, textWidth, std::numeric_limits<int>::max()),
            Qt::AlignLeft | Qt::TextWordWrap,
            text());

        return bounds.height() + margins.top() + margins.bottom();
    }

    QSize minimumSizeHint() const override
    {
        QSize hint = QLabel::minimumSizeHint();
        hint.setWidth(0);
        return hint;
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        painter.setFont(font());
        painter.setPen(palette().color(foregroundRole()));
        painter.drawText(contentsRect(), alignment() | Qt::TextWordWrap, text());
    }
};
}

// ======================================================================
//  MessageGui Implementation
// ======================================================================

MessageGui::MessageGui(ConsoleGui* parent, Message* msg)
    : QWidget(parent), msg(msg), c_parent(parent)
{
    setObjectName("MessageRoot");   // Important: ONLY the outer widget gets the border

    if (msg)
        msg->Subscribe([this]() { 
            Update(); 
            return true;
        });

    // Widgets. Visual styling is defined in default.qss.
    count = new QLabel(this);
    text  = new WordWrapLabel(this);

    count->setObjectName("ConsoleMessageCount");
    text->setObjectName("ConsoleMessageText");

    // Let the complete card own pointer interaction, including clicks over labels.
    text->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    text->setAttribute(Qt::WA_TransparentForMouseEvents);
    count->setAttribute(Qt::WA_TransparentForMouseEvents);

    count->setAlignment(Qt::AlignCenter);
    count->setFixedSize(20, 20);
    setCursor(Qt::PointingHandCursor);

    // The thick colored left border indicates the message type, leaving the
    // compact content row for the wrapped text and circular count badge.
    auto* main_layout = new QHBoxLayout(this);
    main_layout->setContentsMargins(8, 5, 8, 5);
    main_layout->setSpacing(6);
    main_layout->addWidget(text, 1);
    main_layout->addWidget(count, 0, Qt::AlignRight | Qt::AlignVCenter);

    Update();

    // The path is no longer rendered as a link. It is available on hover and
    // clicking anywhere on the card opens the originating source location.
    fullPath = EngineUtils::GetAssetPath(msg->file_name) + ":" + msg->line_num;
    setToolTip(QString::fromStdString(fullPath));
}

void MessageGui::mouseReleaseEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton && !fullPath.empty()) {
        EditorUtils::OpenInVSCode(fullPath);
        event->accept();
        return;
    }

    QWidget::mouseReleaseEvent(event);
}


// ======================================================================
// Update
// ======================================================================

void MessageGui::Update()
{
    if (!msg)
        return;

    // Handle deletion
    if (msg->isDestroyed)
    {
        if (!c_parent) return;

        for (auto it = c_parent->message_widgets.begin(); it != c_parent->message_widgets.end(); ++it)
        {
            if (it->second == this) {
                c_parent->message_widgets.erase(it);
                break;
            }
        }

        deleteLater();
        return;
    }

    // Update contents
    count->setText(QString::number(msg->count));
    text->setText(QString::fromStdString(msg->text));

    const QString messageType = QString::fromStdString(msg->type).toLower();
    if (property("messageType").toString() != messageType) {
        setProperty("messageType", messageType);

        // Dynamic QSS properties require repolishing when their value changes.
        style()->unpolish(this);
        style()->polish(this);
    }

    adjustSize();
}
