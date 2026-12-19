#pragma once

#include "config.hpp"
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace rk {
struct BatchSequence {
    std::filesystem::path directory;
    std::string prefix;
    std::string suffix;
    int padding = 4;
    std::vector<int> frame_numbers;

    std::string pattern() const;
    std::filesystem::path input_pattern() const;
    int frame_count() const;
    std::string frame_range() const;
    std::vector<std::filesystem::path> files() const;
};

struct BatchManifestRecord {
    std::string input_pattern;
    std::string output_path;
    int frame_count = 0;
    std::string frame_range;
    std::optional<std::uintmax_t> size_bytes;
    std::string status;
    std::string error;
};

std::vector<BatchSequence> discover_frame_sequences(const std::filesystem::path &root,
                                                    const std::string &extension = "exr",
                                                    bool recursive = true,
                                                    int min_sequence_length = 1);

std::filesystem::path build_safe_output_path(const BatchSequence &sequence,
                                             const std::filesystem::path &root,
                                             const std::filesystem::path &output_dir,
                                             const std::string &extension = ".mp4");

std::filesystem::path deduplicate_output_path(const std::filesystem::path &path,
                                              const std::set<std::filesystem::path> &reserved);

std::vector<BatchManifestRecord>
run_batch_conversion(const std::filesystem::path &root, const std::filesystem::path &output_dir,
                     const ConversionConfig &template_config,
                     const std::filesystem::path &ocio_config, const std::string &extension = "exr",
                     bool recursive = true, int min_sequence_length = 1, bool overwrite = false,
                     bool dry_run = false, bool fail_fast = false,
                     const std::function<void(const std::string &)> &logger = {});

void write_batch_manifest_json(const std::filesystem::path &path,
                               const std::vector<BatchManifestRecord> &records);
void write_batch_manifest_csv(const std::filesystem::path &path,
                              const std::vector<BatchManifestRecord> &records);
} // namespace rk
