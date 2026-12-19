#include "cli_runner.hpp"
#include "core/batch.hpp"
#include "core/config.hpp"
#include "core/constants.hpp"
#include "core/converter.hpp"
#include "core/exceptions.hpp"
#include "core/path_utils.hpp"
#include "core/presets.hpp"
#include "core/sequence_replacement.hpp"
#include "core/transcode.hpp"
#include "core/video_ingest.hpp"
#include "processing/color_space.hpp"
#include "processing/still_contact_sheet.hpp"
#include "processing/video_encoder.hpp"
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QString>
#include <QStringList>
#include <QtGlobal>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace rk {
namespace {
bool is_subcommand_name(const QString &arg) {
    static const QStringList kCommands = {
        QStringLiteral("ui"),
        QStringLiteral("gui"),
        QStringLiteral("convert-exr-sequence"),
        QStringLiteral("batch-convert"),
        QStringLiteral("contact-sheet"),
        QStringLiteral("replace-sequence-with-mp4"),
        QStringLiteral("batch-replace"),
        QStringLiteral("video-to-exr"),
        QStringLiteral("transcode"),
        QStringLiteral("proxy"),
    };
    return kCommands.contains(arg);
}

std::string lower_ascii(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
}

ColorSpacePreset parse_color_space_choice(const std::string &raw) {
    const auto normalized = lower_ascii(raw);
    if (normalized == "linear_to_srgb")
        return ColorSpacePreset::LinearToSrgb;
    if (normalized == "linear_to_rec709")
        return ColorSpacePreset::LinearToRec709;
    if (normalized == "srgb_to_linear")
        return ColorSpacePreset::SrgbToLinear;
    if (normalized == "no_conversion")
        return ColorSpacePreset::NoConversion;
    if (normalized == "ocio_conversion")
        return ColorSpacePreset::OcioConversion;
    throw std::invalid_argument("Invalid --color-space '" + raw +
                                "'. Expected one of: linear_to_srgb, linear_to_rec709, "
                                "srgb_to_linear, no_conversion, ocio_conversion.");
}

int parse_int_arg(const std::string &opt, const std::string &val) {
    try {
        std::size_t idx = 0;
        const int out = std::stoi(val, &idx);
        if (idx != val.size())
            throw std::invalid_argument("trailing characters");
        return out;
    } catch (const std::exception &) {
        throw std::invalid_argument("Invalid integer value for " + opt + ": '" + val + "'");
    }
}

double parse_double_arg(const std::string &opt, const std::string &val) {
    try {
        std::size_t idx = 0;
        const double out = std::stod(val, &idx);
        if (idx != val.size() || !std::isfinite(out))
            throw std::invalid_argument("not finite");
        return out;
    } catch (const std::exception &) {
        throw std::invalid_argument("Invalid numeric value for " + opt + ": '" + val + "'");
    }
}

std::filesystem::path resolve_preset_path_cli(const std::string &preset_arg) {
    std::string trimmed = preset_arg;
    const auto first = trimmed.find_first_not_of(" \t\r\n");
    if (first == std::string::npos)
        throw PresetError("Preset file not found: " + preset_arg);
    trimmed = trimmed.substr(first, trimmed.find_last_not_of(" \t\r\n") - first + 1);

    const auto direct = path_from_utf8(trimmed);
    std::error_code ec;
    if (std::filesystem::is_regular_file(direct, ec))
        return direct;

    std::vector<std::filesystem::path> search_dirs;
    const QString env_paths = qEnvironmentVariable("RENDERKIT_PRESET_PATH");
    if (!env_paths.isEmpty()) {
        for (const auto &entry : env_paths.split(QDir::listSeparator(), Qt::SkipEmptyParts)) {
            const auto cleaned = entry.trimmed();
            if (!cleaned.isEmpty())
                search_dirs.push_back(path_from_utf8(cleaned.toStdString()));
        }
    }
    if (QCoreApplication::instance()) {
        const auto app_dir = path_from_utf8(QCoreApplication::applicationDirPath().toStdString());
        search_dirs.push_back(app_dir / "presets");
    }
    search_dirs.push_back(std::filesystem::current_path(ec) / "presets");

    for (const auto &dir : search_dirs) {
        const auto candidate = dir / direct;
        if (std::filesystem::is_regular_file(candidate, ec))
            return candidate;
        if (!lower_ascii(trimmed).ends_with(".json")) {
            const auto json_candidate = dir / path_from_utf8(trimmed + ".json");
            if (std::filesystem::is_regular_file(json_candidate, ec))
                return json_candidate;
        }
    }

    throw PresetError("Preset file not found: " + preset_arg);
}

enum class OptKind { Flag, Value };

struct ParsedArgs {
    std::map<std::string, std::string> values;
    std::set<std::string> set_flags;
    std::vector<std::string> positionals;
    bool help_requested = false;

    bool has(const std::string &name) const {
        return set_flags.contains(name) || values.contains(name);
    }
    std::optional<std::string> get(const std::string &name) const {
        const auto it = values.find(name);
        if (it == values.end())
            return std::nullopt;
        return it->second;
    }
};

ParsedArgs parse_subcommand_args(const std::vector<std::string> &args,
                                 const std::map<std::string, OptKind> &schema,
                                 const std::map<std::string, std::string> &aliases = {}) {
    ParsedArgs parsed;
    bool end_of_options = false;

    auto canonical_name = [&](const std::string &opt) -> std::string {
        const auto it = aliases.find(opt);
        return it != aliases.end() ? it->second : opt;
    };

    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string &token = args[i];
        if (!end_of_options && token == "--") {
            end_of_options = true;
            continue;
        }
        if (!end_of_options && (token == "--help" || token == "-h")) {
            parsed.help_requested = true;
            return parsed;
        }
        if (!end_of_options && token.size() > 1 && token[0] == '-') {
            std::string opt_name = token;
            std::optional<std::string> inline_val;
            if (token.starts_with("--")) {
                const auto eq = token.find('=');
                if (eq != std::string::npos) {
                    opt_name = token.substr(0, eq);
                    inline_val = token.substr(eq + 1);
                }
            }
            const std::string canon = canonical_name(opt_name);
            const auto kind_it = schema.find(canon);
            if (kind_it == schema.end())
                throw std::invalid_argument("Unknown option: " + token);
            if (kind_it->second == OptKind::Flag) {
                if (inline_val)
                    throw std::invalid_argument("Flag option does not take a value: " + opt_name);
                parsed.set_flags.insert(canon);
            } else {
                std::string val;
                if (inline_val) {
                    val = *inline_val;
                } else {
                    if (i + 1 >= args.size())
                        throw std::invalid_argument("Option requires a value: " + opt_name);
                    val = args[++i];
                }
                parsed.values[canon] = std::move(val);
                parsed.set_flags.insert(canon);
            }
        } else {
            parsed.positionals.push_back(token);
        }
    }
    return parsed;
}

void print_top_level_help() {
    std::cout << "RenderKit " << constants::kAppVersion << " - VFX workflow tools\n\n"
              << "Usage:\n"
              << "  RenderKit [options]\n"
              << "  RenderKit <command> [options] [args...]\n\n"
              << "Options:\n"
              << "  -h, --help       Show this help message and exit.\n"
              << "  -v, --version    Show version information and exit.\n\n"
              << "Commands:\n"
              << "  ui                        Launch the RenderKit desktop UI.\n"
              << "  convert-exr-sequence      Convert an EXR/image sequence to video.\n"
              << "  batch-convert             Recursively convert discovered sequences.\n"
              << "  contact-sheet             Generate a still contact sheet from a sequence.\n"
              << "  replace-sequence-with-mp4 Replace a sequence with a verified MP4.\n"
              << "  batch-replace             Batch replace EXR sequences below a root.\n"
              << "  video-to-exr              Ingest a video file into an EXR plate sequence.\n"
              << "  transcode                 Transcode a video with optional OCIO/overlays.\n"
              << "  proxy                     Generate a proxy video from video or sequence.\n";
}

int handle_ui(const std::vector<std::string> &args, CliDispatchResult &result) {
    const std::map<std::string, OptKind> schema = {
        {"--input", OptKind::Value},
        {"--preset", OptKind::Value},
    };
    const std::map<std::string, std::string> aliases = {
        {"--open", "--input"},
    };
    const auto parsed = parse_subcommand_args(args, schema, aliases);
    if (parsed.help_requested) {
        std::cout << "Usage: RenderKit ui [--input <path>] [--preset <path_or_name>]\n";
        result.launch_gui = false;
        result.exit_code = 0;
        return 0;
    }
    if (parsed.positionals.size() > 1)
        throw std::invalid_argument("Too many positional arguments for ui command.");

    QString initial_path;
    if (const auto p = parsed.get("--input"))
        initial_path = QString::fromStdString(*p);
    else if (!parsed.positionals.empty())
        initial_path = QString::fromStdString(parsed.positionals.front());

    QString initial_preset;
    if (const auto preset_arg = parsed.get("--preset")) {
        const auto resolved = resolve_preset_path_cli(*preset_arg);
        (void)load_preset_file(resolved);
        initial_preset = QString::fromStdString(path_to_utf8(resolved));
    }

    result.launch_gui = true;
    result.initial_path = initial_path;
    result.initial_preset = initial_preset;
    result.exit_code = 0;
    return 0;
}

void apply_burnin_zone(BurnInElement &el, const std::string &zone) {
    el.zone = zone;
    if (zone.ends_with("_left")) {
        el.alignment = "left";
        el.x = 20;
    } else if (zone.ends_with("_center")) {
        el.alignment = "center";
        el.x = 0;
    } else if (zone.ends_with("_right")) {
        el.alignment = "right";
        el.x = 0;
    }
    el.y = 20;
}

int handle_convert_exr_sequence(const std::vector<std::string> &args) {
    const std::map<std::string, OptKind> schema = {
        {"--preset", OptKind::Value},
        {"--fps", OptKind::Value},
        {"--color-space", OptKind::Value},
        {"--ocio-config", OptKind::Value},
        {"--ocio-input-space", OptKind::Value},
        {"--ocio-display", OptKind::Value},
        {"--ocio-view", OptKind::Value},
        {"--ocio-output-space", OptKind::Value},
        {"--exposure", OptKind::Value},
        {"--gamma", OptKind::Value},
        {"--width", OptKind::Value},
        {"--height", OptKind::Value},
        {"--codec", OptKind::Value},
        {"--bitrate", OptKind::Value},
        {"--quality", OptKind::Value},
        {"--layer", OptKind::Value},
        {"--start-frame", OptKind::Value},
        {"--end-frame", OptKind::Value},
        {"--prefetch-workers", OptKind::Value},
        {"--overwrite", OptKind::Flag},
        {"--burnin-frame", OptKind::Flag},
        {"--burnin-layer", OptKind::Flag},
        {"--burnin-fps", OptKind::Flag},
        {"--burnin-opacity", OptKind::Value},
        {"--burnin-zone", OptKind::Value},
        {"--slate", OptKind::Flag},
        {"--slate-title", OptKind::Value},
        {"--slate-show", OptKind::Value},
        {"--slate-shot", OptKind::Value},
        {"--slate-artist", OptKind::Value},
        {"--slate-notes", OptKind::Value},
        {"--watermark", OptKind::Value},
        {"--watermark-opacity", OptKind::Value},
        {"--watermark-tiled", OptKind::Flag},
        {"--contact-sheet", OptKind::Flag},
        {"--cs-columns", OptKind::Value},
        {"--cs-thumb-width", OptKind::Value},
        {"--cs-padding", OptKind::Value},
        {"--cs-no-labels", OptKind::Flag},
        {"--audio", OptKind::Value},
        {"--no-progress", OptKind::Flag},
        {"--save-preset", OptKind::Value},
    };
    const std::map<std::string, std::string> aliases = {
        {"--ocio", "--ocio-config"},
        {"--input-space", "--ocio-input-space"},
        {"--display", "--ocio-display"},
        {"--view", "--ocio-view"},
    };
    const auto parsed = parse_subcommand_args(args, schema, aliases);
    if (parsed.help_requested) {
        std::cout
            << "Usage: RenderKit convert-exr-sequence <input_pattern> <output_path> [options]\n"
            << "Convert an EXR/image sequence to video.\n";
        return 0;
    }
    if (parsed.positionals.size() != 2) {
        throw std::invalid_argument(
            "convert-exr-sequence requires <input_pattern> and <output_path>.");
    }

    if (parsed.has("--width") != parsed.has("--height")) {
        throw std::invalid_argument("--width and --height must be used together.");
    }

    if (const auto zone = parsed.get("--burnin-zone")) {
        if (std::find(constants::kValidBurninZones.begin(), constants::kValidBurninZones.end(),
                      *zone) == constants::kValidBurninZones.end()) {
            throw std::invalid_argument("Invalid --burnin-zone '" + *zone + "'.");
        }
    }

    const std::string &input_pattern = parsed.positionals[0];
    const std::string &output_path = parsed.positionals[1];

    std::error_code ec;
    if (!parsed.has("--overwrite") && std::filesystem::exists(path_from_utf8(output_path), ec)) {
        std::cerr << "Error: Output file already exists: " << output_path << "\n"
                  << "Use --overwrite to overwrite it.\n";
        return 1;
    }

    ConversionConfig config;
    config.prefetch_workers = 2;
    if (const auto preset_arg = parsed.get("--preset")) {
        const auto resolved = resolve_preset_path_cli(*preset_arg);
        apply_preset_file(resolved, config);
    }
    config.input_pattern = input_pattern;
    config.output_path = output_path;

    if (const auto v = parsed.get("--prefetch-workers"))
        config.prefetch_workers = parse_int_arg("--prefetch-workers", *v);
    if (const auto v = parsed.get("--fps"))
        config.fps = parse_double_arg("--fps", *v);
    if (const auto v = parsed.get("--codec"))
        config.codec = *v;
    if (const auto v = parsed.get("--bitrate"))
        config.bitrate = parse_int_arg("--bitrate", *v);
    if (const auto v = parsed.get("--quality"))
        config.quality = parse_int_arg("--quality", *v);
    if (const auto v = parsed.get("--layer"))
        config.layer = *v;
    if (const auto v = parsed.get("--start-frame"))
        config.start_frame = parse_int_arg("--start-frame", *v);
    if (const auto v = parsed.get("--end-frame"))
        config.end_frame = parse_int_arg("--end-frame", *v);
    if (parsed.has("--width") && parsed.has("--height")) {
        config.width = parse_int_arg("--width", *parsed.get("--width"));
        config.height = parse_int_arg("--height", *parsed.get("--height"));
    }

    const bool has_ocio_flag = parsed.has("--ocio-config") || parsed.has("--ocio-input-space") ||
                               parsed.has("--ocio-display") || parsed.has("--ocio-view") ||
                               parsed.has("--ocio-output-space");
    if (const auto v = parsed.get("--ocio-config"))
        config.ocio_config_path = *v;
    if (const auto v = parsed.get("--ocio-input-space"))
        config.explicit_input_color_space = *v;
    if (const auto v = parsed.get("--ocio-display"))
        config.ocio_display = *v;
    if (const auto v = parsed.get("--ocio-view"))
        config.ocio_view = *v;
    if (const auto v = parsed.get("--ocio-output-space"))
        config.ocio_output_space = *v;
    if (const auto v = parsed.get("--exposure"))
        config.exposure = parse_double_arg("--exposure", *v);
    if (const auto v = parsed.get("--gamma"))
        config.gamma = parse_double_arg("--gamma", *v);

    if (const auto v = parsed.get("--color-space")) {
        config.color_space_preset = parse_color_space_choice(*v);
    } else if (has_ocio_flag && (config.ocio_config_path || config.ocio_display ||
                                 config.ocio_view || config.ocio_output_space)) {
        config.color_space_preset = ColorSpacePreset::OcioConversion;
    }

    if (parsed.has("--contact-sheet"))
        config.contact_sheet_mode = true;
    if (config.contact_sheet_mode) {
        ContactSheetConfig cs = config.contact_sheet_config.value_or(ContactSheetConfig{});
        if (const auto v = parsed.get("--cs-columns"))
            cs.columns = parse_int_arg("--cs-columns", *v);
        if (const auto v = parsed.get("--cs-thumb-width"))
            cs.thumbnail_width = parse_int_arg("--cs-thumb-width", *v);
        if (const auto v = parsed.get("--cs-padding"))
            cs.padding = parse_int_arg("--cs-padding", *v);
        if (parsed.has("--cs-no-labels"))
            cs.show_labels = false;
        config.contact_sheet_config = cs;
    }

    const int burnin_opacity =
        parsed.has("--burnin-opacity")
            ? parse_int_arg("--burnin-opacity", *parsed.get("--burnin-opacity"))
            : 30;
    const auto burnin_zone = parsed.get("--burnin-zone");
    std::vector<BurnInElement> burnin_elements;
    if (parsed.has("--burnin-frame")) {
        BurnInElement el;
        el.text_template = "Frame: {frame}";
        el.x = 20;
        el.y = 10;
        el.font_size = 20;
        el.alignment = "left";
        if (burnin_zone)
            apply_burnin_zone(el, *burnin_zone);
        burnin_elements.push_back(std::move(el));
    }
    if (parsed.has("--burnin-layer")) {
        BurnInElement el;
        el.text_template = "Layer: {layer}";
        el.x = 0;
        el.y = 10;
        el.font_size = 20;
        el.alignment = "center";
        if (burnin_zone)
            apply_burnin_zone(el, *burnin_zone);
        burnin_elements.push_back(std::move(el));
    }
    if (parsed.has("--burnin-fps")) {
        BurnInElement el;
        el.text_template = "FPS: {fps:.2f}";
        el.x = 0;
        el.y = 10;
        el.font_size = 20;
        el.alignment = "right";
        if (burnin_zone)
            apply_burnin_zone(el, *burnin_zone);
        burnin_elements.push_back(std::move(el));
    }
    if (!burnin_elements.empty()) {
        BurnInConfig bi;
        bi.elements = std::move(burnin_elements);
        bi.background_opacity = burnin_opacity;
        config.burnin_config = std::move(bi);
    } else if (config.burnin_config) {
        if (parsed.has("--burnin-opacity"))
            config.burnin_config->background_opacity = burnin_opacity;
        if (burnin_zone) {
            for (auto &el : config.burnin_config->elements)
                apply_burnin_zone(el, *burnin_zone);
        }
    }

    const bool slate_flag_set = parsed.has("--slate") || parsed.has("--slate-title") ||
                                parsed.has("--slate-show") || parsed.has("--slate-shot") ||
                                parsed.has("--slate-artist") || parsed.has("--slate-notes");
    if (slate_flag_set) {
        SlateConfig slate = config.slate_config.value_or(SlateConfig{});
        slate.enabled = true;
        if (const auto v = parsed.get("--slate-title"))
            slate.title = *v;
        if (const auto v = parsed.get("--slate-show"))
            slate.show = *v;
        if (const auto v = parsed.get("--slate-shot"))
            slate.shot = *v;
        if (const auto v = parsed.get("--slate-artist"))
            slate.artist = *v;
        if (const auto v = parsed.get("--slate-notes"))
            slate.notes = *v;
        config.slate_config = std::move(slate);
    }

    if (const auto wm_text = parsed.get("--watermark")) {
        WatermarkConfig wm = config.watermark_config.value_or(WatermarkConfig{});
        wm.text = *wm_text;
        wm.opacity = parsed.has("--watermark-opacity")
                         ? parse_int_arg("--watermark-opacity", *parsed.get("--watermark-opacity"))
                         : (config.watermark_config ? config.watermark_config->opacity : 25);
        wm.tiled = parsed.has("--watermark-tiled")
                       ? true
                       : (config.watermark_config ? config.watermark_config->tiled : false);
        config.watermark_config = std::move(wm);
    } else if (config.watermark_config) {
        if (parsed.has("--watermark-opacity")) {
            config.watermark_config->opacity =
                parse_int_arg("--watermark-opacity", *parsed.get("--watermark-opacity"));
        }
        if (parsed.has("--watermark-tiled"))
            config.watermark_config->tiled = true;
    }

    if (const auto audio = parsed.get("--audio")) {
        config.audio_path = *audio;
        config.copy_audio = true;
    }

    config.validate();

    if (const auto save_path = parsed.get("--save-preset"))
        save_preset_file(path_from_utf8(*save_path), config);

    const auto ocio_path = resolve_ocio_config_path(config.ocio_config_path);
    const bool no_progress = parsed.has("--no-progress");
    int last_pct = -1;
    SequenceConverter(config, ocio_path).convert([&](int current, int total) -> bool {
        if (!no_progress && total > 0) {
            const int pct = (current * 100) / total;
            if (pct != last_pct && (pct % 10 == 0 || current == total)) {
                last_pct = pct;
                std::cerr << "\rConverting: " << current << "/" << total << " (" << pct << "%)"
                          << std::flush;
                if (current == total)
                    std::cerr << "\n";
            }
        }
        return true;
    });

    std::cout << "Successfully converted to: " << output_path << "\n";
    return 0;
}

int handle_batch_convert(const std::vector<std::string> &args) {
    const std::map<std::string, OptKind> schema = {
        {"--output-dir", OptKind::Value},       {"--ext", OptKind::Value},
        {"--no-recursive", OptKind::Flag},      {"--min-frames", OptKind::Value},
        {"--preset", OptKind::Value},           {"--codec", OptKind::Value},
        {"--quality", OptKind::Value},          {"--fps", OptKind::Value},
        {"--color-space", OptKind::Value},      {"--width", OptKind::Value},
        {"--height", OptKind::Value},           {"--overwrite", OptKind::Flag},
        {"--dry-run", OptKind::Flag},           {"--fail-fast", OptKind::Flag},
        {"--manifest-json", OptKind::Value},    {"--manifest-csv", OptKind::Value},
        {"--prefetch-workers", OptKind::Value}, {"--layer", OptKind::Value},
        {"--ocio-config", OptKind::Value},      {"--ocio-input-space", OptKind::Value},
        {"--ocio-display", OptKind::Value},     {"--ocio-view", OptKind::Value},
        {"--exposure", OptKind::Value},         {"--gamma", OptKind::Value},
        {"--no-progress", OptKind::Flag},
    };
    const std::map<std::string, std::string> aliases = {
        {"--out", "--output-dir"},
        {"--ocio", "--ocio-config"},
        {"--input-space", "--ocio-input-space"},
        {"--display", "--ocio-display"},
        {"--view", "--ocio-view"},
    };
    const auto parsed = parse_subcommand_args(args, schema, aliases);
    if (parsed.help_requested) {
        std::cout << "Usage: RenderKit batch-convert <root_dir> [options]\n"
                  << "Recursively convert discovered frame sequences under <root_dir>.\n";
        return 0;
    }
    if (parsed.positionals.size() != 1)
        throw std::invalid_argument("batch-convert requires <root_dir>.");
    if (parsed.has("--width") != parsed.has("--height"))
        throw std::invalid_argument("--width and --height must be used together.");

    const auto root = path_from_utf8(parsed.positionals[0]);
    std::error_code ec;
    if (!std::filesystem::is_directory(root, ec)) {
        std::cerr << "Error: root directory does not exist: " << path_to_utf8(root) << "\n";
        return 1;
    }

    auto output_dir = path_from_utf8(parsed.get("--output-dir").value_or("_review_mp4s"));
    if (!output_dir.is_absolute())
        output_dir = root / output_dir;

    const std::string ext = parsed.get("--ext").value_or("exr");
    const bool recursive = !parsed.has("--no-recursive");
    const int min_frames =
        parsed.has("--min-frames") ? parse_int_arg("--min-frames", *parsed.get("--min-frames")) : 1;
    const bool overwrite = parsed.has("--overwrite");
    const bool dry_run = parsed.has("--dry-run");
    const bool fail_fast = parsed.has("--fail-fast");

    ConversionConfig template_config;
    template_config.prefetch_workers = 2;
    if (const auto preset_arg = parsed.get("--preset")) {
        const auto resolved = resolve_preset_path_cli(*preset_arg);
        apply_preset_file(resolved, template_config);
    }

    if (const auto v = parsed.get("--prefetch-workers"))
        template_config.prefetch_workers = parse_int_arg("--prefetch-workers", *v);
    if (const auto v = parsed.get("--codec"))
        template_config.codec = *v;
    if (const auto v = parsed.get("--quality"))
        template_config.quality = parse_int_arg("--quality", *v);
    if (const auto v = parsed.get("--fps"))
        template_config.fps = parse_double_arg("--fps", *v);
    if (const auto v = parsed.get("--layer"))
        template_config.layer = *v;
    if (parsed.has("--width") && parsed.has("--height")) {
        template_config.width = parse_int_arg("--width", *parsed.get("--width"));
        template_config.height = parse_int_arg("--height", *parsed.get("--height"));
    }

    const bool has_ocio_flag = parsed.has("--ocio-config") || parsed.has("--ocio-input-space") ||
                               parsed.has("--ocio-display") || parsed.has("--ocio-view");
    if (const auto v = parsed.get("--ocio-config"))
        template_config.ocio_config_path = *v;
    if (const auto v = parsed.get("--ocio-input-space"))
        template_config.explicit_input_color_space = *v;
    if (const auto v = parsed.get("--ocio-display"))
        template_config.ocio_display = *v;
    if (const auto v = parsed.get("--ocio-view"))
        template_config.ocio_view = *v;
    if (const auto v = parsed.get("--exposure"))
        template_config.exposure = parse_double_arg("--exposure", *v);
    if (const auto v = parsed.get("--gamma"))
        template_config.gamma = parse_double_arg("--gamma", *v);
    if (const auto v = parsed.get("--color-space")) {
        template_config.color_space_preset = parse_color_space_choice(*v);
    } else if (has_ocio_flag && (template_config.ocio_config_path || template_config.ocio_display ||
                                 template_config.ocio_view || template_config.ocio_output_space)) {
        template_config.color_space_preset = ColorSpacePreset::OcioConversion;
    }

    const auto ocio_path = resolve_ocio_config_path(template_config.ocio_config_path);
    const auto records = run_batch_conversion(
        root, output_dir, template_config, ocio_path, ext, recursive, min_frames, overwrite,
        dry_run, fail_fast, [](const std::string &msg) { std::cout << msg << "\n"; });

    const auto json_path =
        parsed.has("--manifest-json")
            ? path_from_utf8(*parsed.get("--manifest-json"))
            : (dry_run ? std::filesystem::path{} : (output_dir / "renderkit_batch_manifest.json"));
    const auto csv_path =
        parsed.has("--manifest-csv")
            ? path_from_utf8(*parsed.get("--manifest-csv"))
            : (dry_run ? std::filesystem::path{} : (output_dir / "renderkit_batch_manifest.csv"));

    if (!json_path.empty())
        write_batch_manifest_json(json_path, records);
    if (!csv_path.empty())
        write_batch_manifest_csv(csv_path, records);

    int succeeded = 0, failed = 0, skipped = 0;
    for (const auto &r : records) {
        if (r.status == "success")
            ++succeeded;
        else if (r.status == "failed")
            ++failed;
        else if (r.status == "skipped")
            ++skipped;
    }

    std::cout << "Batch complete: " << succeeded << " succeeded, " << failed << " failed, "
              << skipped << " skipped.";
    if (!csv_path.empty())
        std::cout << " CSV: " << path_to_utf8(csv_path);
    if (!json_path.empty())
        std::cout << " JSON: " << path_to_utf8(json_path);
    std::cout << "\n";

    return failed > 0 ? 1 : 0;
}

int handle_contact_sheet(const std::vector<std::string> &args) {
    const std::map<std::string, OptKind> schema = {
        {"--columns", OptKind::Value},     {"--thumb-width", OptKind::Value},
        {"--padding", OptKind::Value},     {"--no-labels", OptKind::Flag},
        {"--font-size", OptKind::Value},   {"--layer", OptKind::Value},
        {"--start-frame", OptKind::Value}, {"--end-frame", OptKind::Value},
        {"--overwrite", OptKind::Flag},
    };
    const auto parsed = parse_subcommand_args(args, schema);
    if (parsed.help_requested) {
        std::cout << "Usage: RenderKit contact-sheet <input_pattern> <output_path> [options]\n"
                  << "Generate a still contact sheet from an image sequence.\n";
        return 0;
    }
    if (parsed.positionals.size() != 2)
        throw std::invalid_argument("contact-sheet requires <input_pattern> and <output_path>.");

    const std::string &input_pattern = parsed.positionals[0];
    const auto output_path = path_from_utf8(parsed.positionals[1]);

    std::error_code ec;
    if (!parsed.has("--overwrite") && std::filesystem::exists(output_path, ec)) {
        std::cerr << "Error: Output file already exists: " << path_to_utf8(output_path) << "\n"
                  << "Use --overwrite to overwrite it.\n";
        return 1;
    }

    ContactSheetConfig cfg;
    if (const auto v = parsed.get("--columns"))
        cfg.columns = parse_int_arg("--columns", *v);
    if (const auto v = parsed.get("--thumb-width"))
        cfg.thumbnail_width = parse_int_arg("--thumb-width", *v);
    if (const auto v = parsed.get("--padding"))
        cfg.padding = parse_int_arg("--padding", *v);
    if (parsed.has("--no-labels"))
        cfg.show_labels = false;
    if (const auto v = parsed.get("--font-size"))
        cfg.font_size = parse_int_arg("--font-size", *v);
    cfg.validate();

    std::optional<std::string> layer = parsed.get("--layer");
    std::optional<int> start_frame;
    std::optional<int> end_frame;
    if (const auto v = parsed.get("--start-frame"))
        start_frame = parse_int_arg("--start-frame", *v);
    if (const auto v = parsed.get("--end-frame"))
        end_frame = parse_int_arg("--end-frame", *v);

    write_sequence_contact_sheet(input_pattern, output_path, cfg, layer, start_frame, end_frame);
    std::cout << "Successfully created contact sheet: " << path_to_utf8(output_path) << "\n";
    return 0;
}

int handle_replace_sequence(const std::vector<std::string> &args) {
    const std::map<std::string, OptKind> schema = {
        {"--delete-source", OptKind::Flag},
        {"--verify", OptKind::Flag},
        {"--dry-run", OptKind::Flag},
        {"--audit-report", OptKind::Value},
    };
    const auto parsed = parse_subcommand_args(args, schema);
    if (parsed.help_requested) {
        std::cout
            << "Usage: RenderKit replace-sequence-with-mp4 <input_pattern> <output_mp4> [options]\n"
            << "Replace one detected image sequence with an MP4.\n";
        return 0;
    }
    if (parsed.positionals.size() != 2) {
        throw std::invalid_argument(
            "replace-sequence-with-mp4 requires <input_pattern> and <output_mp4>.");
    }

    const std::string &input_pattern = parsed.positionals[0];
    const auto output_mp4 = path_from_utf8(parsed.positionals[1]);
    const bool delete_source = parsed.has("--delete-source");
    const bool verify = parsed.has("--verify");
    const bool dry_run = parsed.has("--dry-run");
    std::optional<std::filesystem::path> audit_report;
    if (const auto v = parsed.get("--audit-report"))
        audit_report = path_from_utf8(*v);

    const auto result = replace_sequence_with_mp4(input_pattern, output_mp4, delete_source, verify,
                                                  dry_run, audit_report);

    std::cout << (dry_run ? "Would replace: " : "Replaced: ") << input_pattern << "\n"
              << "MP4: " << path_to_utf8(result.copied_mp4) << "\n";
    if (delete_source) {
        std::cout << "Source frames " << (dry_run ? "would delete: " : "deleted: ")
                  << result.deleted_count << "\n"
                  << "Reclaimed bytes: " << result.reclaimed_bytes << "\n";
    }
    std::cout << "Audit report: " << path_to_utf8(result.audit_report) << "\n";
    return 0;
}

int handle_batch_replace(const std::vector<std::string> &args) {
    const std::map<std::string, OptKind> schema = {
        {"--mp4-dir", OptKind::Value},      {"--delete-source", OptKind::Flag},
        {"--verify", OptKind::Flag},        {"--dry-run", OptKind::Flag},
        {"--audit-report", OptKind::Value},
    };
    const auto parsed = parse_subcommand_args(args, schema);
    if (parsed.help_requested) {
        std::cout << "Usage: RenderKit batch-replace <root_path> [options]\n"
                  << "Replace detected EXR sequences below <root_path> with matching MP4s.\n";
        return 0;
    }
    if (parsed.positionals.size() != 1)
        throw std::invalid_argument("batch-replace requires <root_path>.");

    const auto root_path = path_from_utf8(parsed.positionals[0]);
    std::error_code ec;
    if (!std::filesystem::is_directory(root_path, ec)) {
        std::cerr << "Error: root directory does not exist: " << path_to_utf8(root_path) << "\n";
        return 1;
    }

    auto mp4_dir = path_from_utf8(parsed.get("--mp4-dir").value_or("_review_mp4s"));
    const auto mp4_root = mp4_dir.is_absolute() ? mp4_dir : (root_path / mp4_dir);
    const auto report_path = parsed.has("--audit-report")
                                 ? path_from_utf8(*parsed.get("--audit-report"))
                                 : (root_path / "renderkit-batch-replace-audit.jsonl");

    const auto patterns = find_exr_sequences(root_path);
    if (patterns.empty()) {
        std::cout << "No EXR sequences found below: " << path_to_utf8(root_path) << "\n";
        return 0;
    }

    const bool delete_source = parsed.has("--delete-source");
    const bool verify = parsed.has("--verify");
    const bool dry_run = parsed.has("--dry-run");

    std::set<std::filesystem::path> planned;
    std::vector<SequenceReplacementResult> results;
    for (const auto &pattern : patterns) {
        auto mp4 = find_replacement_mp4(pattern, mp4_root, root_path);
        mp4 = deduplicate_output_path(mp4, planned);
        planned.insert(mp4);
        results.push_back(
            replace_sequence_with_mp4(pattern, mp4, delete_source, verify, dry_run, report_path));
    }

    std::cout << (dry_run ? "Would replace sequences: " : "Replaced sequences: ") << results.size()
              << "\n";
    if (delete_source) {
        int total_deleted = 0;
        std::uintmax_t total_bytes = 0;
        for (const auto &r : results) {
            total_deleted += r.deleted_count;
            total_bytes += r.reclaimed_bytes;
        }
        std::cout << "Source frames " << (dry_run ? "would delete: " : "deleted: ") << total_deleted
                  << "\n"
                  << "Reclaimed bytes: " << total_bytes << "\n";
    }
    std::cout << "Audit report: " << path_to_utf8(report_path) << "\n";
    return 0;
}

int handle_video_to_exr(const std::vector<std::string> &args) {
    const std::map<std::string, OptKind> schema = {
        {"--start-frame", OptKind::Value},  {"--source-start", OptKind::Value},
        {"--source-end", OptKind::Value},   {"--compression", OptKind::Value},
        {"--full-float", OptKind::Flag},    {"--input-space", OptKind::Value},
        {"--output-space", OptKind::Value}, {"--ocio-config", OptKind::Value},
        {"--overwrite", OptKind::Flag},
    };
    const std::map<std::string, std::string> aliases = {
        {"--float32", "--full-float"},
        {"--ocio", "--ocio-config"},
    };
    const auto parsed = parse_subcommand_args(args, schema, aliases);
    if (parsed.help_requested) {
        std::cout << "Usage: RenderKit video-to-exr <input_video> <output_pattern> [options]\n"
                  << "Ingest a video file into an OpenEXR plate sequence.\n";
        return 0;
    }
    if (parsed.positionals.size() != 2)
        throw std::invalid_argument("video-to-exr requires <input_video> and <output_pattern>.");

    VideoToExrConfig cfg;
    cfg.input_path = path_from_utf8(parsed.positionals[0]);
    cfg.output_pattern = parsed.positionals[1];
    if (const auto v = parsed.get("--start-frame"))
        cfg.start_frame = parse_int_arg("--start-frame", *v);
    if (const auto v = parsed.get("--source-start"))
        cfg.source_start_frame = parse_int_arg("--source-start", *v);
    if (const auto v = parsed.get("--source-end"))
        cfg.source_end_frame = parse_int_arg("--source-end", *v);
    if (const auto v = parsed.get("--compression"))
        cfg.compression = *v;
    if (parsed.has("--full-float"))
        cfg.half_float = false;
    if (const auto v = parsed.get("--input-space"))
        cfg.input_space = *v;
    if (const auto v = parsed.get("--output-space"))
        cfg.output_space = *v;
    if (const auto v = parsed.get("--ocio-config"))
        cfg.ocio_config_path = *v;

    const int written = ingest_video_to_exr(cfg, parsed.has("--overwrite"));
    std::cout << "Wrote " << written << " EXR frames to " << cfg.output_pattern << "\n";
    return 0;
}

int handle_transcode(const std::vector<std::string> &args) {
    const std::map<std::string, OptKind> schema = {
        {"--codec", OptKind::Value},
        {"--quality", OptKind::Value},
        {"--bitrate", OptKind::Value},
        {"--fps", OptKind::Value},
        {"--width", OptKind::Value},
        {"--height", OptKind::Value},
        {"--start-frame", OptKind::Value},
        {"--end-frame", OptKind::Value},
        {"--no-audio", OptKind::Flag},
        {"--preset", OptKind::Value},
        {"--color-space", OptKind::Value},
        {"--ocio-config", OptKind::Value},
        {"--ocio-input-space", OptKind::Value},
        {"--ocio-display", OptKind::Value},
        {"--ocio-view", OptKind::Value},
        {"--ocio-output-space", OptKind::Value},
        {"--exposure", OptKind::Value},
        {"--gamma", OptKind::Value},
        {"--watermark", OptKind::Value},
        {"--watermark-opacity", OptKind::Value},
        {"--watermark-tiled", OptKind::Flag},
        {"--overwrite", OptKind::Flag},
    };
    const std::map<std::string, std::string> aliases = {
        {"--ocio", "--ocio-config"},
        {"--input-space", "--ocio-input-space"},
        {"--display", "--ocio-display"},
        {"--view", "--ocio-view"},
        {"--output-space", "--ocio-output-space"},
    };
    const auto parsed = parse_subcommand_args(args, schema, aliases);
    if (parsed.help_requested) {
        std::cout << "Usage: RenderKit transcode <input_video> <output_path> [options]\n"
                  << "Transcode a video file with optional scaling, OCIO grading, and overlays.\n";
        return 0;
    }
    if (parsed.positionals.size() != 2)
        throw std::invalid_argument("transcode requires <input_video> and <output_path>.");

    VideoTranscodeConfig cfg;
    if (const auto preset_arg = parsed.get("--preset")) {
        const auto resolved = resolve_preset_path_cli(*preset_arg);
        const auto preset_cfg = load_preset_file(resolved);
        cfg.codec = preset_cfg.codec;
        cfg.quality = preset_cfg.quality;
        cfg.bitrate = preset_cfg.bitrate;
        cfg.fps = preset_cfg.fps;
        cfg.width = preset_cfg.width;
        cfg.height = preset_cfg.height;
        cfg.start_frame = preset_cfg.start_frame;
        cfg.end_frame = preset_cfg.end_frame;
        cfg.preserve_audio = preset_cfg.copy_audio;
        cfg.color_space_preset = preset_cfg.color_space_preset;
        cfg.input_color_space = preset_cfg.explicit_input_color_space;
        cfg.ocio_config_path = preset_cfg.ocio_config_path;
        cfg.ocio_display = preset_cfg.ocio_display;
        cfg.ocio_view = preset_cfg.ocio_view;
        cfg.ocio_output_space = preset_cfg.ocio_output_space;
        cfg.exposure = preset_cfg.exposure;
        cfg.gamma = preset_cfg.gamma;
        cfg.burnin_config = preset_cfg.burnin_config;
        cfg.slate_config = preset_cfg.slate_config;
        cfg.watermark_config = preset_cfg.watermark_config;
    }

    cfg.input_path = path_from_utf8(parsed.positionals[0]);
    cfg.output_path = path_from_utf8(parsed.positionals[1]);

    if (const auto v = parsed.get("--codec"))
        cfg.codec = *v;
    if (const auto v = parsed.get("--quality"))
        cfg.quality = parse_int_arg("--quality", *v);
    if (const auto v = parsed.get("--bitrate"))
        cfg.bitrate = parse_int_arg("--bitrate", *v);
    if (const auto v = parsed.get("--fps"))
        cfg.fps = parse_double_arg("--fps", *v);
    if (const auto v = parsed.get("--width"))
        cfg.width = parse_int_arg("--width", *v);
    if (const auto v = parsed.get("--height"))
        cfg.height = parse_int_arg("--height", *v);
    if (const auto v = parsed.get("--start-frame"))
        cfg.start_frame = parse_int_arg("--start-frame", *v);
    if (const auto v = parsed.get("--end-frame"))
        cfg.end_frame = parse_int_arg("--end-frame", *v);
    if (parsed.has("--no-audio"))
        cfg.preserve_audio = false;

    const bool has_ocio_flag = parsed.has("--ocio-config") || parsed.has("--ocio-input-space") ||
                               parsed.has("--ocio-display") || parsed.has("--ocio-view") ||
                               parsed.has("--ocio-output-space");
    if (const auto v = parsed.get("--ocio-config"))
        cfg.ocio_config_path = *v;
    if (const auto v = parsed.get("--ocio-input-space"))
        cfg.input_color_space = *v;
    if (const auto v = parsed.get("--ocio-display"))
        cfg.ocio_display = *v;
    if (const auto v = parsed.get("--ocio-view"))
        cfg.ocio_view = *v;
    if (const auto v = parsed.get("--ocio-output-space"))
        cfg.ocio_output_space = *v;
    if (const auto v = parsed.get("--exposure"))
        cfg.exposure = parse_double_arg("--exposure", *v);
    if (const auto v = parsed.get("--gamma"))
        cfg.gamma = parse_double_arg("--gamma", *v);

    if (const auto v = parsed.get("--color-space")) {
        cfg.color_space_preset = parse_color_space_choice(*v);
    } else if (has_ocio_flag && (cfg.ocio_config_path || cfg.ocio_display || cfg.ocio_view ||
                                 cfg.ocio_output_space)) {
        cfg.color_space_preset = ColorSpacePreset::OcioConversion;
    }

    if (const auto wm_text = parsed.get("--watermark")) {
        WatermarkConfig wm = cfg.watermark_config.value_or(WatermarkConfig{});
        wm.text = *wm_text;
        wm.opacity = parsed.has("--watermark-opacity")
                         ? parse_int_arg("--watermark-opacity", *parsed.get("--watermark-opacity"))
                         : (cfg.watermark_config ? cfg.watermark_config->opacity : 25);
        wm.tiled = parsed.has("--watermark-tiled")
                       ? true
                       : (cfg.watermark_config ? cfg.watermark_config->tiled : false);
        cfg.watermark_config = std::move(wm);
    } else if (cfg.watermark_config) {
        if (parsed.has("--watermark-opacity")) {
            cfg.watermark_config->opacity =
                parse_int_arg("--watermark-opacity", *parsed.get("--watermark-opacity"));
        }
        if (parsed.has("--watermark-tiled"))
            cfg.watermark_config->tiled = true;
    }

    transcode_video(cfg, parsed.has("--overwrite"));
    std::cout << "Successfully transcoded video to: " << path_to_utf8(cfg.output_path) << "\n";
    return 0;
}

int handle_proxy(const std::vector<std::string> &args) {
    const std::map<std::string, OptKind> schema = {
        {"--scale", OptKind::Value},    {"--width", OptKind::Value},
        {"--codec", OptKind::Value},    {"--quality", OptKind::Value},
        {"--burnin", OptKind::Flag},    {"--watermark", OptKind::Value},
        {"--overwrite", OptKind::Flag}, {"--output", OptKind::Value},
    };
    const auto parsed = parse_subcommand_args(args, schema);
    if (parsed.help_requested) {
        std::cout << "Usage: RenderKit proxy <input_path_or_pattern> <output_path> [options]\n"
                  << "Generate a scaled proxy video from a video file or image sequence.\n";
        return 0;
    }
    if (parsed.positionals.empty() || parsed.positionals.size() > 2) {
        throw std::invalid_argument(
            "proxy requires <input_path_or_pattern> and <output_path> (or --output).");
    }

    const std::string &input_arg = parsed.positionals[0];
    std::string output_arg;
    if (parsed.positionals.size() == 2)
        output_arg = parsed.positionals[1];
    else if (const auto v = parsed.get("--output"))
        output_arg = *v;

    const double scale =
        parsed.has("--scale") ? parse_double_arg("--scale", *parsed.get("--scale")) : 0.5;
    std::optional<int> target_width;
    if (const auto v = parsed.get("--width"))
        target_width = parse_int_arg("--width", *v);
    const std::string codec = parsed.get("--codec").value_or("libx264");
    const int quality =
        parsed.has("--quality") ? parse_int_arg("--quality", *parsed.get("--quality")) : 6;
    const bool burnin = parsed.has("--burnin");
    const std::optional<std::string> watermark_text = parsed.get("--watermark");
    const bool overwrite = parsed.has("--overwrite");

    generate_proxy(input_arg, output_arg, scale, target_width, codec, quality, burnin,
                   watermark_text, overwrite);
    std::cout << "Successfully created proxy video"
              << (output_arg.empty() ? std::string{} : (": " + output_arg)) << "\n";
    return 0;
}
} // namespace

bool should_launch_gui_for_args(int argc, char **argv) {
    if (argc <= 1 || argv == nullptr)
        return true;
    const QString arg1 = QString::fromLocal8Bit(argv[1]);
    if (arg1 == QStringLiteral("ui") || arg1 == QStringLiteral("gui"))
        return true;
    if (argc == 2 && arg1 != QStringLiteral("--help") && arg1 != QStringLiteral("-h") &&
        arg1 != QStringLiteral("--version") && arg1 != QStringLiteral("-v") &&
        !is_subcommand_name(arg1)) {
        return true;
    }
    return false;
}

CliDispatchResult dispatch_cli(int argc, char **argv) {
    CliDispatchResult result;
    if (argc <= 1 || argv == nullptr) {
        result.launch_gui = true;
        return result;
    }

    const QString arg1 = QString::fromLocal8Bit(argv[1]);
    if (argc == 2 && arg1 != QStringLiteral("--help") && arg1 != QStringLiteral("-h") &&
        arg1 != QStringLiteral("--version") && arg1 != QStringLiteral("-v") &&
        !is_subcommand_name(arg1) && !arg1.startsWith(QLatin1Char('-'))) {
        result.launch_gui = true;
        result.initial_path = arg1;
        return result;
    }

    if (arg1 == QStringLiteral("--version") || arg1 == QStringLiteral("-v")) {
        std::cout << "RenderKit " << constants::kAppVersion << "\n";
        result.exit_code = 0;
        return result;
    }
    if (arg1 == QStringLiteral("--help") || arg1 == QStringLiteral("-h")) {
        print_top_level_help();
        result.exit_code = 0;
        return result;
    }

    std::vector<std::string> sub_args;
    sub_args.reserve(static_cast<std::size_t>(std::max(0, argc - 2)));
    for (int i = 2; i < argc; ++i)
        sub_args.emplace_back(QString::fromLocal8Bit(argv[i]).toUtf8().constData());

    const std::string cmd = arg1.toUtf8().constData();
    try {
        if (cmd == "ui" || cmd == "gui") {
            handle_ui(sub_args, result);
            return result;
        }
        if (cmd == "convert-exr-sequence") {
            result.exit_code = handle_convert_exr_sequence(sub_args);
            return result;
        }
        if (cmd == "batch-convert") {
            result.exit_code = handle_batch_convert(sub_args);
            return result;
        }
        if (cmd == "contact-sheet") {
            result.exit_code = handle_contact_sheet(sub_args);
            return result;
        }
        if (cmd == "replace-sequence-with-mp4") {
            result.exit_code = handle_replace_sequence(sub_args);
            return result;
        }
        if (cmd == "batch-replace") {
            result.exit_code = handle_batch_replace(sub_args);
            return result;
        }
        if (cmd == "video-to-exr") {
            result.exit_code = handle_video_to_exr(sub_args);
            return result;
        }
        if (cmd == "transcode") {
            result.exit_code = handle_transcode(sub_args);
            return result;
        }
        if (cmd == "proxy") {
            result.exit_code = handle_proxy(sub_args);
            return result;
        }
        std::cerr << "Error: Unknown command '" << cmd << "'. Run with --help for usage.\n";
        result.exit_code = 2;
        return result;
    } catch (const std::invalid_argument &e) {
        std::cerr << "Error: " << e.what() << "\n";
        result.launch_gui = false;
        result.exit_code = 2;
        return result;
    } catch (const std::exception &e) {
        std::cerr << "Error: " << e.what() << "\n";
        result.launch_gui = false;
        result.exit_code = 1;
        return result;
    }
}
} // namespace rk
