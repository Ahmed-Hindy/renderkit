#include "config.hpp"
#include "constants.hpp"
#include "exceptions.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>

namespace rk {
void BurnInElement::validate() const {
    if (font_size <= 0)
        throw ConfigurationError("Burn-in font size must be greater than 0");
    if (zone && !zone->empty() &&
        std::find(constants::kValidBurninZones.begin(), constants::kValidBurninZones.end(),
                  *zone) == constants::kValidBurninZones.end()) {
        throw ConfigurationError("Invalid burn-in zone: " + *zone);
    }
}

void BurnInConfig::validate() const {
    if (background_opacity < 0 || background_opacity > 100)
        throw ConfigurationError("Burn-in background opacity must be between 0 and 100");
    for (const auto &element : elements)
        element.validate();
}

void WatermarkConfig::validate() const {
    const bool has_non_space =
        std::any_of(text.begin(), text.end(), [](unsigned char c) { return !std::isspace(c); });
    if (!has_non_space)
        throw ConfigurationError("Watermark text must not be empty");
    if (opacity < 0 || opacity > 100)
        throw ConfigurationError("Watermark opacity must be between 0 and 100");
    if (font_size <= 0)
        throw ConfigurationError("Watermark font size must be greater than 0");
    if (spacing <= 0)
        throw ConfigurationError("Watermark spacing must be greater than 0");
}

void ContactSheetConfig::validate() const {
    if (font_size <= 0)
        throw ConfigurationError("Font size must be greater than 0");
    if (columns <= 0)
        throw ConfigurationError("Columns must be greater than 0");
    if (thumbnail_width && *thumbnail_width <= 0)
        throw ConfigurationError("Thumbnail width must be greater than 0");
    if (padding < 0)
        throw ConfigurationError("Padding cannot be negative");
    if (layer_width && *layer_width <= 0)
        throw ConfigurationError("Layer width must be greater than 0");
    if (layer_height && *layer_height <= 0)
        throw ConfigurationError("Layer height must be greater than 0");
}

std::pair<int, int> ContactSheetConfig::resolve_layer_size(int source_width,
                                                           int source_height) const {
    validate();
    if (source_width <= 0 || source_height <= 0)
        throw ConfigurationError("Source dimensions must be greater than 0");
    auto w = layer_width, h = layer_height;
    if (!w && !h) {
        if (!thumbnail_width)
            return {source_width, source_height};
        w = thumbnail_width;
    }
    if (!w)
        w = std::max(1, static_cast<int>(source_width * (double(*h) / source_height)));
    if (!h)
        h = std::max(1, static_cast<int>(source_height * (double(*w) / source_width)));
    return {*w, *h};
}

void ConversionConfig::validate() const {
    if (input_pattern.empty())
        throw ConfigurationError("Input pattern is required");
    if (output_path.empty())
        throw ConfigurationError("Output path is required");
    if (prefetch_workers <= 0)
        throw ConfigurationError("Prefetch workers must be greater than 0");
    if (fps && (!std::isfinite(*fps) || *fps <= 0))
        throw ConfigurationError("FPS must be greater than 0");
    if (width && *width <= 0)
        throw ConfigurationError("Width must be greater than 0");
    if (height && *height <= 0)
        throw ConfigurationError("Height must be greater than 0");
    if (bitrate && *bitrate <= 0)
        throw ConfigurationError("Bitrate must be greater than 0");
    if (quality < 0 || quality > 10)
        throw ConfigurationError("Quality must be between 0 and 10");
    if (!std::isfinite(exposure))
        throw ConfigurationError("Exposure must be finite");
    if (!std::isfinite(gamma) || gamma <= 0.0)
        throw ConfigurationError("Gamma must be greater than 0");
    if (start_frame && end_frame && *start_frame > *end_frame)
        throw ConfigurationError("Start frame must be <= end frame");
    if (contact_sheet_mode && !contact_sheet_config)
        throw ConfigurationError(
            "Contact sheet config is required when contact sheet mode is enabled");
    if (contact_sheet_config)
        contact_sheet_config->validate();
    if (burnin_config)
        burnin_config->validate();
    if (watermark_config)
        watermark_config->validate();
}
} // namespace rk
