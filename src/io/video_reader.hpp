#pragma once

#include <OpenImageIO/imagebuf.h>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>

namespace rk {
struct VideoInfo {
    int width = 0;
    int height = 0;
    double fps = 24.0;
    std::optional<int> frame_count;
    double pixel_aspect = 1.0;
    std::string codec_name;
    std::string pix_fmt;
    bool has_audio = false;
};

class FFmpegVideoReader {
  public:
    VideoInfo probe(const std::filesystem::path &path) const;
    int decode_frames(const std::filesystem::path &path,
                      const std::function<bool(int frame_index, OIIO::ImageBuf &&frame)> &on_frame,
                      std::optional<int> start_frame = {}, std::optional<int> end_frame = {},
                      bool high_bit_depth = false) const;
};
} // namespace rk
