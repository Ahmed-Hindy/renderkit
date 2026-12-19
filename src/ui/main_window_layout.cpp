#include "main_window.hpp"

#include "custom_widgets.hpp"
#include "preview_widget.hpp"
#include "ui/icon_manager.hpp"

#include <QAction>
#include <QColor>
#include <QFont>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QKeySequence>
#include <QLabel>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QSize>
#include <QSizePolicy>
#include <QSlider>
#include <QSplitter>
#include <QStatusBar>
#include <QString>
#include <QVBoxLayout>
#include <QWidget>

namespace rk {

namespace {

constexpr int kDefaultWindowWidth = 1350;
constexpr int kDefaultWindowHeight = 860;
constexpr int kMinWindowWidth = 650;
constexpr int kMinWindowHeight = 500;
constexpr int kTimelineMaxHeight = 50;
constexpr int kLogMaxBlockCount = 1000;

QIcon make_ui_icon(const char *name, int size = 16) {
    return IconManager().icon(name, QColor(QStringLiteral("#e4e4e7")), size);
}

} // namespace

void MainWindow::build_ui() {
    setWindowTitle(QStringLiteral("RenderKit v2.0.0"));
    setMinimumSize(kMinWindowWidth, kMinWindowHeight);
    resize(kDefaultWindowWidth, kDefaultWindowHeight);

    auto *central_widget = new QWidget();
    central_widget->setAcceptDrops(true);
    setCentralWidget(central_widget);

    auto *root_layout = new QGridLayout(central_widget);
    root_layout->setContentsMargins(0, 0, 0, 0);
    root_layout->setSpacing(0);
    root_layout->setRowStretch(0, 1);
    root_layout->setColumnStretch(0, 1);

    auto *content_widget = new QWidget();
    auto *main_layout = new QVBoxLayout(content_widget);
    main_layout->setContentsMargins(8, 8, 8, 8);
    main_layout->setSpacing(6);
    root_layout->addWidget(content_widget, 0, 0);

    // Drag & Drop overlay
    drop_overlay_ = new QLabel(tr("Drop sequence file or folder anywhere"), central_widget);
    drop_overlay_->setObjectName(QStringLiteral("DropOverlay"));
    drop_overlay_->setAlignment(Qt::AlignCenter);
    drop_overlay_->setVisible(false);
    drop_overlay_->setAcceptDrops(true);
    drop_overlay_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    drop_overlay_->setWordWrap(true);
    root_layout->addWidget(drop_overlay_, 0, 0);

    // Main horizontal splitter: Left = Hero Viewport & Log, Right = Tabbed Inspector
    splitter_ = new QSplitter(Qt::Horizontal);
    splitter_->setObjectName(QStringLiteral("MainSplitter"));
    main_layout->addWidget(splitter_, 1);

    // Left Column: Hero Viewport + Collapsible/Docked Log Drawer
    preview_splitter_ = new QSplitter(Qt::Vertical);
    preview_splitter_->setObjectName(QStringLiteral("LeftSplitter"));

    preview_card_ = new QWidget();
    preview_card_->setObjectName(QStringLiteral("Card"));
    preview_card_->setMinimumHeight(240);
    auto *preview_card_layout = new QVBoxLayout(preview_card_);
    preview_card_layout->setContentsMargins(0, 0, 0, 0);

    auto *preview_group = new QGroupBox();
    auto *preview_layout = new QVBoxLayout(preview_group);
    preview_layout->setContentsMargins(6, 6, 6, 6);
    preview_layout->setSpacing(4);

    preview_ = new PreviewWidget();
    preview_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    preview_layout->addWidget(preview_, 1);

    // Timeline Scrubber Bar
    timeline_widget_ = new QWidget();
    timeline_widget_->setObjectName(QStringLiteral("TimelineWidget"));
    timeline_widget_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    timeline_widget_->setMaximumHeight(kTimelineMaxHeight);
    auto *timeline_layout = new QVBoxLayout(timeline_widget_);
    timeline_layout->setContentsMargins(4, 2, 4, 2);
    timeline_layout->setSpacing(2);

    auto *timeline_row = new QHBoxLayout();
    timeline_row->setContentsMargins(0, 0, 0, 0);
    timeline_row->setSpacing(6);

    timeline_start_ = new QLabel(QStringLiteral("--"));
    timeline_start_->setObjectName(QStringLiteral("TimelineLabel"));
    timeline_start_->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);

    timeline_end_ = new QLabel(QStringLiteral("--"));
    timeline_end_->setObjectName(QStringLiteral("TimelineLabel"));
    timeline_end_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);

    timeline_ = new JumpToClickSlider(Qt::Horizontal);
    timeline_->setObjectName(QStringLiteral("TimelineSlider"));
    timeline_->setTracking(true);
    timeline_->setEnabled(false);
    timeline_->setMinimum(0);
    timeline_->setMaximum(0);
    timeline_->setSingleStep(1);
    timeline_->setFixedHeight(20);

    timeline_row->addWidget(timeline_start_);
    timeline_row->addWidget(timeline_, 1);
    timeline_row->addWidget(timeline_end_);
    timeline_layout->addLayout(timeline_row);

    timeline_current_ = new QLabel(QStringLiteral("Frame: -"));
    timeline_current_->setObjectName(QStringLiteral("TimelineCurrentLabel"));
    timeline_current_->setAlignment(Qt::AlignCenter);
    timeline_current_->setFixedHeight(16);
    timeline_layout->addWidget(timeline_current_);

    timeline_widget_->setVisible(false);
    preview_layout->addWidget(timeline_widget_, 0);
    preview_card_layout->addWidget(preview_group);
    preview_splitter_->addWidget(preview_card_);

    // Log panel
    auto *log_panel = new QWidget();
    log_panel->setObjectName(QStringLiteral("Card"));
    auto *log_panel_layout = new QVBoxLayout(log_panel);
    log_panel_layout->setContentsMargins(0, 0, 0, 0);

    auto *log_group = new QGroupBox(tr("Logs"));
    auto *log_layout = new QVBoxLayout(log_group);
    log_layout->setContentsMargins(6, 8, 6, 6);
    log_layout->setSpacing(6);

    log_ = new QPlainTextEdit();
    log_->setReadOnly(true);
    log_->setFont(QFont(QStringLiteral("Consolas"), 9));
    log_->setMaximumBlockCount(kLogMaxBlockCount);
    log_->setObjectName(QStringLiteral("LogBox"));
    log_layout->addWidget(log_, 1);

    auto *log_actions = new QHBoxLayout();
    log_actions->addStretch();
    auto *clear_log_btn = new QPushButton(tr("Clear Logs"));
    clear_log_btn->setObjectName("clear_logs_btn");
    clear_log_btn->setIcon(make_ui_icon("close"));
    connect(clear_log_btn, &QPushButton::clicked, log_, &QPlainTextEdit::clear);
    log_actions->addWidget(clear_log_btn);
    log_layout->addLayout(log_actions);

    log_panel_layout->addWidget(log_group);
    preview_splitter_->addWidget(log_panel);

    preview_splitter_->setSizes({540, 160});
    preview_splitter_->setStretchFactor(0, 4);
    preview_splitter_->setStretchFactor(1, 1);
    splitter_->addWidget(preview_splitter_);

    // Right Column: Inspector Tabs
    QWidget *settings_panel = build_inspector();
    settings_panel->setObjectName(QStringLiteral("Card"));
    splitter_->addWidget(settings_panel);

    // 60% Left Hero Viewport, 40% Right Inspector
    splitter_->setSizes({760, 480});
    splitter_->setStretchFactor(0, 3);
    splitter_->setStretchFactor(1, 2);

    // Bottom Command Deck
    auto *action_panel = new QWidget();
    action_panel->setObjectName(QStringLiteral("Card"));
    auto *action_layout = new QHBoxLayout(action_panel);
    action_layout->setContentsMargins(10, 6, 10, 6);
    action_layout->setSpacing(10);

    progress_ = new QProgressBar();
    progress_->setMinimum(0);
    progress_->setMaximum(100);
    progress_->setTextVisible(true);
    progress_->setMinimumWidth(180);
    progress_->setMaximumWidth(480);
    progress_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    action_layout->addWidget(progress_, 1);

    progress_label_ = new QLabel(tr("Ready"), action_panel);
    progress_label_->setObjectName(QStringLiteral("ProgressStatusLabel"));
    progress_label_->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    action_layout->addWidget(progress_label_);

    action_layout->addStretch(1);

    play_output_ = new QPushButton();
    play_output_->setFixedSize(26, 26);
    play_output_->setObjectName(QStringLiteral("IconButton"));
    play_output_->setIcon(make_ui_icon("play", 14));
    play_output_->setIconSize(QSize(14, 14));
    play_output_->setToolTip(tr("Play Output Video"));
    play_output_->setVisible(false);
    action_layout->addWidget(play_output_);

    open_output_ = new QPushButton();
    open_output_->setFixedSize(26, 26);
    open_output_->setObjectName(QStringLiteral("IconButton"));
    open_output_->setIcon(make_ui_icon("file_folder", 14));
    open_output_->setIconSize(QSize(14, 14));
    open_output_->setToolTip(tr("Open Output Folder"));
    open_output_->setVisible(false);
    action_layout->addWidget(open_output_);

    convert_ = new QPushButton(tr("Convert"));
    convert_->setMinimumWidth(110);
    convert_->setObjectName(QStringLiteral("PrimaryButton"));
    convert_->setIcon(make_ui_icon("convert"));
    action_layout->addWidget(convert_);

    main_layout->addWidget(action_panel, 0);

    // Menu bar
    QMenuBar *menubar = menuBar();
    QMenu *help_menu = menubar->addMenu(tr("Help"));
    QAction *about_action = help_menu->addAction(tr("About"));
    about_action->setIcon(make_ui_icon("help"));
    about_action->setShortcut(QKeySequence(QStringLiteral("F1")));
    connect(about_action, &QAction::triggered, this, [this]() {
        const QString about_text = QStringLiteral(
            "<h2>RenderKit</h2>"
            "<p><b>Version:</b> 2.0.0</p>"
            "<p><b>Qt Backend:</b> Native Qt6</p>"
            "<p>High-performance image sequence and video processing for VFX workflows.</p>"
            "<hr>"
            "<p><b>Author:</b> Ahmed Hindy</p>"
            "<p><b>License:</b> MIT</p>"
            "<p><b>Repository:</b> <a "
            "href=\"https://github.com/Ahmed-Hindy/renderkit\">GitHub</a></p>");
        QMessageBox msg(this);
        msg.setWindowTitle(tr("About RenderKit"));
        msg.setTextFormat(Qt::RichText);
        msg.setText(about_text);
        msg.setIcon(QMessageBox::Information);
        msg.exec();
    });

    // Status bar (hidden; status feedback is shown in ProgressStatusLabel and Logs)
    statusBar()->setVisible(false);
}

} // namespace rk
