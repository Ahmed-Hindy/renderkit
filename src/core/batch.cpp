#include "batch.hpp"
#include "converter.hpp"
#include "exceptions.hpp"
#include "path_utils.hpp"
#include "processing/video_encoder.hpp"
#include "sequence_names.hpp"
#include <QDirIterator>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <algorithm>
#include <cctype>
#include <iomanip>
#include <map>
#include <sstream>
#include <stdexcept>
#include <tuple>

namespace rk {
namespace {
std::string trim_ascii(std::string value) {
    const auto first = value.find_first_not_of(" \t\r\n");
    if (first == std::string::npos)
        return {};
    return value.substr(first, value.find_last_not_of(" \t\r\n") - first + 1);
}

std::string lower_ascii(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
}

std::string format_padded_frame(int frame_number, int padding) {
    std::ostringstream out;
    out << std::internal << std::setfill('0') << std::setw(padding) << frame_number;
    return out.str();
}

std::string normalize_extension(const std::string &extension) {
    auto ext = lower_ascii(trim_ascii(extension));
    if (ext.empty())
        throw std::invalid_argument("Extension cannot be empty");
    if (ext.front() != '.')
        ext.insert(ext.begin(), '.');
    return ext;
}

std::string normalize_container_extension(const std::string &container_ext) {
    auto ext = lower_ascii(trim_ascii(container_ext));
    if (ext.empty())
        throw std::invalid_argument("Container extension cannot be empty");
    if (ext.front() != '.')
        ext.insert(ext.begin(), '.');
    const std::string body = ext.substr(1);
    if (body.empty() ||
        !std::all_of(body.begin(), body.end(), [](unsigned char c) { return std::isalnum(c); })) {
        throw std::invalid_argument("Invalid container extension: " + container_ext);
    }
    return ext;
}

std::string safe_filename_part(const std::string &value) {
    const auto trimmed = trim_ascii(value);
    std::string out;
    out.reserve(trimmed.size());
    for (unsigned char c : trimmed) {
        const bool ok = c < 128 && (std::isalnum(c) || c == '.' || c == '_' || c == '-');
        out.push_back(ok ? static_cast<char>(c) : '_');
    }
    const auto first = out.find_first_not_of("._-");
    if (first == std::string::npos)
        return "sequence";
    const auto last = out.find_last_not_of("._-");
    const auto stripped = out.substr(first, last - first + 1);
    return stripped.empty() ? std::string("sequence") : stripped;
}

std::string csv_escape(const std::string &field) {
    if (field.find_first_of(",\"\n\r") == std::string::npos)
        return field;
    std::string out;
    out.reserve(field.size() + 4);
    out.push_back('"');
    for (char c : field) {
        if (c == '"')
            out.push_back('"');
        out.push_back(c);
    }
    out.push_back('"');
    return out;
}
} // namespace

std::string BatchSequence::pattern() const {
    return prefix + "%0" + std::to_string(padding) + "d" + suffix;
}

std::filesystem::path BatchSequence::input_pattern() const {
    return directory / path_from_utf8(pattern());
}

int BatchSequence::frame_count() const {
    return static_cast<int>(frame_numbers.size());
}

std::string BatchSequence::frame_range() const {
    if (frame_numbers.empty())
        return {};
    return std::to_string(frame_numbers.front()) + "-" + std::to_string(frame_numbers.back());
}

std::vector<std::filesystem::path> BatchSequence::files() const {
    std::vector<std::filesystem::path> result;
    result.reserve(frame_numbers.size());
    for (int frame_num : frame_numbers) {
        result.push_back(directory /
                         path_from_utf8(prefix + format_padded_frame(frame_num, padding) + suffix));
    }
    return result;
}

std::vector<BatchSequence> discover_frame_sequences(const std::filesystem::path &root,
                                                    const std::string &extension, bool recursive,
                                                    int min_sequence_length) {
    if (min_sequence_length < 1)
        throw std::invalid_argument("min_sequence_length must be >= 1");

    const std::string normalized_ext = normalize_extension(extension);
    using GroupKey = std::tuple<std::filesystem::path, std::string, std::string, int>;
    std::map<GroupKey, std::set<int>> groups;

    std::error_code ec;
    if (!std::filesystem::is_directory(root, ec))
        return {};

    const QString q_root = QString::fromStdString(path_to_utf8(root));
    const QDirIterator::IteratorFlags flags =
        recursive ? QDirIterator::Subdirectories : QDirIterator::NoIteratorFlags;
    QDirIterator it(q_root, QDir::Files | QDir::NoDotAndDotDot, flags);
    while (it.hasNext()) {
        const auto file_path = path_from_utf8(it.next().toStdString());
        const auto parsed = split_numbered_frame_name(file_path, normalized_ext);
        if (!parsed)
            continue;
        const auto &[prefix, frame_text, suffix] = *parsed;
        if (frame_text.empty() || frame_text.size() > 9)
            continue;
        int frame_num = 0;
        try {
            frame_num = std::stoi(frame_text);
        } catch (const std::exception &) {
            continue;
        }
        GroupKey key{file_path.parent_path(), prefix, suffix, static_cast<int>(frame_text.size())};
        groups[std::move(key)].insert(frame_num);
    }

    std::vector<BatchSequence> sequences;
    for (const auto &[key, frames] : groups) {
        if (static_cast<int>(frames.size()) < min_sequence_length)
            continue;
        BatchSequence seq;
        seq.directory = std::get<0>(key);
        seq.prefix = std::get<1>(key);
        seq.suffix = std::get<2>(key);
        seq.padding = std::get<3>(key);
        seq.frame_numbers.assign(frames.begin(), frames.end());
        sequences.push_back(std::move(seq));
    }

    std::sort(sequences.begin(), sequences.end(),
              [](const BatchSequence &a, const BatchSequence &b) {
                  const auto a_dir = a.directory.generic_string();
                  const auto b_dir = b.directory.generic_string();
                  if (a_dir != b_dir)
                      return a_dir < b_dir;
                  return a.pattern() < b.pattern();
              });
    return sequences;
}

std::filesystem::path build_safe_output_path(const BatchSequence &sequence,
                                             const std::filesystem::path &root,
                                             const std::filesystem::path &output_dir,
                                             const std::string &extension) {
    const std::string normalized_ext = normalize_container_extension(extension);
    std::error_code ec;
    auto resolved_seq = std::filesystem::weakly_canonical(sequence.directory, ec);
    if (ec)
        resolved_seq = sequence.directory.lexically_normal();
    ec.clear();
    auto resolved_root = std::filesystem::weakly_canonical(root, ec);
    if (ec)
        resolved_root = root.lexically_normal();

    std::filesystem::path relative_dir;
    if (resolved_seq == resolved_root) {
        relative_dir = ".";
    } else {
        relative_dir = resolved_seq.lexically_relative(resolved_root);
        if (relative_dir.empty() || (*relative_dir.begin() == "..")) {
            throw std::invalid_argument("Sequence directory is not inside batch root directory.");
        }
    }

    std::vector<std::string> name_parts;
    for (const auto &part : relative_dir) {
        const auto s = path_to_utf8(part);
        if (!s.empty() && s != ".")
            name_parts.push_back(s);
    }

    std::string stem = sequence.prefix;
    const auto last = stem.find_last_not_of("._- ");
    stem = (last == std::string::npos) ? std::string("sequence") : stem.substr(0, last + 1);
    if (stem.empty())
        stem = "sequence";
    name_parts.push_back(stem);

    std::string safe_name;
    for (std::size_t i = 0; i < name_parts.size(); ++i) {
        if (i > 0)
            safe_name.push_back('_');
        safe_name += safe_filename_part(name_parts[i]);
    }
    return output_dir / path_from_utf8(safe_name + normalized_ext);
}

std::filesystem::path deduplicate_output_path(const std::filesystem::path &path,
                                              const std::set<std::filesystem::path> &reserved) {
    if (!reserved.contains(path))
        return path;
    const auto parent = path.parent_path();
    const auto stem = path_to_utf8(path.stem());
    const auto ext = path_to_utf8(path.extension());
    for (int index = 2;; ++index) {
        const auto candidate = parent / path_from_utf8(stem + "_" + std::to_string(index) + ext);
        if (!reserved.contains(candidate))
            return candidate;
    }
}

std::vector<BatchManifestRecord>
run_batch_conversion(const std::filesystem::path &root, const std::filesystem::path &output_dir,
                     const ConversionConfig &template_config,
                     const std::filesystem::path &ocio_config, const std::string &extension,
                     bool recursive, int min_sequence_length, bool overwrite, bool dry_run,
                     bool fail_fast, const std::function<void(const std::string &)> &logger) {
    const auto sequences =
        discover_frame_sequences(root, extension, recursive, min_sequence_length);
    const std::string container_ext =
        resolve_codec_profile(QString::fromStdString(template_config.codec))
            .container_ext.toStdString();

    if (!dry_run) {
        std::error_code ec;
        std::filesystem::create_directories(output_dir, ec);
    }

    std::vector<BatchManifestRecord> records;
    records.reserve(sequences.size());
    std::set<std::filesystem::path> reserved;

    for (const auto &sequence : sequences) {
        auto output_path = build_safe_output_path(sequence, root, output_dir, container_ext);
        output_path = deduplicate_output_path(output_path, reserved);
        reserved.insert(output_path);

        BatchManifestRecord record;
        record.input_pattern = path_to_utf8(sequence.input_pattern());
        record.output_path = path_to_utf8(output_path);
        record.frame_count = sequence.frame_count();
        record.frame_range = sequence.frame_range();

        if (dry_run) {
            record.status = "dry_run";
            if (logger)
                logger("Dry run: " + record.input_pattern + " -> " + record.output_path);
            records.push_back(std::move(record));
            continue;
        }

        std::error_code ec;
        if (std::filesystem::exists(output_path, ec) && !overwrite) {
            const auto sz = std::filesystem::file_size(output_path, ec);
            if (!ec)
                record.size_bytes = sz;
            record.status = "skipped";
            if (logger)
                logger("Skipped existing: " + record.output_path);
            records.push_back(std::move(record));
            continue;
        }

        if (output_path.has_parent_path())
            std::filesystem::create_directories(output_path.parent_path(), ec);

        try {
            ConversionConfig seq_config = template_config;
            seq_config.input_pattern = record.input_pattern;
            seq_config.output_path = record.output_path;
            SequenceConverter(std::move(seq_config), ocio_config).convert();

            ec.clear();
            if (std::filesystem::exists(output_path, ec)) {
                const auto sz = std::filesystem::file_size(output_path, ec);
                if (!ec)
                    record.size_bytes = sz;
            }
            record.status = "success";
            if (logger)
                logger("Converted: " + record.input_pattern + " -> " + record.output_path);
            records.push_back(std::move(record));
        } catch (const std::exception &e) {
            record.status = "failed";
            record.error = e.what();
            if (logger)
                logger("Failed: " + record.input_pattern + ": " + record.error);
            records.push_back(std::move(record));
            if (fail_fast)
                break;
        }
    }

    return records;
}

void write_batch_manifest_json(const std::filesystem::path &path,
                               const std::vector<BatchManifestRecord> &records) {
    std::error_code ec;
    if (path.has_parent_path())
        std::filesystem::create_directories(path.parent_path(), ec);
    if (ec)
        throw RenderKitError("Failed to create manifest directory: " + ec.message());

    QJsonArray array;
    for (const auto &record : records) {
        QJsonObject obj;
        obj.insert(QStringLiteral("input_pattern"), QString::fromStdString(record.input_pattern));
        obj.insert(QStringLiteral("output_path"), QString::fromStdString(record.output_path));
        obj.insert(QStringLiteral("frame_count"), record.frame_count);
        obj.insert(QStringLiteral("frame_range"), QString::fromStdString(record.frame_range));
        obj.insert(QStringLiteral("size_bytes"),
                   record.size_bytes ? QJsonValue(static_cast<qint64>(*record.size_bytes))
                                     : QJsonValue::Null);
        obj.insert(QStringLiteral("status"), QString::fromStdString(record.status));
        obj.insert(QStringLiteral("error"), QString::fromStdString(record.error));
        array.append(obj);
    }

    QFile file(QString::fromStdString(path_to_utf8(path)));
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
        throw RenderKitError("Failed to write JSON manifest '" + path_to_utf8(path) +
                             "': " + file.errorString().toStdString());
    const auto bytes = QJsonDocument(array).toJson(QJsonDocument::Indented);
    if (file.write(bytes) != bytes.size() || !file.flush())
        throw RenderKitError("Failed to write JSON manifest '" + path_to_utf8(path) +
                             "': " + file.errorString().toStdString());
}

void write_batch_manifest_csv(const std::filesystem::path &path,
                              const std::vector<BatchManifestRecord> &records) {
    std::error_code ec;
    if (path.has_parent_path())
        std::filesystem::create_directories(path.parent_path(), ec);
    if (ec)
        throw RenderKitError("Failed to create manifest directory: " + ec.message());

    QFile file(QString::fromStdString(path_to_utf8(path)));
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
        throw RenderKitError("Failed to write CSV manifest '" + path_to_utf8(path) +
                             "': " + file.errorString().toStdString());

    std::ostringstream out;
    out << "input_pattern,output_path,frame_count,frame_range,size_bytes,status,error\n";
    for (const auto &record : records) {
        const std::string size_str =
            record.size_bytes ? std::to_string(*record.size_bytes) : std::string{};
        out << csv_escape(record.input_pattern) << ',' << csv_escape(record.output_path) << ','
            << record.frame_count << ',' << csv_escape(record.frame_range) << ',' << size_str << ','
            << csv_escape(record.status) << ',' << csv_escape(record.error) << '\n';
    }

    const auto content = out.str();
    if (file.write(content.data(), static_cast<qint64>(content.size())) !=
            static_cast<qint64>(content.size()) ||
        !file.flush()) {
        throw RenderKitError("Failed to write CSV manifest '" + path_to_utf8(path) +
                             "': " + file.errorString().toStdString());
    }
}
} // namespace rk
