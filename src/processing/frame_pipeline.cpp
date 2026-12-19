#include "frame_pipeline.hpp"
#include "color_space.hpp"
#include "contact_sheet.hpp"
#include "core/exceptions.hpp"
#include "io/image_reader.hpp"
#include "scaler.hpp"
#include "watermark.hpp"
#include <OpenImageIO/imagebufalgo.h>
#include <algorithm>
#include <array>
#include <cmath>

namespace rk {
namespace {
BurnInConfig scale_burnin_config_for_preview(const BurnInConfig &burnin_config, double scale,
                                             int image_width) {
    BurnInConfig scaled = burnin_config;
    const int auto_margin = std::max(1, static_cast<int>(std::lround(20.0 * scale)));

    for (auto &element : scaled.elements) {
        int x_pos = static_cast<int>(std::lround(element.x * scale));
        if (element.x == 0) {
            if (element.alignment == "center")
                x_pos = image_width / 2;
            else if (element.alignment == "right")
                x_pos = std::max(1, image_width - auto_margin);
            else if (element.alignment == "left")
                x_pos = auto_margin;
        }
        element.x = x_pos;
        element.y = std::max(0, static_cast<int>(std::lround(element.y * scale)));
        element.font_size = std::max(1, static_cast<int>(std::lround(element.font_size * scale)));
    }
    return scaled;
}
} // namespace

PreparedFrameBuffer prepare_frame_buffer(const FramePreparationOptions &options) {
    if (!std::isfinite(options.output_scale) || options.output_scale <= 0)
        throw ConfigurationError("Output scale must be positive");
    OIIOReader reader;
    auto buffer =
        options.contact_sheet
            ? ContactSheetGenerator(*options.contact_sheet).composite_layers(options.frame_path)
            : reader.read_imagebuf(options.frame_path, options.layer);
    if (buffer.nchannels() == 3 || buffer.nchannels() == 4)
        buffer = ColorSpaceConverter(options.preset, options.ocio_config)
                     .convert_buf(buffer, options.input_space, options.ocio_options);
    else if (buffer.nchannels() > 0) {
        const std::array<int, 3> order{0, 0, 0};
        buffer = OIIO::ImageBufAlgo::channels(buffer, 3, order);
        if (buffer.has_error())
            throw ImageReadError(buffer.geterror());
    } else
        throw ImageReadError("Unsupported channel count");
    const int source_width = buffer.spec().width, source_height = buffer.spec().height;
    const int width = options.output_width.value_or(
        std::max(1, static_cast<int>(source_width * options.output_scale)));
    const int height = options.output_height.value_or(
        std::max(1, static_cast<int>(source_height * options.output_scale)));
    if (width <= 0 || height <= 0)
        throw ConfigurationError("Output dimensions must be positive");
    if (width != source_width || height != source_height)
        buffer = ImageScaler::scale_buf(buffer, width, height);
    const double effective_scale =
        std::min(width / double(source_width), height / double(source_height));
    if (options.watermark) {
        WatermarkConfig wm = *options.watermark;
        if (options.scale_preview_burnins && effective_scale < 1.0) {
            wm.font_size =
                std::max(1, static_cast<int>(std::lround(wm.font_size * effective_scale)));
            wm.spacing = std::max(1, static_cast<int>(std::lround(wm.spacing * effective_scale)));
        }
        apply_watermark(buffer, wm, options.metadata);
    }
    if (options.burnin) {
        if (options.scale_preview_burnins && effective_scale < 1.0) {
            auto scaled_burnin =
                scale_burnin_config_for_preview(*options.burnin, effective_scale, width);
            apply_burnins(buffer, options.metadata, scaled_burnin);
        } else {
            apply_burnins(buffer, options.metadata, *options.burnin);
        }
    }
    return {std::move(buffer), effective_scale};
}
} // namespace rk
