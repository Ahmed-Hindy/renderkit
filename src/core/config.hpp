#pragma once

#include <array>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace rk {
enum class ColorSpacePreset {
    LinearToSrgb,
    LinearToRec709,
    SrgbToLinear,
    NoConversion,
    OcioConversion
};

struct BurnInElement {
    std::string text_template;
    int x = 50, y = 50;
    std::string font;
    int font_size = 24;
    std::array<float, 3> color = {1, 1, 1};
    std::string alignment = "left";
    std::optional<std::string> zone;
    void validate() const;
};
struct BurnInConfig {
    std::vector<BurnInElement> elements;
    bool use_background = true;
    int background_opacity = 30;
    void validate() const;
};
struct SlateConfig {
    bool enabled = true;
    std::string title, show, shot, artist, notes;
    std::array<float, 4> background_color = {0.06f, 0.06f, 0.08f, 1.0f};
};
struct WatermarkConfig {
    std::string text;
    int opacity = 25;
    int font_size = 36;
    bool tiled = false;
    int spacing = 240;
    void validate() const;
};
struct ContactSheetConfig {
    int columns = 4;
    std::optional<int> thumbnail_width;
    int padding = 4;
    std::array<float, 4> background_color = {0.1f, 0.1f, 0.1f, 1.0f};
    bool show_labels = true;
    int font_size = 16;
    std::optional<int> layer_width, layer_height;
    void validate() const;
    std::pair<int, int> resolve_layer_size(int source_width, int source_height) const;
};
class ContactSheetConfigBuilder {
  public:
    ContactSheetConfigBuilder &with_columns(int value) {
        config_.columns = value;
        return *this;
    }
    ContactSheetConfigBuilder &with_thumbnail_width(int value) {
        config_.thumbnail_width = value;
        return *this;
    }
    ContactSheetConfigBuilder &with_layer_size(int width, std::optional<int> height = {}) {
        config_.layer_width = width;
        config_.layer_height = height;
        return *this;
    }
    ContactSheetConfigBuilder &with_padding(int value) {
        config_.padding = value;
        return *this;
    }
    ContactSheetConfigBuilder &with_labels(bool show, int font_size = 16) {
        config_.show_labels = show;
        config_.font_size = font_size;
        return *this;
    }
    ContactSheetConfig build() const {
        config_.validate();
        return config_;
    }

  private:
    ContactSheetConfig config_;
};
struct ConversionConfig {
    std::string input_pattern, output_path;
    int prefetch_workers = 1;
    std::optional<double> fps;
    ColorSpacePreset color_space_preset = ColorSpacePreset::LinearToSrgb;
    std::optional<int> width, height;
    std::string codec = "libx264";
    std::optional<int> bitrate;
    int quality = 10;
    std::optional<std::string> layer;
    std::optional<int> start_frame, end_frame;
    std::optional<std::string> explicit_input_color_space;
    std::optional<std::string> ocio_config_path;
    std::optional<std::string> ocio_display;
    std::optional<std::string> ocio_view;
    std::optional<std::string> ocio_output_space;
    double exposure = 0.0;
    double gamma = 1.0;
    std::optional<BurnInConfig> burnin_config;
    bool contact_sheet_mode = false;
    std::optional<ContactSheetConfig> contact_sheet_config;
    std::optional<SlateConfig> slate_config;
    std::optional<WatermarkConfig> watermark_config;
    std::optional<std::string> audio_path;
    bool copy_audio = true;
    void validate() const;
};
class ConversionConfigBuilder {
  public:
    ConversionConfigBuilder &with_input_pattern(std::string value) {
        config_.input_pattern = std::move(value);
        return *this;
    }
    ConversionConfigBuilder &with_output_path(std::string value) {
        config_.output_path = std::move(value);
        return *this;
    }
    ConversionConfigBuilder &with_prefetch_workers(int value) {
        config_.prefetch_workers = value;
        return *this;
    }
    ConversionConfigBuilder &with_fps(double value) {
        config_.fps = value;
        return *this;
    }
    ConversionConfigBuilder &with_color_space_preset(ColorSpacePreset value) {
        config_.color_space_preset = value;
        return *this;
    }
    ConversionConfigBuilder &with_explicit_input_color_space(std::string value) {
        config_.explicit_input_color_space = std::move(value);
        return *this;
    }
    ConversionConfigBuilder &with_ocio(std::optional<std::string> config_path = {},
                                       std::optional<std::string> input_space = {},
                                       std::optional<std::string> display = {},
                                       std::optional<std::string> view = {},
                                       std::optional<std::string> output_space = {}) {
        const bool switch_preset = config_path.has_value() || display.has_value() ||
                                   view.has_value() || output_space.has_value();
        if (config_path)
            config_.ocio_config_path = std::move(config_path);
        if (input_space)
            config_.explicit_input_color_space = std::move(input_space);
        if (display)
            config_.ocio_display = std::move(display);
        if (view)
            config_.ocio_view = std::move(view);
        if (output_space)
            config_.ocio_output_space = std::move(output_space);
        if (switch_preset)
            config_.color_space_preset = ColorSpacePreset::OcioConversion;
        return *this;
    }
    ConversionConfigBuilder &with_grade(double exposure = 0.0, double gamma = 1.0) {
        config_.exposure = exposure;
        config_.gamma = gamma;
        return *this;
    }
    ConversionConfigBuilder &with_resolution(int width, int height) {
        config_.width = width;
        config_.height = height;
        return *this;
    }
    ConversionConfigBuilder &with_codec(std::string value) {
        config_.codec = std::move(value);
        return *this;
    }
    ConversionConfigBuilder &with_bitrate(int value) {
        config_.bitrate = value;
        return *this;
    }
    ConversionConfigBuilder &with_quality(int value) {
        config_.quality = value;
        return *this;
    }
    ConversionConfigBuilder &with_layer(std::string value) {
        config_.layer = std::move(value);
        return *this;
    }
    ConversionConfigBuilder &with_frame_range(std::optional<int> start, std::optional<int> end) {
        config_.start_frame = start;
        config_.end_frame = end;
        return *this;
    }
    ConversionConfigBuilder &with_burnin(BurnInConfig value) {
        config_.burnin_config = std::move(value);
        return *this;
    }
    ConversionConfigBuilder &with_contact_sheet(bool enabled,
                                                std::optional<ContactSheetConfig> value = {}) {
        config_.contact_sheet_mode = enabled;
        config_.contact_sheet_config = std::move(value);
        return *this;
    }
    ConversionConfigBuilder &with_slate(SlateConfig value) {
        config_.slate_config = std::move(value);
        return *this;
    }
    ConversionConfigBuilder &with_watermark(std::optional<WatermarkConfig> value) {
        config_.watermark_config = std::move(value);
        return *this;
    }
    ConversionConfigBuilder &with_audio(std::optional<std::string> path, bool copy = true) {
        config_.audio_path = std::move(path);
        config_.copy_audio = copy;
        return *this;
    }
    ConversionConfig build() const {
        config_.validate();
        return config_;
    }

  private:
    ConversionConfig config_;
};
} // namespace rk
