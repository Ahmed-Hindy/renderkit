#include "image_reader.hpp"
#include "core/constants.hpp"
#include "core/exceptions.hpp"
#include "core/path_utils.hpp"
#include "oiio_cache.hpp"
#include <OpenImageIO/imagebufalgo.h>
#include <OpenImageIO/imageio.h>
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <mutex>
#include <set>

namespace rk {
namespace {
std::string trim(std::string value) {
    const auto start = value.find_first_not_of(" \t\r\n");
    if (start == std::string::npos)
        return {};
    return value.substr(start, value.find_last_not_of(" \t\r\n") - start + 1);
}
bool default_part(std::string part) {
    std::transform(part.begin(), part.end(), part.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return part == "rgba" || part == "beauty" || part == "default";
}
LayerMapEntry default_layer(const OIIO::ImageSpec &spec, int subimage) {
    int red = -1, green = -1, blue = -1, alpha = -1;
    std::vector<int> unlayered;
    for (int index = 0; index < static_cast<int>(spec.channelnames.size()); ++index) {
        auto name = spec.channelnames[index];
        if (name.find('.') != std::string::npos)
            continue;
        unlayered.push_back(index);
        std::transform(name.begin(), name.end(), name.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (name == "r" || name == "red")
            red = index;
        else if (name == "g" || name == "green")
            green = index;
        else if (name == "b" || name == "blue")
            blue = index;
        else if (name == "a" || name == "alpha")
            alpha = index;
    }
    if (red >= 0 && green >= 0 && blue >= 0) {
        std::vector<int> rgba{red, green, blue};
        if (alpha >= 0)
            rgba.push_back(alpha);
        return {subimage, std::move(rgba)};
    }
    if (!unlayered.empty() && unlayered.size() != spec.channelnames.size())
        return {subimage, std::move(unlayered)};
    return {subimage, {}};
}
std::optional<double> metadata_fps(const OIIO::ImageSpec &spec) {
    const auto parse_number = [](const std::string &raw) {
        const auto text = trim(raw);
        std::size_t end = 0;
        const double number = std::stod(text, &end);
        if (end != text.size() || !std::isfinite(number))
            throw std::invalid_argument("Invalid FPS metadata");
        return number;
    };
    for (auto key : constants::kFpsMetadataKeys) {
        auto *attr = spec.find_attribute(std::string(key));
        if (!attr)
            continue;
        try {
            if (attr->type().basetype == OIIO::TypeDesc::STRING) {
                const auto value = trim(attr->get_string());
                const auto slash = value.find('/');
                auto fps = parse_number(value.substr(0, slash));
                if (slash != std::string::npos) {
                    const auto denominator = parse_number(value.substr(slash + 1));
                    if (denominator == 0)
                        continue;
                    fps /= denominator;
                }
                return fps;
            }
            if (attr->type().basevalues() * attr->nvalues() >= 2) {
                auto ratio = [attr](auto sample) -> std::optional<double> {
                    using T = decltype(sample);
#if OIIO_VERSION_MAJOR >= 3
                    const auto values = attr->as_cspan<T>();
                    if (values.size() < 2 || values[1] == 0)
                        return {};
                    return static_cast<double>(values[0]) / static_cast<double>(values[1]);
#else
                    const auto *values = static_cast<const T *>(attr->data());
                    const auto count = attr->type().basevalues() * attr->nvalues();
                    if (!values || count < 2 || values[1] == 0)
                        return {};
                    return static_cast<double>(values[0]) / static_cast<double>(values[1]);
#endif
                };
                std::optional<double> value;
                switch (attr->type().basetype) {
                case OIIO::TypeDesc::INT:
                    value = ratio(int{});
                    break;
                case OIIO::TypeDesc::UINT:
                    value = ratio(static_cast<unsigned>(0));
                    break;
                case OIIO::TypeDesc::FLOAT:
                    value = ratio(float{});
                    break;
                case OIIO::TypeDesc::DOUBLE:
                    value = ratio(double{});
                    break;
                default:
                    break;
                }
                if (value && std::isfinite(*value))
                    return value;
                continue;
            }
            const auto value = attr->get_float();
            if (std::isfinite(value))
                return value;
        } catch (const std::exception &) {
        }
    }
    return {};
}
std::unique_ptr<OIIO::ImageInput> open_image(const std::filesystem::path &path) {
    auto input = OIIO::ImageInput::open(path_to_utf8(path));
    if (!input)
        throw ImageReadError("Could not open image: " + path_to_utf8(path) + ": " +
                             OIIO::geterror());
    return input;
}

struct FileStamp {
    std::int64_t mtime_ns = 0;
    std::uintmax_t file_size = 0;
    bool valid = false;

    bool operator==(const FileStamp &other) const = default;
};

FileStamp read_file_stamp(const std::filesystem::path &path) {
    std::error_code ec;
    const auto ftime = std::filesystem::last_write_time(path, ec);
    if (ec)
        return {};
    const auto size = std::filesystem::file_size(path, ec);
    if (ec)
        return {};
    const auto ns =
        std::chrono::duration_cast<std::chrono::nanoseconds>(ftime.time_since_epoch()).count();
    return {ns, size, true};
}

struct CachedFileInfo {
    FileStamp stamp;
    FileInfo info;
};

struct CachedLayerMap {
    FileStamp stamp;
    LayerMap layers;
};

struct ReaderCacheState {
    static constexpr std::size_t kMaxEntries = 8192;
    std::mutex mutex;
    std::unordered_map<std::string, CachedFileInfo> file_info;
    std::unordered_map<std::string, CachedLayerMap> layer_maps;
};

ReaderCacheState &reader_cache() {
    static ReaderCacheState state;
    return state;
}

std::vector<OIIO::ImageSpec> read_subimage_specs(const std::filesystem::path &path,
                                                 const std::string &utf8) {
    std::vector<OIIO::ImageSpec> specs;
    if (auto cache = shared_image_cache()) {
        const OIIO::ustring uname(utf8);
        OIIO::ImageSpec spec;
        for (int index = 0; cache->get_imagespec(uname, spec, index, 0, true); ++index) {
            if (spec.width <= 0 || spec.height <= 0) {
                specs.clear();
                break;
            }
            specs.push_back(std::move(spec));
            spec = OIIO::ImageSpec{};
            const int expected = specs.front().get_int_attribute("oiio:subimages", 0);
            if (expected > 0 && static_cast<int>(specs.size()) >= expected)
                break;
        }
        (void)cache->geterror();
    }
    if (specs.empty()) {
        auto input = open_image(path);
        OIIO::ImageSpec spec;
        for (int index = 0; input->seek_subimage(index, 0, spec); ++index) {
            specs.push_back(std::move(spec));
            spec = OIIO::ImageSpec{};
        }
        if (specs.empty())
            throw ImageReadError("Could not read image specification: " + utf8);
    }
    return specs;
}

FileInfo build_file_info(const std::vector<OIIO::ImageSpec> &specs) {
    const auto &first = specs.front();
    FileInfo info;
    info.width = first.width;
    info.height = first.height;
    info.channels = first.nchannels;
    info.fps = metadata_fps(first);
    std::optional<std::string> fallback_color_space;
    for (auto key : constants::kColorSpaceMetadataKeys) {
        auto *attr = first.find_attribute(std::string(key));
        if (attr) {
            auto value = trim(attr->get_string());
            if (!value.empty()) {
                std::string lower = value;
                std::transform(lower.begin(), lower.end(), lower.begin(),
                               [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                if (key == "oiio:ColorSpace" && lower == "linear") {
                    if (!fallback_color_space)
                        fallback_color_space = value;
                    continue;
                }
                info.color_space = value;
                break;
            }
        }
    }
    if (!info.color_space)
        info.color_space = fallback_color_space;
    std::set<std::string> layers;
    for (const auto &spec : specs) {
        auto part = trim(spec.get_string_attribute("name"));
        if (!part.empty())
            layers.insert(default_part(part) ? "RGBA" : part);
        for (const auto &channel : spec.channelnames) {
            const auto dot = channel.rfind('.');
            if (dot != std::string::npos)
                layers.insert(channel.substr(0, dot));
            else if (part.empty() || default_part(part))
                layers.insert("RGBA");
        }
    }
    info.subimages = static_cast<int>(specs.size());
    info.layers.assign(layers.begin(), layers.end());
    const auto rgba = std::find(info.layers.begin(), info.layers.end(), "RGBA");
    if (rgba != info.layers.end())
        std::rotate(info.layers.begin(), rgba, rgba + 1);
    return info;
}

LayerMap build_layer_map(const std::vector<OIIO::ImageSpec> &specs) {
    LayerMap result;
    std::optional<LayerMapEntry> default_entry;
    for (int index = 0; index < static_cast<int>(specs.size()); ++index) {
        const auto &spec = specs[index];
        const auto part = trim(spec.get_string_attribute("name"));
        if (!part.empty() && !default_part(part))
            result.try_emplace(part, LayerMapEntry{index, {}});
        else if (!default_entry)
            default_entry = default_layer(spec, index);
        std::unordered_map<std::string, std::vector<int>> prefixes;
        for (int channel = 0; channel < static_cast<int>(spec.channelnames.size()); ++channel) {
            const auto &name = spec.channelnames[channel];
            auto dot = name.find('.');
            if (dot != std::string::npos) {
                prefixes[name.substr(0, dot)].push_back(channel);
                const auto last_dot = name.rfind('.');
                if (last_dot != dot)
                    prefixes[name.substr(0, last_dot)].push_back(channel);
            }
        }
        for (auto &[name, channels] : prefixes)
            result.try_emplace(name, LayerMapEntry{index, std::move(channels)});
    }
    if (default_entry)
        result.try_emplace("RGBA", *default_entry);
    return result;
}
} // namespace

FileInfo OIIOReader::get_file_info(const std::filesystem::path &path) const {
    const std::string utf8 = path_to_utf8(path);
    const FileStamp stamp = read_file_stamp(path);
    bool stale_oiio = false;
    if (stamp.valid) {
        auto &cache = reader_cache();
        std::lock_guard lock(cache.mutex);
        if (const auto it = cache.file_info.find(utf8); it != cache.file_info.end()) {
            if (it->second.stamp == stamp)
                return it->second.info;
            cache.file_info.erase(it);
            cache.layer_maps.erase(utf8);
            stale_oiio = true;
        }
    }
    if (stale_oiio) {
        if (auto ic = shared_image_cache())
            ic->invalidate(OIIO::ustring(utf8), true);
    }

    const auto specs = read_subimage_specs(path, utf8);
    FileInfo info = build_file_info(specs);
    if (stamp.valid) {
        LayerMap layer_map = build_layer_map(specs);
        auto &cache = reader_cache();
        std::lock_guard lock(cache.mutex);
        if (cache.file_info.size() >= ReaderCacheState::kMaxEntries)
            cache.file_info.clear();
        if (cache.layer_maps.size() >= ReaderCacheState::kMaxEntries)
            cache.layer_maps.clear();
        cache.file_info.insert_or_assign(utf8, CachedFileInfo{stamp, info});
        cache.layer_maps.insert_or_assign(utf8, CachedLayerMap{stamp, std::move(layer_map)});
    }
    return info;
}

LayerMap OIIOReader::get_layer_map(const std::filesystem::path &path) const {
    const std::string utf8 = path_to_utf8(path);
    const FileStamp stamp = read_file_stamp(path);
    bool stale_oiio = false;
    if (stamp.valid) {
        auto &cache = reader_cache();
        std::lock_guard lock(cache.mutex);
        if (const auto it = cache.layer_maps.find(utf8); it != cache.layer_maps.end()) {
            if (it->second.stamp == stamp)
                return it->second.layers;
            cache.layer_maps.erase(it);
            cache.file_info.erase(utf8);
            stale_oiio = true;
        }
    }
    if (stale_oiio) {
        if (auto ic = shared_image_cache())
            ic->invalidate(OIIO::ustring(utf8), true);
    }

    const auto specs = read_subimage_specs(path, utf8);
    LayerMap result = build_layer_map(specs);
    if (stamp.valid) {
        FileInfo info = build_file_info(specs);
        auto &cache = reader_cache();
        std::lock_guard lock(cache.mutex);
        if (cache.file_info.size() >= ReaderCacheState::kMaxEntries)
            cache.file_info.clear();
        if (cache.layer_maps.size() >= ReaderCacheState::kMaxEntries)
            cache.layer_maps.clear();
        cache.file_info.insert_or_assign(utf8, CachedFileInfo{stamp, std::move(info)});
        cache.layer_maps.insert_or_assign(utf8, CachedLayerMap{stamp, result});
    }
    return result;
}

OIIO::ImageBuf OIIOReader::read_subimagebuf(const std::filesystem::path &path,
                                            int subimage_index) const {
    OIIO::ImageBuf buffer(path_to_utf8(path), subimage_index, 0, shared_image_cache());
    if (!buffer.read(subimage_index, 0, true, OIIO::TypeDesc::FLOAT))
        throw ImageReadError("Could not read image: " + path_to_utf8(path) + ": " +
                             buffer.geterror());
    return buffer;
}

OIIO::ImageBuf OIIOReader::read_imagebuf(const std::filesystem::path &path,
                                         const std::optional<std::string> &layer) const {
    auto layers = get_layer_map(path);
    const bool explicit_layer = layer && !layer->empty();
    auto it = layers.find(explicit_layer ? *layer : "RGBA");
    if (it == layers.end() && !explicit_layer)
        return read_subimagebuf(path, 0);
    if (it == layers.end())
        throw ImageReadError("Image layer not found: " + *layer);
    auto buffer = read_subimagebuf(path, it->second.subimage_index);
    if (it->second.channel_indices.empty())
        return buffer;
    auto result = OIIO::ImageBufAlgo::channels(
        buffer, static_cast<int>(it->second.channel_indices.size()), it->second.channel_indices);
    if (result.has_error())
        throw ImageReadError("Could not extract layer: " + result.geterror());
    return result;
}

std::optional<double> OIIOReader::get_metadata_fps(const std::filesystem::path &path) const {
    return get_file_info(path).fps;
}

void OIIOReader::clear_caches() {
    {
        auto &cache = reader_cache();
        std::lock_guard lock(cache.mutex);
        cache.file_info.clear();
        cache.layer_maps.clear();
    }
    if (auto ic = shared_image_cache())
        ic->invalidate_all(true);
}
} // namespace rk
