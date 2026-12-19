#pragma once
#include "core/config.hpp"
#include <OpenImageIO/imagebuf.h>
#include <filesystem>
#include <optional>
#include <string>

namespace rk {
std::filesystem::path resolve_ocio_config_path(const std::optional<std::string> &explicit_path = {},
                                               const std::filesystem::path &bundled_fallback = {});

struct OcioTransformOptions {
    std::optional<std::string> display;
    std::optional<std::string> view;
    std::optional<std::string> output_space;
    double exposure = 0.0;
    double gamma = 1.0;
};

class ColorSpaceConverter {
  public:
    ColorSpaceConverter(ColorSpacePreset preset, std::filesystem::path config_path)
        : preset_(preset), config_path_(std::move(config_path)) {}
    OIIO::ImageBuf convert_buf(const OIIO::ImageBuf &buffer,
                               const std::optional<std::string> &input_space = {},
                               const OcioTransformOptions &options = {}) const;
    OIIO::ImageBuf convert_spaces(const OIIO::ImageBuf &buffer, const std::string &from_space,
                                  const std::string &to_space) const;

  private:
    ColorSpacePreset preset_;
    std::filesystem::path config_path_;
};
} // namespace rk
