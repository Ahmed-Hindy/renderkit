#pragma once

#include "config.hpp"
#include <filesystem>
#include <functional>
#include <optional>
#include <string>

namespace rk {
struct VideoTranscodeConfig {
    std::filesystem::path input_path;
    std::filesystem::path output_path;
    std::string codec = "libx264";
    int quality = 10;
    std::optional<int> bitrate;
    std::optional<double> fps;
    std::optional<int> width;
    std::optional<int> height;
    std::optional<int> start_frame;
    std::optional<int> end_frame;
    bool preserve_audio = true;
    ColorSpacePreset color_space_preset = ColorSpacePreset::NoConversion;
    std::optional<std::string> input_color_space;
    std::optional<std::string> ocio_config_path;
    std::optional<std::string> ocio_display;
    std::optional<std::string> ocio_view;
    std::optional<std::string> ocio_output_space;
    double exposure = 0.0;
    double gamma = 1.0;
    std::optional<BurnInConfig> burnin_config;
    std::optional<SlateConfig> slate_config;
    std::optional<WatermarkConfig> watermark_config;
    void validate() const;
};

void transcode_video(const VideoTranscodeConfig &config, bool overwrite = false,
                     const std::function<bool(int current, int total)> &progress = {});

void generate_proxy(const std::string &input_path_or_pattern, const std::string &output_path,
                    double scale = 0.5, std::optional<int> target_width = {},
                    const std::string &codec = "libx264", int quality = 6, bool burnin = false,
                    const std::optional<std::string> &watermark_text = {}, bool overwrite = false);
} // namespace rk
