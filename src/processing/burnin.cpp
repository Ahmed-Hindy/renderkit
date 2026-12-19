// clang-format off
#include <fmt/format.h>
// clang-format on
#include "burnin.hpp"
#include "font.hpp"
#include <OpenImageIO/imagebufalgo.h>
#include <algorithm>
#include <array>
#include <stdexcept>
#include <unordered_map>
#include <vector>

namespace rk {
namespace {
struct PlannedBurnIn {
    std::string text;
    int x = 0;
    int y = 0;
    OIIO::ImageBufAlgo::TextAlignX align = OIIO::ImageBufAlgo::TextAlignX::Left;
    int font_size = 24;
    std::string font;
    std::array<float, 4> color{1.0f, 1.0f, 1.0f, 1.0f};
    bool is_top = false;
    bool is_bottom = false;
};

bool is_top_zone(const std::string &zone) {
    return zone == "top_left" || zone == "top_center" || zone == "top_right";
}

bool is_bottom_zone(const std::string &zone) {
    return zone == "bottom_left" || zone == "bottom_center" || zone == "bottom_right";
}
} // namespace

std::string format_burnin(const std::string &text, const BurnInMetadata &metadata) {
    try {
        return fmt::format(
            fmt::runtime(text), fmt::arg("frame", metadata.frame), fmt::arg("file", metadata.file),
            fmt::arg("fps", metadata.fps), fmt::arg("layer", metadata.layer),
            fmt::arg("colorspace", metadata.colorspace), fmt::arg("shot", metadata.shot),
            fmt::arg("show", metadata.show), fmt::arg("artist", metadata.artist),
            fmt::arg("user", metadata.user), fmt::arg("date", metadata.date),
            fmt::arg("resolution", metadata.resolution),
            fmt::arg("frame_range", metadata.frame_range), fmt::arg("timecode", metadata.timecode));
    } catch (const fmt::format_error &error) {
        throw std::invalid_argument(std::string("Invalid burn-in template: ") + error.what());
    }
}

void apply_burnins(OIIO::ImageBuf &buffer, const BurnInMetadata &metadata,
                   const BurnInConfig &config) {
    if (config.elements.empty())
        return;
    const auto &spec = buffer.spec();
    const int width = spec.width;
    const int height = spec.height;
    if (width <= 0 || height <= 0)
        return;

    const int padding = std::max(12, static_cast<int>(width * 0.015));
    const bool draw_bars = config.use_background && config.background_opacity > 0;

    int max_size = 1;
    for (const auto &element : config.elements)
        max_size = std::max(max_size, element.font_size);
    const int legacy_bar_height = max_size * 2;

    std::vector<PlannedBurnIn> planned;
    planned.reserve(config.elements.size());
    std::unordered_map<std::string, int> zone_offsets;

    for (const auto &element : config.elements) {
        const bool has_zone = element.zone && !element.zone->empty();
        if (has_zone && !is_top_zone(*element.zone) && !is_bottom_zone(*element.zone))
            throw std::invalid_argument("Invalid burn-in zone: " + *element.zone);

        auto align = OIIO::ImageBufAlgo::TextAlignX::Left;
        if (!has_zone) {
            if (element.alignment == "center")
                align = OIIO::ImageBufAlgo::TextAlignX::Center;
            else if (element.alignment == "right")
                align = OIIO::ImageBufAlgo::TextAlignX::Right;
            else if (element.alignment != "left")
                throw std::invalid_argument("Invalid burn-in alignment");
        }

        const auto text = format_burnin(element.text_template, metadata);
        if (text.empty())
            continue;

        const int font_size = std::max(1, element.font_size);
        int x = element.x;
        int y = element.y;
        bool is_top = false;
        bool is_bottom = false;

        if (has_zone) {
            const std::string &zone = *element.zone;
            if (zone.ends_with("_left")) {
                x = padding;
                align = OIIO::ImageBufAlgo::TextAlignX::Left;
            } else if (zone.ends_with("_center")) {
                x = width / 2;
                align = OIIO::ImageBufAlgo::TextAlignX::Center;
            } else {
                x = std::max(padding, width - padding);
                align = OIIO::ImageBufAlgo::TextAlignX::Right;
            }

            const int offset = zone_offsets[zone];
            const int line_step = font_size + std::max(6, static_cast<int>(font_size * 0.35));
            if (is_top_zone(zone)) {
                y = std::min(std::max(1, height - 1), padding + font_size + offset);
                is_top = true;
            } else {
                const int descender = std::max(4, static_cast<int>(font_size * 0.2));
                y = std::max(1, std::min(height - 1, height - padding - descender - offset));
                is_bottom = true;
            }
            zone_offsets[zone] = offset + line_step;
        } else {
            if (x == 0)
                x = element.alignment == "center"  ? width / 2
                    : element.alignment == "right" ? std::max(1, width - 20)
                                                   : 20;
            if (draw_bars && y < legacy_bar_height)
                y = static_cast<int>(legacy_bar_height * 0.7);
            is_top = y < height / 2;
            is_bottom = y >= height / 2;
        }

        PlannedBurnIn item;
        item.text = text;
        item.x = x;
        item.y = y;
        item.align = align;
        item.font_size = font_size;
        item.font = element.font.empty() ? default_font() : element.font;
        item.color = {element.color[0], element.color[1], element.color[2], 1.0f};
        item.is_top = is_top;
        item.is_bottom = is_bottom;
        planned.push_back(std::move(item));
    }

    if (planned.empty())
        return;

    if (draw_bars) {
        const float multiplier = 1.0f - std::clamp(config.background_opacity, 0, 100) / 100.0f;
        const std::array<float, 4> factors{multiplier, multiplier, multiplier, 1.0f};

        bool has_top = false;
        int max_top_font = 0;
        int max_top_y = 0;
        bool has_bottom = false;
        int max_bottom_font = 0;
        int min_bottom_y = height;

        for (const auto &item : planned) {
            if (item.is_top) {
                has_top = true;
                max_top_font = std::max(max_top_font, item.font_size);
                max_top_y = std::max(max_top_y, item.y);
            }
            if (item.is_bottom) {
                has_bottom = true;
                max_bottom_font = std::max(max_bottom_font, item.font_size);
                min_bottom_y = std::min(min_bottom_y, item.y);
            }
        }

        if (has_top) {
            const int top_bar_height = std::min(
                height, std::max(max_top_font * 2,
                                 max_top_y + std::max(6, static_cast<int>(max_top_font * 0.35)) +
                                     padding / 2));
            const OIIO::ROI top_roi(spec.x, spec.x + width, spec.y,
                                    std::min(spec.y + top_bar_height, spec.y + height), spec.z,
                                    spec.z + 1);
            if (!OIIO::ImageBufAlgo::mul(buffer, buffer, OIIO::cspan<float>(factors), top_roi))
                throw std::runtime_error("Could not draw burn-in background: " + buffer.geterror());
        }

        if (has_bottom) {
            const int bottom_bar_top =
                std::max(0, std::min(height - max_bottom_font * 2,
                                     min_bottom_y - max_bottom_font - padding / 2));
            const OIIO::ROI bottom_roi(spec.x, spec.x + width, spec.y + bottom_bar_top,
                                       spec.y + height, spec.z, spec.z + 1);
            if (!OIIO::ImageBufAlgo::mul(buffer, buffer, OIIO::cspan<float>(factors), bottom_roi))
                throw std::runtime_error("Could not draw burn-in background: " + buffer.geterror());
        }
    }

    for (const auto &item : planned) {
        const auto bounds = OIIO::ImageBufAlgo::text_size(item.text, item.font_size, item.font);
        if (bounds.defined()) {
            int text_x = spec.x + item.x;
            if (item.align == OIIO::ImageBufAlgo::TextAlignX::Center)
                text_x -= bounds.width() / 2 + bounds.xbegin;
            else if (item.align == OIIO::ImageBufAlgo::TextAlignX::Right)
                text_x -= bounds.width();
            const int text_y = spec.y + item.y;
            if (text_x + bounds.xend <= spec.x || text_x + bounds.xbegin >= spec.x + width ||
                text_y + bounds.yend <= spec.y || text_y + bounds.ybegin >= spec.y + height)
                continue;
        }
        if (!OIIO::ImageBufAlgo::render_text(buffer, spec.x + item.x, spec.y + item.y, item.text,
                                             item.font_size, item.font, item.color, item.align))
            throw std::runtime_error("Could not render burn-in text: " + buffer.geterror());
    }
}
} // namespace rk
