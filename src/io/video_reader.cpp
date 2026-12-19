#include "video_reader.hpp"
#include "core/exceptions.hpp"
#include "core/path_utils.hpp"
#include "ffmpeg_locator.hpp"
#include <QByteArray>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QJsonValue>
#include <QProcess>
#include <QRegularExpression>
#include <QString>
#include <QStringList>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <vector>

namespace rk {
namespace {
std::optional<double> parse_rational_double(const QJsonValue &raw) {
    if (raw.isNull() || raw.isUndefined() || raw.isBool())
        return {};
    if (raw.isDouble()) {
        const double val = raw.toDouble();
        return (std::isfinite(val) && val > 0.0) ? std::optional<double>(val) : std::nullopt;
    }
    const QString text = raw.toString().trimmed();
    if (text.isEmpty() || text.compare("N/A", Qt::CaseInsensitive) == 0)
        return {};
    for (const QChar sep : {QChar('/'), QChar(':')}) {
        const auto idx = text.indexOf(sep);
        if (idx >= 0) {
            bool ok_num = false;
            bool ok_den = false;
            const double num = text.left(idx).trimmed().toDouble(&ok_num);
            const double den = text.mid(idx + 1).trimmed().toDouble(&ok_den);
            if (!ok_num || !ok_den || den <= 0.0 || num <= 0.0)
                return {};
            const double val = num / den;
            return std::isfinite(val) && val > 0.0 ? std::optional<double>(val) : std::nullopt;
        }
    }
    bool ok = false;
    const double val = text.toDouble(&ok);
    if (!ok || !std::isfinite(val) || val <= 0.0)
        return {};
    return val;
}

std::optional<int> parse_positive_int(const QJsonValue &raw) {
    if (raw.isNull() || raw.isUndefined() || raw.isBool())
        return {};
    if (raw.isDouble()) {
        const double d = raw.toDouble();
        if (!std::isfinite(d) || d <= 0.0)
            return {};
        return static_cast<int>(std::llround(d));
    }
    const QString text = raw.toString().trimmed();
    if (text.isEmpty() || text.compare("N/A", Qt::CaseInsensitive) == 0)
        return {};
    bool ok = false;
    const int val = text.toInt(&ok);
    return (ok && val > 0) ? std::optional<int>(val) : std::nullopt;
}

std::optional<double> parse_positive_double(const QJsonValue &raw) {
    if (raw.isNull() || raw.isUndefined() || raw.isBool())
        return {};
    if (raw.isDouble()) {
        const double d = raw.toDouble();
        return (std::isfinite(d) && d > 0.0) ? std::optional<double>(d) : std::nullopt;
    }
    const QString text = raw.toString().trimmed();
    if (text.isEmpty() || text.compare("N/A", Qt::CaseInsensitive) == 0)
        return {};
    bool ok = false;
    const double d = text.toDouble(&ok);
    return (ok && std::isfinite(d) && d > 0.0) ? std::optional<double>(d) : std::nullopt;
}

VideoInfo parse_ffmpeg_stderr_info(const QString &stderr_text, const std::string &utf8_path) {
    VideoInfo info;
    std::optional<double> duration_seconds;
    const QRegularExpression duration_re(R"(Duration:\s*(\d+):(\d+):(\d+(?:\.\d+)?))");
    if (const auto m = duration_re.match(stderr_text); m.hasMatch()) {
        const double hours = m.captured(1).toDouble();
        const double mins = m.captured(2).toDouble();
        const double secs = m.captured(3).toDouble();
        const double total = hours * 3600.0 + mins * 60.0 + secs;
        if (std::isfinite(total) && total > 0.0)
            duration_seconds = total;
    }

    const QRegularExpression audio_re(R"(Stream\s+#\d+:\d+[^\n:]*:\s*Audio:)");
    if (audio_re.match(stderr_text).hasMatch())
        info.has_audio = true;

    const QRegularExpression video_re(R"(Stream\s+#\d+:\d+[^\n:]*:\s*Video:\s*([^\n]+))");
    const auto video_match = video_re.match(stderr_text);
    if (!video_match.hasMatch())
        throw VideoReadError("No video stream found in '" + utf8_path + "'");

    const QString line = video_match.captured(1).trimmed();

    // Split top-level comma-separated tokens (ignoring commas inside parentheses).
    QStringList tokens;
    QString current;
    int depth = 0;
    for (const QChar ch : line) {
        if (ch == '(' || ch == '[') {
            ++depth;
            current.append(ch);
        } else if (ch == ')' || ch == ']') {
            depth = std::max(0, depth - 1);
            current.append(ch);
        } else if (ch == ',' && depth == 0) {
            tokens.append(current.trimmed());
            current.clear();
        } else {
            current.append(ch);
        }
    }
    if (!current.trimmed().isEmpty())
        tokens.append(current.trimmed());

    if (!tokens.isEmpty()) {
        const QString codec_tok = tokens[0];
        const auto space_idx = codec_tok.indexOf(' ');
        info.codec_name =
            (space_idx >= 0 ? codec_tok.left(space_idx) : codec_tok).trimmed().toStdString();
    }
    if (tokens.size() >= 2) {
        const QString fmt_tok = tokens[1];
        const auto paren_idx = fmt_tok.indexOf('(');
        info.pix_fmt = (paren_idx >= 0 ? fmt_tok.left(paren_idx) : fmt_tok).trimmed().toStdString();
    }

    const QRegularExpression dim_re(R"(\b([1-9]\d*)x([1-9]\d*)\b)");
    if (const auto m = dim_re.match(line); m.hasMatch()) {
        info.width = m.captured(1).toInt();
        info.height = m.captured(2).toInt();
    }
    if (info.width <= 0 || info.height <= 0)
        throw VideoReadError("Invalid video dimensions in '" + utf8_path + "'");

    const QRegularExpression sar_re(R"(\bSAR\s+(\d+):(\d+))");
    if (const auto m = sar_re.match(line); m.hasMatch()) {
        const double num = m.captured(1).toDouble();
        const double den = m.captured(2).toDouble();
        if (num > 0.0 && den > 0.0)
            info.pixel_aspect = num / den;
    }

    std::optional<double> parsed_fps;
    const QRegularExpression fps_re(R"((\d+(?:\.\d+)?)\s*fps\b)");
    if (const auto m = fps_re.match(line); m.hasMatch()) {
        const double v = m.captured(1).toDouble();
        if (std::isfinite(v) && v > 0.0)
            parsed_fps = v;
    }
    if (!parsed_fps) {
        const QRegularExpression tbr_re(R"((\d+(?:\.\d+)?)\s*tbr\b)");
        if (const auto m = tbr_re.match(line); m.hasMatch()) {
            const double v = m.captured(1).toDouble();
            if (std::isfinite(v) && v > 0.0)
                parsed_fps = v;
        }
    }
    if (!parsed_fps)
        throw VideoReadError("Could not determine frame rate for '" + utf8_path + "'");
    info.fps = *parsed_fps;

    if (duration_seconds) {
        const int estimated = static_cast<int>(std::llround(*duration_seconds * info.fps));
        if (estimated > 0)
            info.frame_count = estimated;
    }
    return info;
}

class ProcessGuard {
  public:
    explicit ProcessGuard(QProcess &process) : process_(process) {}
    ~ProcessGuard() {
        if (process_.state() != QProcess::NotRunning) {
            process_.terminate();
            if (!process_.waitForFinished(2000)) {
                process_.kill();
                process_.waitForFinished(2000);
            }
        }
    }
    ProcessGuard(const ProcessGuard &) = delete;
    ProcessGuard &operator=(const ProcessGuard &) = delete;

  private:
    QProcess &process_;
};
} // namespace

VideoInfo FFmpegVideoReader::probe(const std::filesystem::path &path) const {
    const std::string utf8 = path_to_utf8(path);
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec))
        throw VideoReadError("Video file not found: " + utf8);

    const QString ffprobe = discover_ffprobe(false);
    if (!ffprobe.isEmpty()) {
        QProcess proc;
        proc.setProcessChannelMode(QProcess::SeparateChannels);
        const QStringList args{
            "-v",
            "error",
            "-show_entries",
            "stream=index,codec_type,codec_name,pix_fmt,width,height,r_frame_rate,avg_frame_rate,"
            "nb_frames,sample_aspect_ratio",
            "-show_entries",
            "format=duration",
            "-of",
            "json",
            QString::fromStdString(utf8),
        };
        proc.start(ffprobe, args, QIODevice::ReadOnly);
        if (!proc.waitForStarted(10000))
            throw VideoReadError("Failed to start ffprobe for '" + utf8 +
                                 "': " + proc.errorString().toStdString());
        if (!proc.waitForFinished(30000)) {
            proc.kill();
            proc.waitForFinished(2000);
            throw VideoReadError("ffprobe timed out for '" + utf8 + "'");
        }
        const QByteArray stdout_data = proc.readAllStandardOutput();
        const QByteArray stderr_data = proc.readAllStandardError();
        if (proc.exitStatus() != QProcess::NormalExit || proc.exitCode() != 0) {
            QString details = QString::fromUtf8(stderr_data).trimmed();
            if (details.isEmpty())
                details = QString::fromUtf8(stdout_data).trimmed();
            if (details.isEmpty())
                details = QString("exit code %1").arg(proc.exitCode());
            throw VideoReadError("ffprobe failed for '" + utf8 + "': " + details.toStdString());
        }

        QJsonParseError parse_error;
        const QJsonDocument doc = QJsonDocument::fromJson(stdout_data, &parse_error);
        if (parse_error.error != QJsonParseError::NoError || !doc.isObject())
            throw VideoReadError("Invalid JSON from ffprobe for '" + utf8 +
                                 "': " + parse_error.errorString().toStdString());

        const QJsonObject root = doc.object();
        const QJsonValue streams_val = root.value("streams");
        if (!streams_val.isArray())
            throw VideoReadError("No streams found in ffprobe output for '" + utf8 + "'");

        const QJsonArray streams = streams_val.toArray();
        QJsonObject video_stream;
        bool found_video = false;
        bool has_audio = false;
        for (const QJsonValue &entry : streams) {
            if (!entry.isObject())
                continue;
            const QJsonObject obj = entry.toObject();
            const QString codec_type = obj.value("codec_type").toString().trimmed().toLower();
            if (codec_type == "video" && !found_video) {
                video_stream = obj;
                found_video = true;
            } else if (codec_type == "audio") {
                has_audio = true;
            }
        }
        if (!found_video)
            throw VideoReadError("No video stream found in '" + utf8 + "'");

        const auto width = parse_positive_int(video_stream.value("width"));
        const auto height = parse_positive_int(video_stream.value("height"));
        if (!width || !height)
            throw VideoReadError("Invalid video dimensions in '" + utf8 + "'");

        auto fps = parse_rational_double(video_stream.value("r_frame_rate"));
        if (!fps)
            fps = parse_rational_double(video_stream.value("avg_frame_rate"));
        if (!fps)
            throw VideoReadError("Could not determine frame rate for '" + utf8 + "'");

        VideoInfo info;
        info.width = *width;
        info.height = *height;
        info.fps = *fps;
        info.frame_count = parse_positive_int(video_stream.value("nb_frames"));
        if (!info.frame_count && root.value("format").isObject()) {
            const auto duration =
                parse_positive_double(root.value("format").toObject().value("duration"));
            if (duration) {
                const int est = static_cast<int>(std::llround(*duration * info.fps));
                if (est > 0)
                    info.frame_count = est;
            }
        }
        info.pixel_aspect =
            parse_rational_double(video_stream.value("sample_aspect_ratio")).value_or(1.0);
        info.codec_name = video_stream.value("codec_name").toString().toStdString();
        info.pix_fmt = video_stream.value("pix_fmt").toString().toStdString();
        info.has_audio = has_audio;
        return info;
    }

    QString ffmpeg;
    try {
        ffmpeg = discover_ffmpeg();
    } catch (const RenderKitError &error) {
        throw VideoReadError(error.what());
    }

    QProcess proc;
    proc.setProcessChannelMode(QProcess::SeparateChannels);
    proc.start(ffmpeg, {"-hide_banner", "-i", QString::fromStdString(utf8)}, QIODevice::ReadOnly);
    if (!proc.waitForStarted(10000))
        throw VideoReadError("Failed to start ffmpeg to probe '" + utf8 +
                             "': " + proc.errorString().toStdString());
    if (!proc.waitForFinished(30000)) {
        proc.kill();
        proc.waitForFinished(2000);
        throw VideoReadError("ffmpeg probe timed out for '" + utf8 + "'");
    }
    const QString stderr_text = QString::fromUtf8(proc.readAllStandardError());
    return parse_ffmpeg_stderr_info(stderr_text, utf8);
}

int FFmpegVideoReader::decode_frames(
    const std::filesystem::path &path,
    const std::function<bool(int frame_index, OIIO::ImageBuf &&frame)> &on_frame,
    std::optional<int> start_frame, std::optional<int> end_frame, bool high_bit_depth) const {
    if (!on_frame)
        throw VideoReadError("Frame callback is required");
    if (start_frame && *start_frame < 0)
        throw VideoReadError("start_frame must be >= 0");
    if (end_frame && *end_frame < 0)
        throw VideoReadError("end_frame must be >= 0");
    if (start_frame && end_frame && *start_frame > *end_frame)
        throw VideoReadError("start_frame must be <= end_frame");

    const std::string utf8 = path_to_utf8(path);
    const VideoInfo info = probe(path);

    QString ffmpeg;
    try {
        ffmpeg = discover_ffmpeg();
    } catch (const RenderKitError &error) {
        throw VideoReadError(error.what());
    }

    const QString pix_fmt = high_bit_depth ? "rgb48le" : "rgb24";
    QStringList args{"-v", "error", "-i", QString::fromStdString(utf8)};
    int frame_index = 0;
    if (start_frame || end_frame) {
        const int s_idx = start_frame.value_or(0);
        frame_index = s_idx;
        if (end_frame) {
            const QString vf = QString("select=between(n\\,%1\\,%2),setpts=PTS-STARTPTS")
                                   .arg(s_idx)
                                   .arg(*end_frame);
            args << "-vf" << vf << "-vsync"
                 << "0"
                 << "-frames:v" << QString::number(*end_frame - s_idx + 1);
        } else {
            const QString vf = QString("select=gte(n\\,%1),setpts=PTS-STARTPTS").arg(s_idx);
            args << "-vf" << vf << "-vsync"
                 << "0";
        }
    }
    args << "-f"
         << "rawvideo"
         << "-pix_fmt" << pix_fmt << "pipe:1";

    const std::size_t sample_count =
        static_cast<std::size_t>(info.width) * static_cast<std::size_t>(info.height) * 3;
    const std::size_t bytes_per_sample = high_bit_depth ? 2 : 1;
    const std::size_t frame_bytes = sample_count * bytes_per_sample;
    if (frame_bytes == 0)
        throw VideoReadError("Invalid frame byte size for '" + utf8 + "'");

    QProcess proc;
    ProcessGuard guard(proc);
    proc.setProcessChannelMode(QProcess::SeparateChannels);
    proc.start(ffmpeg, args, QIODevice::ReadOnly);
    if (!proc.waitForStarted(10000))
        throw VideoReadError("Failed to start ffmpeg for '" + utf8 +
                             "': " + proc.errorString().toStdString());

    QByteArray stdout_buf;
    QByteArray stderr_tail;
    std::vector<float> floats(sample_count);
    int decoded_count = 0;
    bool cancelled = false;

    auto drain_stderr = [&] {
        constexpr qsizetype kMaxTail = 64 * 1024;
        const QByteArray chunk = proc.readAllStandardError();
        if (chunk.isEmpty())
            return;
        stderr_tail.append(chunk);
        if (stderr_tail.size() > kMaxTail)
            stderr_tail.remove(0, stderr_tail.size() - kMaxTail);
    };

    auto emit_ready_frames = [&]() -> bool {
        qsizetype offset = 0;
        const qsizetype frame_size = static_cast<qsizetype>(frame_bytes);
        while (stdout_buf.size() - offset >= frame_size) {
            const auto *raw =
                reinterpret_cast<const unsigned char *>(stdout_buf.constData() + offset);
            if (high_bit_depth) {
                for (std::size_t i = 0; i < sample_count; ++i) {
                    const std::uint16_t val = static_cast<std::uint16_t>(raw[i * 2]) |
                                              (static_cast<std::uint16_t>(raw[i * 2 + 1]) << 8);
                    floats[i] = static_cast<float>(val) / 65535.0f;
                }
            } else {
                for (std::size_t i = 0; i < sample_count; ++i)
                    floats[i] = static_cast<float>(raw[i]) / 255.0f;
            }
            offset += frame_size;

            OIIO::ImageSpec spec(info.width, info.height, 3, OIIO::TypeDesc::FLOAT);
            if (std::abs(info.pixel_aspect - 1.0) > 1e-4)
                spec.attribute("PixelAspectRatio", static_cast<float>(info.pixel_aspect));
            OIIO::ImageBuf frame(spec);
            const OIIO::ROI roi(0, info.width, 0, info.height, 0, 1, 0, 3);
#if OIIO_VERSION_MAJOR >= 3
            const bool set_ok =
                frame.set_pixels(roi, OIIO::cspan<float>(floats.data(), floats.size()));
#else
            const bool set_ok = frame.set_pixels(roi, OIIO::TypeDesc::FLOAT, floats.data());
#endif
            if (!set_ok)
                throw VideoReadError("Failed to populate ImageBuf for frame " +
                                     std::to_string(frame_index) + ": " + frame.geterror());

            ++decoded_count;
            const bool keep_going = on_frame(frame_index, std::move(frame));
            ++frame_index;
            if (!keep_going) {
                cancelled = true;
                stdout_buf.remove(0, offset);
                return false;
            }
        }
        if (offset > 0)
            stdout_buf.remove(0, offset);
        return true;
    };

    while (true) {
        stdout_buf.append(proc.readAllStandardOutput());
        drain_stderr();
        if (!emit_ready_frames())
            break;
        if (proc.state() == QProcess::NotRunning)
            break;
        if (!proc.waitForReadyRead(30000)) {
            if (proc.state() == QProcess::NotRunning)
                break;
            throw VideoReadError("Timed out reading video frames from FFmpeg for '" + utf8 + "'");
        }
    }

    if (cancelled) {
        if (proc.state() != QProcess::NotRunning) {
            proc.terminate();
            if (!proc.waitForFinished(2000)) {
                proc.kill();
                proc.waitForFinished(2000);
            }
        }
        return decoded_count;
    }

    stdout_buf.append(proc.readAllStandardOutput());
    drain_stderr();
    if (!emit_ready_frames())
        return decoded_count;

    if (!stdout_buf.isEmpty())
        throw VideoReadError("Truncated video frame at index " + std::to_string(frame_index) +
                             " in '" + utf8 + "': expected " + std::to_string(frame_bytes) +
                             " bytes, got " + std::to_string(stdout_buf.size()));

    if (proc.state() != QProcess::NotRunning && !proc.waitForFinished(10000))
        throw VideoReadError("FFmpeg did not finish decoding '" + utf8 + "'");

    if (proc.exitStatus() != QProcess::NormalExit || proc.exitCode() != 0) {
        const QString err = QString::fromUtf8(stderr_tail).trimmed();
        throw VideoReadError(
            "FFmpeg decode failed for '" + utf8 + "': " +
            (err.isEmpty() ? "exit code " + std::to_string(proc.exitCode()) : err.toStdString()));
    }

    return decoded_count;
}
} // namespace rk
