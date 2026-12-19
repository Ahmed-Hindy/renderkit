#include "oiio_cache.hpp"

namespace rk {
#if OIIO_VERSION_MAJOR >= 3
std::shared_ptr<OIIO::ImageCache> shared_image_cache() {
    static auto cache = OIIO::ImageCache::create(false);
    return cache;
}
#else
OIIO::ImageCache *shared_image_cache() {
    static auto *cache = OIIO::ImageCache::create(false);
    return cache;
}
#endif
} // namespace rk
