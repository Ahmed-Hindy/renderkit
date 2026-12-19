// clang-format off
#include <fmt/format.h>
// clang-format on
#include "watermark.hpp"
#include "core/exceptions.hpp"
#include "font.hpp"
#include <OpenImageIO/imagebufalgo.h>
#include <algorithm>
#include <array>
#include <cctype>
#include <optional>
#include <regex>
#include <string>
#include <vector>

namespace rk {
namespace {
template <typename T> std::string format_with_spec(const T &value, const std::string &fmt_spec) {
    if (fmt_spec.empty())
        return fmt::format("{}", value);
    try {
        return fmt::format(fmt::runtime("{:" + fmt_spec + "}"), value);
    } catch (const fmt::format_error &) {
        return fmt::format("{}", value);
    }
}

std::optional<std::string> resolve_token_value(const std::string &key,
                                               const BurnInMetadata &metadata) {
    std::string lookup = key;
    if (lookup.rfind("exr:", 0) == 0)
        lookup = lookup.substr(4);

    std::string field = lookup;
    std::string fmt_spec;
    if (const auto colon = lookup.find(':'); colon != std::string::npos) {
        field = lookup.substr(0, colon);
        fmt_spec = lookup.substr(colon + 1);
    }

    if (field == "frame")
        return format_with_spec(metadata.frame, fmt_spec);
    if (field == "fps")
        return format_with_spec(metadata.fps, fmt_spec);
    if (field == "file" || field == "filename")
        return format_with_spec(metadata.file, fmt_spec);
    if (field == "layer")
        return format_with_spec(metadata.layer, fmt_spec);
    if (field == "colorspace")
        return format_with_spec(metadata.colorspace, fmt_spec);
    if (field == "shot")
        return format_with_spec(metadata.shot, fmt_spec);
    if (field == "show")
        return format_with_spec(metadata.show, fmt_spec);
    if (field == "artist")
        return format_with_spec(metadata.artist, fmt_spec);
    if (field == "user")
        return format_with_spec(metadata.user, fmt_spec);
    if (field == "date")
        return format_with_spec(metadata.date, fmt_spec);
    if (field == "resolution")
        return format_with_spec(metadata.resolution, fmt_spec);
    if (field == "frame_range")
        return format_with_spec(metadata.frame_range, fmt_spec);
    if (field == "timecode")
        return format_with_spec(metadata.timecode, fmt_spec);
    return {};
}

std::string resolve_watermark_text(const std::string &tmpl, const BurnInMetadata &metadata) {
    static const std::regex token_re(R"(\{([a-zA-Z0-9_.:/-]+)\})");
    std::string result;
    std::sregex_iterator it(tmpl.begin(), tmpl.end(), token_re);
    std::sregex_iterator end;
    std::size_t last_pos = 0;
    for (; it != end; ++it) {
        const auto &match = *it;
        result.append(tmpl, last_pos, static_cast<std::size_t>(match.position()) - last_pos);
        if (const auto resolved = resolve_token_value(match[1].str(), metadata))
            result.append(*resolved);
        else
            result.append(match.str());
        last_pos = static_cast<std::size_t>(match.position() + match.length());
    }
    result.append(tmpl, last_pos, tmpl.size() - last_pos);
    return result;
}

void draw_centered_text(OIIO::ImageBuf &overlay, int x, int y, const std::string &text,
                        int font_size, const std::string &font) {
    constexpr std::array<float, 4> kWhite{1.0f, 1.0f, 1.0f, 1.0f};
    if (!OIIO::ImageBufAlgo::render_text(
            overlay, x, y, text, font_size, font, OIIO::cspan<float>(kWhite),
            OIIO::ImageBufAlgo::TextAlignX::Center, OIIO::ImageBufAlgo::TextAlignY::Center))
        throw RenderKitError("Failed to render watermark text '" + text +
                             "': " + overlay.geterror());
}
} // namespace

void apply_watermark(OIIO::ImageBuf &buffer, const WatermarkConfig &config,
                     const BurnInMetadata &metadata) {
    const float alpha = std::clamp(config.opacity / 100.0f, 0.0f, 1.0f);
    if (alpha <= 0.0f)
        return;

    const auto &spec = buffer.spec();
    const int width = spec.width;
    const int height = spec.height;
    if (width <= 0 || height <= 0 || spec.nchannels <= 0)
        return;

    const std::string text = resolve_watermark_text(config.text, metadata);
    const bool has_non_space =
        std::any_of(text.begin(), text.end(), [](unsigned char c) { return !std::isspace(c); });
    if (!has_non_space)
        return;

    OIIO::ImageSpec overlay_spec(width, height, 4, OIIO::TypeDesc::FLOAT);
    overlay_spec.x = spec.x;
    overlay_spec.y = spec.y;
    overlay_spec.full_x = spec.full_x;
    overlay_spec.full_y = spec.full_y;
    overlay_spec.full_width = spec.full_width;
    overlay_spec.full_height = spec.full_height;
    OIIO::ImageBuf overlay(overlay_spec);
    constexpr std::array<float, 4> kTransparent{0.0f, 0.0f, 0.0f, 0.0f};
    if (!OIIO::ImageBufAlgo::fill(overlay, OIIO::cspan<float>(kTransparent)))
        throw RenderKitError("Failed to initialize watermark overlay: " + overlay.geterror());

    const int font_size = std::max(1, config.font_size);
    const std::string font = default_font();

    if (config.tiled) {
        const int spacing = std::max(1, config.spacing);
        const int half_step = spacing / 2;

        const int y_start = std::min(half_step, height / 2);
        std::vector<int> y_positions;
        for (int y = y_start; y < height; y += spacing)
            y_positions.push_back(y);
        if (y_positions.empty())
            y_positions.push_back(height / 2);

        const int x_even_start = std::min(half_step, width / 2);
        std::vector<int> even_xs;
        for (int x = x_even_start; x < width; x += spacing)
            even_xs.push_back(x);
        if (even_xs.empty())
            even_xs.push_back(width / 2);

        const int odd_start = (x_even_start + half_step) % spacing;
        std::vector<int> odd_xs;
        for (int x = odd_start; x < width; x += spacing)
            odd_xs.push_back(x);
        if (odd_xs.empty())
            odd_xs.push_back(std::clamp((width / 2) + (half_step / 2), 0, width - 1));

        for (std::size_t row = 0; row < y_positions.size(); ++row) {
            const int rel_y = std::clamp(y_positions[row], 0, height - 1);
            const auto &row_xs = (row % 2 == 1) ? odd_xs : even_xs;
            for (int rel_x : row_xs) {
                const int clamped_x = std::clamp(rel_x, 0, width - 1);
                draw_centered_text(overlay, spec.x + clamped_x, spec.y + rel_y, text, font_size,
                                   font);
            }
        }
    } else {
        draw_centered_text(overlay, spec.x + width / 2, spec.y + height / 2, text, font_size, font);
    }

    if (alpha < 1.0f) {
        const std::array<float, 4> scale{alpha, alpha, alpha, alpha};
        if (!OIIO::ImageBufAlgo::mul(overlay, overlay, OIIO::cspan<float>(scale)))
            throw RenderKitError("Failed to scale watermark opacity: " + overlay.geterror());
    }

    const int nchannels = spec.nchannels;
    if (nchannels == 4) {
        OIIO::ImageBuf composited;
        if (spec.alpha_channel >= 0) {
            composited = OIIO::ImageBufAlgo::over(overlay, buffer);
        } else {
            const std::array<int, 4> order{0, 1, 2, 3};
            const std::array<std::string, 4> names{"R", "G", "B", "A"};
            auto bg_rgba = OIIO::ImageBufAlgo::channels(buffer, 4, order, {}, names);
            if (bg_rgba.has_error())
                throw RenderKitError("Failed to prepare RGBA buffer for watermark: " +
                                     bg_rgba.geterror());
            composited = OIIO::ImageBufAlgo::over(overlay, bg_rgba);
            if (!composited.has_error() && spec.channelnames.size() >= 4) {
                composited =
                    OIIO::ImageBufAlgo::channels(composited, 4, order, {}, spec.channelnames);
            }
        }
        if (composited.has_error())
            throw RenderKitError("Failed to composite watermark: " + composited.geterror());
        buffer = std::move(composited);
        return;
    }

    if (nchannels == 3) {
        const std::array<int, 4> expand_order{0, 1, 2, -1};
        const std::array<float, 4> expand_vals{0.0f, 0.0f, 0.0f, 1.0f};
        const std::array<std::string, 4> rgba_names{"R", "G", "B", "A"};
        auto bg_rgba =
            OIIO::ImageBufAlgo::channels(buffer, 4, expand_order, expand_vals, rgba_names);
        if (bg_rgba.has_error())
            throw RenderKitError("Failed to expand RGB buffer for watermark: " +
                                 bg_rgba.geterror());
        auto composited = OIIO::ImageBufAlgo::over(overlay, bg_rgba);
        if (composited.has_error())
            throw RenderKitError("Failed to composite watermark: " + composited.geterror());
        const std::array<int, 3> rgb_order{0, 1, 2};
        std::vector<std::string> ch_names =
            spec.channelnames.size() >= 3
                ? std::vector<std::string>{spec.channelnames[0], spec.channelnames[1],
                                           spec.channelnames[2]}
                : std::vector<std::string>{"R", "G", "B"};
        auto restored = OIIO::ImageBufAlgo::channels(composited, 3, rgb_order, {}, ch_names);
        if (restored.has_error())
            throw RenderKitError("Failed to restore RGB channels: " + restored.geterror());
        buffer = std::move(restored);
        return;
    }

    const std::array<int, 4> expand_order{0, 0, 0, -1};
    const std::array<float, 4> expand_vals{0.0f, 0.0f, 0.0f, 1.0f};
    const std::array<std::string, 4> rgba_names{"R", "G", "B", "A"};
    auto bg_rgba = OIIO::ImageBufAlgo::channels(buffer, 4, expand_order, expand_vals, rgba_names);
    if (bg_rgba.has_error())
        throw RenderKitError("Failed to prepare buffer for watermark: " + bg_rgba.geterror());
    auto composited = OIIO::ImageBufAlgo::over(overlay, bg_rgba);
    if (composited.has_error())
        throw RenderKitError("Failed to composite watermark: " + composited.geterror());
    std::vector<int> out_order;
    for (int i = 0; i < nchannels; ++i)
        out_order.push_back(i);
    auto restored =
        OIIO::ImageBufAlgo::channels(composited, nchannels, out_order, {}, spec.channelnames);
    if (restored.has_error())
        throw RenderKitError("Failed to restore watermark channels: " + restored.geterror());
    buffer = std::move(restored);
}
} // namespace rk
