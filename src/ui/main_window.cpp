#include "main_window.hpp"
#include "collapsible_group.hpp"
#include "core/constants.hpp"
#include "core/exceptions.hpp"
#include "core/logging.hpp"
#include "core/path_utils.hpp"
#include "core/presets.hpp"
#include "core/sequence_names.hpp"
#include "icon_manager.hpp"
#include "io/file_utils.hpp"
#include "io/image_reader.hpp"
#include "preview_widget.hpp"
#include <OpenImageIO/color.h>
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
#include <QStyle>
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
bool is_mov_codec(const QString &codec_id) {
    const auto trimmed = codec_id.trimmed();
    return trimmed.startsWith(QStringLiteral("prores_"), Qt::CaseInsensitive) ||
           trimmed.startsWith(QStringLiteral("dnxhr_"), Qt::CaseInsensitive) ||
           trimmed.startsWith(QStringLiteral("dnxhd"), Qt::CaseInsensitive);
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
    connect(browse_ocio_btn_, &QPushButton::clicked, this, [this] {
        const auto start_dir = ocio_config_edit_->text().trimmed().isEmpty()
                                   ? QString{}
                                   : QFileInfo(ocio_config_edit_->text().trimmed()).absolutePath();
        const auto file =
            QFileDialog::getOpenFileName(this, tr("Select OpenColorIO Config"), start_dir,
                                         tr("OCIO Config (*.ocio);;All Files (*.*)"));
        if (!file.isEmpty())
            apply_ocio_config(file, true);
    });
    connect(ocio_config_edit_, &QLineEdit::textEdited, this, [this] {
        last_attempted_ocio_input_.clear();
        set_validation_state(ocio_config_edit_, "");
    });
    connect(ocio_config_edit_, &QLineEdit::textChanged, this, [this](const QString &text) {
        const auto trimmed = text.trimmed();
        if (trimmed.isEmpty()) {
            if (!applied_ocio_config_path_.isEmpty())
                apply_ocio_config(QString(), true);
            else
                set_validation_state(ocio_config_edit_, "");
        } else if (QFileInfo::exists(trimmed) && QFileInfo(trimmed).isFile()) {
            apply_ocio_config(trimmed, false);
        }
    });
    connect(ocio_config_edit_, &QLineEdit::editingFinished, this, [this] {
        const auto trimmed = ocio_config_edit_->text().trimmed();
        if (trimmed == applied_ocio_config_path_ || trimmed == last_attempted_ocio_input_)
            return;
        last_attempted_ocio_input_ = trimmed;
        apply_ocio_config(trimmed, true);
    });
    connect(ocio_display_combo_, &QComboBox::currentIndexChanged, this, [this] {
        std::filesystem::path resolved;
        try {
            resolved = ocio_path();
        } catch (const std::exception &) {
            resolved = bundled_ocio_fallback();
        }
        populate_ocio_views(resolved);
        request_preview();
    });
    connect(ocio_view_combo_, &QComboBox::currentIndexChanged, this, [this] { request_preview(); });
    connect(exposure_spin_, &QDoubleSpinBox::valueChanged, this, [this] { request_preview(); });
    connect(gamma_spin_, &QDoubleSpinBox::valueChanged, this, [this] { request_preview(); });
    connect(browse_output_, &QPushButton::clicked, this, [this] {
        QSettings settings(QSettings::defaultFormat(), QSettings::UserScope, "RenderKit",
                           "RenderKit");
        auto file = QFileDialog::getSaveFileName(
            this, "Save Video As", settings.value("last_output_dir").toString(),
            "Video Files (*.mp4 *.mov);;MP4 Files (*.mp4);;MOV Files (*.mov);;All Files (*.*)");
        if (!file.isEmpty()) {
            const auto extension = QFileInfo(file).suffix().toLower();
            if (extension != "mp4" && extension != "mov") {
                const bool mov = codec_ && is_mov_codec(codec_->currentData().toString());
                file += mov ? ".mov" : ".mp4";
            }
            output_->setText(file);
            settings.setValue("last_output_dir", QFileInfo(file).absolutePath());
        }
    });
    connect(codec_, &QComboBox::currentIndexChanged, this, [this] { on_codec_changed(); });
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
        for (QWidget *widget : QList<QWidget *>{burnin_frame_, burnin_layer_, burnin_fps_,
                                                font_size_, opacity_, burnin_zone_combo_})
            widget->setEnabled(enabled);
    });
    connect(burnin_zone_combo_, &QComboBox::currentIndexChanged, this, [this] {
        preset_burnin_zones_.clear();
        request_preview();
    });
    connect(slate_enable_check_, &QCheckBox::toggled, this, [this](bool enabled) {
        for (QWidget *widget :
             QList<QWidget *>{slate_title_edit_, slate_show_edit_, slate_shot_edit_,
                              slate_artist_edit_, slate_notes_edit_})
            widget->setEnabled(enabled);
        if (enabled)
            slate_group_->set_expanded(true);
        if (!sequence_ && !(enabled && slate_preview_check_->isChecked())) {
            ++preview_generation_;
            if (current_preview_) {
                disconnect(current_preview_, &PreviewWorker::preview_ready, this, nullptr);
                disconnect(current_preview_, &PreviewWorker::preview_failed, this, nullptr);
            }
            preview_pending_ = false;
            preview_->set_message("No preview");
        }
        request_preview();
    });
    connect(slate_preview_check_, &QCheckBox::toggled, this, [this](bool enabled) {
        if (!sequence_ && !(enabled && slate_enable_check_->isChecked())) {
            ++preview_generation_;
            if (current_preview_) {
                disconnect(current_preview_, &PreviewWorker::preview_ready, this, nullptr);
                disconnect(current_preview_, &PreviewWorker::preview_failed, this, nullptr);
            }
            preview_pending_ = false;
            preview_->set_message("No preview");
        }
        request_preview();
    });
    for (QLineEdit *edit : {slate_title_edit_, slate_show_edit_, slate_shot_edit_,
                            slate_artist_edit_, slate_notes_edit_}) {
        connect(edit, &QLineEdit::textChanged, this, [this] {
            if (slate_enable_check_->isChecked() && slate_preview_check_->isChecked())
                request_preview();
        });
    }
    connect(watermark_enable_check_, &QCheckBox::toggled, this, [this](bool enabled) {
        for (QWidget *widget : QList<QWidget *>{watermark_text_edit_, watermark_opacity_spin_,
                                                watermark_tiled_check_})
            widget->setEnabled(enabled);
        if (enabled)
            watermark_group_->set_expanded(true);
        request_preview();
    });
    connect(watermark_text_edit_, &QLineEdit::textChanged, this, [this] {
        if (watermark_enable_check_->isChecked())
            request_preview();
    });
    connect(watermark_opacity_spin_, &QSpinBox::valueChanged, this, [this] {
        if (watermark_enable_check_->isChecked())
            request_preview();
    });
    connect(watermark_tiled_check_, &QCheckBox::toggled, this, [this] {
        if (watermark_enable_check_->isChecked())
            request_preview();
    });
    connect(load_preset_, &QPushButton::clicked, this, [this] {
        const auto file =
            QFileDialog::getOpenFileName(this, tr("Load Conversion Preset"), QString(),
                                         tr("JSON Presets (*.json);;All Files (*.*)"));
        if (file.isEmpty())
            return;
        QString error;
        if (!apply_preset_impl(path_from_utf8(file.toStdString()), &error)) {
            QMessageBox::warning(this, tr("Preset Load Failed"), error);
            return;
        }
        progress_label_->setText(QString("Loaded preset: %1").arg(QFileInfo(file).fileName()));
    });
    connect(save_preset_, &QPushButton::clicked, this, [this] {
        auto file = QFileDialog::getSaveFileName(this, tr("Save Conversion Preset"), QString(),
                                                 tr("JSON Presets (*.json);;All Files (*.*)"));
        if (file.isEmpty())
            return;
        if (QFileInfo(file).suffix().compare(QStringLiteral("json"), Qt::CaseInsensitive) != 0)
            file += QStringLiteral(".json");
        QString error;
        if (!save_preset_impl(path_from_utf8(file.toStdString()), &error)) {
            QMessageBox::warning(this, tr("Preset Save Failed"), error);
            return;
        }
        progress_label_->setText(QString("Saved preset: %1").arg(QFileInfo(file).fileName()));
    });
    connect(reset_settings_, &QPushButton::clicked, this, [this] {
        if (QMessageBox::question(this, "Reset to Defaults",
                                  "Reset settings panels to their default values?") !=
            QMessageBox::Yes)
            return;
        QSignalBlocker blockWidth(width_), blockHeight(height_), blockExposure(exposure_spin_),
            blockGamma(gamma_spin_), blockZone(burnin_zone_combo_),
            blockSlateEn(slate_enable_check_), blockSlatePv(slate_preview_check_),
            blockSlateTitle(slate_title_edit_), blockSlateShow(slate_show_edit_),
            blockSlateShot(slate_shot_edit_), blockSlateArtist(slate_artist_edit_),
            blockSlateNotes(slate_notes_edit_), blockWmEn(watermark_enable_check_),
            blockWmText(watermark_text_edit_), blockWmOp(watermark_opacity_spin_),
            blockWmTiled(watermark_tiled_check_);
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
        exposure_spin_->setValue(0.0);
        gamma_spin_->setValue(1.0);
        preset_burnin_zones_.clear();
        burnin_zone_combo_->setCurrentIndex(0);
        slate_enable_check_->setChecked(false);
        slate_preview_check_->setChecked(false);
        slate_title_edit_->clear();
        slate_show_edit_->clear();
        slate_shot_edit_->clear();
        slate_artist_edit_->clear();
        slate_notes_edit_->clear();
        watermark_enable_check_->setChecked(false);
        watermark_text_edit_->clear();
        watermark_opacity_spin_->setValue(25);
        watermark_tiled_check_->setChecked(false);
        for (auto *widget : {keep_fps_, keep_range_, keep_resolution_, burnin_, burnin_frame_,
                             burnin_layer_, burnin_fps_, overwrite_})
            widget->setChecked(true);
        sheet_->setChecked(false);
        aspect_link_->setChecked(true);
        aspect_ratio_ = 1920.0 / 1080.0;
        codec_->setCurrentIndex(0);
        apply_ocio_config(QString(), false, false);
        for (QWidget *widget : QList<QWidget *>{burnin_frame_, burnin_layer_, burnin_fps_,
                                                font_size_, opacity_, burnin_zone_combo_})
            widget->setEnabled(true);
        for (QWidget *widget :
             QList<QWidget *>{slate_title_edit_, slate_show_edit_, slate_shot_edit_,
                              slate_artist_edit_, slate_notes_edit_})
            widget->setEnabled(false);
        for (QWidget *widget : QList<QWidget *>{watermark_text_edit_, watermark_opacity_spin_,
                                                watermark_tiled_check_})
            widget->setEnabled(false);
        on_codec_changed();
        save_settings();
        request_preview();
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
    for (QWidget *widget : QList<QWidget *>{burnin_frame_, burnin_layer_, burnin_fps_, font_size_,
                                            opacity_, burnin_zone_combo_})
        widget->setEnabled(burnin_->isChecked());
    for (QWidget *widget : QList<QWidget *>{slate_title_edit_, slate_show_edit_, slate_shot_edit_,
                                            slate_artist_edit_, slate_notes_edit_})
        widget->setEnabled(slate_enable_check_->isChecked());
    for (QWidget *widget :
         QList<QWidget *>{watermark_text_edit_, watermark_opacity_spin_, watermark_tiled_check_})
        widget->setEnabled(watermark_enable_check_->isChecked());
    on_codec_changed();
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
std::filesystem::path MainWindow::bundled_ocio_fallback() const {
    const auto bundled =
        QDir(QCoreApplication::applicationDirPath()).filePath("data/ocio/config.ocio");
    if (QFileInfo::exists(bundled))
        return path_from_utf8(bundled.toStdString());
    return std::filesystem::path("resources/ocio/config.ocio");
}
std::filesystem::path MainWindow::ocio_path() const {
    std::optional<std::string> custom_ocio_path;
    if (ocio_config_edit_) {
        const auto text = ocio_config_edit_->text().trimmed();
        if (!text.isEmpty())
            custom_ocio_path = text.toStdString();
    }
    return resolve_ocio_config_path(custom_ocio_path, bundled_ocio_fallback());
}
bool MainWindow::apply_ocio_config(const QString &raw_path, bool interactive,
                                   bool trigger_preview) {
    const QString trimmed = raw_path.trimmed();
    std::filesystem::path resolved;
    try {
        const std::optional<std::string> explicit_path =
            trimmed.isEmpty() ? std::nullopt : std::optional<std::string>(trimmed.toStdString());
        resolved = resolve_ocio_config_path(explicit_path, bundled_ocio_fallback());
        if (!std::filesystem::is_regular_file(resolved))
            throw ColorSpaceError("OCIO config file not found: " + path_to_utf8(resolved));
        OIIO::ColorConfig check_cfg(path_to_utf8(resolved));
        if (check_cfg.has_error())
            throw ColorSpaceError(check_cfg.geterror());
    } catch (const std::exception &error) {
        const QString msg = QString::fromUtf8(error.what());
        log_warn(std::string("Invalid OCIO config: ") + error.what());
        if (!trimmed.isEmpty() && ocio_config_edit_)
            set_validation_state(ocio_config_edit_, "invalid");
        if (interactive)
            QMessageBox::warning(this, tr("Invalid OCIO Config"), msg);
        return false;
    }

    applied_ocio_config_path_ = trimmed;
    last_attempted_ocio_input_ = trimmed;
    if (ocio_config_edit_) {
        QSignalBlocker blocker(ocio_config_edit_);
        ocio_config_edit_->setText(trimmed);
        set_validation_state(ocio_config_edit_, trimmed.isEmpty() ? "" : "valid");
    }
    populate_color_spaces(resolved);
    populate_ocio_displays(resolved);
    if (trigger_preview)
        request_preview();
    return true;
}
void MainWindow::on_codec_changed() {
    if (!codec_ || !output_)
        return;
    const bool mov = is_mov_codec(codec_->currentData().toString());
    const QString target_ext = mov ? QStringLiteral(".mov") : QStringLiteral(".mp4");
    output_->setPlaceholderText(
        QStringLiteral("Select output destination (%1)...").arg(target_ext));
    const QString current = output_->text().trimmed();
    if (mov && current.endsWith(QStringLiteral(".mp4"), Qt::CaseInsensitive))
        output_->setText(current.left(current.size() - 4) + QStringLiteral(".mov"));
    else if (!mov && current.endsWith(QStringLiteral(".mov"), Qt::CaseInsensitive))
        output_->setText(current.left(current.size() - 4) + QStringLiteral(".mp4"));
}
OcioTransformOptions MainWindow::ocio_transform_options() const {
    OcioTransformOptions options;
    if (ocio_display_combo_) {
        const auto display = ocio_display_combo_->currentData().toString().trimmed();
        if (!display.isEmpty())
            options.display = display.toStdString();
    }
    if (ocio_view_combo_ && ocio_view_combo_->isEnabled()) {
        const auto view = ocio_view_combo_->currentData().toString().trimmed();
        if (!view.isEmpty())
            options.view = view.toStdString();
    }
    if (exposure_spin_)
        options.exposure = exposure_spin_->value();
    if (gamma_spin_)
        options.gamma = std::max(0.1, gamma_spin_->value());
    return options;
}
std::optional<SlateConfig> MainWindow::slate_config() const {
    if (!slate_enable_check_ || !slate_enable_check_->isChecked())
        return std::nullopt;
    SlateConfig config;
    config.enabled = true;
    if (slate_title_edit_)
        config.title = slate_title_edit_->text().trimmed().toStdString();
    if (slate_show_edit_)
        config.show = slate_show_edit_->text().trimmed().toStdString();
    if (slate_shot_edit_)
        config.shot = slate_shot_edit_->text().trimmed().toStdString();
    if (slate_artist_edit_)
        config.artist = slate_artist_edit_->text().trimmed().toStdString();
    if (slate_notes_edit_)
        config.notes = slate_notes_edit_->text().trimmed().toStdString();
    return config;
}
std::optional<WatermarkConfig> MainWindow::watermark_config(bool strict) const {
    if (!watermark_enable_check_ || !watermark_enable_check_->isChecked())
        return std::nullopt;
    const QString text = watermark_text_edit_ ? watermark_text_edit_->text().trimmed() : QString{};
    if (text.isEmpty()) {
        if (strict)
            throw ConfigurationError("Watermark text must not be empty when watermark is enabled.");
        return std::nullopt;
    }
    WatermarkConfig config;
    config.text = text.toStdString();
    config.opacity = watermark_opacity_spin_ ? watermark_opacity_spin_->value() : 25;
    config.tiled = watermark_tiled_check_ ? watermark_tiled_check_->isChecked() : false;
    config.validate();
    return config;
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
    const QString selected_zone =
        burnin_zone_combo_ ? burnin_zone_combo_->currentData().toString().trimmed() : QString{};
    for (const auto &[enabled, key, text, alignment] :
         {std::tuple{burnin_frame_, QStringLiteral("frame"), "Frame: {frame}", "left"},
          std::tuple{burnin_layer_, QStringLiteral("layer"), "Layer: {layer}", "center"},
          std::tuple{burnin_fps_, QStringLiteral("fps"), "FPS: {fps:.2f}", "right"}}) {
        if (enabled->isChecked() && (enabled != burnin_layer_ || !sheet_->isChecked())) {
            BurnInElement element;
            element.text_template = text;
            element.alignment = alignment;
            element.x = 0;
            element.y = 10;
            element.font_size = font_size_->value();
            if (!selected_zone.isEmpty()) {
                element.zone = selected_zone.toStdString();
            } else if (preset_burnin_zones_.contains(key)) {
                const auto preserved = preset_burnin_zones_.value(key).trimmed();
                if (!preserved.isEmpty())
                    element.zone = preserved.toStdString();
            }
            config.elements.push_back(element);
        }
    }
    return config;
}
ConversionConfig MainWindow::build_conversion_config(bool for_preset, bool strict_watermark) const {
    ConversionConfig config;
    config.input_pattern = input_->currentText().trimmed().toStdString();
    config.output_path = output_->text().trimmed().toStdString();
    const QString codec_id = codec_->currentData().toString().trimmed();
    config.codec = codec_id.isEmpty() ? "libx264" : codec_id.toStdString();
    if (for_preset) {
        if (config.input_pattern.empty())
            config.input_pattern = "render.%04d.exr";
        if (config.output_path.empty())
            config.output_path =
                std::string("preset_output") + (is_mov_codec(codec_id) ? ".mov" : ".mp4");
        if (!keep_fps_->isChecked())
            config.fps = fps_->value();
    } else {
        config.fps = keep_fps_->isChecked() && source_fps_ ? source_fps_
                                                           : std::optional<double>(fps_->value());
    }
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
    if (ocio_config_edit_) {
        const auto custom_ocio = ocio_config_edit_->text().trimmed();
        if (!custom_ocio.isEmpty())
            config.ocio_config_path = custom_ocio.toStdString();
    }
    const auto ocio_opts = ocio_transform_options();
    config.ocio_display = ocio_opts.display;
    config.ocio_view = ocio_opts.view;
    config.exposure = ocio_opts.exposure;
    config.gamma = ocio_opts.gamma;
    config.quality = quality_->value();
    config.prefetch_workers = workers_->value();
    if (burnin_->isChecked())
        config.burnin_config = burnin_config();
    if (sheet_->isChecked()) {
        config.contact_sheet_mode = true;
        config.contact_sheet_config = contact_sheet_config();
    }
    config.slate_config = slate_config();
    config.watermark_config = watermark_config(strict_watermark);
    return config;
}
bool MainWindow::apply_preset(const std::filesystem::path &path) {
    return apply_preset_impl(path);
}
bool MainWindow::save_preset(const std::filesystem::path &path) const {
    return save_preset_impl(path);
}
bool MainWindow::save_preset_impl(const std::filesystem::path &path, QString *error_out) const {
    try {
        ConversionConfig config = build_conversion_config(/*for_preset=*/true,
                                                          /*strict_watermark=*/true);
        config.validate();
        save_preset_file(path, config);
        log_info("Saved preset: " + path_to_utf8(path));
        return true;
    } catch (const std::exception &error) {
        log_error(std::string("Preset save failed: ") + error.what());
        if (error_out)
            *error_out = QString::fromUtf8(error.what());
        return false;
    }
}
bool MainWindow::apply_preset_impl(const std::filesystem::path &path, QString *error_out) {
    try {
        ConversionConfig config = build_conversion_config(/*for_preset=*/true,
                                                          /*strict_watermark=*/false);
        apply_preset_file(path, config);

        {
            QSignalBlocker blockCodec(codec_), blockQuality(quality_), blockWorkers(workers_),
                blockKeepFps(keep_fps_), blockFps(fps_), blockKeepRange(keep_range_),
                blockStart(start_), blockEnd(end_), blockKeepRes(keep_resolution_),
                blockWidth(width_), blockHeight(height_), blockLayer(layer_),
                blockExposure(exposure_spin_), blockGamma(gamma_spin_), blockSheet(sheet_),
                blockCols(columns_), blockPad(padding_), blockBurnin(burnin_),
                blockBurninFrame(burnin_frame_), blockBurninLayer(burnin_layer_),
                blockBurninFps(burnin_fps_), blockFontSize(font_size_), blockOpacity(opacity_),
                blockZone(burnin_zone_combo_), blockSlateEn(slate_enable_check_),
                blockSlatePv(slate_preview_check_), blockSlateTitle(slate_title_edit_),
                blockSlateShow(slate_show_edit_), blockSlateShot(slate_shot_edit_),
                blockSlateArtist(slate_artist_edit_), blockSlateNotes(slate_notes_edit_),
                blockWmEn(watermark_enable_check_), blockWmText(watermark_text_edit_),
                blockWmOp(watermark_opacity_spin_), blockWmTiled(watermark_tiled_check_);

            if (!config.codec.empty()) {
                const int codec_idx = codec_->findData(QString::fromStdString(config.codec));
                if (codec_idx >= 0)
                    codec_->setCurrentIndex(codec_idx);
            }
            quality_->setValue(
                std::clamp(config.quality, quality_->minimum(), quality_->maximum()));
            workers_->setValue(
                std::clamp(config.prefetch_workers, workers_->minimum(), workers_->maximum()));

            if (!config.fps) {
                keep_fps_->setChecked(true);
            } else {
                keep_fps_->setChecked(false);
                fps_->setValue(*config.fps);
            }

            if (config.width && config.height) {
                keep_resolution_->setChecked(false);
                width_->setValue(*config.width);
                height_->setValue(*config.height);
                if (*config.height > 0)
                    aspect_ratio_ = *config.width / double(*config.height);
            } else {
                keep_resolution_->setChecked(true);
            }

            if (config.start_frame && config.end_frame) {
                keep_range_->setChecked(false);
                if (*config.start_frame < start_->minimum())
                    start_->setMinimum(*config.start_frame);
                if (*config.end_frame > end_->maximum())
                    end_->setMaximum(*config.end_frame);
                start_->setValue(*config.start_frame);
                end_->setValue(*config.end_frame);
            } else {
                keep_range_->setChecked(true);
            }

            if (config.layer && !config.layer->empty()) {
                pending_layer_ = QString::fromStdString(*config.layer);
                int idx = layer_->findText(pending_layer_, Qt::MatchExactly);
                if (idx < 0)
                    idx = layer_->findText(pending_layer_, Qt::MatchFixedString);
                if (idx >= 0) {
                    layer_->setCurrentIndex(idx);
                    pending_layer_.clear();
                }
            }

            const QString preset_ocio = config.ocio_config_path
                                            ? QString::fromStdString(*config.ocio_config_path)
                                            : QString{};
            apply_ocio_config(preset_ocio, /*interactive=*/false, /*trigger_preview=*/false);

            std::filesystem::path resolved_ocio;
            try {
                resolved_ocio = ocio_path();
            } catch (const std::exception &) {
                resolved_ocio = bundled_ocio_fallback();
            }
            populate_ocio_displays(
                resolved_ocio,
                config.ocio_display ? QString::fromStdString(*config.ocio_display) : QString{},
                config.ocio_view ? QString::fromStdString(*config.ocio_view) : QString{});

            {
                QSignalBlocker blockColor(color_);
                if (config.explicit_input_color_space &&
                    !config.explicit_input_color_space->empty()) {
                    const QString space =
                        QString::fromStdString(*config.explicit_input_color_space);
                    int idx = color_->findData(space, Qt::UserRole + 1, Qt::MatchFixedString);
                    if (idx < 0)
                        idx = color_->findText(space, Qt::MatchFixedString);
                    if (idx < 0)
                        idx = color_->findText(space, Qt::MatchContains);
                    if (idx < 0) {
                        color_->addItem(space, static_cast<int>(ColorSpacePreset::OcioConversion));
                        idx = color_->count() - 1;
                        color_->setItemData(idx, space, Qt::UserRole + 1);
                        color_->setItemData(idx, space, Qt::UserRole + 3);
                    }
                    color_->setCurrentIndex(idx);
                } else if (color_->count() > 0) {
                    color_->setCurrentIndex(0);
                }
            }

            exposure_spin_->setValue(config.exposure);
            gamma_spin_->setValue(std::max(0.1, config.gamma));

            sheet_->setChecked(config.contact_sheet_mode);
            if (config.contact_sheet_config) {
                columns_->setValue(std::clamp(config.contact_sheet_config->columns,
                                              columns_->minimum(), columns_->maximum()));
                padding_->setValue(std::clamp(config.contact_sheet_config->padding,
                                              padding_->minimum(), padding_->maximum()));
            }
            if (config.contact_sheet_mode)
                sheet_group_->set_expanded(true);

            preset_burnin_zones_.clear();
            if (!config.burnin_config) {
                burnin_->setChecked(false);
                burnin_zone_combo_->setCurrentIndex(0);
            } else {
                burnin_->setChecked(true);
                bool has_frame = false, has_layer = false, has_fps = false;
                std::set<std::string> non_empty_zones;
                bool has_empty_zone = false;
                for (const auto &el : config.burnin_config->elements) {
                    if (el.text_template.find("{frame}") != std::string::npos)
                        has_frame = true;
                    if (el.text_template.find("{layer}") != std::string::npos)
                        has_layer = true;
                    if (el.text_template.find("{fps") != std::string::npos)
                        has_fps = true;
                    if (el.zone && !el.zone->empty())
                        non_empty_zones.insert(*el.zone);
                    else
                        has_empty_zone = true;
                }
                burnin_frame_->setChecked(has_frame);
                burnin_layer_->setChecked(has_layer);
                burnin_fps_->setChecked(has_fps);
                if (!config.burnin_config->elements.empty()) {
                    font_size_->setValue(
                        std::clamp(config.burnin_config->elements.front().font_size,
                                   font_size_->minimum(), font_size_->maximum()));
                }
                opacity_->setValue(std::clamp(config.burnin_config->background_opacity,
                                              opacity_->minimum(), opacity_->maximum()));
                if (non_empty_zones.size() == 1 && !has_empty_zone) {
                    const int idx = burnin_zone_combo_->findData(
                        QString::fromStdString(*non_empty_zones.begin()));
                    burnin_zone_combo_->setCurrentIndex(idx >= 0 ? idx : 0);
                } else if (!non_empty_zones.empty()) {
                    for (const auto &el : config.burnin_config->elements) {
                        if (!el.zone || el.zone->empty())
                            continue;
                        const auto z = QString::fromStdString(*el.zone);
                        if (el.text_template.find("{frame}") != std::string::npos)
                            preset_burnin_zones_[QStringLiteral("frame")] = z;
                        if (el.text_template.find("{layer}") != std::string::npos)
                            preset_burnin_zones_[QStringLiteral("layer")] = z;
                        if (el.text_template.find("{fps") != std::string::npos)
                            preset_burnin_zones_[QStringLiteral("fps")] = z;
                    }
                    burnin_zone_combo_->setCurrentIndex(0);
                } else {
                    burnin_zone_combo_->setCurrentIndex(0);
                }
            }

            if (!config.slate_config) {
                slate_enable_check_->setChecked(false);
                slate_preview_check_->setChecked(false);
                slate_title_edit_->clear();
                slate_show_edit_->clear();
                slate_shot_edit_->clear();
                slate_artist_edit_->clear();
                slate_notes_edit_->clear();
            } else {
                slate_enable_check_->setChecked(config.slate_config->enabled);
                slate_title_edit_->setText(QString::fromStdString(config.slate_config->title));
                slate_show_edit_->setText(QString::fromStdString(config.slate_config->show));
                slate_shot_edit_->setText(QString::fromStdString(config.slate_config->shot));
                slate_artist_edit_->setText(QString::fromStdString(config.slate_config->artist));
                slate_notes_edit_->setText(QString::fromStdString(config.slate_config->notes));
                if (config.slate_config->enabled)
                    slate_group_->set_expanded(true);
            }

            if (!config.watermark_config) {
                watermark_enable_check_->setChecked(false);
                watermark_text_edit_->clear();
                watermark_opacity_spin_->setValue(25);
                watermark_tiled_check_->setChecked(false);
            } else {
                watermark_enable_check_->setChecked(true);
                watermark_text_edit_->setText(
                    QString::fromStdString(config.watermark_config->text));
                watermark_opacity_spin_->setValue(std::clamp(config.watermark_config->opacity,
                                                             watermark_opacity_spin_->minimum(),
                                                             watermark_opacity_spin_->maximum()));
                watermark_tiled_check_->setChecked(config.watermark_config->tiled);
                watermark_group_->set_expanded(true);
            }
        }

        fps_->setDisabled(keep_fps_->isChecked());
        start_->setDisabled(keep_range_->isChecked());
        end_->setDisabled(keep_range_->isChecked());
        width_->setDisabled(keep_resolution_->isChecked());
        height_->setDisabled(keep_resolution_->isChecked());
        aspect_link_->setDisabled(keep_resolution_->isChecked());
        layer_->setEnabled(
            !sheet_->isChecked() &&
            (layer_->count() > 1 || (layer_->count() == 1 && layer_->itemText(0) != "RGBA")));
        columns_->setEnabled(sheet_->isChecked());
        padding_->setEnabled(sheet_->isChecked());
        update_contact_sheet_tooltips(columns_, padding_, sheet_->isChecked());
        for (QWidget *widget : QList<QWidget *>{burnin_frame_, burnin_layer_, burnin_fps_,
                                                font_size_, opacity_, burnin_zone_combo_})
            widget->setEnabled(burnin_->isChecked());
        for (QWidget *widget :
             QList<QWidget *>{slate_title_edit_, slate_show_edit_, slate_shot_edit_,
                              slate_artist_edit_, slate_notes_edit_})
            widget->setEnabled(slate_enable_check_->isChecked());
        for (QWidget *widget : QList<QWidget *>{watermark_text_edit_, watermark_opacity_spin_,
                                                watermark_tiled_check_})
            widget->setEnabled(watermark_enable_check_->isChecked());

        on_codec_changed();
        request_preview();
        log_info("Loaded preset: " + path_to_utf8(path));
        return true;
    } catch (const std::exception &error) {
        log_warn(std::string("Preset load failed: ") + error.what());
        if (error_out)
            *error_out = QString::fromUtf8(error.what());
        return false;
    }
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
            if (!pending_layer_.isEmpty()) {
                int match_idx = layer_->findText(pending_layer_, Qt::MatchExactly);
                if (match_idx < 0)
                    match_idx = layer_->findText(pending_layer_, Qt::MatchFixedString);
                if (match_idx >= 0)
                    layer_->setCurrentIndex(match_idx);
                pending_layer_.clear();
            }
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
            const std::string auto_ext =
                codec_ && is_mov_codec(codec_->currentData().toString()) ? ".mov" : ".mp4";
            const auto stem = derive_sequence_stem(pattern_text.toStdString());
            const auto auto_output = QString::fromStdString(
                path_to_utf8(sequence_->base_path / path_from_utf8(stem + auto_ext)));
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
    const bool preview_slate = !scrubbing && slate_enable_check_ &&
                               slate_enable_check_->isChecked() && slate_preview_check_ &&
                               slate_preview_check_->isChecked();
    const bool has_sequence = sequence_ && !sequence_->frame_numbers.empty();
    if (!has_sequence && !preview_slate)
        return;
    const auto generation = ++preview_generation_;
    if (current_preview_ && current_preview_->isRunning()) {
        disconnect(current_preview_, &PreviewWorker::preview_ready, this, nullptr);
        disconnect(current_preview_, &PreviewWorker::preview_failed, this, nullptr);
        preview_pending_ = true;
        return;
    }
    PreviewWorker::Request req;
    int frame = 1;
    if (has_sequence) {
        const int idx = std::clamp(timeline_->value(), 0,
                                   static_cast<int>(sequence_->frame_numbers.size()) - 1);
        frame = sequence_->frame_numbers.at(static_cast<std::size_t>(idx));
        req.options.frame_path = sequence_->get_file_path(frame);
    }
    try {
        req.options.ocio_config = ocio_path();
    } catch (const std::exception &error) {
        preview_->set_message(QString::fromUtf8(error.what()));
        log_error("Preview error: " + std::string(error.what()));
        return;
    }
    req.options.layer = layer_->currentText().toStdString();
    const auto preview_path = req.options.frame_path.empty()
                                  ? QString()
                                  : QString::fromStdString(path_to_utf8(req.options.frame_path));
    req.options.preset = static_cast<ColorSpacePreset>(color_->currentData().toInt());
    if (req.options.preset == ColorSpacePreset::OcioConversion)
        req.options.input_space = color_->currentData(Qt::UserRole + 1).toString().toStdString();
    req.options.output_scale = preview_scale_->value() / 100.0;
    req.options.ocio_options = ocio_transform_options();
    req.ocio_options = req.options.ocio_options;
    if (has_sequence && sheet_->isChecked() && !scrubbing)
        req.options.contact_sheet = contact_sheet_config();
    if (has_sequence && burnin_->isChecked() && !scrubbing) {
        req.options.burnin = burnin_config();
        req.options.scale_preview_burnins = true;
    }
    if (!scrubbing) {
        const auto wm = watermark_config(/*strict=*/false);
        req.options.watermark = wm;
        req.watermark = wm;
        req.slate = slate_config();
        req.preview_slate = preview_slate;
    }
    req.options.metadata.frame = frame;
    req.options.metadata.file = req.options.frame_path.empty()
                                    ? std::string{}
                                    : path_to_utf8(req.options.frame_path.filename());
    req.options.metadata.fps = keep_fps_->isChecked() && source_fps_ ? *source_fps_ : fps_->value();
    req.options.metadata.layer = layer_->currentText().toStdString();
    req.options.metadata.colorspace = req.options.input_space.value_or("");
    if (slate_shot_edit_)
        req.options.metadata.shot = slate_shot_edit_->text().trimmed().toStdString();
    if (slate_show_edit_)
        req.options.metadata.show = slate_show_edit_->text().trimmed().toStdString();
    if (slate_artist_edit_)
        req.options.metadata.artist = slate_artist_edit_->text().trimmed().toStdString();
    if (width_->value() > 0 && height_->value() > 0)
        req.options.metadata.resolution =
            std::to_string(width_->value()) + "x" + std::to_string(height_->value());
    if (has_sequence) {
        const int range_start =
            keep_range_->isChecked() ? sequence_->frame_numbers.front() : start_->value();
        const int range_end =
            keep_range_->isChecked() ? sequence_->frame_numbers.back() : end_->value();
        req.options.metadata.frame_range =
            std::to_string(range_start) + "-" + std::to_string(range_end);
    }
    auto *worker = new PreviewWorker(std::move(req), this);
    current_preview_ = worker;
    previews_.append(worker);
    connect(worker, &PreviewWorker::preview_ready, this,
            [this, preview_path, generation](const QImage &image) {
                if (generation != preview_generation_)
                    return;
                if (!preview_path.isEmpty())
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
        ConversionConfig config =
            build_conversion_config(/*for_preset=*/false, /*strict_watermark=*/true);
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
    const QList<std::pair<QString, QSpinBox *>> integers{
        {"width", width_},
        {"height", height_},
        {"prefetch_workers", workers_},
        {"preview_scale", preview_scale_},
        {"burnin_font_size", font_size_},
        {"burnin_opacity", opacity_},
        {"cs_columns", columns_},
        {"cs_padding", padding_},
        {"watermark_opacity", watermark_opacity_spin_}};
    for (const auto &[key, widget] : integers)
        settings.setValue(key, widget->value());
    const QList<std::pair<QString, QCheckBox *>> booleans{
        {"keep_source_fps", keep_fps_},
        {"keep_source_frame_range", keep_range_},
        {"keep_resolution", keep_resolution_},
        {"burnin_enable", burnin_},
        {"burnin_frame", burnin_frame_},
        {"burnin_layer", burnin_layer_},
        {"burnin_fps", burnin_fps_},
        {"cs_enable", sheet_},
        {"slate_enable", slate_enable_check_},
        {"slate_preview", slate_preview_check_},
        {"watermark_enable", watermark_enable_check_},
        {"watermark_tiled", watermark_tiled_check_}};
    for (const auto &[key, widget] : booleans)
        settings.setValue(key, widget->isChecked());
    settings.setValue("quality", quality_->value());
    settings.setValue("aspect_linked", aspect_link_->isChecked());
    settings.setValue("fps", fps_->value());
    settings.setValue("codec_text", codec_->currentText());
    settings.setValue("exposure", exposure_spin_->value());
    settings.setValue("gamma", gamma_spin_->value());
    settings.setValue("ocio_config_path", ocio_config_edit_->text().trimmed());
    settings.setValue("ocio_display", ocio_display_combo_->currentData().toString());
    settings.setValue("ocio_view", ocio_view_combo_->currentData().toString());
    settings.setValue("burnin_zone", burnin_zone_combo_->currentData().toString());
    settings.setValue("slate_title", slate_title_edit_->text());
    settings.setValue("slate_show", slate_show_edit_->text());
    settings.setValue("slate_shot", slate_shot_edit_->text());
    settings.setValue("slate_artist", slate_artist_edit_->text());
    settings.setValue("slate_notes", slate_notes_edit_->text());
    settings.setValue("watermark_text", watermark_text_edit_->text());
}
void MainWindow::restore_settings() {
    QSettings settings(QSettings::defaultFormat(), QSettings::UserScope, "RenderKit", "RenderKit");
    QSignalBlocker width_blocker(width_), height_blocker(height_), exposure_blocker(exposure_spin_),
        gamma_blocker(gamma_spin_), zone_blocker(burnin_zone_combo_),
        slate_en_blocker(slate_enable_check_), slate_pv_blocker(slate_preview_check_),
        slate_title_blocker(slate_title_edit_), slate_show_blocker(slate_show_edit_),
        slate_shot_blocker(slate_shot_edit_), slate_artist_blocker(slate_artist_edit_),
        slate_notes_blocker(slate_notes_edit_), wm_en_blocker(watermark_enable_check_),
        wm_text_blocker(watermark_text_edit_), wm_op_blocker(watermark_opacity_spin_),
        wm_tiled_blocker(watermark_tiled_check_);
    const QList<std::pair<QString, QSpinBox *>> integers{
        {"width", width_},
        {"height", height_},
        {"prefetch_workers", workers_},
        {"preview_scale", preview_scale_},
        {"burnin_font_size", font_size_},
        {"burnin_opacity", opacity_},
        {"cs_columns", columns_},
        {"cs_padding", padding_},
        {"watermark_opacity", watermark_opacity_spin_}};
    for (const auto &[key, widget] : integers)
        if (settings.contains(key))
            widget->setValue(settings.value(key).toInt());
    const QList<std::pair<QString, QCheckBox *>> booleans{
        {"keep_source_fps", keep_fps_},
        {"keep_source_frame_range", keep_range_},
        {"keep_resolution", keep_resolution_},
        {"burnin_enable", burnin_},
        {"burnin_frame", burnin_frame_},
        {"burnin_layer", burnin_layer_},
        {"burnin_fps", burnin_fps_},
        {"cs_enable", sheet_},
        {"slate_enable", slate_enable_check_},
        {"slate_preview", slate_preview_check_},
        {"watermark_enable", watermark_enable_check_},
        {"watermark_tiled", watermark_tiled_check_}};
    for (const auto &[key, widget] : booleans)
        if (settings.contains(key))
            widget->setChecked(settings.value(key).toBool());
    quality_->setValue(settings.value("quality", 10).toInt());
    aspect_link_->setChecked(settings.value("aspect_linked", true).toBool());
    aspect_ratio_ = width_->value() / double(height_->value());
    fps_->setValue(settings.value("fps", 24).toDouble());
    codec_->setCurrentText(settings.value("codec_text", codec_->currentText()).toString());
    exposure_spin_->setValue(settings.value("exposure", 0.0).toDouble());
    gamma_spin_->setValue(std::max(0.1, settings.value("gamma", 1.0).toDouble()));
    if (settings.contains("ocio_config_path")) {
        const auto saved_ocio = settings.value("ocio_config_path").toString().trimmed();
        if (!saved_ocio.isEmpty())
            apply_ocio_config(saved_ocio, /*interactive=*/false, /*trigger_preview=*/false);
    }
    if (settings.contains("ocio_display") || settings.contains("ocio_view")) {
        const auto saved_display = settings.value("ocio_display").toString().trimmed();
        const auto saved_view = settings.value("ocio_view").toString().trimmed();
        if (!saved_display.isEmpty() || !saved_view.isEmpty()) {
            std::filesystem::path resolved;
            try {
                resolved = ocio_path();
            } catch (const std::exception &) {
                resolved = bundled_ocio_fallback();
            }
            populate_ocio_displays(resolved, saved_display, saved_view);
        }
    }
    if (settings.contains("burnin_zone")) {
        const auto zone = settings.value("burnin_zone").toString().trimmed();
        const int idx = zone.isEmpty() ? 0 : burnin_zone_combo_->findData(zone);
        burnin_zone_combo_->setCurrentIndex(idx >= 0 ? idx : 0);
    }
    slate_title_edit_->setText(settings.value("slate_title", "").toString());
    slate_show_edit_->setText(settings.value("slate_show", "").toString());
    slate_shot_edit_->setText(settings.value("slate_shot", "").toString());
    slate_artist_edit_->setText(settings.value("slate_artist", "").toString());
    slate_notes_edit_->setText(settings.value("slate_notes", "").toString());
    watermark_text_edit_->setText(settings.value("watermark_text", "").toString());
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
