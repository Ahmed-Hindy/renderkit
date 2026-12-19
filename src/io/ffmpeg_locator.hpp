#pragma once

#include <QString>

namespace rk {
QString discover_ffmpeg();
QString discover_ffprobe(bool required = false);
} // namespace rk
