#include "sequence_replacement.hpp"
#include "batch.hpp"
#include "exceptions.hpp"
#include "io/ffmpeg_locator.hpp"
#include "io/image_reader.hpp"
#include "io/oiio_cache.hpp"
#include "path_utils.hpp"
#include "sequence.hpp"
#include <QDateTime>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QProcess>
#include <QString>
#include <QStringList>
#include <algorithm>
#include <cmath>
#include <limits>
#include <regex>
#include <tuple>

namespace rk {
namespace {
constexpr const char *kDefaultAuditFilename = "renderkit-replacement-audit.jsonl";

std::string remove_frame_token(std::string filename) {
    filename = std::regex_replace(filename, std::regex(R"(%0?\d+d|%d)"), "");
    filename = std::regex_replace(filename, std::regex(R"(\$F\d*)"), "");
    filename = std::regex_replace(filename, std::regex(R"(#+)"), "");
    return filename;
}

std::optional<std::tuple<std::string, std::string, int>>
split_sequence_pattern_name(const std::string &pattern_name) {
    static const std::regex token_re(R"((%0?(\d+)d|\$F(\d+)|#+))");
    std::smatch match;
    if (!std::regex_search(pattern_name, match, token_re))
        return std::nullopt;
    int padding = 0;
    if (match[2].matched && !match[2].str().empty())
        padding = std::stoi(match[2].str());
    else if (match[3].matched && !match[3].str().empty())
        padding = std::stoi(match[3].str());
    else
        padding = static_cast<int>(match[0].length());
    return std::tuple{
        pattern_name.substr(0, static_cast<std::size_t>(match.position())),
        pattern_name.substr(static_cast<std::size_t>(match.position() + match.length())), padding};
}

void validate_ffprobe_frame_count(const std::filesystem::path &mp4_path,
                                  const QByteArray &stdout_data, int expected_frames) {
    QJsonParseError parse_error{};
    const auto doc = QJsonDocument::fromJson(stdout_data, &parse_error);
    if (parse_error.error != QJsonParseError::NoError || !doc.isObject()) {
        throw SequenceReplacementError("Could not parse ffprobe output for " +
                                       path_to_utf8(mp4_path) + ": " +
                                       parse_error.errorString().toStdString());
    }
    const auto obj = doc.object();
    const auto streams_val = obj.value(QStringLiteral("streams"));
    if (!streams_val.isArray() || streams_val.toArray().isEmpty() ||
        !streams_val.toArray().at(0).isObject()) {
        throw SequenceReplacementError("Replacement MP4 has no readable video stream: " +
                                       path_to_utf8(mp4_path));
    }
    const auto stream = streams_val.toArray().at(0).toObject();
    QJsonValue raw_frames = stream.value(QStringLiteral("nb_read_frames"));
    if (raw_frames.isNull() || raw_frames.isUndefined() ||
        (raw_frames.isString() && raw_frames.toString().trimmed().isEmpty())) {
        raw_frames = stream.value(QStringLiteral("nb_frames"));
    }

    int actual_frames = 0;
    if (raw_frames.isString()) {
        bool ok = false;
        actual_frames = raw_frames.toString().trimmed().toInt(&ok);
        if (!ok) {
            throw SequenceReplacementError(
                "Replacement MP4 frame count is not an integer: " + path_to_utf8(mp4_path) + " (" +
                raw_frames.toString().toStdString() + ")");
        }
    } else if (raw_frames.isDouble() && !raw_frames.isBool()) {
        const double d = raw_frames.toDouble();
        if (!std::isfinite(d) || std::floor(d) != d) {
            throw SequenceReplacementError("Replacement MP4 frame count is missing or invalid: " +
                                           path_to_utf8(mp4_path));
        }
        actual_frames = static_cast<int>(d);
    } else {
        throw SequenceReplacementError("Replacement MP4 frame count is missing or invalid: " +
                                       path_to_utf8(mp4_path));
    }

    if (actual_frames != expected_frames) {
        throw SequenceReplacementError(
            "Replacement MP4 frame count mismatch for " + path_to_utf8(mp4_path) + ": expected " +
            std::to_string(expected_frames) + ", got " + std::to_string(actual_frames));
    }
}

void prepare_audit_report(const std::filesystem::path &audit_report) {
    std::error_code ec;
    if (audit_report.has_parent_path())
        std::filesystem::create_directories(audit_report.parent_path(), ec);
    if (ec) {
        throw SequenceReplacementError("Could not write audit report: " +
                                       path_to_utf8(audit_report));
    }
    QFile file(QString::fromStdString(path_to_utf8(audit_report)));
    if (!file.open(QIODevice::WriteOnly | QIODevice::Append)) {
        throw SequenceReplacementError("Could not write audit report: " +
                                       path_to_utf8(audit_report));
    }
    file.flush();
}

void append_audit_record(const std::filesystem::path &audit_report,
                         const SequenceReplacementResult &result) {
    QJsonArray src_frames;
    for (const auto &p : result.source_frames)
        src_frames.append(QString::fromStdString(path_to_utf8(p)));
    QJsonArray del_frames;
    for (const auto &p : result.deleted_frames)
        del_frames.append(QString::fromStdString(path_to_utf8(p)));

    QJsonObject record;
    record.insert(QStringLiteral("timestamp"),
                  QDateTime::currentDateTimeUtc().toString(Qt::ISODate));
    record.insert(QStringLiteral("source_pattern"), QString::fromStdString(result.source_pattern));
    record.insert(QStringLiteral("source_frames"), src_frames);
    record.insert(QStringLiteral("source_count"), static_cast<int>(result.source_frames.size()));
    record.insert(QStringLiteral("replacement_mp4"),
                  QString::fromStdString(path_to_utf8(result.replacement_mp4)));
    record.insert(QStringLiteral("copied_mp4"),
                  QString::fromStdString(path_to_utf8(result.copied_mp4)));
    record.insert(QStringLiteral("deleted_frames"), del_frames);
    record.insert(QStringLiteral("deleted_count"), result.deleted_count);
    record.insert(QStringLiteral("reclaimed_bytes"), static_cast<qint64>(result.reclaimed_bytes));
    record.insert(QStringLiteral("dry_run"), result.dry_run);
    record.insert(QStringLiteral("verified"), result.verified);
    record.insert(QStringLiteral("copied"), result.copied);

    const QByteArray line = QJsonDocument(record).toJson(QJsonDocument::Compact) + '\n';
    QFile file(QString::fromStdString(path_to_utf8(audit_report)));
    if (!file.open(QIODevice::WriteOnly | QIODevice::Append) || file.write(line) != line.size() ||
        !file.flush()) {
        throw SequenceReplacementError("Could not write audit report: " +
                                       path_to_utf8(audit_report));
    }
}
} // namespace

void verify_mp4_readable(const std::filesystem::path &mp4_path,
                         std::optional<int> expected_frames) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(mp4_path, ec))
        throw SequenceReplacementError("Replacement MP4 does not exist: " + path_to_utf8(mp4_path));

    QString ffprobe_exe;
    try {
        ffprobe_exe = discover_ffprobe(true);
    } catch (const SequenceReplacementError &) {
        throw;
    } catch (const std::exception &e) {
        throw SequenceReplacementError(std::string("Could not locate ffprobe: ") + e.what());
    }
    if (ffprobe_exe.isEmpty())
        throw SequenceReplacementError("ffprobe executable not found.");

    const QString mp4_q = QString::fromStdString(path_to_utf8(mp4_path));
    QStringList args;
    if (!expected_frames) {
        args = {"-v",
                "error",
                "-show_entries",
                "format=duration",
                "-of",
                "default=noprint_wrappers=1:nokey=1",
                mp4_q};
    } else {
        args = {"-v",
                "error",
                "-select_streams",
                "v:0",
                "-count_frames",
                "-show_entries",
                "stream=nb_read_frames,nb_frames:format=duration",
                "-of",
                "json",
                mp4_q};
    }

    QProcess proc;
    proc.start(ffprobe_exe, args);
    if (!proc.waitForStarted(10000)) {
        throw SequenceReplacementError("Could not run ffprobe: " +
                                       proc.errorString().toStdString());
    }
    if (!proc.waitForFinished(120000)) {
        proc.kill();
        proc.waitForFinished(5000);
        throw SequenceReplacementError("ffprobe timed out verifying: " + path_to_utf8(mp4_path));
    }

    const QByteArray stdout_data = proc.readAllStandardOutput();
    const QByteArray stderr_data = proc.readAllStandardError();
    if (proc.exitStatus() != QProcess::NormalExit || proc.exitCode() != 0) {
        auto details = stderr_data.trimmed();
        if (details.isEmpty())
            details = stdout_data.trimmed();
        if (details.isEmpty())
            details = "ffprobe returned an error";
        throw SequenceReplacementError("Replacement MP4 is not readable: " +
                                       path_to_utf8(mp4_path) + " (" + details.toStdString() + ")");
    }

    if (expected_frames)
        validate_ffprobe_frame_count(mp4_path, stdout_data, *expected_frames);
}

std::vector<std::string> find_exr_sequences(const std::filesystem::path &root) {
    const auto sequences = discover_frame_sequences(root, "exr", true, 1);
    std::vector<std::string> patterns;
    patterns.reserve(sequences.size());
    for (const auto &seq : sequences)
        patterns.push_back(path_to_utf8(seq.input_pattern()));
    std::sort(patterns.begin(), patterns.end());
    return patterns;
}

std::filesystem::path find_replacement_mp4(const std::string &pattern,
                                           const std::filesystem::path &mp4_root,
                                           const std::optional<std::filesystem::path> &root) {
    const auto seq_path = path_from_utf8(pattern);
    const auto filename = path_to_utf8(seq_path.filename());
    if (root) {
        if (const auto parts = split_sequence_pattern_name(filename)) {
            BatchSequence seq;
            seq.directory = seq_path.parent_path();
            seq.prefix = std::get<0>(*parts);
            seq.suffix = std::get<1>(*parts);
            seq.padding = std::get<2>(*parts);
            seq.frame_numbers = {0};
            return build_safe_output_path(seq, *root, mp4_root, ".mp4");
        }
    }

    const auto cleaned = path_from_utf8(remove_frame_token(filename));
    std::string stem = path_to_utf8(cleaned.stem());
    const auto first = stem.find_first_not_of(" ._-");
    if (first == std::string::npos)
        stem = "sequence";
    else {
        const auto last = stem.find_last_not_of(" ._-");
        stem = stem.substr(first, last - first + 1);
    }
    return mp4_root / path_from_utf8(stem + ".mp4");
}

SequenceReplacementResult
replace_sequence_with_mp4(const std::string &input_pattern, const std::filesystem::path &output_mp4,
                          bool delete_source, bool verify, bool dry_run,
                          const std::optional<std::filesystem::path> &audit_report) {
    FrameSequence sequence;
    try {
        sequence = SequenceDetector::detect_sequence(input_pattern);
    } catch (const SequenceDetectionError &e) {
        throw SequenceReplacementError(e.what());
    }

    std::vector<std::filesystem::path> source_frames;
    std::error_code ec;
    for (int frame_num : sequence.frame_numbers) {
        auto frame_path = sequence.get_file_path(frame_num);
        if (std::filesystem::is_regular_file(frame_path, ec))
            source_frames.push_back(std::move(frame_path));
    }
    if (source_frames.empty())
        throw SequenceReplacementError("No source frames found for pattern: " + input_pattern);

    auto source_mp4 = std::filesystem::weakly_canonical(output_mp4, ec);
    if (ec)
        source_mp4 = std::filesystem::absolute(output_mp4, ec);
    ec.clear();

    const auto destination_mp4 = sequence.base_path / output_mp4.filename();
    auto resolved_dest = std::filesystem::weakly_canonical(destination_mp4, ec);
    if (ec)
        resolved_dest = std::filesystem::absolute(destination_mp4, ec);
    ec.clear();

    const auto report_path =
        audit_report.value_or(sequence.base_path / path_from_utf8(kDefaultAuditFilename));
    prepare_audit_report(report_path);

    const int expected_frames = static_cast<int>(source_frames.size());
    bool verified = false;
    if (verify || (delete_source && !dry_run)) {
        verify_mp4_readable(source_mp4, expected_frames);
        verified = true;
    }

    if (!std::filesystem::is_regular_file(source_mp4, ec)) {
        throw SequenceReplacementError("Replacement MP4 does not exist: " +
                                       path_to_utf8(source_mp4));
    }

    bool copied = false;
    if (!dry_run) {
        if (source_mp4 != resolved_dest) {
            if (destination_mp4.has_parent_path())
                std::filesystem::create_directories(destination_mp4.parent_path(), ec);
            std::filesystem::copy_file(source_mp4, destination_mp4,
                                       std::filesystem::copy_options::overwrite_existing, ec);
            if (ec) {
                throw SequenceReplacementError("Could not copy MP4 to '" +
                                               path_to_utf8(destination_mp4) +
                                               "': " + ec.message());
            }
            copied = true;
        }
        if (delete_source) {
            verify_mp4_readable(destination_mp4, expected_frames);
            verified = true;
        }
    }

    std::vector<std::filesystem::path> deleted_frames;
    std::uintmax_t reclaimed_bytes = 0;
    if (delete_source) {
        if (dry_run) {
            deleted_frames = source_frames;
            for (const auto &p : source_frames) {
                const auto sz = std::filesystem::file_size(p, ec);
                if (!ec)
                    reclaimed_bytes += sz;
            }
        } else {
            if (auto cache = shared_image_cache())
                cache->close_all();
            OIIOReader::clear_caches();
            for (const auto &p : source_frames) {
                if (!std::filesystem::is_regular_file(p, ec))
                    continue;
                if (auto cache = shared_image_cache())
                    cache->invalidate(OIIO::ustring(path_to_utf8(p)), true);
                const auto sz = std::filesystem::file_size(p, ec);
                if (!ec)
                    reclaimed_bytes += sz;
                if (!std::filesystem::remove(p, ec) || ec) {
                    throw SequenceReplacementError("Could not delete source frame '" +
                                                   path_to_utf8(p) + "': " + ec.message());
                }
                deleted_frames.push_back(p);
            }
        }
    }

    SequenceReplacementResult result;
    result.source_pattern = input_pattern;
    result.source_frames = std::move(source_frames);
    result.replacement_mp4 = source_mp4;
    result.copied_mp4 = destination_mp4;
    result.audit_report = report_path;
    result.deleted_frames = std::move(deleted_frames);
    result.deleted_count = delete_source ? static_cast<int>(result.deleted_frames.size()) : 0;
    result.reclaimed_bytes = delete_source ? reclaimed_bytes : 0;
    result.dry_run = dry_run;
    result.verified = verified;
    result.copied = copied;

    append_audit_record(report_path, result);
    return result;
}
} // namespace rk
