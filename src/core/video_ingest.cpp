#include "video_ingest.hpp"
#include "constants.hpp"
#include "exceptions.hpp"
#include "io/video_reader.hpp"
#include "path_utils.hpp"
#include "processing/color_space.hpp"
#include <OpenImageIO/imageio.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <exception>
#include <optional>
#include <string>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace rk {
namespace {
std::string trim_ascii(std::string value) {
    const auto first = value.find_first_not_of(" \t\r\n");
    if (first == std::string::npos)
        return {};
    return value.substr(first, value.find_last_not_of(" \t\r\n") - first + 1);
}

std::string lower_ascii(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
}

std::string format_frame_number(int frame_number, int width) {
    if (width <= 0)
        return std::to_string(frame_number);
    const std::size_t target = static_cast<std::size_t>(std::clamp(width, 1, 32));
    if (frame_number < 0) {
        const long long abs_val = -static_cast<long long>(frame_number);
        auto digits = std::to_string(abs_val);
        if (digits.size() < target)
            digits.insert(0, target - digits.size(), '0');
        return "-" + digits;
    }
    auto digits = std::to_string(frame_number);
    if (digits.size() < target)
        digits.insert(0, target - digits.size(), '0');
    return digits;
}

std::filesystem::path build_partial_exr_path(const std::filesystem::path &target_path) {
    const auto stem = path_to_utf8(target_path.stem());
    const auto ext = path_to_utf8(target_path.extension());
    return target_path.parent_path() / path_from_utf8("." + stem + ".partial" + ext);
}
} // namespace

void VideoToExrConfig::validate() const {
    if (input_path.empty())
        throw ConfigurationError("Input video path is required.");
    if (trim_ascii(output_pattern).empty())
        throw ConfigurationError("Output pattern must be a non-empty string.");
    const auto norm_comp = lower_ascii(trim_ascii(compression));
    if (std::find(constants::kValidExrCompressions.begin(), constants::kValidExrCompressions.end(),
                  norm_comp) == constants::kValidExrCompressions.end()) {
        throw ConfigurationError("Invalid EXR compression '" + compression + "'.");
    }
    if (source_start_frame && *source_start_frame < 0)
        throw ConfigurationError("source_start_frame must be >= 0.");
    if (source_end_frame && *source_end_frame < 0)
        throw ConfigurationError("source_end_frame must be >= 0.");
    if (source_start_frame && source_end_frame && *source_start_frame > *source_end_frame)
        throw ConfigurationError("source_start_frame must be <= source_end_frame.");
}

std::filesystem::path format_sequence_frame_path(const std::string &output_pattern,
                                                 int frame_number) {
    std::string printf_out;
    printf_out.reserve(output_pattern.size() + 16);
    bool matched_printf = false;
    for (std::size_t i = 0; i < output_pattern.size(); ++i) {
        if (output_pattern[i] == '%') {
            if (i + 1 < output_pattern.size() && output_pattern[i + 1] == '%') {
                printf_out.push_back('%');
                ++i;
                continue;
            }
            std::size_t j = i + 1;
            if (j < output_pattern.size() && output_pattern[j] == '0')
                ++j;
            std::size_t digits_start = j;
            while (j < output_pattern.size() &&
                   std::isdigit(static_cast<unsigned char>(output_pattern[j]))) {
                ++j;
            }
            if (j < output_pattern.size() && output_pattern[j] == 'd') {
                int width = 0;
                if (j > digits_start) {
                    try {
                        width = std::stoi(output_pattern.substr(digits_start, j - digits_start));
                    } catch (const std::exception &) {
                        width = 0;
                    }
                }
                printf_out += format_frame_number(frame_number, width);
                matched_printf = true;
                i = j;
                continue;
            }
        }
        printf_out.push_back(output_pattern[i]);
    }
    if (matched_printf)
        return path_from_utf8(printf_out);

    const auto pattern_path = path_from_utf8(output_pattern);
    const std::string filename = path_to_utf8(pattern_path.filename());
    std::string hash_out;
    hash_out.reserve(filename.size() + 16);
    bool matched_hash = false;
    for (std::size_t i = 0; i < filename.size();) {
        if (filename[i] == '#') {
            std::size_t j = i;
            while (j < filename.size() && filename[j] == '#')
                ++j;
            hash_out += format_frame_number(frame_number, static_cast<int>(j - i));
            matched_hash = true;
            i = j;
        } else {
            hash_out.push_back(filename[i]);
            ++i;
        }
    }
    if (matched_hash)
        return pattern_path.parent_path() / path_from_utf8(hash_out);

    throw VideoIngestError("Output pattern '" + output_pattern +
                           "' does not contain a frame token (%0Nd, %d, or #).");
}

int ingest_video_to_exr(const VideoToExrConfig &config, bool overwrite,
                        const std::function<bool(int current, int total)> &progress) {
    config.validate();

    const auto first_target = format_sequence_frame_path(config.output_pattern, config.start_frame);
    std::error_code ec;
    if (!std::filesystem::is_regular_file(config.input_path, ec)) {
        throw VideoIngestError("Input video file does not exist: " +
                               path_to_utf8(config.input_path));
    }

    if (first_target.has_parent_path()) {
        std::filesystem::create_directories(first_target.parent_path(), ec);
        if (ec) {
            throw VideoIngestError("Could not create output directory '" +
                                   path_to_utf8(first_target.parent_path()) + "': " + ec.message());
        }
    }

    const std::string normalized_compression = lower_ascii(trim_ascii(config.compression));
    const std::string in_space = trim_ascii(config.input_space);
    const std::string out_space = trim_ascii(config.output_space);
    const std::string in_lower = lower_ascii(in_space);
    const std::string out_lower = lower_ascii(out_space);

    enum class IngestColorMode { None, Preset, ExplicitSpaces };
    IngestColorMode color_mode = IngestColorMode::None;
    ColorSpacePreset color_preset = ColorSpacePreset::NoConversion;
    std::optional<ColorSpaceConverter> converter;

    const bool has_explicit_ocio =
        config.ocio_config_path.has_value() && !trim_ascii(*config.ocio_config_path).empty();
    if (has_explicit_ocio) {
        if (in_space != out_space) {
            color_mode = IngestColorMode::ExplicitSpaces;
            converter.emplace(ColorSpacePreset::OcioConversion,
                              resolve_ocio_config_path(config.ocio_config_path));
        }
    } else if (in_lower != out_lower) {
        const auto ocio_path = resolve_ocio_config_path();
        if (in_lower == "srgb" && out_lower == "linear") {
            color_mode = IngestColorMode::Preset;
            color_preset = ColorSpacePreset::SrgbToLinear;
        } else if (in_lower == "linear" && out_lower == "srgb") {
            color_mode = IngestColorMode::Preset;
            color_preset = ColorSpacePreset::LinearToSrgb;
        } else if (in_lower == "linear" && (out_lower == "rec709" || out_lower == "rec.709" ||
                                            out_lower == "bt709" || out_lower == "bt.709")) {
            color_mode = IngestColorMode::Preset;
            color_preset = ColorSpacePreset::LinearToRec709;
        } else {
            color_mode = IngestColorMode::ExplicitSpaces;
            color_preset = ColorSpacePreset::OcioConversion;
        }
        converter.emplace(color_preset, ocio_path);
    }

    FFmpegVideoReader reader;
    int total_frames = 0;
    try {
        const VideoInfo info = reader.probe(config.input_path);
        if (info.frame_count) {
            const int s = config.source_start_frame.value_or(0);
            const int e = config.source_end_frame
                              ? std::min(*info.frame_count - 1, *config.source_end_frame)
                              : (*info.frame_count - 1);
            total_frames = std::max(0, e - s + 1);
        }
    } catch (const std::exception &) {
        total_frames = 0;
    }

    const OIIO::TypeDesc write_format =
        config.half_float ? OIIO::TypeDesc::HALF : OIIO::TypeDesc::FLOAT;
    int written_count = 0;
    bool cancelled = false;
    std::exception_ptr callback_error;

    reader.decode_frames(
        config.input_path,
        [&](int /*source_idx*/, OIIO::ImageBuf &&frame) -> bool {
            try {
                const int target_frame = config.start_frame + written_count;
                const auto target_path =
                    format_sequence_frame_path(config.output_pattern, target_frame);

                std::error_code dir_ec;
                if (target_path.has_parent_path())
                    std::filesystem::create_directories(target_path.parent_path(), dir_ec);

                if (!overwrite && std::filesystem::exists(target_path, dir_ec)) {
                    throw VideoIngestError("Output file already exists: " +
                                           path_to_utf8(target_path));
                }

                float pixel_aspect = 1.0f;
                const float raw_par = frame.spec().get_float_attribute("PixelAspectRatio", 1.0f);
                if (std::isfinite(raw_par) && raw_par > 0.0f)
                    pixel_aspect = raw_par;

                OIIO::ImageBuf out_buf = std::move(frame);
                if (converter) {
                    if (color_mode == IngestColorMode::ExplicitSpaces)
                        out_buf = converter->convert_spaces(out_buf, in_space, out_space);
                    else
                        out_buf = converter->convert_buf(out_buf, in_space);
                }

                out_buf.specmod().attribute("compression", normalized_compression);
                if (std::abs(pixel_aspect - 1.0f) > 1e-4f)
                    out_buf.specmod().attribute("PixelAspectRatio", pixel_aspect);
                out_buf.set_write_format(write_format);

                const auto partial_path = build_partial_exr_path(target_path);
                std::error_code rm_ec;
                std::filesystem::remove(partial_path, rm_ec);

                if (!out_buf.write(path_to_utf8(partial_path))) {
                    const std::string err =
                        out_buf.has_error() ? out_buf.geterror() : OIIO::geterror();
                    std::filesystem::remove(partial_path, rm_ec);
                    throw VideoIngestError("Failed to write EXR frame " +
                                           std::to_string(target_frame) + " to '" +
                                           path_to_utf8(partial_path) + "': " + err);
                }

#ifdef _WIN32
                if (!MoveFileExW(partial_path.c_str(), target_path.c_str(),
                                 MOVEFILE_REPLACE_EXISTING)) {
                    const DWORD err_code = GetLastError();
                    std::filesystem::remove(partial_path, rm_ec);
                    throw VideoIngestError("Failed to replace EXR frame '" +
                                           path_to_utf8(target_path) + "' (Windows error " +
                                           std::to_string(err_code) + ")");
                }
#else
                std::error_code rename_ec;
                std::filesystem::rename(partial_path, target_path, rename_ec);
                if (rename_ec) {
                    std::filesystem::remove(partial_path, rm_ec);
                    throw VideoIngestError("Failed to finalize EXR frame '" +
                                           path_to_utf8(target_path) + "': " + rename_ec.message());
                }
#endif

                ++written_count;
                if (progress && !progress(written_count, total_frames)) {
                    cancelled = true;
                    return false;
                }
                return true;
            } catch (...) {
                callback_error = std::current_exception();
                return false;
            }
        },
        config.source_start_frame, config.source_end_frame, true);

    if (callback_error)
        std::rethrow_exception(callback_error);
    if (cancelled)
        throw ConversionCancelledError("Video-to-EXR conversion cancelled by user.");
    if (written_count == 0) {
        throw VideoIngestError("No frames were decoded from '" + path_to_utf8(config.input_path) +
                               "'.");
    }
    return written_count;
}
} // namespace rk
