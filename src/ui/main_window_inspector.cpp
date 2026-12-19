#include "main_window.hpp"

#include "collapsible_group.hpp"
#include "core/config.hpp"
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

void populate_color_space_combo(QComboBox *combo, const std::filesystem::path &ocio) {
    OIIO::ColorConfig config(path_to_utf8(ocio));
    if (config.has_error())
        return;
    for (const auto &space : config.getColorSpaceNames()) {
        if (QString::fromStdString(space).compare("Utility - Linear - sRGB", Qt::CaseInsensitive) ==
            0) {
            combo->addItem(QString::fromStdString(space),
                           static_cast<int>(ColorSpacePreset::OcioConversion));
            combo->setItemData(combo->count() - 1, QString::fromStdString(space), Qt::UserRole + 1);
            combo->setItemData(combo->count() - 1, QString::fromStdString(space), Qt::UserRole + 3);
            break;
        }
    }
    auto roles = config.getRoles();
    std::sort(roles.begin(), roles.end());
    for (const auto &role : roles) {
        const char *space = config.getColorSpaceNameByRole(role);
        if (!space || !*space)
            continue;
        combo->addItem(QString::fromStdString(role) + " (" + QString::fromUtf8(space) + ")",
                       static_cast<int>(ColorSpacePreset::OcioConversion));
        combo->setItemData(combo->count() - 1, QString::fromStdString(role), Qt::UserRole + 1);
        combo->setItemData(combo->count() - 1, QString::fromUtf8(space), Qt::UserRole + 3);
    }
}
void populate_codecs(QComboBox *combo) {
    struct CodecEntry {
        const char *id;
        const char *label;
    };
    const std::array<CodecEntry, 3> codecs = {{
        {"libx264", "H.264 - Default"},
        {"libx265", "H.265 - High Efficiency"},
        {"libaom-av1", "AV1 - Maximum Compression"},
    }};

    combo->clear();
    for (const auto &entry : codecs) {
        combo->addItem(QString::fromUtf8(entry.label), QString::fromUtf8(entry.id));
    }
    combo->setCurrentIndex(0);
}

} // namespace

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
        populate_color_space_combo(color_, ocio_path());
        color_->setToolTip(tr("Select input color space (OCIO/Standard). Output is always sRGB."));
        form_layout->addRow(tr("Color Space:"), color_);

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
    reset_layout->addStretch();
    reset_settings_ = new QPushButton(tr("Reset to defaults"), panel);
    reset_settings_->setObjectName(QStringLiteral("reset_settings_btn"));
    reset_settings_->setToolTip(tr("Reset all settings to default values."));
    reset_layout->addWidget(reset_settings_);
    panel_layout->addLayout(reset_layout);

    return panel;
}

} // namespace rk
