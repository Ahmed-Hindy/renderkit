#pragma once
#include "core/sequence.hpp"
#include "workers.hpp"
#include <QHash>
#include <QMainWindow>
#include <QPointer>
#include <filesystem>
#include <memory>
#include <optional>

class QCheckBox;
class QAbstractButton;
class QTabWidget;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QProgressBar;
class QPushButton;
class QSlider;
class QSpinBox;
class QSplitter;
class QTimer;
class QSystemTrayIcon;
namespace rk {
class CollapsibleGroup;
class PreviewWidget;
struct UiLogState;
class MainWindow : public QMainWindow {
    Q_OBJECT
  public:
    explicit MainWindow(const QString &initial_path = {}, QWidget *parent = nullptr);
    ~MainWindow() override;

    bool apply_preset(const std::filesystem::path &path);
    bool save_preset(const std::filesystem::path &path) const;

  protected:
    void closeEvent(QCloseEvent *event) override;
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dragLeaveEvent(QDragLeaveEvent *event) override;
    void dropEvent(QDropEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;

  private:
    void build_ui();
    QWidget *build_inspector();
    void load_sequence(const QString &path);
    void request_preview(bool scrubbing = false);
    void update_output_actions();
    void open_output(bool folder);
    void start_conversion();
    void cancel_conversion();
    void update_convert_gate();
    void set_convert_button_state(bool converting);
    void setup_tray();
    void show_conversion_success(const QString &path);
    void save_settings();
    void restore_settings();
    void populate_color_spaces(const std::filesystem::path &config_path);
    void populate_ocio_displays(const std::filesystem::path &config_path,
                                const QString &selected_display = {},
                                const QString &selected_view = {});
    void populate_ocio_views(const std::filesystem::path &config_path,
                             const QString &selected_view = {});
    bool apply_ocio_config(const QString &raw_path, bool interactive = true,
                           bool trigger_preview = true);
    void on_codec_changed();
    bool apply_preset_impl(const std::filesystem::path &path, QString *error_out = nullptr);
    bool save_preset_impl(const std::filesystem::path &path, QString *error_out = nullptr) const;
    ConversionConfig build_conversion_config(bool for_preset, bool strict_watermark) const;
    BurnInConfig burnin_config() const;
    ContactSheetConfig contact_sheet_config() const;
    OcioTransformOptions ocio_transform_options() const;
    std::optional<SlateConfig> slate_config() const;
    std::optional<WatermarkConfig> watermark_config(bool strict = false) const;
    std::filesystem::path bundled_ocio_fallback() const;
    std::filesystem::path ocio_path() const;
    QComboBox *input_ = nullptr, *layer_ = nullptr, *color_ = nullptr, *codec_ = nullptr;
    QComboBox *ocio_display_combo_ = nullptr, *ocio_view_combo_ = nullptr;
    QComboBox *burnin_zone_combo_ = nullptr;
    QLineEdit *output_ = nullptr, *ocio_config_edit_ = nullptr;
    QLineEdit *slate_title_edit_ = nullptr, *slate_show_edit_ = nullptr,
              *slate_shot_edit_ = nullptr, *slate_artist_edit_ = nullptr,
              *slate_notes_edit_ = nullptr;
    QLineEdit *watermark_text_edit_ = nullptr;
    QLabel *sequence_info_ = nullptr, *progress_label_ = nullptr, *drop_overlay_ = nullptr;
    QLabel *timeline_start_ = nullptr, *timeline_end_ = nullptr, *timeline_current_ = nullptr;
    PreviewWidget *preview_ = nullptr;
    QSpinBox *start_ = nullptr, *end_ = nullptr, *width_ = nullptr, *height_ = nullptr,
             *workers_ = nullptr, *preview_scale_ = nullptr, *font_size_ = nullptr,
             *opacity_ = nullptr, *columns_ = nullptr, *padding_ = nullptr,
             *watermark_opacity_spin_ = nullptr;
    QDoubleSpinBox *fps_ = nullptr, *exposure_spin_ = nullptr, *gamma_spin_ = nullptr;
    QCheckBox *keep_fps_ = nullptr, *keep_range_ = nullptr, *keep_resolution_ = nullptr,
              *burnin_ = nullptr, *burnin_frame_ = nullptr, *burnin_layer_ = nullptr,
              *burnin_fps_ = nullptr, *sheet_ = nullptr, *overwrite_ = nullptr,
              *slate_enable_check_ = nullptr, *slate_preview_check_ = nullptr,
              *watermark_enable_check_ = nullptr, *watermark_tiled_check_ = nullptr;
    QSlider *timeline_ = nullptr, *quality_ = nullptr;
    QProgressBar *progress_ = nullptr;
    QPushButton *convert_ = nullptr;
    QAbstractButton *aspect_link_ = nullptr;
    QPushButton *browse_input_ = nullptr, *browse_ocio_btn_ = nullptr, *browse_output_ = nullptr,
                *load_preset_ = nullptr, *save_preset_ = nullptr, *reset_settings_ = nullptr;
    QTabWidget *settings_tabs_ = nullptr;
    QWidget *timeline_widget_ = nullptr, *preview_card_ = nullptr;
    int layout_mode_ = -1;
    QPushButton *play_output_ = nullptr, *open_output_ = nullptr;
    QSplitter *splitter_ = nullptr;
    QSplitter *preview_splitter_ = nullptr;
    QPlainTextEdit *log_ = nullptr;
    std::shared_ptr<UiLogState> log_state_;
    CollapsibleGroup *sheet_group_ = nullptr, *slate_group_ = nullptr, *watermark_group_ = nullptr;
    QTimer *preview_timer_ = nullptr;
    QSystemTrayIcon *tray_ = nullptr;
    QPointer<ConversionWorker> conversion_;
    QList<QPointer<PreviewWorker>> previews_;
    QPointer<PreviewWorker> current_preview_;
    QList<QPointer<FileInfoWorker>> info_workers_;
    QPointer<FileInfoWorker> current_info_;
    std::optional<FrameSequence> sequence_;
    std::optional<double> source_fps_;
    QString applied_ocio_config_path_;
    QString last_attempted_ocio_input_;
    QString pending_layer_;
    QHash<QString, QString> preset_burnin_zones_;
    bool scrubbing_ = false;
    bool preview_pending_ = false;
    bool cancelling_ = false;
    bool output_actions_visible_ = false;
    quint64 sequence_generation_ = 0, preview_generation_ = 0;
    double aspect_ratio_ = 1920.0 / 1080.0;
};
} // namespace rk
