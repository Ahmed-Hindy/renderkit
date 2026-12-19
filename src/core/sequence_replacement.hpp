#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace rk {
struct SequenceReplacementResult {
    std::string source_pattern;
    std::vector<std::filesystem::path> source_frames;
    std::filesystem::path replacement_mp4;
    std::filesystem::path copied_mp4;
    std::filesystem::path audit_report;
    std::vector<std::filesystem::path> deleted_frames;
    int deleted_count = 0;
    std::uintmax_t reclaimed_bytes = 0;
    bool dry_run = false;
    bool verified = false;
    bool copied = false;
};

void verify_mp4_readable(const std::filesystem::path &mp4_path,
                         std::optional<int> expected_frames = {});

std::vector<std::string> find_exr_sequences(const std::filesystem::path &root);

std::filesystem::path find_replacement_mp4(const std::string &pattern,
                                           const std::filesystem::path &mp4_root,
                                           const std::optional<std::filesystem::path> &root = {});

SequenceReplacementResult
replace_sequence_with_mp4(const std::string &input_pattern, const std::filesystem::path &output_mp4,
                          bool delete_source = false, bool verify = false, bool dry_run = false,
                          const std::optional<std::filesystem::path> &audit_report = {});
} // namespace rk
