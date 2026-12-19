#include "main_window.hpp"

#include "collapsible_group.hpp"
#include "core/config.hpp"
#include "core/constants.hpp"
#include "core/path_utils.hpp"
#include "custom_widgets.hpp"
#include "icon_manager.hpp"

#include <OpenImageIO/color.h>

#include <QCheckBox>
#include <QColor>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QFrame>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSize>
#include <QSizePolicy>
#include <QSlider>
#include <QSpinBox>
#include <QTabWidget>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWidget>

#include <algorithm>
#include <array>
#include <string>
#include <vector>

namespace rk {

namespace {

QColor default_icon_color() {
    return QColor(QStringLiteral("#e4e4e7"));
}

QHBoxLayout *make_row_layout(int spacing = 6) {
    auto *row = new QHBoxLayout();
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(spacing);
    return row;
}

NoWheelSpinBox *make_spin(int minimum, int maximum, int value, const QString &suffix,
                          const QString &object_name, const QString &tooltip, QWidget *parent) {
    auto *spin = new NoWheelSpinBox(parent);
    if (!object_name.isEmpty()) {
        spin->setObjectName(object_name);
    }
    spin->setRange(minimum, maximum);
    spin->setValue(value);
    if (!suffix.isEmpty()) {
        spin->setSuffix(suffix);
    }
    if (!tooltip.isEmpty()) {
        spin->setToolTip(tooltip);
    }
    return spin;
}

QCheckBox *make_check(const QString &text, bool checked, const QString &object_name,
                      const QString &tooltip, QWidget *parent) {
    auto *check = new QCheckBox(text, parent);
    if (!object_name.isEmpty()) {
        check->setObjectName(object_name);
    }
    check->setChecked(checked);
    if (!tooltip.isEmpty()) {
        check->setToolTip(tooltip);
    }
    return check;
}

QScrollArea *make_tab_scroll(QWidget *parent, QWidget *&container_out) {
    auto *scroll = new QScrollArea(parent);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    container_out = new QWidget(scroll);
    container_out->setMinimumWidth(0);
    scroll->setWidget(container_out);
    return scroll;
}

QString format_quality_label(int value) {
    if (value == 10) {
        return QStringLiteral("10 (Max)");
    }
    if (value == 0) {
        return QStringLiteral("0 (Min)");
    }
    if (value == 5)
        return "5 (Med)";
    if (value == 8)
        return "8 (VFX)";
    return QString::number(value);
}

void populate_codecs(QComboBox *combo) {
    struct CodecEntry {
        const char *id;
        const char *label;
    };
    const std::array<CodecEntry, 10> codecs = {{
        {"libx264", "H.264 - Default"},
        {"libx265", "H.265 - High Efficiency"},
        {"hevc_10bit", "H.265 10-bit (HEVC)"},
        {"libaom-av1", "AV1 - Maximum Compression"},
        {"mpeg4", "MPEG-4"},
        {"prores_422", "Apple ProRes 422 (.mov)"},
        {"prores_hq", "Apple ProRes 422 HQ (.mov)"},
        {"prores_4444", "Apple ProRes 4444 (.mov)"},
        {"dnxhr_hq", "Avid DNxHR HQ (.mov)"},
        {"dnxhr_hqx", "Avid DNxHR HQX 10-bit (.mov)"},
    }};

    combo->clear();
    for (const auto &entry : codecs) {
        combo->addItem(QString::fromUtf8(entry.label), QString::fromUtf8(entry.id));
    }
    combo->setCurrentIndex(0);
}

} // namespace

void MainWindow::populate_color_spaces(const std::filesystem::path &config_path) {
    if (!color_) {
        return;
    }
    QSignalBlocker blocker(color_);
    color_->clear();
    if (config_path.empty() || !std::filesystem::is_regular_file(config_path)) {
        return;
    }
    OIIO::ColorConfig config(path_to_utf8(config_path));
    if (config.has_error()) {
        return;
    }
    const auto spaces = config.getColorSpaceNames();
    QString utility_linear;
    for (const auto &space : spaces) {
        if (QString::fromStdString(space).compare("Utility - Linear - sRGB", Qt::CaseInsensitive) ==
            0) {
            utility_linear = QString::fromStdString(space);
            color_->addItem(utility_linear, static_cast<int>(ColorSpacePreset::OcioConversion));
            color_->setItemData(color_->count() - 1, utility_linear, Qt::UserRole + 1);
            color_->setItemData(color_->count() - 1, utility_linear, Qt::UserRole + 3);
            break;
        }
    }
    auto roles = config.getRoles();
    std::sort(roles.begin(), roles.end());
    for (const auto &role : roles) {
        const char *space = config.getColorSpaceNameByRole(role);
        if (!space || !*space) {
            continue;
        }
        const auto role_q = QString::fromStdString(role);
        const auto space_q = QString::fromUtf8(space);
        color_->addItem(role_q + " (" + space_q + ")",
                        static_cast<int>(ColorSpacePreset::OcioConversion));
        color_->setItemData(color_->count() - 1, role_q, Qt::UserRole + 1);
        color_->setItemData(color_->count() - 1, space_q, Qt::UserRole + 3);
    }
    for (const auto &space : spaces) {
        const auto space_q = QString::fromStdString(space);
        if (!utility_linear.isEmpty() &&
            space_q.compare(utility_linear, Qt::CaseInsensitive) == 0) {
            continue;
        }
        color_->addItem(space_q, static_cast<int>(ColorSpacePreset::OcioConversion));
        color_->setItemData(color_->count() - 1, space_q, Qt::UserRole + 1);
        color_->setItemData(color_->count() - 1, space_q, Qt::UserRole + 3);
    }
    if (color_->count() > 0) {
        color_->setCurrentIndex(0);
    }
}

void MainWindow::populate_ocio_views(const std::filesystem::path &config_path,
                                     const QString &selected_view) {
    if (!ocio_view_combo_) {
        return;
    }
    const QString display =
        ocio_display_combo_ ? ocio_display_combo_->currentData().toString().trimmed() : QString();
    QSignalBlocker blocker(ocio_view_combo_);
    ocio_view_combo_->clear();
    ocio_view_combo_->addItem(tr("(Default / Automatic)"), QString());
    if (display.isEmpty()) {
        ocio_view_combo_->setEnabled(false);
        ocio_view_combo_->setCurrentIndex(0);
        return;
    }

    std::vector<std::string> views;
    try {
        if (!config_path.empty() && std::filesystem::is_regular_file(config_path)) {
            OIIO::ColorConfig config(path_to_utf8(config_path));
            if (!config.has_error()) {
                views = config.getViewNames(display.toStdString());
            }
        }
    } catch (const std::exception &) {
    }

    for (const auto &view_name : views) {
        const auto view_q = QString::fromStdString(view_name);
        ocio_view_combo_->addItem(view_q, view_q);
    }
    ocio_view_combo_->setEnabled(!views.empty());

    const QString target = selected_view.trimmed();
    if (!target.isEmpty()) {
        int idx = ocio_view_combo_->findData(target);
        if (idx < 0) {
            ocio_view_combo_->addItem(target, target);
            idx = ocio_view_combo_->count() - 1;
            ocio_view_combo_->setEnabled(true);
        }
        ocio_view_combo_->setCurrentIndex(idx);
    } else {
        ocio_view_combo_->setCurrentIndex(0);
    }
}

void MainWindow::populate_ocio_displays(const std::filesystem::path &config_path,
                                        const QString &selected_display,
                                        const QString &selected_view) {
    if (!ocio_display_combo_) {
        return;
    }
    std::vector<std::string> displays;
    try {
        if (!config_path.empty() && std::filesystem::is_regular_file(config_path)) {
            OIIO::ColorConfig config(path_to_utf8(config_path));
            if (!config.has_error()) {
                displays = config.getDisplayNames();
            }
        }
    } catch (const std::exception &) {
    }

    {
        QSignalBlocker blocker(ocio_display_combo_);
        ocio_display_combo_->clear();
        ocio_display_combo_->addItem(tr("(Default / Automatic)"), QString());
        for (const auto &display_name : displays) {
            const auto display_q = QString::fromStdString(display_name);
            ocio_display_combo_->addItem(display_q, display_q);
        }
        const QString target = selected_display.trimmed();
        if (!target.isEmpty()) {
            int idx = ocio_display_combo_->findData(target);
            if (idx < 0) {
                ocio_display_combo_->addItem(target, target);
                idx = ocio_display_combo_->count() - 1;
            }
            ocio_display_combo_->setCurrentIndex(idx);
        } else {
            ocio_display_combo_->setCurrentIndex(0);
        }
    }
    populate_ocio_views(config_path, selected_view);
}

QWidget *MainWindow::build_inspector() {
    auto *panel = new QWidget(this);
    auto *panel_layout = new QVBoxLayout(panel);
    panel_layout->setContentsMargins(6, 6, 6, 6);
    panel_layout->setSpacing(6);

    settings_tabs_ = new QTabWidget(panel);
    settings_tabs_->setObjectName(QStringLiteral("SettingsTabs"));
    settings_tabs_->setUsesScrollButtons(false);

    const QColor icon_color = default_icon_color();

    // Tab 1: Sequence
    QWidget *seq_container = nullptr;
    auto *seq_scroll = make_tab_scroll(settings_tabs_, seq_container);
    {
        auto *layout = new QVBoxLayout(seq_container);
        layout->setSpacing(10);
        layout->setContentsMargins(6, 8, 6, 8);

        auto *form_layout = new QFormLayout();
        form_layout->setSpacing(10);
        form_layout->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);

        auto *input_pattern_layout = new QHBoxLayout();
        input_pattern_layout->setSpacing(6);
        input_ = new NoWheelComboBox(seq_container);
        input_->setObjectName(QStringLiteral("input_pattern_combo"));
        input_->setEditable(true);
        input_->setInsertPolicy(QComboBox::NoInsert);
        if (auto *line_edit = input_->lineEdit()) {
            line_edit->setPlaceholderText(tr("e.g. render.%04d.exr or render.####.exr"));
        }
        input_->setToolTip(tr("Enter a sequence pattern or select a recent one."));
        input_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        input_->setMinimumWidth(0);
        input_pattern_layout->addWidget(input_, 1);

        browse_input_ = new QPushButton(tr("Browse"), seq_container);
        browse_input_->setObjectName(QStringLiteral("browse_input_btn"));
        browse_input_->setMaximumWidth(90);
        browse_input_->setIcon(IconManager().icon(QStringLiteral("browse"), icon_color, 16));
        input_pattern_layout->addWidget(browse_input_);
        form_layout->addRow(tr("Pattern:"), input_pattern_layout);

        sequence_info_ = new QLabel(tr("No sequence detected"), seq_container);
        sequence_info_->setObjectName(QStringLiteral("SequenceInfoLabel"));
        sequence_info_->setWordWrap(true);
        sequence_info_->setMinimumHeight(32);
        form_layout->addRow(tr("Info:"), sequence_info_);

        auto *layer_layout = new QHBoxLayout();
        layer_layout->setSpacing(8);
        layer_ = new NoWheelComboBox(seq_container);
        layer_->setObjectName(QStringLiteral("layer_combo"));
        layer_->addItem(QStringLiteral("RGBA"));
        layer_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        layer_->setMinimumWidth(0);
        layer_->setEnabled(false);
        layer_->setToolTip(tr("Select EXR layer (AOV) to process."));
        layer_layout->addWidget(layer_, 1);

        sheet_ =
            make_check(tr("Contact Sheet"), false, QStringLiteral("cs_enable_check"),
                       tr("Generate a multi-layer contact sheet grid across all detected AOVs."),
                       seq_container);
        layer_layout->addWidget(sheet_);
        form_layout->addRow(tr("Layer / AOV:"), layer_layout);

        color_ = new NoWheelComboBox(seq_container);
        color_->setObjectName(QStringLiteral("color_space_combo"));
        color_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        color_->setMinimumWidth(0);
        color_->setEditable(false);
        color_->setToolTip(tr("Select input color space (OCIO/Standard). Output is always sRGB."));
        form_layout->addRow(tr("Color Space:"), color_);

        auto *ocio_config_layout = new QHBoxLayout();
        ocio_config_layout->setSpacing(6);
        ocio_config_edit_ = new QLineEdit(seq_container);
        ocio_config_edit_->setObjectName(QStringLiteral("ocio_config_edit"));
        ocio_config_edit_->setPlaceholderText(tr("Default (bundled or $OCIO)"));
        ocio_config_edit_->setToolTip(tr("Optional custom OpenColorIO config.ocio path."));
        ocio_config_edit_->setClearButtonEnabled(true);
        ocio_config_edit_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        ocio_config_edit_->setMinimumWidth(0);
        ocio_config_layout->addWidget(ocio_config_edit_, 1);

        browse_ocio_btn_ = new QPushButton(tr("Browse"), seq_container);
        browse_ocio_btn_->setObjectName(QStringLiteral("browse_ocio_btn"));
        browse_ocio_btn_->setMaximumWidth(90);
        browse_ocio_btn_->setIcon(IconManager().icon(QStringLiteral("browse"), icon_color, 16));
        ocio_config_layout->addWidget(browse_ocio_btn_);
        form_layout->addRow(tr("OCIO Config:"), ocio_config_layout);

        auto *display_view_layout = new QHBoxLayout();
        display_view_layout->setSpacing(6);
        ocio_display_combo_ = new NoWheelComboBox(seq_container);
        ocio_display_combo_->setObjectName(QStringLiteral("ocio_display_combo"));
        ocio_display_combo_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        ocio_display_combo_->setMinimumWidth(0);
        ocio_display_combo_->setToolTip(tr("Optional OCIO Display transform."));
        display_view_layout->addWidget(ocio_display_combo_, 1);

        display_view_layout->addWidget(new QLabel(tr("View:"), seq_container));

        ocio_view_combo_ = new NoWheelComboBox(seq_container);
        ocio_view_combo_->setObjectName(QStringLiteral("ocio_view_combo"));
        ocio_view_combo_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        ocio_view_combo_->setMinimumWidth(0);
        ocio_view_combo_->setToolTip(tr("Optional OCIO View transform."));
        display_view_layout->addWidget(ocio_view_combo_, 1);
        form_layout->addRow(tr("OCIO Display:"), display_view_layout);

        std::filesystem::path initial_ocio;
        try {
            initial_ocio = ocio_path();
        } catch (const std::exception &) {
            initial_ocio = bundled_ocio_fallback();
        }
        populate_color_spaces(color_ ? initial_ocio : std::filesystem::path{});
        populate_ocio_displays(initial_ocio);

        auto *grade_layout = new QHBoxLayout();
        grade_layout->setSpacing(8);
        exposure_spin_ = new NoWheelDoubleSpinBox(seq_container);
        exposure_spin_->setObjectName(QStringLiteral("exposure_spin"));
        exposure_spin_->setRange(-10.0, 10.0);
        exposure_spin_->setSingleStep(0.25);
        exposure_spin_->setDecimals(2);
        exposure_spin_->setValue(0.0);
        exposure_spin_->setSuffix(QStringLiteral(" EV"));
        exposure_spin_->setToolTip(tr("Scene-linear exposure adjustment in stops."));
        grade_layout->addWidget(new QLabel(tr("Exposure:"), seq_container));
        grade_layout->addWidget(exposure_spin_);

        gamma_spin_ = new NoWheelDoubleSpinBox(seq_container);
        gamma_spin_->setObjectName(QStringLiteral("gamma_spin"));
        gamma_spin_->setRange(0.1, 4.0);
        gamma_spin_->setSingleStep(0.05);
        gamma_spin_->setDecimals(2);
        gamma_spin_->setValue(1.0);
        gamma_spin_->setToolTip(tr("Display gamma adjustment (default 1.0)."));
        grade_layout->addWidget(new QLabel(tr("Gamma:"), seq_container));
        grade_layout->addWidget(gamma_spin_);
        grade_layout->addStretch();
        form_layout->addRow(tr("Grade:"), grade_layout);

        layout->addLayout(form_layout);
        layout->addStretch();
    }
    settings_tabs_->addTab(seq_scroll, tr("Sequence"));

    // Tab 2: Transcode
    QWidget *out_container = nullptr;
    auto *out_scroll = make_tab_scroll(settings_tabs_, out_container);
    {
        auto *layout = new QVBoxLayout(out_container);
        layout->setSpacing(10);
        layout->setContentsMargins(6, 8, 6, 8);

        auto *grid_layout = new QGridLayout();
        grid_layout->setHorizontalSpacing(8);
        grid_layout->setVerticalSpacing(10);
        grid_layout->setColumnStretch(0, 0);
        grid_layout->setColumnStretch(1, 1);

        auto *output_path_layout = new QHBoxLayout();
        output_path_layout->setSpacing(6);
        output_ = new QLineEdit(out_container);
        output_->setObjectName(QStringLiteral("output_path_edit"));
        output_->setPlaceholderText(tr("Select output destination (.mp4)..."));
        output_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        output_->setMinimumWidth(0);
        output_path_layout->addWidget(output_, 1);

        browse_output_ = new QPushButton(tr("Browse"), out_container);
        browse_output_->setObjectName(QStringLiteral("browse_output_btn"));
        browse_output_->setMaximumWidth(90);
        browse_output_->setIcon(IconManager().icon(QStringLiteral("browse"), icon_color, 16));
        output_path_layout->addWidget(browse_output_);
        grid_layout->addWidget(new QLabel(tr("Output File:"), out_container), 0, 0);
        grid_layout->addLayout(output_path_layout, 0, 1);

        auto *frame_range_cell = new QVBoxLayout();
        frame_range_cell->setContentsMargins(0, 0, 0, 0);
        frame_range_cell->setSpacing(4);

        auto *frame_range_layout = make_row_layout();
        start_ = make_spin(1, 999999, 1, QString(), QStringLiteral("start_frame_spin"), QString(),
                           out_container);
        start_->setMinimumWidth(84);
        start_->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
        frame_range_layout->addWidget(new QLabel(tr("Start:"), out_container));
        frame_range_layout->addWidget(start_);

        end_ = make_spin(1, 999999, 1, QString(), QStringLiteral("end_frame_spin"), QString(),
                         out_container);
        end_->setMinimumWidth(84);
        end_->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
        frame_range_layout->addWidget(new QLabel(tr("End:"), out_container));
        frame_range_layout->addWidget(end_);
        frame_range_layout->addStretch(1);
        frame_range_cell->addLayout(frame_range_layout);

        keep_range_ =
            make_check(tr("Keep source range"), true,
                       QStringLiteral("keep_source_frame_range_check"), QString(), out_container);
        frame_range_cell->addWidget(keep_range_);
        grid_layout->addWidget(new QLabel(tr("Frame Range:"), out_container), 1, 0,
                               Qt::AlignLeft | Qt::AlignTop);
        grid_layout->addLayout(frame_range_cell, 1, 1);

        fps_ = new NoWheelDoubleSpinBox(out_container);
        fps_->setObjectName(QStringLiteral("fps_spin"));
        fps_->setMinimumWidth(104);
        fps_->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
        fps_->setRange(0.01, 120.0);
        fps_->setDecimals(3);
        fps_->setValue(24.0);
        fps_->setSuffix(QStringLiteral(" fps"));

        keep_fps_ = make_check(tr("Keep source FPS"), true, QStringLiteral("keep_source_fps_check"),
                               QString(), out_container);
        auto *fps_layout = make_row_layout(10);
        fps_layout->addWidget(fps_);
        fps_layout->addWidget(keep_fps_);
        fps_layout->addStretch(1);
        grid_layout->addWidget(new QLabel(tr("Frame Rate:"), out_container), 2, 0);
        grid_layout->addLayout(fps_layout, 2, 1);

        auto *resolution_cell = new QVBoxLayout();
        resolution_cell->setContentsMargins(0, 0, 0, 0);
        resolution_cell->setSpacing(4);

        auto *resolution_layout = make_row_layout();
        width_ = make_spin(1, 7680, 1920, QStringLiteral(" px"), QStringLiteral("width_spin"),
                           QString(), out_container);
        width_->setMinimumWidth(92);
        width_->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
        resolution_layout->addWidget(new QLabel(tr("W:"), out_container));
        resolution_layout->addWidget(width_);

        auto *aspect_btn = new QToolButton(out_container);
        aspect_btn->setCheckable(true);
        aspect_btn->setChecked(true);
        aspect_btn->setObjectName(QStringLiteral("AspectLinkButton"));
        aspect_btn->setToolTip(tr("Lock aspect ratio"));
        aspect_btn->setIcon(IconManager().icon(QStringLiteral("link_on"), icon_color, 14));
        aspect_btn->setIconSize(QSize(14, 14));
        aspect_btn->setFixedSize(26, 26);
        aspect_link_ = aspect_btn;
        resolution_layout->addWidget(aspect_link_);

        height_ = make_spin(1, 4320, 1080, QStringLiteral(" px"), QStringLiteral("height_spin"),
                            QString(), out_container);
        height_->setMinimumWidth(92);
        height_->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
        resolution_layout->addWidget(new QLabel(tr("H:"), out_container));
        resolution_layout->addWidget(height_);
        resolution_layout->addStretch(1);
        resolution_cell->addLayout(resolution_layout);

        keep_resolution_ =
            make_check(tr("Keep source resolution"), true, QStringLiteral("keep_resolution_check"),
                       QString(), out_container);
        resolution_cell->addWidget(keep_resolution_);
        grid_layout->addWidget(new QLabel(tr("Resolution:"), out_container), 3, 0,
                               Qt::AlignLeft | Qt::AlignTop);
        grid_layout->addLayout(resolution_cell, 3, 1);

        layout->addLayout(grid_layout);

        auto *codec_form = new QFormLayout();
        codec_form->setSpacing(10);
        codec_form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);

        codec_ = new NoWheelComboBox(out_container);
        codec_->setObjectName(QStringLiteral("codec_combo"));
        codec_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        codec_->setMinimumWidth(0);
        populate_codecs(codec_);
        codec_form->addRow(tr("Video Codec:"), codec_);

        auto *quality_layout = new QHBoxLayout();
        quality_layout->setSpacing(8);
        quality_ = new NoWheelSlider(Qt::Horizontal, out_container);
        quality_->setObjectName(QStringLiteral("quality_slider"));
        quality_->setMinimumWidth(80);
        quality_->setRange(0, 10);
        quality_->setValue(10);
        quality_->setTickPosition(QSlider::TicksBelow);
        quality_->setTickInterval(1);
        quality_->setToolTip(tr("Visual Quality (0-10), 10 is visually lossless."));

        auto *quality_label = new QLabel(format_quality_label(10), out_container);
        quality_label->setObjectName(QStringLiteral("QualityLabel"));
        quality_label->setMinimumWidth(68);
        connect(quality_, &QSlider::valueChanged, this, [quality_label](int value) {
            quality_label->setText(format_quality_label(value));
        });

        quality_layout->addWidget(quality_, 1);
        quality_layout->addWidget(quality_label);
        codec_form->addRow(tr("Visual Quality:"), quality_layout);

        layout->addLayout(codec_form);
        layout->addStretch();
    }
    settings_tabs_->addTab(out_scroll, tr("Transcode"));

    // Tab 3: Overlays
    QWidget *overlay_container = nullptr;
    auto *overlay_scroll = make_tab_scroll(settings_tabs_, overlay_container);
    {
        auto *overlay_layout = new QVBoxLayout(overlay_container);
        overlay_layout->setContentsMargins(4, 4, 4, 4);
        overlay_layout->setSpacing(8);

        auto *burnin_group = new QGroupBox(tr("Burn-in Metadata"), overlay_container);
        auto *burnin_layout = new QVBoxLayout(burnin_group);
        burnin_layout->setSpacing(8);
        burnin_layout->setContentsMargins(6, 6, 6, 6);

        burnin_ = make_check(tr("Enable Overlays"), true, QStringLiteral("BurninEnableCheck"),
                             tr("Enable or disable all burn-in overlays"), burnin_group);
        burnin_layout->addWidget(burnin_);

        auto *toggles_layout = new QGridLayout();
        toggles_layout->setSpacing(8);

        burnin_frame_ = make_check(tr("Frame Number"), true, QStringLiteral("burnin_frame_check"),
                                   tr("Overlay the current frame number (top-left)"), burnin_group);
        toggles_layout->addWidget(burnin_frame_, 0, 0);

        burnin_layer_ =
            make_check(tr("Layer / AOV Name"), true, QStringLiteral("burnin_layer_check"),
                       tr("Overlay the active EXR layer name"), burnin_group);
        toggles_layout->addWidget(burnin_layer_, 0, 1);

        burnin_fps_ = make_check(tr("Frame Rate (FPS)"), true, QStringLiteral("burnin_fps_check"),
                                 tr("Overlay the video frame rate"), burnin_group);
        toggles_layout->addWidget(burnin_fps_, 1, 0);

        burnin_layout->addLayout(toggles_layout);

        auto *burnin_form = new QFormLayout();
        burnin_form->setSpacing(8);

        font_size_ = make_spin(6, 72, 20, QStringLiteral(" pt"),
                               QStringLiteral("burnin_font_size_spin"), QString(), burnin_group);
        burnin_form->addRow(tr("Font Size:"), font_size_);

        opacity_ = make_spin(0, 100, 30, QStringLiteral(" %"),
                             QStringLiteral("burnin_opacity_spin"), QString(), burnin_group);
        burnin_form->addRow(tr("Box Opacity:"), opacity_);

        burnin_zone_combo_ = new NoWheelComboBox(burnin_group);
        burnin_zone_combo_->setObjectName(QStringLiteral("burnin_zone_combo"));
        burnin_zone_combo_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        burnin_zone_combo_->setMinimumWidth(0);
        burnin_zone_combo_->addItem(tr("(Auto)"), QString());
        for (const auto zone : constants::kValidBurninZones) {
            const auto zone_q = QString::fromUtf8(zone.data(), static_cast<int>(zone.size()));
            burnin_zone_combo_->addItem(zone_q, zone_q);
        }
        burnin_zone_combo_->setToolTip(tr(
            "Select a 6-zone HUD placement for burn-in overlays, or (Auto) for default layout."));
        burnin_form->addRow(tr("HUD Zone:"), burnin_zone_combo_);

        burnin_layout->addLayout(burnin_form);
        overlay_layout->addWidget(burnin_group);

        sheet_group_ = new CollapsibleGroup(tr("Contact Sheet Grid"), false, overlay_container);
        sheet_group_->setObjectName(QStringLiteral("cs_section"));
        auto *cs_layout = sheet_group_->content_layout();
        cs_layout->setSpacing(8);
        cs_layout->setContentsMargins(6, 6, 6, 6);

        auto *cs_form = new QFormLayout();
        cs_form->setSpacing(8);
        cs_form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);

        const ContactSheetConfig cs_defaults{};
        columns_ = make_spin(1, 20, cs_defaults.columns, QString(),
                             QStringLiteral("cs_columns_spin"), QString(), sheet_group_);
        cs_form->addRow(tr("Grid Columns:"), columns_);

        padding_ = make_spin(0, 100, cs_defaults.padding, QStringLiteral(" px"),
                             QStringLiteral("cs_padding_spin"), QString(), sheet_group_);
        cs_form->addRow(tr("Tile Padding:"), padding_);

        cs_layout->addLayout(cs_form);
        sheet_group_->set_expanded(false);
        overlay_layout->addWidget(sheet_group_);

        slate_group_ = new CollapsibleGroup(tr("Intro Slate"), false, overlay_container);
        slate_group_->setObjectName(QStringLiteral("slate_section"));
        auto *slate_layout = slate_group_->content_layout();
        slate_layout->setSpacing(8);
        slate_layout->setContentsMargins(6, 6, 6, 6);

        slate_enable_check_ =
            make_check(tr("Enable Intro Slate"), false, QStringLiteral("slate_enable_check"),
                       tr("Prepend an intro slate frame to the encoded video."), slate_group_);
        slate_layout->addWidget(slate_enable_check_);

        slate_preview_check_ =
            make_check(tr("Preview Slate Card"), false, QStringLiteral("slate_preview_check"),
                       tr("Preview the rendered intro slate card in the viewport."), slate_group_);
        slate_layout->addWidget(slate_preview_check_);

        auto *slate_form = new QFormLayout();
        slate_form->setSpacing(8);
        slate_form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);

        slate_title_edit_ = new QLineEdit(slate_group_);
        slate_title_edit_->setObjectName(QStringLiteral("slate_title_edit"));
        slate_title_edit_->setPlaceholderText(tr("Shot / Dailies title"));
        slate_form->addRow(tr("Title:"), slate_title_edit_);

        slate_show_edit_ = new QLineEdit(slate_group_);
        slate_show_edit_->setObjectName(QStringLiteral("slate_show_edit"));
        slate_show_edit_->setPlaceholderText(tr("Show or project name"));
        slate_form->addRow(tr("Show:"), slate_show_edit_);

        slate_shot_edit_ = new QLineEdit(slate_group_);
        slate_shot_edit_->setObjectName(QStringLiteral("slate_shot_edit"));
        slate_shot_edit_->setPlaceholderText(tr("Shot code"));
        slate_form->addRow(tr("Shot:"), slate_shot_edit_);

        slate_artist_edit_ = new QLineEdit(slate_group_);
        slate_artist_edit_->setObjectName(QStringLiteral("slate_artist_edit"));
        slate_artist_edit_->setPlaceholderText(tr("Artist name"));
        slate_form->addRow(tr("Artist:"), slate_artist_edit_);

        slate_notes_edit_ = new QLineEdit(slate_group_);
        slate_notes_edit_->setObjectName(QStringLiteral("slate_notes_edit"));
        slate_notes_edit_->setPlaceholderText(tr("Review notes"));
        slate_form->addRow(tr("Notes:"), slate_notes_edit_);

        slate_layout->addLayout(slate_form);
        slate_group_->set_expanded(false);
        overlay_layout->addWidget(slate_group_);

        watermark_group_ = new CollapsibleGroup(tr("Watermark"), false, overlay_container);
        watermark_group_->setObjectName(QStringLiteral("watermark_section"));
        auto *watermark_layout = watermark_group_->content_layout();
        watermark_layout->setSpacing(8);
        watermark_layout->setContentsMargins(6, 6, 6, 6);

        watermark_enable_check_ =
            make_check(tr("Enable Watermark"), false, QStringLiteral("watermark_enable_check"),
                       tr("Burn a text watermark across output frames."), watermark_group_);
        watermark_layout->addWidget(watermark_enable_check_);

        auto *watermark_form = new QFormLayout();
        watermark_form->setSpacing(8);
        watermark_form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);

        watermark_text_edit_ = new QLineEdit(watermark_group_);
        watermark_text_edit_->setObjectName(QStringLiteral("watermark_text_edit"));
        watermark_text_edit_->setPlaceholderText(tr("e.g. CONFIDENTIAL"));
        watermark_form->addRow(tr("Text:"), watermark_text_edit_);

        watermark_opacity_spin_ =
            make_spin(0, 100, 25, QStringLiteral(" %"), QStringLiteral("watermark_opacity_spin"),
                      QString(), watermark_group_);
        watermark_form->addRow(tr("Opacity:"), watermark_opacity_spin_);

        watermark_tiled_check_ =
            make_check(tr("Tile across frame"), false, QStringLiteral("watermark_tiled_check"),
                       QString(), watermark_group_);
        watermark_form->addRow(watermark_tiled_check_);

        watermark_layout->addLayout(watermark_form);
        watermark_group_->set_expanded(false);
        overlay_layout->addWidget(watermark_group_);

        overlay_layout->addStretch();
    }
    settings_tabs_->addTab(overlay_scroll, tr("Overlays"));

    // Tab 4: Advanced
    QWidget *adv_container = nullptr;
    auto *adv_scroll = make_tab_scroll(settings_tabs_, adv_container);
    {
        auto *layout = new QVBoxLayout(adv_container);
        layout->setSpacing(10);
        layout->setContentsMargins(6, 8, 6, 8);

        auto *form_layout = new QFormLayout();
        form_layout->setSpacing(10);
        form_layout->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);

        workers_ = make_spin(
            1, 16, 2, QString(), QStringLiteral("prefetch_workers_spin"),
            tr("Concurrent frame reads to saturate I/O bandwidth (1 disables prefetching)."),
            adv_container);
        form_layout->addRow(tr("Prefetch Workers:"), workers_);

        preview_scale_ =
            make_spin(5, 100, 75, QStringLiteral(" %"), QStringLiteral("preview_scale_spin"),
                      tr("Scale down preview resolution to enhance real-time responsiveness."),
                      adv_container);
        form_layout->addRow(tr("Preview Scale:"), preview_scale_);

        overwrite_ = make_check(tr("Overwrite existing output files"), true,
                                QStringLiteral("overwrite_check"), QString(), adv_container);
        form_layout->addRow(overwrite_);

        layout->addLayout(form_layout);
        layout->addStretch();
    }
    settings_tabs_->addTab(adv_scroll, tr("Advanced"));

    panel_layout->addWidget(settings_tabs_, 1);

    auto *reset_layout = new QHBoxLayout();
    reset_layout->setContentsMargins(4, 2, 4, 2);
    load_preset_ = new QPushButton(tr("Load Preset"), panel);
    load_preset_->setObjectName(QStringLiteral("load_preset_btn"));
    load_preset_->setToolTip(tr("Load conversion settings from a JSON preset file."));
    reset_layout->addWidget(load_preset_);

    save_preset_ = new QPushButton(tr("Save Preset"), panel);
    save_preset_->setObjectName(QStringLiteral("save_preset_btn"));
    save_preset_->setToolTip(tr("Save current conversion settings to a JSON preset file."));
    reset_layout->addWidget(save_preset_);

    reset_layout->addStretch();
    reset_settings_ = new QPushButton(tr("Reset to defaults"), panel);
    reset_settings_->setObjectName(QStringLiteral("reset_settings_btn"));
    reset_settings_->setToolTip(tr("Reset all settings to default values."));
    reset_layout->addWidget(reset_settings_);
    panel_layout->addLayout(reset_layout);

    return panel;
}

} // namespace rk
