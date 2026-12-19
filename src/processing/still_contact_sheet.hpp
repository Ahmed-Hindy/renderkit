#pragma once

#include "core/config.hpp"
#include <filesystem>
#include <optional>
#include <string>

namespace rk {
void write_sequence_contact_sheet(const std::string &input_pattern,
                                  const std::filesystem::path &output_path,
                                  const ContactSheetConfig &config,
                                  const std::optional<std::string> &layer = {},
                                  std::optional<int> start_frame = {},
                                  std::optional<int> end_frame = {});
} // namespace rk
