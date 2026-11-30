#include "dock-widgets/BackgroundTasksDock.hpp"

#include "engine/jobs/JobSystem.hpp"
#include "utils/ProperyFactory.hpp"

#include <QFontMetrics>
#include <QHBoxLayout>
#include <QLabel>
#include <QProgressBar>
#include <QPushButton>
#include <QResizeEvent>
#include <QScrollArea>
#include <QScreen>
#include <QSizePolicy>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace {

constexpr int summaryWidth = 272;
constexpr int rowHeight = 22;

struct TaskEntry {
    JobId id = 0;
    QString name;
    QString detail;
    int progress = 0;
    bool canCancel = false;

    bool operator==(const TaskEntry&) const = default;
};

QString StatusText(const JobStatus& job) {
    if (job.state == JobState::Cancelled) return QObject::tr("Cancelled");
    if (job.state == JobState::Failed) {
        return job.error.empty() ? QObject::tr("Failed")
                                 : QObject::tr("Failed: %1").arg(QString::fromStdString(job.error));
    }
    if (job.state == JobState::Succeeded) return QObject::tr("Completed");
    if (job.cancellationRequested) return QObject::tr("Cancelling…");
    if (job.state == JobState::Queued) return QObject::tr("Queued");
    if (job.state == JobState::WaitingForMain) return QObject::tr("Waiting to apply results");
    return job.label.empty() ? QObject::tr("Running") : QString::fromStdString(job.label);
}

TaskEntry MakeEntry(const JobStatus& job) {
    const bool running = job.state == JobState::RunningWorker || job.state == JobState::RunningMain;
    const bool determinate = std::isfinite(job.fraction) && job.fraction >= 0.0f;
    const int progress = determinate
        ? static_cast<int>(std::lround(std::clamp(job.fraction, 0.0f, 1.0f) * 100.0f))
        : (running ? -1 : 0);
    return {job.id, QString::fromStdString(job.title), StatusText(job), progress,
            job.canCancel && !job.cancellationRequested};
}

class ElidedTaskName final : public QLabel {
public:
    explicit ElidedTaskName(QWidget* parent) : QLabel(parent) {
        setObjectName(QStringLiteral("BackgroundTaskName"));
        setTextFormat(Qt::PlainText);
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        auto bold = font();
        bold.setBold(true);
        setFont(bold);
    }

    void SetName(const QString& name) {
        if (fullName == name) return;
        fullName = name;
        setAccessibleName(fullName);
        UpdateText();
    }

protected:
    void resizeEvent(QResizeEvent* event) override {
        QLabel::resizeEvent(event);
        UpdateText();
    }

    void changeEvent(QEvent* event) override {
        QLabel::changeEvent(event);
        if (event->type() == QEvent::FontChange) UpdateText();
    }

private:
    void UpdateText() {
        setText(fontMetrics().elidedText(fullName, Qt::ElideRight, contentsRect().width()));
    }

    QString fullName;
};

class TaskProgressRow final : public QWidget {
public:
    explicit TaskProgressRow(bool allowCancel, QWidget* parent = nullptr) : QWidget(parent) {
        setObjectName(QStringLiteral("BackgroundTaskRow"));
        setFixedHeight(rowHeight);
        auto* layout = new QHBoxLayout(this);
        layout->setContentsMargins(8, 0, 8, 0);
        layout->setSpacing(6);

        title = new ElidedTaskName(this);
        layout->addWidget(title, 1);
        if (allowCancel) {
            cancel = new QToolButton(this);
            cancel->setText(tr("Cancel"));
            cancel->setToolTip(tr("Cancel this task"));
            cancel->hide();
            connect(cancel, &QToolButton::clicked, this, [this]() {
                JobSystem::Get().RequestCancel(jobId);
            });
            layout->addWidget(cancel);
        }
        progress = new QProgressBar(this);
        progress->setObjectName(QStringLiteral("BackgroundTaskProgress"));
        progress->setTextVisible(false);
        progress->setFixedSize(88, 6);
        layout->addWidget(progress);
    }

    void SetTask(const TaskEntry& entry) {
        jobId = entry.id;
        title->SetName(entry.name);
        setAccessibleDescription(entry.detail);
        setToolTip(entry.detail.isEmpty()
            ? QStringLiteral("<qt>%1</qt>").arg(entry.name.toHtmlEscaped())
            : QStringLiteral("<qt>%1<br>%2</qt>").arg(entry.name.toHtmlEscaped(), entry.detail.toHtmlEscaped()));
        if (cancel) cancel->setVisible(entry.canCancel);
        if (entry.progress < 0) {
            progress->setRange(0, 0);
        } else {
            progress->setRange(0, 100);
            progress->setValue(entry.progress);
        }
    }

private:
    ElidedTaskName* title = nullptr;
    QProgressBar* progress = nullptr;
    QToolButton* cancel = nullptr;
    JobId jobId = 0;
};

class TaskEntryWidget final : public PropertyWidget<TaskEntry> {
public:
    QWidget* GetWidget() override { return row.data(); }
    bool IsValid() override { return !row.isNull(); }
    void SetValue(const TaskEntry& entry) override {
        value = entry;
        if (row) row->SetTask(value);
    }
    TaskEntry GetValue() override { return value; }

private:
    QPointer<TaskProgressRow> row = new TaskProgressRow(true);
    TaskEntry value;
};

} // namespace

template<>
inline PropertyWidget<TaskEntry>* PropertyFactory::Create<TaskEntry>(const Properties::PropDesc&) {
    return new TaskEntryWidget;
}

struct BackgroundTasksDock::Ui {
    QPushButton* anchor = nullptr;
    TaskProgressRow* summary = nullptr;
    QLabel* empty = nullptr;
    QPushButton* clear = nullptr;
    std::unique_ptr<ListPropertyWidget<TaskEntry>> list;
};

QPushButton* BackgroundTasksDock::CreateButton(QWidget* parent) {
    auto* button = new QPushButton(parent);
    button->setObjectName(QStringLiteral("BackgroundTasksButton"));
    button->setFixedSize(summaryWidth, rowHeight);
    auto* popup = new BackgroundTasksDock(button);
    connect(button, &QPushButton::clicked, popup, [popup]() {
        if (popup->isVisible()) popup->hide();
        else popup->ShowAt();
    });
    return button;
}

BackgroundTasksDock::BackgroundTasksDock(QPushButton* anchor)
    : QWidget(anchor, Qt::Popup), ui(std::make_unique<Ui>()) {
    ui->anchor = anchor;
    ui->summary = new TaskProgressRow(false, anchor);
    ui->summary->setAttribute(Qt::WA_TransparentForMouseEvents);
    auto* summaryLayout = new QHBoxLayout(anchor);
    summaryLayout->setContentsMargins(0, 0, 0, 0);
    summaryLayout->addWidget(ui->summary);

    setObjectName(QStringLiteral("BackgroundTasksPopup"));
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(4, 4, 4, 4);
    layout->setSpacing(4);

    ui->clear = new QPushButton(tr("Clear inactive"), this);
    layout->addWidget(ui->clear, 0, Qt::AlignLeft);
    connect(ui->clear, &QPushButton::clicked, this, [this]() {
        JobSystem::Get().ClearInactive();
        Refresh(true);
    });

    ui->empty = new QLabel(tr("No background tasks"), this);
    ui->empty->setAlignment(Qt::AlignCenter);
    layout->addWidget(ui->empty);

    auto* scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    layout->addWidget(scroll, 1);
    ui->list = std::make_unique<ListPropertyWidget<TaskEntry>>(
        Properties::PropDesc().ReadOnly(), nullptr, /*reorderable=*/false, /*showHeader=*/false);
    auto* listContents = new QWidget(scroll);
    auto* listLayout = new QVBoxLayout(listContents);
    listLayout->setContentsMargins(0, 0, 0, 0);
    listLayout->setSpacing(0);
    listLayout->addWidget(ui->list->GetWidget());
    listLayout->addStretch();
    scroll->setWidget(listContents);

    auto* timer = new QTimer(this);
    connect(timer, &QTimer::timeout, this, [this]() { Refresh(isVisible()); });
    timer->start(200);
    Refresh(false);
}

BackgroundTasksDock::~BackgroundTasksDock() = default;

void BackgroundTasksDock::ShowAt() {
    auto* anchor = ui->anchor;
    if (!anchor->screen()) return;
    Refresh(true);
    const QRect available = anchor->screen()->availableGeometry();
    setFixedSize(std::min(anchor->width(), available.width()), std::min(240, available.height()));
    QPoint position = anchor->mapToGlobal(QPoint(0, anchor->height()));
    position.setX(std::clamp(position.x(), available.left(), available.right() - width() + 1));
    if (position.y() + height() > available.bottom() + 1)
        position.setY(anchor->mapToGlobal(QPoint(0, 0)).y() - height());
    position.setY(std::clamp(position.y(), available.top(), available.bottom() - height() + 1));
    move(position);
    show();
}

void BackgroundTasksDock::Refresh(bool updateList) {
    auto& system = JobSystem::Get();
    auto jobs = system.SnapshotActive();
    auto inactive = system.SnapshotInactive();
    const auto newerFirst = [](const JobStatus& a, const JobStatus& b) { return a.id > b.id; };
    const bool hasInactive = !inactive.empty();
    // Prefer the final status if a job appeared in both snapshots.
    inactive.insert(inactive.end(), jobs.begin(), jobs.end());
    const auto newest = std::min_element(inactive.begin(), inactive.end(), newerFirst);
    const TaskEntry summary = newest == inactive.end()
        ? TaskEntry{0, tr("No background tasks")}
        : MakeEntry(*newest);
    ui->summary->SetTask(summary);
    ui->anchor->setAccessibleName(tr("Background tasks: %1").arg(summary.name));
    ui->anchor->setToolTip(ui->summary->toolTip());
    if (!updateList) return;

    std::stable_sort(inactive.begin(), inactive.end(), newerFirst);
    std::vector<TaskEntry> entries;
    entries.reserve(inactive.size());
    for (const auto& job : inactive) {
        if (entries.empty() || entries.back().id != job.id)
            entries.push_back(MakeEntry(job));
    }
    ui->clear->setEnabled(hasInactive);
    ui->empty->setVisible(entries.empty());
    ui->list->GetWidget()->setVisible(!entries.empty());
    ui->list->SetValue(entries);
}
