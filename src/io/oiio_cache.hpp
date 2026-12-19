#pragma once
#include <memory>

#include <OpenImageIO/imagecache.h>

namespace rk {
#if OIIO_VERSION_MAJOR >= 3
std::shared_ptr<OIIO::ImageCache> shared_image_cache();
#else
OIIO::ImageCache *shared_image_cache();
#endif
} // namespace rk
