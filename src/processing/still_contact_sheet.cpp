#include "still_contact_sheet.hpp"
#include "contact_sheet.hpp"
#include "core/exceptions.hpp"
#include "core/path_utils.hpp"
#include "core/sequence.hpp"
#include "font.hpp"
#include "io/image_reader.hpp"
#include "scaler.hpp"
#include <OpenImageIO/imagebufalgo.h>
#include <algorithm>
#include <array>
#include <filesystem>
#include <vector>

namespace rk {
namespace {
OIIO::ImageBuf to_rgb_buf(const OIIO::ImageBuf &buf) {
    const int nchannels = buf.nchannels();
    if (nchannels == 3)
        return buf;
    std::array<int, 3> order{};
    if (nchannels >= 3)
        order = {0, 1, 2};
    else if (nchannels == 2)
        order = {0, 1, 1};
    else if (nchannels == 1)
        order = {0, 0, 0};
    else
        throw ImageReadError("Unsupported channel count for contact sheet frame");
    auto rgb = OIIO::ImageBufAlgo::channels(buf, 3, order);
    if (rgb.has_error())
        throw ImageReadError("Failed to convert contact sheet frame to RGB: " + rgb.geterror());
    return rgb;
}
} // namespace

void write_sequence_contact_sheet(const std::string &input_pattern,
                                  const std::filesystem::path &output_path,
                                  const ContactSheetConfig &config,
                                  const std::optional<std::string> &layer,
                                  std::optional<int> start_frame, std::optional<int> end_frame) {
    config.validate();
    const FrameSequence sequence = SequenceDetector::detect_sequence(input_pattern);
    std::vector<int> frames;
    frames.reserve(sequence.frame_numbers.size());
    for (int frame : sequence.frame_numbers) {
        if ((!start_frame || frame >= *start_frame) && (!end_frame || frame <= *end_frame))
            frames.push_back(frame);
    }
    if (frames.empty())
        throw ConfigurationError("No frames found in specified range");

    OIIOReader reader;
    auto first_buf =
        to_rgb_buf(reader.read_imagebuf(sequence.get_file_path(frames.front()), layer));
    const auto [thumb_w, thumb_h] =
        config.resolve_layer_size(first_buf.spec().width, first_buf.spec().height);
    const auto [label_gap, label_h] = contact_sheet_label_metrics(config);
    const int padding = config.padding;
    const int cell_w = thumb_w + padding * 2;
    const int cell_h = thumb_h + padding * 2 + label_h;
    const int rows = (static_cast<int>(frames.size()) + config.columns - 1) / config.columns;

    OIIO::ImageBuf canvas(
        OIIO::ImageSpec(cell_w * config.columns, cell_h * rows, 3, OIIO::TypeDesc::FLOAT));
    if (!OIIO::ImageBufAlgo::fill(canvas, OIIO::cspan<float>(config.background_color)))
        throw ImageReadError("Failed to initialize contact sheet canvas: " + canvas.geterror());

    const std::string font = default_font();
    constexpr std::array<float, 4> kLabelColor{1.0f, 1.0f, 1.0f, 1.0f};

    for (std::size_t index = 0; index < frames.size(); ++index) {
        const int frame_number = frames[index];
        auto buf =
            (index == 0)
                ? std::move(first_buf)
                : to_rgb_buf(reader.read_imagebuf(sequence.get_file_path(frame_number), layer));
        if (buf.spec().width != thumb_w || buf.spec().height != thumb_h)
            buf = ImageScaler::scale_buf(buf, thumb_w, thumb_h);

        const int col = static_cast<int>(index % static_cast<std::size_t>(config.columns));
        const int row = static_cast<int>(index / static_cast<std::size_t>(config.columns));
        const int x = col * cell_w + padding;
        const int y = row * cell_h + padding;

        if (!OIIO::ImageBufAlgo::paste(canvas, x, y, 0, 0, buf))
            throw ImageReadError("Failed to paste frame " + std::to_string(frame_number) + ": " +
                                 canvas.geterror());

        if (config.show_labels) {
            const int baseline = y + thumb_h + label_gap + config.font_size -
                                 std::max(2, static_cast<int>(config.font_size * 0.2));
            if (!OIIO::ImageBufAlgo::render_text(canvas, x, baseline, std::to_string(frame_number),
                                                 config.font_size, font,
                                                 OIIO::cspan<float>(kLabelColor)))
                throw ImageReadError("Failed to render frame label " +
                                     std::to_string(frame_number) + ": " + canvas.geterror());
        }
    }

    if (!output_path.parent_path().empty()) {
        std::error_code ec;
        std::filesystem::create_directories(output_path.parent_path(), ec);
        if (ec)
            throw ImageReadError("Could not create contact sheet directory: " + ec.message());
    }
    if (!canvas.write(path_to_utf8(output_path)))
        throw ImageReadError("Failed to write contact sheet: " + canvas.geterror());
}
} // namespace rk
