#pragma once

#include <filesystem>
#include <functional>
#include <optional>
#include <string>

namespace rk {
struct VideoToExrConfig {
    std::filesystem::path input_path;
    std::string output_pattern;
    int start_frame = 1001;
    std::optional<int> source_start_frame;
    std::optional<int> source_end_frame;
    std::string compression = "dwaa";
    bool half_float = true;
    std::string input_space = "sRGB";
    std::string output_space = "Linear";
    std::optional<std::string> ocio_config_path;
    void validate() const;
};

std::filesystem::path format_sequence_frame_path(const std::string &output_pattern,
                                                 int frame_number);

int ingest_video_to_exr(const VideoToExrConfig &config, bool overwrite = false,
                        const std::function<bool(int current, int total)> &progress = {});
} // namespace rk
