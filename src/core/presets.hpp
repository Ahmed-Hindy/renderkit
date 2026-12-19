#pragma once

#include "config.hpp"
#include <filesystem>
#include <string>

namespace rk {
ConversionConfig load_preset_file(const std::filesystem::path &path,
                                  const std::string &input_pattern = "",
                                  const std::string &output_path = "");
void apply_preset_file(const std::filesystem::path &path, ConversionConfig &config);
void save_preset_file(const std::filesystem::path &path, const ConversionConfig &config);
} // namespace rk
