#include "transcode.hpp"
#include "constants.hpp"
#include "converter.hpp"
#include "exceptions.hpp"
#include "io/image_reader.hpp"
#include "io/video_reader.hpp"
#include "path_utils.hpp"
#include "processing/burnin.hpp"
#include "processing/color_space.hpp"
#include "processing/scaler.hpp"
#include "processing/slate.hpp"
#include "processing/video_encoder.hpp"
#include "processing/watermark.hpp"
#include "sequence.hpp"
#include "sequence_names.hpp"
#include <QDate>
#include <QString>
#include <QtGlobal>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <exception>
#include <optional>
#include <regex>
#include <string>
#include <utility>

namespace rk {
namespace {
std::string lower_ascii(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
}

int make_even(long long dimension) {
    const long long clamped = std::max<long long>(2, dimension);
    return static_cast<int>((clamped % 2 == 0) ? clamped : (clamped + 1));
}

std::string resolve_current_user() {
    QString user = qEnvironmentVariable("USER", qEnvironmentVariable("USERNAME", "artist"));
    if (user.trimmed().isEmpty())
        user = qEnvironmentVariable("USERNAME", "artist");
    if (user.trimmed().isEmpty())
        user = QStringLiteral("artist");
    return user.toStdString();
}

std::string format_smpte_timecode(int frame_number, double fps) {
    const long long timebase = std::max<long long>(1, std::llround(fps));
    const long long total_frames = std::max<long long>(0, static_cast<long long>(frame_number));
    const long long ff = total_frames % timebase;
    const long long total_seconds = total_frames / timebase;
    const long long ss = total_seconds % 60;
    const long long total_minutes = total_seconds / 60;
    const long long mm = total_minutes % 60;
    const long long hh = (total_minutes / 60) % 24;
    return QStringLiteral("%1:%2:%3:%4")
        .arg(hh, 2, 10, QChar('0'))
        .arg(mm, 2, 10, QChar('0'))
        .arg(ss, 2, 10, QChar('0'))
        .arg(ff, 2, 10, QChar('0'))
        .toStdString();
}

std::string preset_label(ColorSpacePreset preset) {
    switch (preset) {
    case ColorSpacePreset::LinearToSrgb:
        return "linear_to_srgb";
    case ColorSpacePreset::LinearToRec709:
        return "linear_to_rec709";
    case ColorSpacePreset::SrgbToLinear:
        return "srgb_to_linear";
    case ColorSpacePreset::NoConversion:
        return "no_conversion";
    case ColorSpacePreset::OcioConversion:
        return "ocio_conversion";
    }
    return "no_conversion";
}

std::pair<int, int> resolve_target_dimensions(int source_width, int source_height,
                                              std::optional<int> width, std::optional<int> height,
                                              const std::string &codec) {
    int target_w = source_width;
    int target_h = source_height;
    if (width && height) {
        target_w = *width;
        target_h = *height;
    } else if (width) {
        target_w = *width;
        target_h =
            make_even(std::llround(source_height * (*width / static_cast<double>(source_width))));
    } else if (height) {
        target_h = *height;
        target_w =
            make_even(std::llround(source_width * (*height / static_cast<double>(source_height))));
    }

    const auto profile = resolve_codec_profile(QString::fromStdString(codec));
    if (profile.macro_block_size > 2) {
        target_w = make_even(target_w);
        target_h = make_even(target_h);
    }
    return {std::max(1, target_w), std::max(1, target_h)};
}

bool is_video_input_path(const std::string &input_path_or_pattern) {
    static const std::regex explicit_token_re(R"(%0?\d*d|\$F\d*|#+)");
    if (std::regex_search(input_path_or_pattern, explicit_token_re))
        return false;

    const auto path = path_from_utf8(input_path_or_pattern);
    auto ext = lower_ascii(path_to_utf8(path.extension()));
    if (!ext.empty() && ext.front() == '.')
        ext.erase(ext.begin());

    if (std::find(constants::kSupportedInputVideoExtensions.begin(),
                  constants::kSupportedInputVideoExtensions.end(),
                  ext) != constants::kSupportedInputVideoExtensions.end()) {
        return true;
    }
    if (std::find(constants::kOiioSupportedExtensions.begin(),
                  constants::kOiioSupportedExtensions.end(),
                  ext) != constants::kOiioSupportedExtensions.end()) {
        return false;
    }
    std::error_code ec;
    return std::filesystem::is_regular_file(path, ec);
}

BurnInConfig build_proxy_burnin_config() {
    BurnInConfig cfg;
    cfg.use_background = true;
    cfg.background_opacity = 35;

    BurnInElement shot;
    shot.text_template = "{shot}";
    shot.x = 20;
    shot.y = 20;
    shot.font_size = 18;
    shot.alignment = "left";
    shot.zone = "top_left";
    cfg.elements.push_back(std::move(shot));

    BurnInElement frame_el;
    frame_el.text_template = "Frame: {frame}";
    frame_el.x = 20;
    frame_el.y = 20;
    frame_el.font_size = 18;
    frame_el.alignment = "left";
    frame_el.zone = "bottom_left";
    cfg.elements.push_back(std::move(frame_el));

    BurnInElement tc;
    tc.text_template = "{timecode}";
    tc.x = 0;
    tc.y = 20;
    tc.font_size = 18;
    tc.alignment = "right";
    tc.zone = "bottom_right";
    cfg.elements.push_back(std::move(tc));

    return cfg;
}
} // namespace

void VideoTranscodeConfig::validate() const {
    if (input_path.empty())
        throw ConfigurationError("Input video path is required.");
    if (output_path.empty())
        throw ConfigurationError("Output video path is required.");
    if (fps && (!std::isfinite(*fps) || *fps <= 0.0))
        throw ConfigurationError("FPS must be greater than 0.");
    if (quality < 0 || quality > 10)
        throw ConfigurationError("Quality must be between 0 and 10.");
    if (bitrate && *bitrate <= 0)
        throw ConfigurationError("Bitrate must be greater than 0.");
    if (width && *width <= 0)
        throw ConfigurationError("Width must be greater than 0.");
    if (height && *height <= 0)
        throw ConfigurationError("Height must be greater than 0.");
    if (start_frame && *start_frame < 0)
        throw ConfigurationError("Start frame must be >= 0.");
    if (end_frame && *end_frame < 0)
        throw ConfigurationError("End frame must be >= 0.");
    if (start_frame && end_frame && *start_frame > *end_frame)
        throw ConfigurationError("Start frame must be <= end frame.");
    if (!std::isfinite(exposure))
        throw ConfigurationError("Exposure must be finite.");
    if (!std::isfinite(gamma) || gamma <= 0.0)
        throw ConfigurationError("Gamma must be greater than 0.");
    if (burnin_config)
        burnin_config->validate();
    if (watermark_config)
        watermark_config->validate();
}

void transcode_video(const VideoTranscodeConfig &config, bool overwrite,
                     const std::function<bool(int current, int total)> &progress) {
    config.validate();

    std::error_code ec;
    if (!overwrite && std::filesystem::exists(config.output_path, ec)) {
        throw VideoEncodingError("Output file already exists: " + path_to_utf8(config.output_path));
    }
    if (!std::filesystem::is_regular_file(config.input_path, ec)) {
        throw VideoReadError("Input video file does not exist: " + path_to_utf8(config.input_path));
    }

    FFmpegVideoReader reader;
    const VideoInfo info = reader.probe(config.input_path);
    const double target_fps = config.fps.value_or(info.fps);
    const auto [target_width, target_height] = resolve_target_dimensions(
        info.width, info.height, config.width, config.height, config.codec);

    int total_frames = 0;
    if (info.frame_count) {
        const int s = config.start_frame.value_or(0);
        const int e = config.end_frame ? std::min(*info.frame_count - 1, *config.end_frame)
                                       : (*info.frame_count - 1);
        total_frames = std::max(0, e - s + 1);
    }

    const bool has_ocio = config.ocio_config_path.has_value() || config.ocio_display.has_value() ||
                          config.ocio_view.has_value() || config.ocio_output_space.has_value();
    const bool has_grade = std::abs(config.exposure) > 1e-6 || std::abs(config.gamma - 1.0) > 1e-6;
    const ColorSpacePreset active_preset =
        has_ocio ? ColorSpacePreset::OcioConversion : config.color_space_preset;

    std::optional<ColorSpaceConverter> color_converter;
    std::optional<std::string> effective_input_space = config.input_color_space;
    const OcioTransformOptions ocio_options{
        config.ocio_display, config.ocio_view, config.ocio_output_space,
        config.exposure,     config.gamma,
    };
    if (active_preset != ColorSpacePreset::NoConversion || has_grade) {
        const auto ocio_path = resolve_ocio_config_path(config.ocio_config_path);
        color_converter.emplace(active_preset, ocio_path);
        if (active_preset == ColorSpacePreset::OcioConversion &&
            (!effective_input_space || effective_input_space->empty())) {
            effective_input_space = "sRGB";
        }
    }

    const bool mux_audio = config.preserve_audio && info.has_audio;
    const QString audio_source =
        mux_audio ? QString::fromStdString(path_to_utf8(config.input_path)) : QString{};
    VideoEncoder encoder(QString::fromStdString(path_to_utf8(config.output_path)), target_width,
                         target_height, target_fps, QString::fromStdString(config.codec),
                         config.quality, config.bitrate, QString{}, audio_source, mux_audio);

    const std::string shot = path_to_utf8(config.input_path.stem());
    const std::string date_str = QDate::currentDate().toString(Qt::ISODate).toStdString();
    const std::string user_str = resolve_current_user();
    const std::string frame_range_str = [&] {
        if (config.start_frame || config.end_frame) {
            const int s = config.start_frame.value_or(0);
            const int e = config.end_frame.value_or(info.frame_count ? (*info.frame_count - 1) : s);
            return std::to_string(s) + "-" + std::to_string(e);
        }
        if (info.frame_count && *info.frame_count > 0)
            return std::string("0-") + std::to_string(*info.frame_count - 1);
        return std::string("0");
    }();

    BurnInMetadata metadata;
    metadata.file = path_to_utf8(config.input_path.filename());
    metadata.fps = target_fps;
    metadata.layer = "RGB";
    metadata.colorspace = config.ocio_output_space.value_or(
        effective_input_space.value_or(preset_label(active_preset)));
    metadata.shot = shot;
    metadata.show = config.slate_config ? config.slate_config->show : std::string{};
    metadata.artist = config.slate_config ? config.slate_config->artist : std::string{};
    metadata.user = user_str;
    metadata.date = date_str;
    metadata.resolution = std::to_string(target_width) + "x" + std::to_string(target_height);
    metadata.frame_range = frame_range_str;

    if (config.slate_config && config.slate_config->enabled) {
        if (progress && !progress(0, total_frames))
            throw ConversionCancelledError("Video transcode cancelled by user.");
        auto slate_meta = metadata;
        slate_meta.frame = config.start_frame.value_or(0);
        slate_meta.timecode = format_smpte_timecode(slate_meta.frame, target_fps);
        slate_meta.resolution =
            std::to_string(encoder.width()) + "x" + std::to_string(encoder.height());
        auto slate_buf =
            render_slate_frame(*config.slate_config, encoder.width(), encoder.height(), slate_meta);
        encoder.write_frame(slate_buf);
    }

    int frames_written = 0;
    bool cancelled = false;
    std::exception_ptr callback_error;

    reader.decode_frames(
        config.input_path,
        [&](int frame_idx, OIIO::ImageBuf &&frame) -> bool {
            try {
                OIIO::ImageBuf buf = std::move(frame);
                if (color_converter)
                    buf = color_converter->convert_buf(buf, effective_input_space, ocio_options);

                if (buf.spec().width != target_width || buf.spec().height != target_height)
                    buf = ImageScaler::scale_buf(buf, target_width, target_height);

                metadata.frame = frame_idx;
                metadata.timecode = format_smpte_timecode(frame_idx, target_fps);

                if (config.burnin_config)
                    apply_burnins(buf, metadata, *config.burnin_config);
                if (config.watermark_config)
                    apply_watermark(buf, *config.watermark_config, metadata);

                encoder.write_frame(buf);
                ++frames_written;

                if (progress && !progress(frames_written, total_frames)) {
                    cancelled = true;
                    return false;
                }
                return true;
            } catch (...) {
                callback_error = std::current_exception();
                return false;
            }
        },
        config.start_frame, config.end_frame, true);

    if (callback_error)
        std::rethrow_exception(callback_error);
    if (cancelled)
        throw ConversionCancelledError("Video transcode cancelled by user.");
    if (frames_written == 0) {
        throw VideoReadError("No frames were decoded from '" + path_to_utf8(config.input_path) +
                             "'.");
    }

    encoder.finish();
    if (progress)
        progress(frames_written, total_frames > 0 ? total_frames : frames_written);
}

void generate_proxy(const std::string &input_path_or_pattern, const std::string &output_path,
                    double scale, std::optional<int> target_width, const std::string &codec,
                    int quality, bool burnin, const std::optional<std::string> &watermark_text,
                    bool overwrite) {
    if (input_path_or_pattern.empty())
        throw ConfigurationError("Input path or sequence pattern is required.");
    if (!target_width && (!std::isfinite(scale) || scale <= 0.0 || scale > 1.0))
        throw ConfigurationError("scale must be greater than 0.0 and <= 1.0.");
    if (target_width && *target_width <= 0)
        throw ConfigurationError("target_width must be greater than 0.");
    if (quality < 0 || quality > 10)
        throw ConfigurationError("Quality must be between 0 and 10.");

    const std::string ext =
        resolve_codec_profile(QString::fromStdString(codec)).container_ext.toStdString();

    std::optional<BurnInConfig> burnin_cfg;
    if (burnin)
        burnin_cfg = build_proxy_burnin_config();

    std::optional<WatermarkConfig> watermark_cfg;
    if (watermark_text && !watermark_text->empty()) {
        WatermarkConfig wm;
        wm.text = *watermark_text;
        wm.validate();
        watermark_cfg = std::move(wm);
    }

    if (is_video_input_path(input_path_or_pattern)) {
        const auto src_path = path_from_utf8(input_path_or_pattern);
        const auto info = FFmpegVideoReader().probe(src_path);
        const int scaled_w =
            target_width ? make_even(*target_width) : make_even(std::llround(info.width * scale));
        const int scaled_h = target_width
                                 ? make_even(std::llround(
                                       info.height * (scaled_w / static_cast<double>(info.width))))
                                 : make_even(std::llround(info.height * scale));

        const auto resolved_output =
            output_path.empty() ? (src_path.parent_path() / "Proxy" /
                                   path_from_utf8(path_to_utf8(src_path.stem()) + "_proxy" + ext))
                                : path_from_utf8(output_path);

        VideoTranscodeConfig cfg;
        cfg.input_path = src_path;
        cfg.output_path = resolved_output;
        cfg.codec = codec;
        cfg.quality = quality;
        cfg.width = scaled_w;
        cfg.height = scaled_h;
        cfg.preserve_audio = true;
        cfg.burnin_config = std::move(burnin_cfg);
        cfg.watermark_config = std::move(watermark_cfg);
        transcode_video(cfg, overwrite);
        return;
    }

    const auto seq = SequenceDetector::detect_sequence(input_path_or_pattern);
    const auto sample = seq.get_file_path(seq.frame_numbers.front());
    const auto info = OIIOReader().get_file_info(sample);
    if (info.width <= 0 || info.height <= 0)
        throw ConfigurationError("Could not determine sequence resolution for proxy generation.");

    const int scaled_w =
        target_width ? make_even(*target_width) : make_even(std::llround(info.width * scale));
    const int scaled_h =
        target_width
            ? make_even(std::llround(info.height * (scaled_w / static_cast<double>(info.width))))
            : make_even(std::llround(info.height * scale));

    std::string stem = derive_sequence_stem(input_path_or_pattern);
    if (stem.empty())
        stem = "sequence";
    const auto resolved_output =
        output_path.empty() ? (seq.base_path / "Proxy" / path_from_utf8(stem + "_proxy" + ext))
                            : path_from_utf8(output_path);

    std::error_code ec;
    if (!overwrite && std::filesystem::exists(resolved_output, ec)) {
        throw VideoEncodingError("Output file already exists: " + path_to_utf8(resolved_output));
    }

    ConversionConfig cfg;
    cfg.input_pattern = input_path_or_pattern;
    cfg.output_path = path_to_utf8(resolved_output);
    cfg.prefetch_workers = 2;
    cfg.fps = SequenceDetector::auto_detect_fps(seq.frame_numbers, 24.0, sample);
    cfg.width = scaled_w;
    cfg.height = scaled_h;
    cfg.codec = codec;
    cfg.quality = quality;
    cfg.burnin_config = std::move(burnin_cfg);
    cfg.watermark_config = std::move(watermark_cfg);

    SequenceConverter(std::move(cfg), resolve_ocio_config_path()).convert();
}
} // namespace rk
