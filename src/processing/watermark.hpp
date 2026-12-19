#pragma once

#include "burnin.hpp"
#include "core/config.hpp"
#include <OpenImageIO/imagebuf.h>

namespace rk {
void apply_watermark(OIIO::ImageBuf &buffer, const WatermarkConfig &config,
                     const BurnInMetadata &metadata = {});
} // namespace rk
