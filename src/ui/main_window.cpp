#include "main_window.hpp"
#include "collapsible_group.hpp"
#include "core/constants.hpp"
#include "core/exceptions.hpp"
#include "core/logging.hpp"
#include "core/path_utils.hpp"
#include "core/sequence_names.hpp"
#include "icon_manager.hpp"
#include "io/file_utils.hpp"
#include "io/image_reader.hpp"
#include "preview_widget.hpp"
#include <QAbstractButton>
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QCloseEvent>
#include <QComboBox>
#include <QDesktopServices>
#include <QDir>
#include <QDoubleSpinBox>
#include <QDragEnterEvent>
#include <QDragLeaveEvent>
#include <QDropEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QMimeData>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QResizeEvent>
#include <QSettings>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QSplitter>
#include <QStatusBar>
#include <QSystemTrayIcon>
#include <QTimer>
#include <QUrl>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <map>
#include <mutex>
#include <set>
#include <spdlog/spdlog.h>
#include <tuple>

namespace rk {
struct UiLogState {
    std::mutex mutex;
    QPlainTextEdit *target = nullptr;
};
namespace {
void polish_validation_widget(QWidget *widget, const QString &state) {
    if (!widget)
        return;
    widget->setProperty("validationState", state);
    widget->style()->unpolish(widget);
    widget->style()->polish(widget);
    widget->update();
}
void set_validation_state(QComboBox *input, const QString &state) {
    polish_validation_widget(input, state);
    polish_validation_widget(input ? input->lineEdit() : nullptr, state);
}
void set_validation_state(QLineEdit *edit, const QString &state) {
    polish_validation_widget(edit, state);
}
void update_contact_sheet_tooltips(QSpinBox *columns, QSpinBox *padding, bool enabled) {
    if (enabled) {
        columns->setToolTip("Number of columns in the contact sheet grid.");
        padding->setToolTip("Padding in pixels between contact sheet tiles.");
    } else {
        const QString reason = "Enable Contact Sheet mode to configure grid settings.";
        columns->setToolTip(reason);
        padding->setToolTip(reason);
    }
}
void log_info(const std::string &message) {
    if (auto logger = spdlog::get("renderkit"))
        logger->info("{}", message);
}
void log_warn(const std::string &message) {
    if (auto logger = spdlog::get("renderkit"))
        logger->warn("{}", message);
}
void log_error(const std::string &message) {
    if (auto logger = spdlog::get("renderkit"))
        logger->error("{}", message);
}
bool supported_image(const std::filesystem::path &path) {
    auto extension = path_to_utf8(path.extension());
    if (!extension.empty() && extension.front() == '.')
        extension.erase(extension.begin());
    std::transform(
        extension.begin(), extension.end(), extension.begin(),
        [](unsigned char character) { return static_cast<char>(std::tolower(character)); });
    return std::find(constants::kOiioSupportedExtensions.begin(),
                     constants::kOiioSupportedExtensions.end(),
                     extension) != constants::kOiioSupportedExtensions.end();
}
} // namespace
MainWindow::MainWindow(const QString &initial_path, QWidget *parent) : QMainWindow(parent) {
    setAcceptDrops(true);
    setProperty("theme", "dark");
    QFile theme(":/stylesheets/matcha.qss");
    if (theme.open(QIODevice::ReadOnly))
        setStyleSheet(QString::fromUtf8(theme.readAll()));
    build_ui();
    setup_tray();
    convert_->setEnabled(false);
    log_state_ = std::make_shared<UiLogState>();
    log_state_->target = log_;
    try {
        setup_logging([state = log_state_](const std::string &line) {
            std::lock_guard lock(state->mutex);
            if (auto *target = state->target) {
                const auto text = QString::fromUtf8(line.data(), static_cast<int>(line.size()));
                if (QThread::currentThread() == target->thread())
                    target->appendPlainText(text);
                else
                    QMetaObject::invokeMethod(
                        target, [target, text] { target->appendPlainText(text); },
                        Qt::QueuedConnection);
            }
        });
        log_info("Using bundled OCIO config: " + path_to_utf8(ocio_path()));
        if (!tray_)
            log_info("System tray is not available; skipping tray icon setup.");
    } catch (const std::exception &) {
        log_->appendPlainText("Could not initialize file logging");
    }
    preview_->set_output_path(output_->text());
    connect(output_, &QLineEdit::textChanged, preview_, &PreviewWidget::set_output_path);
    connect(output_, &QLineEdit::textChanged, this, &MainWindow::update_output_actions);
    update_output_actions();
    preview_timer_ = new QTimer(this);
    preview_timer_->setSingleShot(true);
    preview_timer_->setInterval(40);
    connect(preview_timer_, &QTimer::timeout, this, [this] { request_preview(scrubbing_); });
    connect(timeline_, &QSlider::valueChanged, this, [this](int index) {
        if (sequence_ && index >= 0 && index < static_cast<int>(sequence_->frame_numbers.size()))
            timeline_current_->setText(QString("Frame: %1").arg(sequence_->frame_numbers[index]));
        preview_timer_->start();
    });
    connect(timeline_, &QSlider::sliderPressed, this, [this] { scrubbing_ = true; });
    connect(timeline_, &QSlider::sliderReleased, this, [this] {
        scrubbing_ = false;
        preview_timer_->stop();
        request_preview();
    });
    connect(browse_input_, &QPushButton::clicked, this, [this] {
        QSettings settings(QSettings::defaultFormat(), QSettings::UserScope, "RenderKit",
                           "RenderKit");
        const auto file =
            QFileDialog::getOpenFileName(this, "Select a Frame File (to detect pattern)",
                                         settings.value("last_input_dir").toString(),
                                         "Image Files (*.exr *.png *.jpg *.jpeg);;All Files (*.*)");
        if (!file.isEmpty())
            load_sequence(file);
    });
    connect(browse_output_, &QPushButton::clicked, this, [this] {
        QSettings settings(QSettings::defaultFormat(), QSettings::UserScope, "RenderKit",
                           "RenderKit");
        auto file = QFileDialog::getSaveFileName(this, "Save Video As",
                                                 settings.value("last_output_dir").toString(),
                                                 "MP4 Files (*.mp4);;All Files (*.*)");
        if (!file.isEmpty()) {
            const auto extension = QFileInfo(file).suffix().toLower();
            if (extension != "mp4" && extension != "mov")
                file += ".mp4";
            output_->setText(file);
            settings.setValue("last_output_dir", QFileInfo(file).absolutePath());
        }
    });
    connect(open_output_, &QPushButton::clicked, this, [this] { open_output(true); });
    connect(play_output_, &QPushButton::clicked, this, [this] { open_output(false); });
    connect(output_, &QLineEdit::textChanged, this, [this] { update_convert_gate(); });
    connect(input_->lineEdit(), &QLineEdit::editingFinished, this, [this] {
        if (!input_->currentText().isEmpty())
            load_sequence(input_->currentText());
    });
    connect(input_->lineEdit(), &QLineEdit::textEdited, this, [this] {
        ++sequence_generation_;
        ++preview_generation_;
        timeline_start_->setText("--");
        timeline_end_->setText("--");
        timeline_current_->setText("Frame: -");
        if (current_info_) {
            disconnect(current_info_, &FileInfoWorker::info_ready, this, nullptr);
            disconnect(current_info_, &FileInfoWorker::info_failed, this, nullptr);
        }
        if (current_preview_) {
            disconnect(current_preview_, &PreviewWorker::preview_ready, this, nullptr);
            disconnect(current_preview_, &PreviewWorker::preview_failed, this, nullptr);
        }
        preview_pending_ = false;
        sequence_.reset();
        source_fps_.reset();
        timeline_->setEnabled(false);
        timeline_widget_->setVisible(false);
        preview_->set_message("No preview");
        sequence_info_->setText("No sequence detected");
        set_validation_state(input_, "");
        input_->lineEdit()->setToolTip({});
        update_convert_gate();
    });
    connect(input_, &QComboBox::activated, this, [this](int index) {
        if (input_->itemData(index).toString() == "clear_recent") {
            const auto current =
                sequence_ ? QString::fromStdString(path_to_utf8(sequence_->base_path /
                                                                path_from_utf8(sequence_->pattern)))
                          : QString{};
            QSettings(QSettings::defaultFormat(), QSettings::UserScope, "RenderKit", "RenderKit")
                .remove("recent_patterns");
            input_->clear();
            input_->setEditText(current);
        } else
            load_sequence(input_->itemText(index));
    });
    connect(sheet_, &QCheckBox::toggled, this, [this](bool enabled) {
        layer_->setEnabled(!enabled && (layer_->count() > 1 ||
                                        (layer_->count() == 1 && layer_->itemText(0) != "RGBA")));
        columns_->setEnabled(enabled);
        padding_->setEnabled(enabled);
        update_contact_sheet_tooltips(columns_, padding_, enabled);
        if (enabled)
            sheet_group_->set_expanded(true);
        request_preview();
    });
    connect(layer_, &QComboBox::currentIndexChanged, this, [this] { request_preview(); });
    connect(color_, &QComboBox::currentIndexChanged, this, [this] { request_preview(); });
    connect(keep_fps_, &QCheckBox::toggled, fps_, &QWidget::setDisabled);
    connect(keep_range_, &QCheckBox::toggled, start_, &QWidget::setDisabled);
    connect(keep_range_, &QCheckBox::toggled, end_, &QWidget::setDisabled);
    connect(keep_resolution_, &QCheckBox::toggled, width_, &QWidget::setDisabled);
    connect(keep_resolution_, &QCheckBox::toggled, height_, &QWidget::setDisabled);
    connect(keep_resolution_, &QCheckBox::toggled, aspect_link_, &QWidget::setDisabled);
    connect(width_, &QSpinBox::valueChanged, this, [this](int value) {
        if (aspect_link_->isChecked() && aspect_ratio_ > 0) {
            QSignalBlocker blocker(height_);
            height_->setValue(static_cast<int>(std::round(value / aspect_ratio_)));
        }
    });
    connect(height_, &QSpinBox::valueChanged, this, [this](int value) {
        if (aspect_link_->isChecked() && aspect_ratio_ > 0) {
            QSignalBlocker blocker(width_);
            width_->setValue(static_cast<int>(std::round(value * aspect_ratio_)));
        }
    });
    connect(aspect_link_, &QAbstractButton::toggled, this, [this](bool linked) {
        aspect_link_->setIcon(
            IconManager().icon(linked ? "link_on" : "link_off", QColor("#e4e4e7"), 16));
        aspect_link_->setToolTip(linked ? "Aspect ratio locked" : "Aspect ratio unlocked");
        if (linked && height_->value())
            aspect_ratio_ = width_->value() / double(height_->value());
    });
    for (auto *widget : {burnin_, burnin_frame_, burnin_layer_, burnin_fps_})
        connect(widget, &QCheckBox::toggled, this, [this] { preview_timer_->start(); });
    for (auto *widget : {font_size_, opacity_, columns_, padding_, preview_scale_})
        connect(widget, &QSpinBox::valueChanged, this, [this] { preview_timer_->start(); });
    connect(fps_, &QDoubleSpinBox::valueChanged, this, [this] { preview_timer_->start(); });
    for (auto *dimension : {width_, height_}) {
        connect(dimension, &QSpinBox::valueChanged, this, [this] {
            if (sheet_->isChecked())
                preview_timer_->start();
        });
    }
    connect(keep_resolution_, &QCheckBox::toggled, this, [this] {
        if (sheet_->isChecked())
            preview_timer_->start();
    });
    connect(convert_, &QPushButton::clicked, this, [this] {
        if (conversion_)
            cancel_conversion();
        else
            start_conversion();
    });
    set_convert_button_state(false);
    connect(burnin_, &QCheckBox::toggled, this, [this](bool enabled) {
        for (QWidget *widget :
             QList<QWidget *>{burnin_frame_, burnin_layer_, burnin_fps_, font_size_, opacity_})
            widget->setEnabled(enabled);
    });
    connect(reset_settings_, &QPushButton::clicked, this, [this] {
        if (QMessageBox::question(this, "Reset to Defaults",
                                  "Reset settings panels to their default values?") !=
            QMessageBox::Yes)
            return;
        QSignalBlocker blockWidth(width_), blockHeight(height_);
        fps_->setValue(24);
        width_->setValue(1920);
        height_->setValue(1080);
        quality_->setValue(10);
        workers_->setValue(2);
        preview_scale_->setValue(75);
        font_size_->setValue(20);
        opacity_->setValue(30);
        columns_->setValue(4);
        padding_->setValue(4);
        for (auto *widget : {keep_fps_, keep_range_, keep_resolution_, burnin_, burnin_frame_,
                             burnin_layer_, burnin_fps_, overwrite_})
            widget->setChecked(true);
        sheet_->setChecked(false);
        aspect_link_->setChecked(true);
        aspect_ratio_ = 1920.0 / 1080.0;
        codec_->setCurrentIndex(0);
        save_settings();
        progress_label_->setText("Settings reset to defaults");
        log_info("Settings reset to defaults.");
        QTimer::singleShot(3000, this, [this] {
            if (!conversion_ && progress_label_->text() == "Settings reset to defaults")
                progress_label_->setText("Ready");
        });
    });
    convert_->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_Return));
    auto *cancel_shortcut = new QShortcut(QKeySequence(Qt::Key_Escape), this);
    connect(cancel_shortcut, &QShortcut::activated, this, &MainWindow::cancel_conversion);
    restore_settings();
    fps_->setDisabled(keep_fps_->isChecked());
    start_->setDisabled(keep_range_->isChecked());
    end_->setDisabled(keep_range_->isChecked());
    width_->setDisabled(keep_resolution_->isChecked());
    height_->setDisabled(keep_resolution_->isChecked());
    aspect_link_->setDisabled(keep_resolution_->isChecked());
    columns_->setEnabled(sheet_->isChecked());
    padding_->setEnabled(sheet_->isChecked());
    update_contact_sheet_tooltips(columns_, padding_, sheet_->isChecked());
    for (QWidget *widget :
         QList<QWidget *>{burnin_frame_, burnin_layer_, burnin_fps_, font_size_, opacity_})
        widget->setEnabled(burnin_->isChecked());
    if (!initial_path.isEmpty())
        load_sequence(initial_path);
}
MainWindow::~MainWindow() {
    {
        std::lock_guard lock(log_state_->mutex);
        log_state_->target = nullptr;
    }
    if (conversion_) {
        conversion_->cancel();
        conversion_->wait();
    }
    for (auto worker : previews_)
        if (worker)
            worker->wait();
    for (auto worker : info_workers_)
        if (worker)
            worker->wait();
}
std::filesystem::path MainWindow::ocio_path() const {
    auto bundled = QDir(QCoreApplication::applicationDirPath()).filePath("data/ocio/config.ocio");
    if (QFileInfo::exists(bundled))
        return path_from_utf8(bundled.toStdString());
    return std::filesystem::path("resources/ocio/config.ocio");
}
ContactSheetConfig MainWindow::contact_sheet_config() const {
    ContactSheetConfig config;
    config.columns = columns_->value();
    config.padding = padding_->value();
    config.show_labels = burnin_->isChecked() && burnin_layer_->isChecked();
    config.font_size = font_size_->value();
    if (!keep_resolution_->isChecked()) {
        config.layer_width = width_->value();
        config.layer_height = height_->value();
    }
    config.validate();
    return config;
}
BurnInConfig MainWindow::burnin_config() const {
    BurnInConfig config;
    config.background_opacity = opacity_->value();
    for (const auto &[enabled, text, alignment] :
         {std::tuple{burnin_frame_, "Frame: {frame}", "left"},
          std::tuple{burnin_layer_, "Layer: {layer}", "center"},
          std::tuple{burnin_fps_, "FPS: {fps:.2f}", "right"}}) {
        if (enabled->isChecked() && (enabled != burnin_layer_ || !sheet_->isChecked())) {
            BurnInElement element;
            element.text_template = text;
            element.alignment = alignment;
            element.x = 0;
            element.y = 10;
            element.font_size = font_size_->value();
            config.elements.push_back(element);
        }
    }
    return config;
}
void MainWindow::load_sequence(const QString &input) {
    const auto generation = ++sequence_generation_;
    ++preview_generation_;
    timeline_start_->setText("--");
    timeline_end_->setText("--");
    timeline_current_->setText("Frame: -");
    if (current_info_) {
        disconnect(current_info_, &FileInfoWorker::info_ready, this, nullptr);
        disconnect(current_info_, &FileInfoWorker::info_failed, this, nullptr);
    }
    if (current_preview_) {
        disconnect(current_preview_, &PreviewWorker::preview_ready, this, nullptr);
        disconnect(current_preview_, &PreviewWorker::preview_failed, this, nullptr);
    }
    preview_pending_ = false;
    sequence_.reset();
    timeline_->setEnabled(false);
    timeline_widget_->hide();
    update_convert_gate();
    set_validation_state(input_, "");
    sequence_info_->setText("Reading sequence…");
    auto *worker = new FileInfoWorker(input, this);
    current_info_ = worker;
    info_workers_.append(worker);
    connect(
        worker, &FileInfoWorker::info_ready, this,
        [this, generation](const QString &pattern_text, const FrameSequence &sequence,
                           const FileInfo &info) {
            if (generation != sequence_generation_)
                return;
            sequence_ = sequence;
            log_info("Loaded sequence: " + pattern_text.toStdString());
            log_info("Sequence detected: " + std::to_string(sequence_->frame_numbers.size()) +
                     " frames");
            source_fps_ = info.fps;
            {
                QSignalBlocker blocker(color_);
                const bool selected_metadata = color_->currentData(Qt::UserRole + 2).toBool();
                for (int i = color_->count() - 1; i >= 0; --i)
                    if (color_->itemData(i, Qt::UserRole + 2).toBool())
                        color_->removeItem(i);
                if (selected_metadata)
                    color_->setCurrentIndex(0);
                if (info.color_space) {
                    const auto space = QString::fromStdString(*info.color_space);
                    int index = -1;
                    for (const auto &role : {"rendering", "scene_linear", "compositing_linear"}) {
                        const auto candidate = color_->findData(role, Qt::UserRole + 1);
                        if (candidate >= 0 && color_->itemData(candidate, Qt::UserRole + 3)
                                                      .toString()
                                                      .compare(space, Qt::CaseInsensitive) == 0) {
                            index = candidate;
                            break;
                        }
                    }
                    if (index < 0) {
                        // The Python inspector prefers the first matching role over a raw space.
                        for (int i = 0; i < color_->count(); ++i) {
                            const auto role = color_->itemData(i, Qt::UserRole + 1).toString();
                            const auto mapped = color_->itemData(i, Qt::UserRole + 3).toString();
                            if (role != mapped && mapped.compare(space, Qt::CaseInsensitive) == 0) {
                                index = i;
                                break;
                            }
                        }
                    }
                    if (index < 0)
                        index = color_->findText(space, Qt::MatchContains);
                    if (index < 0) {
                        color_->addItem(space, static_cast<int>(ColorSpacePreset::OcioConversion));
                        index = color_->count() - 1;
                        color_->setItemData(index, space, Qt::UserRole + 1);
                        color_->setItemData(index, true, Qt::UserRole + 2);
                    }
                    color_->setCurrentIndex(index);
                    log_info("Auto-detected Color Space from metadata: " + *info.color_space);
                } else {
                    log_info("No specific Color Space metadata found.");
                }
            }
            set_validation_state(input_, "valid");
            input_->lineEdit()->setToolTip("Input pattern and metadata valid.");
            QSettings settings(QSettings::defaultFormat(), QSettings::UserScope, "RenderKit",
                               "RenderKit");
            auto recent = settings.value("recent_patterns").toStringList();
            recent.removeAll(pattern_text);
            recent.prepend(pattern_text);
            while (recent.size() > 10)
                recent.removeLast();
            settings.setValue("recent_patterns", recent);
            settings.setValue("last_input_dir",
                              QString::fromStdString(path_to_utf8(sequence_->base_path)));
            input_->blockSignals(true);
            input_->clear();
            input_->addItems(recent);
            input_->addItem("Clear recent patterns", "clear_recent");
            input_->setEditText(pattern_text);
            input_->blockSignals(false);
            const auto first = sequence_->frame_numbers.front();
            const auto last = sequence_->frame_numbers.back();
            sequence_info_->setText(QString("Detected %1 frames\nFrame range: %2-%3\nPattern: %4")
                                        .arg(sequence_->frame_numbers.size())
                                        .arg(first)
                                        .arg(last)
                                        .arg(QFileInfo(pattern_text).fileName()));
            start_->setRange(first, last);
            end_->setRange(first, last);
            start_->setValue(first);
            end_->setValue(last);
            if (info.width > 0 && info.height > 0) {
                const QSignalBlocker block_width(width_), block_height(height_);
                aspect_ratio_ = info.width / double(info.height);
                width_->setValue(info.width);
                height_->setValue(info.height);
                log_info("Auto-detected resolution from metadata: " + std::to_string(info.width) +
                         "x" + std::to_string(info.height));
            }
            if (info.fps) {
                fps_->setValue(*info.fps);
                log_info("Auto-detected FPS from metadata: " +
                         QString::number(*info.fps, 'g', 6).toStdString());
            } else {
                log_info("No FPS information found in metadata.");
            }
            layer_->blockSignals(true);
            layer_->clear();
            for (const auto &name : info.layers)
                layer_->addItem(QString::fromStdString(name));
            if (layer_->count() == 0)
                layer_->addItem("RGBA");
            layer_->blockSignals(false);
            if (layer_->count() > 1)
                log_info("Found " + std::to_string(layer_->count()) + " layers.");
            const int max_cols = std::max(1, layer_->count());
            const auto old_columns = columns_->value();
            columns_->setMaximum(max_cols);
            if (old_columns > max_cols)
                columns_->setValue(max_cols);
            else if (old_columns == ContactSheetConfig{}.columns) {
                const int suggested =
                    max_cols <= 3 ? max_cols : static_cast<int>(std::ceil(std::sqrt(max_cols)));
                columns_->setValue(std::clamp(suggested, 1, max_cols));
            }
            timeline_->setEnabled(true);
            timeline_widget_->show();
            layer_->setEnabled(
                !sheet_->isChecked() &&
                (layer_->count() > 1 || (layer_->count() == 1 && layer_->itemText(0) != "RGBA")));
            timeline_->setRange(0, static_cast<int>(sequence_->frame_numbers.size()) - 1);
            timeline_->setValue(0);
            timeline_start_->setText(QString::number(sequence_->frame_numbers.front()));
            timeline_end_->setText(QString::number(sequence_->frame_numbers.back()));
            timeline_current_->setText(QString("Frame: %1").arg(sequence_->frame_numbers.front()));
            const auto stem = derive_sequence_stem(pattern_text.toStdString());
            const auto auto_output = QString::fromStdString(
                path_to_utf8(sequence_->base_path / path_from_utf8(stem + ".mp4")));
            output_->setText(auto_output);
            log_info("Auto-detected output: " + QFileInfo(auto_output).fileName().toStdString());
            progress_label_->setText(
                QString("Sequence detected: %1 frames").arg(sequence_->frame_numbers.size()));
            update_convert_gate();
            request_preview();
        });
    connect(worker, &FileInfoWorker::info_failed, this, [this, generation](const QString &error) {
        if (generation != sequence_generation_)
            return;
        log_error("Sequence error: " + error.toStdString());
        sequence_.reset();
        timeline_->setEnabled(false);
        timeline_widget_->hide();
        update_convert_gate();
        preview_->set_message("No preview");
        set_validation_state(input_, "invalid");
        input_->lineEdit()->setToolTip(error);
        sequence_info_->setText(error);
    });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
    info_workers_.erase(std::remove_if(info_workers_.begin(), info_workers_.end(),
                                       [](const auto &item) { return item.isNull(); }),
                        info_workers_.end());
}
void MainWindow::request_preview(bool scrubbing) {
    if (!sequence_ || sequence_->frame_numbers.empty())
        return;
    const auto generation = ++preview_generation_;
    if (current_preview_ && current_preview_->isRunning()) {
        disconnect(current_preview_, &PreviewWorker::preview_ready, this, nullptr);
        disconnect(current_preview_, &PreviewWorker::preview_failed, this, nullptr);
        preview_pending_ = true;
        return;
    }
    const auto frame = sequence_->frame_numbers.at(static_cast<std::size_t>(timeline_->value()));
    FramePreparationOptions options;
    options.frame_path = sequence_->get_file_path(frame);
    options.ocio_config = ocio_path();
    options.layer = layer_->currentText().toStdString();
    const auto preview_path = QString::fromStdString(path_to_utf8(options.frame_path));
    options.preset = static_cast<ColorSpacePreset>(color_->currentData().toInt());
    if (options.preset == ColorSpacePreset::OcioConversion)
        options.input_space = color_->currentData(Qt::UserRole + 1).toString().toStdString();
    options.output_scale = preview_scale_->value() / 100.0;
    if (sheet_->isChecked() && !scrubbing)
        options.contact_sheet = contact_sheet_config();
    if (burnin_->isChecked() && !scrubbing) {
        options.burnin = burnin_config();
        options.scale_preview_burnins = true;
    }
    options.metadata = {frame, path_to_utf8(options.frame_path.filename()), fps_->value(),
                        layer_->currentText().toStdString(), options.input_space.value_or("")};
    auto *worker = new PreviewWorker(std::move(options), this);
    current_preview_ = worker;
    previews_.append(worker);
    connect(worker, &PreviewWorker::preview_ready, this,
            [this, preview_path, generation](const QImage &image) {
                if (generation != preview_generation_)
                    return;
                preview_->set_source_path(preview_path);
                preview_->set_image(image);
            });
    connect(worker, &PreviewWorker::preview_failed, this, [this, generation](const QString &error) {
        if (generation == preview_generation_) {
            preview_->set_message(error);
            log_error("Preview error: " + error.toStdString());
        }
    });
    connect(worker, &QThread::finished, this, [this, worker] {
        if (current_preview_ == worker) {
            current_preview_ = nullptr;
            if (preview_pending_) {
                preview_pending_ = false;
                request_preview(scrubbing_);
            }
        }
    });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
    previews_.erase(std::remove_if(previews_.begin(), previews_.end(),
                                   [](const auto &item) { return item.isNull(); }),
                    previews_.end());
}
void MainWindow::update_output_actions() {
    const auto path = output_->text().trimmed();
    const auto info = QFileInfo(path);
    const bool available = !path.isEmpty() && info.exists() && info.isFile();
    play_output_->setEnabled(available);
    open_output_->setEnabled(available);
    const bool visible = !conversion_ && (output_actions_visible_ || available);
    play_output_->setVisible(visible);
    open_output_->setVisible(visible);
}
void MainWindow::open_output(bool folder) {
    const QFileInfo file(output_->text().trimmed());
    if (!file.exists() || !file.isFile()) {
        update_output_actions();
        QMessageBox::warning(this, "File Not Found",
                             "Output file does not exist:\n" + file.absoluteFilePath());
        return;
    }
    const auto path = folder ? file.absolutePath() : file.absoluteFilePath();
    if (!QDesktopServices::openUrl(QUrl::fromLocalFile(path)))
        QMessageBox::warning(this, "Error", "Could not open:\n" + path);
}
void MainWindow::setup_tray() {
    if (tray_ || !QSystemTrayIcon::isSystemTrayAvailable()) {
        return;
    }
    tray_ = new QSystemTrayIcon(this);
    tray_->setIcon(IconManager().icon("info", QColor("#e4e4e7")));
    tray_->setToolTip("RenderKit");
    tray_->show();
}

void MainWindow::show_conversion_success(const QString &path) {
    QString raw_path = path.trimmed();
    if (raw_path.isEmpty() && output_) {
        raw_path = output_->text().trimmed();
    }
    const QFileInfo info(raw_path.isEmpty() ? QString() : QDir::cleanPath(raw_path));
    const QString abs_path = raw_path.isEmpty() ? QString() : info.absoluteFilePath();
    const QString parent_dir = raw_path.isEmpty() ? QString() : info.absolutePath();

    const QString notify_title = tr("Conversion completed");
    const QString notify_message = tr("Output: %1").arg(abs_path);
    if (tray_ && tray_->isVisible()) {
        tray_->showMessage(notify_title, notify_message, QSystemTrayIcon::Information, 5000);
    } else {
        QApplication::beep();
        QApplication::alert(this, 3000);
    }

    auto *box = new QMessageBox(this);
    box->setObjectName(QStringLiteral("ConversionSuccess"));
    box->setAttribute(Qt::WA_DeleteOnClose, true);
    box->setWindowModality(Qt::WindowModal);
    box->setWindowTitle(tr("Success"));
    box->setIcon(QMessageBox::NoIcon);

    QString theme = property("theme").toString();
    if (theme.isEmpty()) {
        theme = QStringLiteral("dark");
    }
    const QColor check_color(theme == QLatin1String("light") ? QStringLiteral("#1a7f37")
                                                             : QStringLiteral("#3fb950"));
    const QIcon check_icon = IconManager().icon(QStringLiteral("check"), check_color, 48);
    box->setIconPixmap(check_icon.pixmap(48, 48));

    box->setTextFormat(Qt::PlainText);
    box->setText(tr("Conversion completed successfully!"));
    box->setInformativeText(tr("Output: %1").arg(abs_path));

    QPushButton *open_folder_btn =
        box->addButton(tr("Open output folder"), QMessageBox::ActionRole);
    QPushButton *copy_path_btn = box->addButton(tr("Copy output path"), QMessageBox::ActionRole);
    box->addButton(QMessageBox::Ok);

    const QPointer<QAbstractButton> open_ptr(open_folder_btn);
    const QPointer<QAbstractButton> copy_ptr(copy_path_btn);
    connect(box, &QMessageBox::buttonClicked, this,
            [open_ptr, copy_ptr, abs_path, parent_dir](QAbstractButton *button) {
                if (!button) {
                    return;
                }
                if (button == open_ptr) {
                    if (parent_dir.isEmpty()) {
                        return;
                    }
                    const QUrl url = QUrl::fromLocalFile(parent_dir);
                    if (url.isValid() && url.isLocalFile()) {
                        QDesktopServices::openUrl(url);
                    }
                } else if (button == copy_ptr) {
                    if (QClipboard *clipboard = QApplication::clipboard()) {
                        clipboard->setText(abs_path);
                    }
                }
            });

    box->open();
}
void MainWindow::update_convert_gate() {
    const auto output_text = output_->text().trimmed();
    bool output_valid = false;
    QString output_error;
    if (output_text.isEmpty()) {
        set_validation_state(output_, "");
        output_->setToolTip("");
    } else {
        const auto [valid, error] = validate_output_filename(output_text.toStdString());
        output_valid = valid;
        output_error = QString::fromStdString(error);
        if (valid) {
            set_validation_state(output_, "valid");
            output_->setToolTip("Output path looks valid.");
        } else {
            set_validation_state(output_, "invalid");
            output_->setToolTip(output_error);
        }
    }
    if (conversion_) {
        convert_->setEnabled(!cancelling_);
        return;
    }
    const bool ready = sequence_.has_value() && output_valid;
    convert_->setEnabled(ready);
    if (ready) {
        convert_->setToolTip("Start conversion.");
    } else if (!sequence_.has_value()) {
        convert_->setToolTip("Select an input image sequence to enable Convert.");
    } else if (output_text.isEmpty()) {
        convert_->setToolTip("Enter a valid output path to enable Convert.");
    } else {
        convert_->setToolTip(output_error);
    }
}
void MainWindow::cancel_conversion() {
    if (!conversion_ || cancelling_)
        return;
    const auto worker = conversion_;
    if (QMessageBox::question(this, "Cancel Conversion",
                              "Are you sure you want to cancel the conversion?") !=
            QMessageBox::Yes ||
        !worker || conversion_ != worker)
        return;
    cancelling_ = true;
    convert_->setEnabled(false);
    progress_label_->setText("Cancelling conversion...");
    worker->cancel();
}
void MainWindow::set_convert_button_state(bool converting) {
    if (converting) {
        convert_->setText("Cancel");
        convert_->setIcon(IconManager().icon("close", QColor("#e4e4e7")));
        convert_->setToolTip("Cancel the running conversion.");
        convert_->setEnabled(!cancelling_);
        return;
    }
    convert_->setText("Convert");
    convert_->setIcon(IconManager().icon("convert", QColor("#e4e4e7")));
    convert_->setToolTip("Start conversion.");
    update_convert_gate();
}
void MainWindow::start_conversion() {
    if (conversion_)
        return;
    try {
        if (!sequence_)
            throw ConfigurationError("Choose an image sequence first");
        const auto [valid, error] = validate_output_filename(output_->text().toStdString());
        if (!valid)
            throw ConfigurationError(error);
        if (!overwrite_->isChecked() && QFileInfo::exists(output_->text().trimmed()))
            throw ConfigurationError("Output file already exists");
        ConversionConfig config;
        config.input_pattern = input_->currentText().toStdString();
        config.output_path = output_->text().trimmed().toStdString();
        config.fps = keep_fps_->isChecked() && source_fps_ ? source_fps_
                                                           : std::optional<double>(fps_->value());
        if (!keep_range_->isChecked()) {
            config.start_frame = start_->value();
            config.end_frame = end_->value();
        }
        if (!keep_resolution_->isChecked()) {
            config.width = width_->value();
            config.height = height_->value();
        }
        config.layer = layer_->currentText().toStdString();
        config.color_space_preset = static_cast<ColorSpacePreset>(color_->currentData().toInt());
        if (config.color_space_preset == ColorSpacePreset::OcioConversion)
            config.explicit_input_color_space =
                color_->currentData(Qt::UserRole + 1).toString().toStdString();
        else if (config.color_space_preset == ColorSpacePreset::LinearToSrgb)
            config.explicit_input_color_space = "";
        config.codec = codec_->currentData().toString().toStdString();
        config.quality = quality_->value();
        config.prefetch_workers = workers_->value();
        if (burnin_->isChecked())
            config.burnin_config = burnin_config();
        if (sheet_->isChecked()) {
            config.contact_sheet_mode = true;
            config.contact_sheet_config = contact_sheet_config();
        }
        config.validate();
        auto *worker = new ConversionWorker(std::move(config), ocio_path(), this);
        log_info("Conversion started: " + output_->text().toStdString());
        cancelling_ = false;
        conversion_ = worker;
        output_actions_visible_ = false;
        progress_->setRange(0, 0);
        progress_label_->setText("Starting conversion...");
        update_output_actions();
        set_convert_button_state(true);
        connect(worker, &ConversionWorker::progress_changed, this,
                [this, worker](int current, int total) {
                    if (cancelling_ || conversion_ != worker || total <= 0)
                        return;
                    if (progress_->minimum() != 0 || progress_->maximum() != total)
                        progress_->setRange(0, total);
                    progress_->setValue(current);
                    const int percentage =
                        static_cast<int>((static_cast<double>(current) / total) * 100);
                    progress_label_->setText(QString("Processing frame %1/%2 (%3%)")
                                                 .arg(current)
                                                 .arg(total)
                                                 .arg(percentage));
                });
        connect(worker, &ConversionWorker::conversion_finished, this,
                [this, worker](const QString &path) {
                    if (conversion_ != worker)
                        return;
                    cancelling_ = false;
                    progress_->setRange(0, 100);
                    progress_->setValue(100);
                    progress_label_->setText("Conversion complete");
                    log_info("Conversion complete: " + path.toStdString());
                    output_actions_visible_ = true;
                    show_conversion_success(path);
                });
        connect(worker, &ConversionWorker::conversion_failed, this,
                [this, worker](const QString &error) {
                    if (conversion_ != worker)
                        return;
                    cancelling_ = false;
                    progress_->setRange(0, 100);
                    progress_->setValue(0);
                    progress_label_->setText("Conversion failed");
                    log_error("Conversion failed: " + error.toStdString());
                    QMessageBox::warning(this, "Conversion failed", error);
                });
        connect(worker, &ConversionWorker::conversion_cancelled, this, [this, worker] {
            if (conversion_ != worker)
                return;
            cancelling_ = false;
            progress_->setRange(0, 100);
            progress_->setValue(0);
            progress_label_->setText("Conversion cancelled");
            log_warn("Conversion cancelled");
        });
        connect(worker, &QThread::finished, this, [this, worker] {
            if (conversion_ == worker) {
                conversion_ = nullptr;
                cancelling_ = false;
                set_convert_button_state(false);
                update_output_actions();
            }
        });
        connect(worker, &QThread::finished, worker, &QObject::deleteLater);
        worker->start();
    } catch (const std::exception &error) {
        log_error(std::string("Cannot convert: ") + error.what());
        QMessageBox::warning(this, "Cannot convert", QString::fromUtf8(error.what()));
    }
}
void MainWindow::save_settings() {
    QSettings settings(QSettings::defaultFormat(), QSettings::UserScope, "RenderKit", "RenderKit");
    const QList<std::pair<QString, QSpinBox *>> integers{{"width", width_},
                                                         {"height", height_},
                                                         {"prefetch_workers", workers_},
                                                         {"preview_scale", preview_scale_},
                                                         {"burnin_font_size", font_size_},
                                                         {"burnin_opacity", opacity_},
                                                         {"cs_columns", columns_},
                                                         {"cs_padding", padding_}};
    for (const auto &[key, widget] : integers)
        settings.setValue(key, widget->value());
    const QList<std::pair<QString, QCheckBox *>> booleans{
        {"keep_source_fps", keep_fps_},        {"keep_source_frame_range", keep_range_},
        {"keep_resolution", keep_resolution_}, {"burnin_enable", burnin_},
        {"burnin_frame", burnin_frame_},       {"burnin_layer", burnin_layer_},
        {"burnin_fps", burnin_fps_},           {"cs_enable", sheet_}};
    for (const auto &[key, widget] : booleans)
        settings.setValue(key, widget->isChecked());
    settings.setValue("quality", quality_->value());
    settings.setValue("aspect_linked", aspect_link_->isChecked());
    settings.setValue("fps", fps_->value());
    settings.setValue("codec_text", codec_->currentText());
}
void MainWindow::restore_settings() {
    QSettings settings(QSettings::defaultFormat(), QSettings::UserScope, "RenderKit", "RenderKit");
    QSignalBlocker width_blocker(width_), height_blocker(height_);
    const QList<std::pair<QString, QSpinBox *>> integers{{"width", width_},
                                                         {"height", height_},
                                                         {"prefetch_workers", workers_},
                                                         {"preview_scale", preview_scale_},
                                                         {"burnin_font_size", font_size_},
                                                         {"burnin_opacity", opacity_},
                                                         {"cs_columns", columns_},
                                                         {"cs_padding", padding_}};
    for (const auto &[key, widget] : integers)
        if (settings.contains(key))
            widget->setValue(settings.value(key).toInt());
    const QList<std::pair<QString, QCheckBox *>> booleans{
        {"keep_source_fps", keep_fps_},        {"keep_source_frame_range", keep_range_},
        {"keep_resolution", keep_resolution_}, {"burnin_enable", burnin_},
        {"burnin_frame", burnin_frame_},       {"burnin_layer", burnin_layer_},
        {"burnin_fps", burnin_fps_},           {"cs_enable", sheet_}};
    for (const auto &[key, widget] : booleans)
        if (settings.contains(key))
            widget->setChecked(settings.value(key).toBool());
    quality_->setValue(settings.value("quality", 10).toInt());
    aspect_link_->setChecked(settings.value("aspect_linked", true).toBool());
    aspect_ratio_ = width_->value() / double(height_->value());
    fps_->setValue(settings.value("fps", 24).toDouble());
    codec_->setCurrentText(settings.value("codec_text", codec_->currentText()).toString());
    const auto recent = settings.value("recent_patterns").toStringList();
    input_->addItems(recent);
    if (!recent.isEmpty())
        input_->addItem("Clear recent patterns", "clear_recent");
    input_->setEditText("");
}
void MainWindow::closeEvent(QCloseEvent *event) {
    if (conversion_ && QMessageBox::question(this, "Cancel conversion?",
                                             "A conversion is running. Cancel it and close?") !=
                           QMessageBox::Yes) {
        event->ignore();
        return;
    }
    if (conversion_) {
        conversion_->cancel();
        conversion_->wait();
    }
    save_settings();
    event->accept();
}
void MainWindow::dragEnterEvent(QDragEnterEvent *event) {
    const auto urls = event->mimeData()->urls();
    if (std::any_of(urls.begin(), urls.end(), [](const QUrl &url) { return url.isLocalFile(); })) {
        drop_overlay_->show();
        drop_overlay_->raise();
        event->acceptProposedAction();
    }
}
void MainWindow::dragLeaveEvent(QDragLeaveEvent *event) {
    drop_overlay_->hide();
    event->accept();
}
void MainWindow::resizeEvent(QResizeEvent *event) {
    QMainWindow::resizeEvent(event);
    if (!splitter_ || !preview_ || !preview_splitter_)
        return;
    const auto height = event->size().height();
    const int mode = height < 750 ? 0 : height < 1000 ? 1 : 2;
    if (layout_mode_ == mode)
        return;
    layout_mode_ = mode;
    preview_card_->show();
    splitter_->setSizes(mode == 0   ? QList<int>{390, 390}
                        : mode == 1 ? QList<int>{760, 480}
                                    : QList<int>{880, 520});
    preview_splitter_->setSizes(mode == 0   ? QList<int>{420, 120}
                                : mode == 1 ? QList<int>{540, 160}
                                            : QList<int>{640, 200});
}
void MainWindow::dropEvent(QDropEvent *event) {
    drop_overlay_->hide();
    const auto urls = event->mimeData()->urls();
    if (urls.isEmpty())
        return;
    if (urls.size() == 1 && urls.front().isLocalFile() &&
        QFileInfo(urls.front().toLocalFile()).isFile()) {
        const auto path = path_from_utf8(urls.front().toLocalFile().toStdString());
        if (supported_image(path))
            load_sequence(urls.front().toLocalFile());
        else
            sequence_info_->setText("Drop a supported image sequence");
        event->acceptProposedAction();
        return;
    }
    std::map<std::string, std::set<std::filesystem::path>> groups;
    bool has_directory = false;
    auto collect = [&groups](const std::filesystem::path &path) {
        if (supported_image(path))
            if (auto pattern = build_pattern_from_path(path))
                groups[*pattern].insert(path.lexically_normal());
    };
    for (const auto &url : urls) {
        if (!url.isLocalFile())
            continue;
#ifdef Q_OS_WIN
        const std::filesystem::path path(url.toLocalFile().toStdWString());
#else
        const std::filesystem::path path(url.toLocalFile().toStdString());
#endif
        std::error_code ec;
        if (std::filesystem::is_directory(path, ec)) {
            has_directory = true;
            for (std::filesystem::directory_iterator it(path, ec), end; !ec && it != end;
                 it.increment(ec))
                if (it->is_regular_file(ec))
                    collect(it->path());
        } else
            collect(path);
    }
    auto best = std::max_element(groups.begin(), groups.end(), [](const auto &a, const auto &b) {
        return a.second.size() < b.second.size();
    });
    if (best != groups.end() && (has_directory || best->second.size() >= 2))
        load_sequence(QString::fromStdString(best->first));
    else
        sequence_info_->setText(has_directory ? "No supported numbered images found"
                                              : "No sequence with at least two frames found");
    event->acceptProposedAction();
}
} // namespace rk
