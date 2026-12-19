#include "color_space.hpp"
#include "core/constants.hpp"
#include "core/exceptions.hpp"
#include "core/path_utils.hpp"
#include <OpenImageIO/color.h>
#include <OpenImageIO/imagebufalgo.h>
#include <QCoreApplication>
#include <QDir>
#include <QString>
#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <vector>

namespace rk {
namespace {
std::string lower(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
}
std::string resolve_exact(const OIIO::ColorConfig &config, const std::string &name) {
    for (int index = 0; index < config.getNumColorSpaces(); ++index) {
        const char *candidate = config.getColorSpaceNameByIndex(index);
        if (candidate && lower(candidate) == lower(name))
            return candidate;
    }
    if (const char *role = config.getColorSpaceNameByRole(name))
        return role;
    for (const auto &role : config.getRoles()) {
        if (lower(role) == lower(name)) {
            if (const char *space = config.getColorSpaceNameByRole(role))
                return space;
        }
    }
    return {};
}
std::string resolve(const OIIO::ColorConfig &config, const std::string &name) {
    if (auto exact = resolve_exact(config, name); !exact.empty())
        return exact;
    const auto key = lower(name);
    const std::vector<std::string> *aliases = nullptr;
    static const std::vector<std::string> kSrgbAliases{"Utility - sRGB - Texture", "Output - sRGB",
                                                       "srgb_display", "out_srgb", "matte_paint"};
    static const std::vector<std::string> kLinearAliases{"Utility - Linear - sRGB", "scene_linear",
                                                         "rendering", "default"};
    static const std::vector<std::string> kRec709Aliases{"Output - Rec.709", "Output - Rec709",
                                                         "Utility - Rec.709 - Display"};
    static const std::vector<std::string> kRawAliases{"Utility - Raw", "data"};
    if (key == "srgb")
        aliases = &kSrgbAliases;
    else if (key == "linear")
        aliases = &kLinearAliases;
    else if (key == "rec709" || key == "rec.709" || key == "bt709" || key == "bt.709")
        aliases = &kRec709Aliases;
    else if (key == "raw")
        aliases = &kRawAliases;
    if (aliases) {
        for (const auto &candidate : *aliases) {
            if (auto resolved = resolve_exact(config, candidate); !resolved.empty())
                return resolved;
        }
    }
    return {};
}
std::vector<std::string> available(const OIIO::ColorConfig &config,
                                   const std::vector<std::string> &candidates) {
    std::vector<std::string> result;
    for (const auto &candidate : candidates) {
        auto space = resolve(config, candidate);
        if (!space.empty() && std::find(result.begin(), result.end(), space) == result.end())
            result.push_back(space);
    }
    return result;
}
OIIO::ImageBuf checked(OIIO::ImageBuf value) {
    if (value.has_error())
        throw ColorSpaceError(value.geterror());
    return value;
}
OIIO::ImageBuf apply_exposure(const OIIO::ImageBuf &buf, double exposure) {
    if (std::abs(exposure) <= 1e-6)
        return buf;
    const float mult = static_cast<float>(std::pow(2.0, exposure));
    if (buf.nchannels() >= 4) {
        const std::array<float, 4> scale{mult, mult, mult, 1.0f};
        return checked(OIIO::ImageBufAlgo::mul(buf, OIIO::cspan<float>(scale)));
    }
    return checked(OIIO::ImageBufAlgo::mul(buf, mult));
}
OIIO::ImageBuf apply_gamma(const OIIO::ImageBuf &buf, double gamma) {
    if (std::abs(gamma - 1.0) <= 1e-6)
        return buf;
    auto clamped = checked(OIIO::ImageBufAlgo::max(buf, 0.0f));
    const float inv_g = static_cast<float>(1.0 / gamma);
    if (clamped.nchannels() >= 4) {
        const std::array<float, 4> exponent{inv_g, inv_g, inv_g, 1.0f};
        return checked(OIIO::ImageBufAlgo::pow(clamped, OIIO::cspan<float>(exponent)));
    }
    const std::array<float, 3> exponent{inv_g, inv_g, inv_g};
    return checked(OIIO::ImageBufAlgo::pow(clamped, OIIO::cspan<float>(exponent)));
}
std::string resolve_display_name(const OIIO::ColorConfig &config,
                                 const std::optional<std::string> &requested) {
    const auto displays = config.getDisplayNames();
    if (requested && !requested->empty()) {
        for (const auto &d : displays) {
            if (d == *requested || lower(d) == lower(*requested))
                return d;
        }
        throw ColorSpaceError("OCIO display not found: " + *requested);
    }
    const char *def = config.getDefaultDisplayName();
    if (!def || !*def)
        throw ColorSpaceError("OCIO config does not define a default display.");
    return def;
}
std::string resolve_view_name(const OIIO::ColorConfig &config, const std::string &display,
                              const std::optional<std::string> &requested) {
    const auto views = config.getViewNames(display);
    if (requested && !requested->empty()) {
        for (const auto &v : views) {
            if (v == *requested || lower(v) == lower(*requested))
                return v;
        }
        throw ColorSpaceError("OCIO view '" + *requested + "' not found for display '" + display +
                              "'.");
    }
    const char *def = config.getDefaultViewName(display);
    if (!def || !*def)
        throw ColorSpaceError("OCIO display '" + display + "' does not define a default view.");
    return def;
}
} // namespace

std::filesystem::path resolve_ocio_config_path(const std::optional<std::string> &explicit_path,
                                               const std::filesystem::path &bundled_fallback) {
    std::error_code ec;
    if (explicit_path && !explicit_path->empty()) {
        const auto candidate = path_from_utf8(*explicit_path);
        if (!std::filesystem::is_regular_file(candidate, ec))
            throw ColorSpaceError("OCIO config file not found: " + *explicit_path);
        OIIO::ColorConfig test_cfg(path_to_utf8(candidate));
        if (auto err = test_cfg.geterror(); !err.empty())
            throw ColorSpaceError("Failed to load OCIO config '" + *explicit_path + "': " + err);
        return candidate;
    }

    const QString env_ocio = qEnvironmentVariable("OCIO").trimmed();
    if (!env_ocio.isEmpty()) {
        const auto env_path = path_from_utf8(env_ocio.toStdString());
        if (std::filesystem::is_regular_file(env_path, ec)) {
            OIIO::ColorConfig test_cfg(path_to_utf8(env_path));
            if (!test_cfg.has_error())
                return env_path;
        }
    }

    if (!bundled_fallback.empty() && std::filesystem::is_regular_file(bundled_fallback, ec))
        return bundled_fallback;

    if (QCoreApplication::instance()) {
        const QString app_dir_path = QCoreApplication::applicationDirPath();
        if (!app_dir_path.isEmpty()) {
            const QDir app_dir(app_dir_path);
            for (const QString &candidate_q :
                 {app_dir.filePath("data/ocio/config.ocio"),
                  QDir::cleanPath(app_dir.filePath("../Resources/data/ocio/config.ocio"))}) {
                const auto candidate = path_from_utf8(candidate_q.toStdString());
                if (std::filesystem::is_regular_file(candidate, ec))
                    return candidate;
            }
        }
    }

    auto dir = std::filesystem::current_path(ec);
    for (int depth = 0; !ec && depth < 8 && !dir.empty(); ++depth) {
        const auto candidate = dir / "resources" / "ocio" / "config.ocio";
        if (std::filesystem::is_regular_file(candidate, ec))
            return candidate;
        const auto parent = dir.parent_path();
        if (parent == dir)
            break;
        dir = parent;
    }

    throw ColorSpaceError("Bundled OCIO config not found.");
}

OIIO::ImageBuf ColorSpaceConverter::convert_buf(const OIIO::ImageBuf &buffer,
                                                const std::optional<std::string> &input_space,
                                                const OcioTransformOptions &options) const {
    if (!std::isfinite(options.exposure))
        throw ColorSpaceError("Exposure must be finite.");
    if (!std::isfinite(options.gamma) || options.gamma <= 0.0)
        throw ColorSpaceError("Gamma must be greater than 0.");

    auto source = checked(OIIO::ImageBufAlgo::copy(buffer, OIIO::TypeDesc::FLOAT));

    const bool has_display_view =
        (options.display && !options.display->empty()) || (options.view && !options.view->empty());
    const bool has_output_space = options.output_space && !options.output_space->empty();
    const ColorSpacePreset effective_preset =
        (has_display_view || has_output_space) ? ColorSpacePreset::OcioConversion : preset_;

    if (effective_preset == ColorSpacePreset::NoConversion) {
        if (std::abs(options.exposure) <= 1e-6 && std::abs(options.gamma - 1.0) <= 1e-6)
            return source;
        if (source.nchannels() != 3 && source.nchannels() != 4)
            throw ColorSpaceError("Color conversion expects 3 or 4 channel images.");
        source = apply_exposure(source, options.exposure);
        return apply_gamma(source, options.gamma);
    }

    if (source.nchannels() != 3 && source.nchannels() != 4)
        throw ColorSpaceError("Color conversion expects 3 or 4 channel images.");

    const std::filesystem::path resolved_config =
        config_path_.empty() ? resolve_ocio_config_path() : config_path_;
    if (!std::filesystem::is_regular_file(resolved_config))
        throw ColorSpaceError("Bundled OCIO config not found.");
    OIIO::ColorConfig config(path_to_utf8(resolved_config));
    if (auto error = config.geterror(); !error.empty())
        throw ColorSpaceError(error);

    source = apply_exposure(source, options.exposure);

    if (effective_preset == ColorSpacePreset::OcioConversion && has_display_view) {
        if (!input_space || input_space->empty())
            throw ColorSpaceError("OCIO input color space is required.");
        auto resolved_in = resolve(config, *input_space);
        const std::string from_space = resolved_in.empty() ? *input_space : resolved_in;
        const std::string display = resolve_display_name(config, options.display);
        const std::string view = resolve_view_name(config, display, options.view);

        auto result = OIIO::ImageBufAlgo::ociodisplay(source, display, view, from_space, "", true,
                                                      "", "", &config);
        if (!result.has_error())
            return apply_gamma(result, options.gamma);

        const char *dv_space = config.getDisplayViewColorSpaceName(display, view);
        if (!dv_space || !*dv_space)
            throw ColorSpaceError(result.geterror());
        auto fallback =
            OIIO::ImageBufAlgo::colorconvert(source, from_space, dv_space, true, "", "", &config);
        if (fallback.has_error())
            throw ColorSpaceError(fallback.geterror());
        return apply_gamma(fallback, options.gamma);
    }

    const std::vector<std::string> linear{"linear", "Linear", "scene_linear", "scene-linear"};
    const std::vector<std::string> srgb{"sRGB", "srgb", "Output - sRGB", "srgb_display",
                                        "out_srgb"};
    const std::vector<std::string> rec709{"Rec709", "Rec.709",          "rec709",         "BT.709",
                                          "bt709",  "Output - Rec.709", "Output - Rec709"};
    std::vector<std::string> from, to;
    if (effective_preset == ColorSpacePreset::OcioConversion) {
        if (!input_space || input_space->empty())
            throw ColorSpaceError("OCIO input color space is required.");
        auto resolved = resolve(config, *input_space);
        from.push_back(resolved.empty() ? *input_space : resolved);
        if (has_output_space) {
            auto resolved_out = resolve(config, *options.output_space);
            to.push_back(resolved_out.empty() ? *options.output_space : resolved_out);
        } else {
            std::vector<std::string> outputs;
            for (auto candidate : constants::kOcioOutputCandidates)
                outputs.emplace_back(candidate);
            to = available(config, outputs);
            if (to.empty()) {
                const char *display = config.getDefaultDisplayName();
                const char *view = display ? config.getDefaultViewName(display) : nullptr;
                const char *space =
                    display && view ? config.getDisplayViewColorSpaceName(display, view) : nullptr;
                if (space && *space)
                    to.emplace_back(space);
            }
        }
    } else if (effective_preset == ColorSpacePreset::SrgbToLinear) {
        source = checked(OIIO::ImageBufAlgo::clamp(source, 0.0f, 1.0f));
        from = available(config, srgb);
        to = available(config, linear);
    } else {
        auto denominator = checked(OIIO::ImageBufAlgo::add(source, 1.0f));
        source = checked(OIIO::ImageBufAlgo::clamp(
            checked(OIIO::ImageBufAlgo::div(source, denominator)), 0.0f, 1.0f));
        from = available(config, linear);
        to =
            available(config, effective_preset == ColorSpacePreset::LinearToRec709 ? rec709 : srgb);
    }

    std::string error;
    for (const auto &source_space : from) {
        for (const auto &target_space : to) {
            auto result = OIIO::ImageBufAlgo::colorconvert(source, source_space, target_space, true,
                                                           "", "", &config);
            if (!result.has_error()) {
                if (effective_preset == ColorSpacePreset::LinearToSrgb ||
                    effective_preset == ColorSpacePreset::LinearToRec709)
                    result = checked(OIIO::ImageBufAlgo::clamp(result, 0.0f, 1.0f));
                return apply_gamma(result, options.gamma);
            }
            error = result.geterror();
        }
    }
    throw ColorSpaceError(error.empty() ? "Could not resolve color spaces in OCIO config." : error);
}

OIIO::ImageBuf ColorSpaceConverter::convert_spaces(const OIIO::ImageBuf &buffer,
                                                   const std::string &from_space,
                                                   const std::string &to_space) const {
    if (from_space.empty() || to_space.empty())
        throw ColorSpaceError("Both source and target color spaces are required.");
    auto source = checked(OIIO::ImageBufAlgo::copy(buffer, OIIO::TypeDesc::FLOAT));
    if (source.nchannels() != 3 && source.nchannels() != 4)
        throw ColorSpaceError("Color conversion expects 3 or 4 channel images.");
    const std::filesystem::path resolved_config =
        config_path_.empty() ? resolve_ocio_config_path() : config_path_;
    if (!std::filesystem::is_regular_file(resolved_config))
        throw ColorSpaceError("Bundled OCIO config not found.");
    OIIO::ColorConfig config(path_to_utf8(resolved_config));
    if (auto error = config.geterror(); !error.empty())
        throw ColorSpaceError(error);

    const std::string resolved_from = resolve(config, from_space);
    const std::string resolved_to = resolve(config, to_space);
    auto result = OIIO::ImageBufAlgo::colorconvert(
        source, resolved_from.empty() ? from_space : resolved_from,
        resolved_to.empty() ? to_space : resolved_to, true, "", "", &config);
    if (result.has_error())
        throw ColorSpaceError(result.geterror());
    return result;
}
} // namespace rk
