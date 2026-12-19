#pragma once

#include "burnin.hpp"
#include "core/config.hpp"
#include <OpenImageIO/imagebuf.h>

namespace rk {
OIIO::ImageBuf render_slate_frame(const SlateConfig &config, int width, int height,
                                  const BurnInMetadata &metadata = {});
} // namespace rk
