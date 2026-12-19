#include "slate.hpp"
#include "core/exceptions.hpp"
#include "font.hpp"
#include <OpenImageIO/imagebufalgo.h>
#include <QDate>
#include <algorithm>
#include <array>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace rk {
namespace {
constexpr std::array<float, 4> kAccentRuleColor{0.28f, 0.56f, 0.96f, 1.0f};
constexpr std::array<float, 4> kTitleColor{0.96f, 0.97f, 0.99f, 1.0f};
constexpr std::array<float, 4> kLabelColor{0.62f, 0.67f, 0.76f, 1.0f};
constexpr std::array<float, 4> kValueColor{0.92f, 0.94f, 0.97f, 1.0f};
constexpr std::array<float, 4> kNotesColor{0.82f, 0.85f, 0.90f, 1.0f};

std::string format_fps(double fps) {
    if (fps <= 0.0)
        return {};
    std::ostringstream out;
    out << fps;
    return out.str();
}

void draw_text(OIIO::ImageBuf &buf, int x, int y, const std::string &text, int font_size,
               const std::string &font, const std::array<float, 4> &color) {
    if (!OIIO::ImageBufAlgo::render_text(buf, x, y, text, font_size, font,
                                         OIIO::cspan<float>(color)))
        throw RenderKitError("Failed to render slate text '" + text + "': " + buf.geterror());
}
} // namespace

OIIO::ImageBuf render_slate_frame(const SlateConfig &config, int width, int height,
                                  const BurnInMetadata &metadata) {
    if (width <= 0 || height <= 0)
        throw ConfigurationError("Slate dimensions must be positive");

    OIIO::ImageBuf buf(OIIO::ImageSpec(width, height, 4, OIIO::TypeDesc::FLOAT));
    if (!OIIO::ImageBufAlgo::fill(buf, OIIO::cspan<float>(config.background_color)))
        throw RenderKitError("Failed to fill slate background: " + buf.geterror());

    const std::string font = default_font();
    const int margin_x = std::max(16, static_cast<int>(width * 0.07));
    const int margin_y = std::max(16, static_cast<int>(height * 0.10));
    const int title_font_size = std::clamp(static_cast<int>(height * 0.055), 14, 64);
    const int body_font_size = std::clamp(static_cast<int>(height * 0.028), 10, 32);
    const int row_step = body_font_size + std::max(6, static_cast<int>(body_font_size * 0.55));

    const std::string show = !config.show.empty() ? config.show : metadata.show;
    const std::string shot = !config.shot.empty() ? config.shot : metadata.shot;
    const std::string artist = !config.artist.empty() ? config.artist : metadata.artist;
    const std::string title =
        !config.title.empty() ? config.title : (!shot.empty() ? shot : std::string("SLATE"));
    const std::string date_val = !metadata.date.empty()
                                     ? metadata.date
                                     : QDate::currentDate().toString("yyyy-MM-dd").toStdString();
    const std::string frame_range = metadata.frame_range;
    const std::string fps_val = format_fps(metadata.fps);
    const std::string resolution = !metadata.resolution.empty()
                                       ? metadata.resolution
                                       : (std::to_string(width) + "x" + std::to_string(height));
    const std::string colorspace = metadata.colorspace;
    const std::string notes = config.notes;

    int cursor_y = std::min(std::max(1, height - 1), margin_y + title_font_size);
    draw_text(buf, margin_x, cursor_y, title, title_font_size, font, kTitleColor);

    const int rule_top = std::min(std::max(1, height - 2),
                                  cursor_y + std::max(8, static_cast<int>(title_font_size * 0.35)));
    const int rule_height = std::max(2, static_cast<int>(height * 0.004));
    const int rule_bottom = std::min(height, rule_top + rule_height);
    const int rule_right = std::max(margin_x + 1, width - margin_x);
    if (rule_top < rule_bottom && margin_x < rule_right) {
        const OIIO::ROI rule_roi(margin_x, rule_right, rule_top, rule_bottom, 0, 1, 0, 4);
        if (!OIIO::ImageBufAlgo::fill(buf, OIIO::cspan<float>(kAccentRuleColor), rule_roi))
            throw RenderKitError("Failed to draw slate accent rule: " + buf.geterror());
    }

    cursor_y = rule_bottom + row_step + std::max(8, static_cast<int>(body_font_size * 0.5));
    const int label_col_x = margin_x;
    const int value_col_x =
        std::min(width - margin_x, margin_x + std::max(90, static_cast<int>(width * 0.16)));

    const std::vector<std::pair<std::string, std::string>> rows{
        {"SHOW", show},
        {"SHOT", shot},
        {"ARTIST", artist},
        {"DATE", date_val},
        {"FRAMES", frame_range},
        {"FPS", fps_val},
        {"RESOLUTION", resolution},
        {"COLORSPACE", colorspace},
    };

    for (const auto &[label, value] : rows) {
        if (value.empty())
            continue;
        if (cursor_y >= height - margin_y)
            break;
        draw_text(buf, label_col_x, cursor_y, label, body_font_size, font, kLabelColor);
        draw_text(buf, value_col_x, cursor_y, value, body_font_size, font, kValueColor);
        cursor_y += row_step;
    }

    if (!notes.empty() && cursor_y < height - margin_y) {
        cursor_y =
            std::min(height - 1, cursor_y + std::max(4, static_cast<int>(body_font_size * 0.35)));
        if (cursor_y < height - margin_y) {
            draw_text(buf, label_col_x, cursor_y, "NOTES", body_font_size, font, kLabelColor);
            std::istringstream stream(notes);
            std::string line;
            while (std::getline(stream, line)) {
                if (cursor_y >= height - margin_y)
                    break;
                draw_text(buf, value_col_x, cursor_y, line, body_font_size, font, kNotesColor);
                cursor_y += row_step;
            }
        }
    }

    return buf;
}
} // namespace rk
