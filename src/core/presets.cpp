#include "presets.hpp"
#include "exceptions.hpp"
#include "path_utils.hpp"
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QJsonValue>
#include <QString>
#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <limits>
#include <optional>
#include <string>
#include <vector>

namespace rk {
namespace {
constexpr int kPresetSchemaVersion = 1;

std::string lower_ascii(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
}

bool is_exact_int(const QJsonValue &val, int &out) {
    if (!val.isDouble() || val.isBool())
        return false;
    const double d = val.toDouble();
    if (!std::isfinite(d) || std::floor(d) != d)
        return false;
    if (d < static_cast<double>(std::numeric_limits<int>::min()) ||
        d > static_cast<double>(std::numeric_limits<int>::max()))
        return false;
    out = static_cast<int>(d);
    return true;
}

bool is_finite_double(const QJsonValue &val, double &out) {
    if (!val.isDouble() || val.isBool())
        return false;
    const double d = val.toDouble();
    if (!std::isfinite(d))
        return false;
    out = d;
    return true;
}

int require_int(const QJsonObject &obj, const char *key) {
    const auto val = obj.value(QLatin1String(key));
    int out = 0;
    if (!is_exact_int(val, out))
        throw PresetError(std::string("Preset '") + key + "' must be an integer.");
    return out;
}

int optional_int_or(const QJsonObject &obj, const char *key, int fallback) {
    if (!obj.contains(QLatin1String(key)))
        return fallback;
    const auto val = obj.value(QLatin1String(key));
    if (val.isNull())
        return fallback;
    int out = 0;
    if (!is_exact_int(val, out))
        throw PresetError(std::string("Preset '") + key + "' must be an integer.");
    return out;
}

std::optional<int> optional_nullable_int(const QJsonObject &obj, const char *key) {
    const auto val = obj.value(QLatin1String(key));
    if (val.isNull() || val.isUndefined())
        return std::nullopt;
    int out = 0;
    if (!is_exact_int(val, out))
        throw PresetError(std::string("Preset '") + key + "' must be an integer or null.");
    return out;
}

std::optional<double> optional_nullable_double(const QJsonObject &obj, const char *key) {
    const auto val = obj.value(QLatin1String(key));
    if (val.isNull() || val.isUndefined())
        return std::nullopt;
    double out = 0.0;
    if (!is_finite_double(val, out))
        throw PresetError(std::string("Preset '") + key + "' must be a number or null.");
    return out;
}

std::optional<std::string> optional_nullable_string(const QJsonObject &obj, const char *key) {
    const auto val = obj.value(QLatin1String(key));
    if (val.isNull() || val.isUndefined())
        return std::nullopt;
    if (!val.isString())
        throw PresetError(std::string("Preset '") + key + "' must be a string or null.");
    return val.toString().toStdString();
}

std::string require_string(const QJsonObject &obj, const char *key) {
    const auto val = obj.value(QLatin1String(key));
    if (!val.isString())
        throw PresetError(std::string("Preset '") + key + "' must be a string.");
    return val.toString().toStdString();
}

std::string optional_string_or(const QJsonObject &obj, const char *key,
                               const std::string &fallback) {
    if (!obj.contains(QLatin1String(key)))
        return fallback;
    const auto val = obj.value(QLatin1String(key));
    if (val.isNull())
        return fallback;
    if (!val.isString())
        throw PresetError(std::string("Preset '") + key + "' must be a string.");
    return val.toString().toStdString();
}

bool optional_bool_or(const QJsonObject &obj, const char *key, bool fallback) {
    if (!obj.contains(QLatin1String(key)))
        return fallback;
    const auto val = obj.value(QLatin1String(key));
    if (!val.isBool())
        throw PresetError(std::string("Preset '") + key + "' must be a boolean.");
    return val.toBool();
}

std::string color_space_preset_to_string(ColorSpacePreset preset) {
    switch (preset) {
    case ColorSpacePreset::LinearToSrgb:
        return "linear_to_srgb";
    case ColorSpacePreset::LinearToRec709:
        return "linear_to_rec709";
    case ColorSpacePreset::SrgbToLinear:
        return "srgb_to_linear";
    case ColorSpacePreset::NoConversion:
        return "no_conversion";
    case ColorSpacePreset::OcioConversion:
        return "ocio_conversion";
    }
    throw PresetError("Unsupported ColorSpacePreset enum value.");
}

ColorSpacePreset parse_color_space_preset(const std::string &raw) {
    const auto normalized = lower_ascii(raw);
    if (normalized == "linear_to_srgb")
        return ColorSpacePreset::LinearToSrgb;
    if (normalized == "linear_to_rec709")
        return ColorSpacePreset::LinearToRec709;
    if (normalized == "srgb_to_linear")
        return ColorSpacePreset::SrgbToLinear;
    if (normalized == "no_conversion")
        return ColorSpacePreset::NoConversion;
    if (normalized == "ocio_conversion")
        return ColorSpacePreset::OcioConversion;
    throw PresetError("Invalid color_space_preset '" + raw + "' in preset.");
}

QJsonArray float3_to_json(const std::array<float, 3> &c) {
    return QJsonArray{static_cast<double>(c[0]), static_cast<double>(c[1]),
                      static_cast<double>(c[2])};
}

QJsonArray float4_to_json(const std::array<float, 4> &c) {
    return QJsonArray{static_cast<double>(c[0]), static_cast<double>(c[1]),
                      static_cast<double>(c[2]), static_cast<double>(c[3])};
}

std::array<float, 3> parse_float3(const QJsonValue &val, const char *context) {
    if (!val.isArray())
        throw PresetError(std::string(context) + " must have 3 numeric components.");
    const auto arr = val.toArray();
    if (arr.size() != 3)
        throw PresetError(std::string(context) + " must have 3 numeric components.");
    std::array<float, 3> out{};
    for (int i = 0; i < 3; ++i) {
        double d = 0.0;
        if (!is_finite_double(arr.at(i), d))
            throw PresetError(std::string(context) + " must have 3 numeric components.");
        out[static_cast<std::size_t>(i)] = static_cast<float>(d);
    }
    return out;
}

std::array<float, 4> parse_float4_or_3(const QJsonValue &val, const char *context,
                                       bool allow_three) {
    if (!val.isArray())
        throw PresetError(std::string(context) + " must be a numeric color array.");
    const auto arr = val.toArray();
    if (arr.size() != 4 && !(allow_three && arr.size() == 3)) {
        throw PresetError(std::string(context) + (allow_three
                                                      ? " must have 3 or 4 numeric components."
                                                      : " must have 4 numeric components."));
    }
    std::array<float, 4> out{0.0f, 0.0f, 0.0f, 1.0f};
    for (int i = 0; i < arr.size(); ++i) {
        double d = 0.0;
        if (!is_finite_double(arr.at(i), d))
            throw PresetError(std::string(context) + " must contain finite numbers.");
        out[static_cast<std::size_t>(i)] = static_cast<float>(d);
    }
    return out;
}

QJsonValue serialize_burnin_config(const std::optional<BurnInConfig> &cfg) {
    if (!cfg)
        return QJsonValue::Null;
    QJsonArray elements;
    for (const auto &el : cfg->elements) {
        QJsonObject item;
        item.insert(QStringLiteral("text_template"), QString::fromStdString(el.text_template));
        item.insert(QStringLiteral("x"), el.x);
        item.insert(QStringLiteral("y"), el.y);
        item.insert(QStringLiteral("font"), QString::fromStdString(el.font));
        item.insert(QStringLiteral("font_size"), el.font_size);
        item.insert(QStringLiteral("color"), float3_to_json(el.color));
        item.insert(QStringLiteral("alignment"), QString::fromStdString(el.alignment));
        item.insert(QStringLiteral("zone"),
                    el.zone ? QJsonValue(QString::fromStdString(*el.zone)) : QJsonValue::Null);
        elements.append(item);
    }
    QJsonObject obj;
    obj.insert(QStringLiteral("elements"), elements);
    obj.insert(QStringLiteral("use_background"), cfg->use_background);
    obj.insert(QStringLiteral("background_opacity"), cfg->background_opacity);
    return obj;
}

std::optional<BurnInConfig> deserialize_burnin_config(const QJsonValue &raw) {
    if (raw.isNull())
        return std::nullopt;
    if (!raw.isObject())
        throw PresetError("Preset 'burnin_config' must be an object or null.");
    const auto obj = raw.toObject();
    BurnInConfig cfg;
    cfg.use_background = optional_bool_or(obj, "use_background", true);
    cfg.background_opacity = optional_int_or(obj, "background_opacity", 30);

    if (obj.contains(QStringLiteral("elements"))) {
        const auto raw_elements = obj.value(QStringLiteral("elements"));
        if (!raw_elements.isArray())
            throw PresetError("Preset 'burnin_config.elements' must be a list.");
        const auto arr = raw_elements.toArray();
        for (const auto &entry : arr) {
            if (!entry.isObject())
                throw PresetError("Each burn-in element in preset must be an object.");
            const auto el_obj = entry.toObject();
            BurnInElement el;
            el.text_template = require_string(el_obj, "text_template");
            el.x = optional_int_or(el_obj, "x", 50);
            el.y = optional_int_or(el_obj, "y", 50);
            el.font = optional_string_or(el_obj, "font", "");
            el.font_size = optional_int_or(el_obj, "font_size", 24);
            if (el_obj.contains(QStringLiteral("color")) &&
                !el_obj.value(QStringLiteral("color")).isNull()) {
                el.color =
                    parse_float3(el_obj.value(QStringLiteral("color")), "Burn-in element 'color'");
            }
            el.alignment = optional_string_or(el_obj, "alignment", "left");
            if (el_obj.contains(QStringLiteral("zone")))
                el.zone = optional_nullable_string(el_obj, "zone");
            cfg.elements.push_back(std::move(el));
        }
    }

    try {
        cfg.validate();
    } catch (const ConfigurationError &e) {
        throw PresetError(std::string("Invalid burn-in configuration in preset: ") + e.what());
    }
    return cfg;
}

QJsonValue serialize_contact_sheet_config(const std::optional<ContactSheetConfig> &cfg) {
    if (!cfg)
        return QJsonValue::Null;
    QJsonObject obj;
    obj.insert(QStringLiteral("columns"), cfg->columns);
    obj.insert(QStringLiteral("thumbnail_width"),
               cfg->thumbnail_width ? QJsonValue(*cfg->thumbnail_width) : QJsonValue::Null);
    obj.insert(QStringLiteral("padding"), cfg->padding);
    obj.insert(QStringLiteral("background_color"), float4_to_json(cfg->background_color));
    obj.insert(QStringLiteral("show_labels"), cfg->show_labels);
    obj.insert(QStringLiteral("font_size"), cfg->font_size);
    obj.insert(QStringLiteral("layer_width"),
               cfg->layer_width ? QJsonValue(*cfg->layer_width) : QJsonValue::Null);
    obj.insert(QStringLiteral("layer_height"),
               cfg->layer_height ? QJsonValue(*cfg->layer_height) : QJsonValue::Null);
    return obj;
}

std::optional<ContactSheetConfig> deserialize_contact_sheet_config(const QJsonValue &raw) {
    if (raw.isNull())
        return std::nullopt;
    if (!raw.isObject())
        throw PresetError("Preset 'contact_sheet_config' must be an object or null.");
    const auto obj = raw.toObject();
    ContactSheetConfig cfg;
    cfg.columns = optional_int_or(obj, "columns", 4);
    if (obj.contains(QStringLiteral("thumbnail_width")))
        cfg.thumbnail_width = optional_nullable_int(obj, "thumbnail_width");
    cfg.padding = optional_int_or(obj, "padding", 4);
    if (obj.contains(QStringLiteral("background_color")) &&
        !obj.value(QStringLiteral("background_color")).isNull()) {
        cfg.background_color = parse_float4_or_3(obj.value(QStringLiteral("background_color")),
                                                 "Contact sheet 'background_color'", true);
    }
    cfg.show_labels = optional_bool_or(obj, "show_labels", true);
    cfg.font_size = optional_int_or(obj, "font_size", 16);
    if (obj.contains(QStringLiteral("layer_width")))
        cfg.layer_width = optional_nullable_int(obj, "layer_width");
    if (obj.contains(QStringLiteral("layer_height")))
        cfg.layer_height = optional_nullable_int(obj, "layer_height");

    try {
        cfg.validate();
    } catch (const ConfigurationError &e) {
        throw PresetError(std::string("Invalid contact sheet configuration in preset: ") +
                          e.what());
    }
    return cfg;
}

QJsonValue serialize_slate_config(const std::optional<SlateConfig> &cfg) {
    if (!cfg)
        return QJsonValue::Null;
    QJsonObject obj;
    obj.insert(QStringLiteral("enabled"), cfg->enabled);
    obj.insert(QStringLiteral("title"), QString::fromStdString(cfg->title));
    obj.insert(QStringLiteral("show"), QString::fromStdString(cfg->show));
    obj.insert(QStringLiteral("shot"), QString::fromStdString(cfg->shot));
    obj.insert(QStringLiteral("artist"), QString::fromStdString(cfg->artist));
    obj.insert(QStringLiteral("notes"), QString::fromStdString(cfg->notes));
    obj.insert(QStringLiteral("background_color"), float4_to_json(cfg->background_color));
    return obj;
}

std::optional<SlateConfig> deserialize_slate_config(const QJsonValue &raw) {
    if (raw.isNull())
        return std::nullopt;
    if (!raw.isObject())
        throw PresetError("Preset 'slate_config' must be an object or null.");
    const auto obj = raw.toObject();
    SlateConfig cfg;
    cfg.enabled = optional_bool_or(obj, "enabled", true);
    cfg.title = optional_string_or(obj, "title", "");
    cfg.show = optional_string_or(obj, "show", "");
    cfg.shot = optional_string_or(obj, "shot", "");
    cfg.artist = optional_string_or(obj, "artist", "");
    cfg.notes = optional_string_or(obj, "notes", "");
    if (obj.contains(QStringLiteral("background_color")) &&
        !obj.value(QStringLiteral("background_color")).isNull()) {
        cfg.background_color = parse_float4_or_3(obj.value(QStringLiteral("background_color")),
                                                 "Slate 'background_color'", false);
    }
    return cfg;
}

QJsonValue serialize_watermark_config(const std::optional<WatermarkConfig> &cfg) {
    if (!cfg)
        return QJsonValue::Null;
    QJsonObject obj;
    obj.insert(QStringLiteral("text"), QString::fromStdString(cfg->text));
    obj.insert(QStringLiteral("opacity"), cfg->opacity);
    obj.insert(QStringLiteral("font_size"), cfg->font_size);
    obj.insert(QStringLiteral("tiled"), cfg->tiled);
    obj.insert(QStringLiteral("spacing"), cfg->spacing);
    return obj;
}

std::optional<WatermarkConfig> deserialize_watermark_config(const QJsonValue &raw) {
    if (raw.isNull())
        return std::nullopt;
    if (!raw.isObject())
        throw PresetError("Preset 'watermark_config' must be an object or null.");
    const auto obj = raw.toObject();
    WatermarkConfig cfg;
    cfg.text = require_string(obj, "text");
    cfg.opacity = optional_int_or(obj, "opacity", 25);
    cfg.font_size = optional_int_or(obj, "font_size", 36);
    cfg.tiled = optional_bool_or(obj, "tiled", false);
    cfg.spacing = optional_int_or(obj, "spacing", 240);
    try {
        cfg.validate();
    } catch (const ConfigurationError &e) {
        throw PresetError(std::string("Invalid watermark configuration in preset: ") + e.what());
    }
    return cfg;
}

QJsonObject read_preset_object(const std::filesystem::path &path) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec))
        throw PresetError("Failed to read preset file '" + path_to_utf8(path) +
                          "': file not found.");
    QFile file(QString::fromStdString(path_to_utf8(path)));
    if (!file.open(QIODevice::ReadOnly))
        throw PresetError("Failed to read preset file '" + path_to_utf8(path) +
                          "': " + file.errorString().toStdString());
    const auto raw_bytes = file.readAll();
    QJsonParseError parse_error{};
    const auto doc = QJsonDocument::fromJson(raw_bytes, &parse_error);
    if (parse_error.error != QJsonParseError::NoError)
        throw PresetError("Invalid JSON in preset file '" + path_to_utf8(path) +
                          "': " + parse_error.errorString().toStdString());
    if (!doc.isObject())
        throw PresetError("Preset file '" + path_to_utf8(path) + "' must contain a JSON object.");
    const auto obj = doc.object();
    if (!obj.contains(QStringLiteral("schema_version")))
        throw PresetError("Preset file '" + path_to_utf8(path) + "' is missing schema_version.");
    int version = 0;
    if (!is_exact_int(obj.value(QStringLiteral("schema_version")), version) ||
        version != kPresetSchemaVersion) {
        throw PresetError("Unsupported preset schema_version; expected " +
                          std::to_string(kPresetSchemaVersion) + ".");
    }
    return obj;
}

void validate_preset_config_fields(const ConversionConfig &cfg) {
    if (cfg.prefetch_workers <= 0)
        throw PresetError("Preset prefetch_workers must be greater than 0.");
    if (cfg.fps && (!std::isfinite(*cfg.fps) || *cfg.fps <= 0.0))
        throw PresetError("Preset fps must be greater than 0.");
    if (cfg.width && *cfg.width <= 0)
        throw PresetError("Preset width must be greater than 0.");
    if (cfg.height && *cfg.height <= 0)
        throw PresetError("Preset height must be greater than 0.");
    if (cfg.bitrate && *cfg.bitrate <= 0)
        throw PresetError("Preset bitrate must be greater than 0.");
    if (cfg.quality < 0 || cfg.quality > 10)
        throw PresetError("Preset quality must be between 0 and 10.");
    if (!std::isfinite(cfg.exposure))
        throw PresetError("Preset exposure must be finite.");
    if (!std::isfinite(cfg.gamma) || cfg.gamma <= 0.0)
        throw PresetError("Preset gamma must be greater than 0.");
    if (cfg.start_frame && cfg.end_frame && *cfg.start_frame > *cfg.end_frame)
        throw PresetError("Preset start_frame must be <= end_frame.");
    if (cfg.contact_sheet_mode && !cfg.contact_sheet_config)
        throw PresetError(
            "Preset contact_sheet_config is required when contact_sheet_mode is true.");
}
} // namespace

void apply_preset_file(const std::filesystem::path &path, ConversionConfig &config) {
    const auto obj = read_preset_object(path);
    ConversionConfig updated = config;

    if (obj.contains(QStringLiteral("prefetch_workers")) &&
        !obj.value(QStringLiteral("prefetch_workers")).isNull()) {
        updated.prefetch_workers = require_int(obj, "prefetch_workers");
    }
    if (obj.contains(QStringLiteral("fps")))
        updated.fps = optional_nullable_double(obj, "fps");
    if (obj.contains(QStringLiteral("color_space_preset")) &&
        !obj.value(QStringLiteral("color_space_preset")).isNull()) {
        updated.color_space_preset =
            parse_color_space_preset(require_string(obj, "color_space_preset"));
    }
    if (obj.contains(QStringLiteral("width")))
        updated.width = optional_nullable_int(obj, "width");
    if (obj.contains(QStringLiteral("height")))
        updated.height = optional_nullable_int(obj, "height");
    if (obj.contains(QStringLiteral("codec")) && !obj.value(QStringLiteral("codec")).isNull())
        updated.codec = require_string(obj, "codec");
    if (obj.contains(QStringLiteral("bitrate")))
        updated.bitrate = optional_nullable_int(obj, "bitrate");
    if (obj.contains(QStringLiteral("quality")) && !obj.value(QStringLiteral("quality")).isNull())
        updated.quality = require_int(obj, "quality");
    if (obj.contains(QStringLiteral("layer")))
        updated.layer = optional_nullable_string(obj, "layer");
    if (obj.contains(QStringLiteral("start_frame")))
        updated.start_frame = optional_nullable_int(obj, "start_frame");
    if (obj.contains(QStringLiteral("end_frame")))
        updated.end_frame = optional_nullable_int(obj, "end_frame");
    if (obj.contains(QStringLiteral("explicit_input_color_space")))
        updated.explicit_input_color_space =
            optional_nullable_string(obj, "explicit_input_color_space");
    if (obj.contains(QStringLiteral("ocio_config_path")))
        updated.ocio_config_path = optional_nullable_string(obj, "ocio_config_path");
    if (obj.contains(QStringLiteral("ocio_display")))
        updated.ocio_display = optional_nullable_string(obj, "ocio_display");
    if (obj.contains(QStringLiteral("ocio_view")))
        updated.ocio_view = optional_nullable_string(obj, "ocio_view");
    if (obj.contains(QStringLiteral("ocio_output_space")))
        updated.ocio_output_space = optional_nullable_string(obj, "ocio_output_space");
    if (obj.contains(QStringLiteral("exposure")) &&
        !obj.value(QStringLiteral("exposure")).isNull()) {
        double exp = 0.0;
        if (!is_finite_double(obj.value(QStringLiteral("exposure")), exp))
            throw PresetError("Preset 'exposure' must be a number.");
        updated.exposure = exp;
    }
    if (obj.contains(QStringLiteral("gamma")) && !obj.value(QStringLiteral("gamma")).isNull()) {
        double gam = 1.0;
        if (!is_finite_double(obj.value(QStringLiteral("gamma")), gam))
            throw PresetError("Preset 'gamma' must be a number.");
        updated.gamma = gam;
    }
    if (obj.contains(QStringLiteral("burnin_config")))
        updated.burnin_config =
            deserialize_burnin_config(obj.value(QStringLiteral("burnin_config")));
    if (obj.contains(QStringLiteral("contact_sheet_mode"))) {
        const auto val = obj.value(QStringLiteral("contact_sheet_mode"));
        if (!val.isBool())
            throw PresetError("Preset 'contact_sheet_mode' must be a boolean.");
        updated.contact_sheet_mode = val.toBool();
    }
    if (obj.contains(QStringLiteral("contact_sheet_config"))) {
        updated.contact_sheet_config =
            deserialize_contact_sheet_config(obj.value(QStringLiteral("contact_sheet_config")));
    }
    if (obj.contains(QStringLiteral("slate_config")))
        updated.slate_config = deserialize_slate_config(obj.value(QStringLiteral("slate_config")));
    if (obj.contains(QStringLiteral("watermark_config")))
        updated.watermark_config =
            deserialize_watermark_config(obj.value(QStringLiteral("watermark_config")));
    if (obj.contains(QStringLiteral("audio_path")))
        updated.audio_path = optional_nullable_string(obj, "audio_path");
    if (obj.contains(QStringLiteral("copy_audio"))) {
        const auto val = obj.value(QStringLiteral("copy_audio"));
        if (!val.isBool())
            throw PresetError("Preset 'copy_audio' must be a boolean.");
        updated.copy_audio = val.toBool();
    }

    validate_preset_config_fields(updated);
    config = std::move(updated);
}

ConversionConfig load_preset_file(const std::filesystem::path &path,
                                  const std::string &input_pattern,
                                  const std::string &output_path) {
    ConversionConfig config;
    config.input_pattern = input_pattern;
    config.output_path = output_path;
    apply_preset_file(path, config);
    return config;
}

void save_preset_file(const std::filesystem::path &path, const ConversionConfig &config) {
    QJsonObject obj;
    obj.insert(QStringLiteral("schema_version"), kPresetSchemaVersion);
    obj.insert(QStringLiteral("prefetch_workers"), config.prefetch_workers);
    obj.insert(QStringLiteral("fps"), config.fps ? QJsonValue(*config.fps) : QJsonValue::Null);
    obj.insert(QStringLiteral("color_space_preset"),
               QString::fromStdString(color_space_preset_to_string(config.color_space_preset)));
    obj.insert(QStringLiteral("width"),
               config.width ? QJsonValue(*config.width) : QJsonValue::Null);
    obj.insert(QStringLiteral("height"),
               config.height ? QJsonValue(*config.height) : QJsonValue::Null);
    obj.insert(QStringLiteral("codec"), QString::fromStdString(config.codec));
    obj.insert(QStringLiteral("bitrate"),
               config.bitrate ? QJsonValue(*config.bitrate) : QJsonValue::Null);
    obj.insert(QStringLiteral("quality"), config.quality);
    obj.insert(QStringLiteral("layer"),
               config.layer ? QJsonValue(QString::fromStdString(*config.layer)) : QJsonValue::Null);
    obj.insert(QStringLiteral("start_frame"),
               config.start_frame ? QJsonValue(*config.start_frame) : QJsonValue::Null);
    obj.insert(QStringLiteral("end_frame"),
               config.end_frame ? QJsonValue(*config.end_frame) : QJsonValue::Null);
    obj.insert(QStringLiteral("explicit_input_color_space"),
               config.explicit_input_color_space
                   ? QJsonValue(QString::fromStdString(*config.explicit_input_color_space))
                   : QJsonValue::Null);
    obj.insert(QStringLiteral("ocio_config_path"),
               config.ocio_config_path
                   ? QJsonValue(QString::fromStdString(*config.ocio_config_path))
                   : QJsonValue::Null);
    obj.insert(QStringLiteral("ocio_display"),
               config.ocio_display ? QJsonValue(QString::fromStdString(*config.ocio_display))
                                   : QJsonValue::Null);
    obj.insert(QStringLiteral("ocio_view"),
               config.ocio_view ? QJsonValue(QString::fromStdString(*config.ocio_view))
                                : QJsonValue::Null);
    obj.insert(QStringLiteral("ocio_output_space"),
               config.ocio_output_space
                   ? QJsonValue(QString::fromStdString(*config.ocio_output_space))
                   : QJsonValue::Null);
    obj.insert(QStringLiteral("exposure"), config.exposure);
    obj.insert(QStringLiteral("gamma"), config.gamma);
    obj.insert(QStringLiteral("burnin_config"), serialize_burnin_config(config.burnin_config));
    obj.insert(QStringLiteral("contact_sheet_mode"), config.contact_sheet_mode);
    obj.insert(QStringLiteral("contact_sheet_config"),
               serialize_contact_sheet_config(config.contact_sheet_config));
    obj.insert(QStringLiteral("slate_config"), serialize_slate_config(config.slate_config));
    obj.insert(QStringLiteral("watermark_config"),
               serialize_watermark_config(config.watermark_config));
    obj.insert(QStringLiteral("audio_path"),
               config.audio_path ? QJsonValue(QString::fromStdString(*config.audio_path))
                                 : QJsonValue::Null);
    obj.insert(QStringLiteral("copy_audio"), config.copy_audio);

    std::error_code ec;
    if (path.has_parent_path())
        std::filesystem::create_directories(path.parent_path(), ec);
    if (ec)
        throw PresetError("Failed to save preset to '" + path_to_utf8(path) + "': " + ec.message());

    QFile file(QString::fromStdString(path_to_utf8(path)));
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
        throw PresetError("Failed to save preset to '" + path_to_utf8(path) +
                          "': " + file.errorString().toStdString());
    const auto payload = QJsonDocument(obj).toJson(QJsonDocument::Indented);
    if (file.write(payload) != payload.size() || !file.flush())
        throw PresetError("Failed to save preset to '" + path_to_utf8(path) +
                          "': " + file.errorString().toStdString());
}
} // namespace rk
