#include "video_encoder.hpp"
#include "core/exceptions.hpp"
#include "io/ffmpeg_locator.hpp"
#include "scaler.hpp"
#include <OpenImageIO/imagebufalgo.h>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <unordered_map>
#include <vector>
#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace rk {
namespace {
bool is_fallback_eligible(const QString &alias) {
    static const QSet<QString> kEligible{
        "libx264",
        "h264",
        "avc1",
        "libx265",
        "hevc",
        "libaom-av1",
        "libsvtav1",
        "av1",
        "mpeg4",
        "mp4v",
        "xvid",
        "h264_nvenc",
        "hevc_nvenc",
        "h264_qsv",
        "hevc_qsv",
        "h264_videotoolbox",
        "hevc_videotoolbox",
        "h264_vaapi",
    };
    return kEligible.contains(alias);
}

QSet<QString> probe_encoders(const QString &executable) {
    static std::mutex mutex;
    static std::unordered_map<std::string, QSet<QString>> cache;
    std::lock_guard lock(mutex);
    const auto key = executable.toStdString();
    if (const auto found = cache.find(key); found != cache.end())
        return found->second;
    QProcess probe;
    probe.setProcessChannelMode(QProcess::MergedChannels);
    probe.start(executable, {"-hide_banner", "-encoders"});
    if (!probe.waitForStarted(10000) || !probe.waitForFinished(30000) || probe.exitCode() != 0)
        return cache.emplace(key, QSet<QString>{}).first->second;
    const auto output = QString::fromUtf8(probe.readAll());
    const QRegularExpression line(R"(^\s*V\S*\s+(\S+))", QRegularExpression::MultilineOption);
    QSet<QString> available;
    auto matches = line.globalMatch(output);
    while (matches.hasNext())
        available.insert(matches.next().captured(1));
    return cache.emplace(key, std::move(available)).first->second;
}

QString select_encoder(const QString &executable, const QString &requested, bool fallback_allowed) {
    const auto available = probe_encoders(executable);
    if (available.isEmpty() || available.contains(requested))
        return requested;
    if (!fallback_allowed)
        throw VideoEncodingError("Requested FFmpeg encoder '" + requested.toStdString() +
                                 "' is not available");
    QStringList fallback;
    if (requested == "libx264")
        fallback = {"libx265", "libaom-av1", "libsvtav1", "mpeg4"};
    else if (requested == "libx265")
        fallback = {"libaom-av1", "libsvtav1", "mpeg4"};
    else if (requested == "libaom-av1")
        fallback = {"libsvtav1", "libx265", "mpeg4"};
    else if (requested == "libsvtav1")
        fallback = {"libaom-av1", "libx265", "mpeg4"};
    else if (requested == "mpeg4")
        fallback = {"libx265", "libaom-av1", "libsvtav1"};
    else if (requested.startsWith("hevc_"))
        fallback = {"libx265", "libaom-av1", "libsvtav1", "mpeg4"};
    else if (requested.startsWith("h264_"))
        fallback = {"libx264", "libx265", "libaom-av1", "libsvtav1", "mpeg4"};
    else
        fallback = {"libx264", "libx265", "libaom-av1", "libsvtav1", "mpeg4"};
    for (const auto &candidate : fallback)
        if (available.contains(candidate))
            return candidate;
    return requested;
}

int align_dimension(int value, int macro_block_size) {
    const int divisor = std::max(1, macro_block_size);
    return ((value + divisor - 1) / divisor) * divisor;
}
} // namespace

CodecProfile resolve_codec_profile(const QString &codec) {
    const QString key = codec.trimmed().toLower();
    if (key == "libx264" || key == "h264" || key == "avc1")
        return {"libx264", "rgb24", "yuv420p", 8, false, {}, 16, ".mp4"};
    if (key == "libx265" || key == "hevc")
        return {"libx265", "rgb24", "yuv420p", 8, false, {}, 16, ".mp4"};
    if (key == "hevc_10bit" || key == "libx265_10bit")
        return {"libx265", "rgb48le", "yuv420p10le", 10, false, {"-tag:v", "hvc1"}, 16, ".mp4"};
    if (key == "libaom-av1" || key == "av1")
        return {"libaom-av1", "rgb24", "yuv420p", 8, false, {}, 16, ".mp4"};
    if (key == "libsvtav1")
        return {"libsvtav1", "rgb24", "yuv420p", 8, false, {}, 16, ".mp4"};
    if (key == "mpeg4" || key == "mp4v" || key == "xvid")
        return {"mpeg4", "rgb24", "yuv420p", 8, false, {}, 16, ".mp4"};
    if (key == "prores_proxy")
        return {"prores_ks", "rgb48le", "yuv422p10le",
                10,          false,     {"-profile:v", "0", "-vendor", "apl0"},
                2,           ".mov"};
    if (key == "prores_lt")
        return {"prores_ks", "rgb48le", "yuv422p10le",
                10,          false,     {"-profile:v", "1", "-vendor", "apl0"},
                2,           ".mov"};
    if (key == "prores_422")
        return {"prores_ks", "rgb48le", "yuv422p10le",
                10,          false,     {"-profile:v", "2", "-vendor", "apl0"},
                2,           ".mov"};
    if (key == "prores_hq" || key == "prores")
        return {"prores_ks", "rgb48le", "yuv422p10le",
                10,          false,     {"-profile:v", "3", "-vendor", "apl0"},
                2,           ".mov"};
    if (key == "prores_4444")
        return {"prores_ks", "rgba64le", "yuva444p12le",
                12,          true,       {"-profile:v", "4", "-vendor", "apl0"},
                2,           ".mov"};
    if (key == "prores_xq")
        return {"prores_ks", "rgba64le", "yuva444p12le",
                12,          true,       {"-profile:v", "5", "-vendor", "apl0"},
                2,           ".mov"};
    if (key == "dnxhr_lb")
        return {"dnxhd", "rgb24", "yuv422p", 8, false, {"-profile:v", "dnxhr_lb"}, 2, ".mov"};
    if (key == "dnxhr_sq")
        return {"dnxhd", "rgb24", "yuv422p", 8, false, {"-profile:v", "dnxhr_sq"}, 2, ".mov"};
    if (key == "dnxhr_hq")
        return {"dnxhd", "rgb24", "yuv422p", 8, false, {"-profile:v", "dnxhr_hq"}, 2, ".mov"};
    if (key == "dnxhr_hqx")
        return {"dnxhd", "rgb48le", "yuv422p10le", 10, false, {"-profile:v", "dnxhr_hqx"},
                2,       ".mov"};
    if (key == "h264_nvenc")
        return {"h264_nvenc", "rgb24", "yuv420p", 8, false, {"-preset", "p4"}, 16, ".mp4"};
    if (key == "hevc_nvenc")
        return {"hevc_nvenc", "rgb24", "yuv420p", 8, false, {"-preset", "p4"}, 16, ".mp4"};
    if (key == "h264_qsv")
        return {"h264_qsv", "rgb24", "yuv420p", 8, false, {"-preset", "medium"}, 16, ".mp4"};
    if (key == "hevc_qsv")
        return {"hevc_qsv", "rgb24", "yuv420p", 8, false, {"-preset", "medium"}, 16, ".mp4"};
    if (key == "h264_videotoolbox")
        return {"h264_videotoolbox", "rgb24", "yuv420p", 8, false, {}, 16, ".mp4"};
    if (key == "hevc_videotoolbox")
        return {"hevc_videotoolbox", "rgb24", "yuv420p", 8, false, {}, 16, ".mp4"};
    if (key == "h264_vaapi")
        return {"h264_vaapi", "rgb24", "yuv420p", 8, false, {}, 16, ".mp4"};

    return {codec.trimmed(), "rgb24", "yuv420p", 8, false, {}, 16, ".mp4"};
}

VideoEncoder::VideoEncoder(const QString &output_path, int width, int height, double fps,
                           QString codec, int quality, std::optional<int> bitrate,
                           const QString &ffmpeg_executable, const QString &audio_source,
                           bool copy_audio) {
    if (width <= 0 || height <= 0 || fps <= 0 || quality < 0 || quality > 10 ||
        (bitrate && *bitrate <= 0))
        throw VideoEncodingError("Invalid video encoder settings");

    const QString alias = codec.trimmed().toLower();
    CodecProfile profile = resolve_codec_profile(codec);
    width_ = align_dimension(width, profile.macro_block_size);
    height_ = align_dimension(height, profile.macro_block_size);
    bit_depth_ = profile.bit_depth;
    needs_alpha_ = profile.needs_alpha;

    destination_ = QFileInfo(output_path).absoluteFilePath();
    const QFileInfo destination(destination_);
    if (!QDir().mkpath(destination.absolutePath()))
        throw VideoEncodingError("Could not create output directory");

    const QString executable = ffmpeg_executable.isEmpty() ? discover_ffmpeg() : ffmpeg_executable;
    const QString selected_codec =
        select_encoder(executable, profile.ffmpeg_codec, is_fallback_eligible(alias));
    if (selected_codec != profile.ffmpeg_codec) {
        profile = resolve_codec_profile(selected_codec);
        bit_depth_ = profile.bit_depth;
        needs_alpha_ = profile.needs_alpha;
    }

    QStringList args{"-y",
                     "-f",
                     "rawvideo",
                     "-vcodec",
                     "rawvideo",
                     "-s",
                     QString::number(width_) + "x" + QString::number(height_),
                     "-pix_fmt",
                     profile.pix_fmt_in,
                     "-r",
                     QString::number(fps, 'f', 2),
                     "-i",
                     "pipe:0"};

    if (!audio_source.isEmpty()) {
        args << "-i" << audio_source << "-map"
             << "0:v:0"
             << "-map"
             << "1:a:0?"
             << "-c:a" << (copy_audio ? "copy" : "aac") << "-shortest";
    } else {
        args << "-an";
    }

    args << "-vcodec" << selected_codec << "-pix_fmt" << profile.pix_fmt_out;

    for (const auto &extra : profile.extra_params)
        args << extra;

    if (bitrate) {
        args << "-b:v" << (QString::number(*bitrate) + "k");
        if (selected_codec == "libaom-av1")
            args << "-cpu-used"
                 << "6";
        else if (selected_codec == "libsvtav1")
            args << "-preset"
                 << "8";
    }
    args << "-v"
         << "warning"
         << "-movflags"
         << "+faststart"
         << "-color_primaries"
         << "bt709"
         << "-color_trc"
         << "bt709"
         << "-colorspace"
         << "bt709";
    if (!bitrate) {
        if (selected_codec == "libx264" || selected_codec == "libx265")
            args << "-crf" << QString::number(static_cast<int>(18 + (10 - quality) * 1.7));
        else if (selected_codec == "libaom-av1")
            args << "-crf" << QString::number(20 + (10 - quality) * 3) << "-cpu-used"
                 << "6"
                 << "-b:v"
                 << "0";
        else if (selected_codec == "libsvtav1")
            args << "-crf" << QString::number(20 + (10 - quality) * 3) << "-preset"
                 << "8";
        else if (selected_codec == "mpeg4")
            args << "-q:v" << QString::number(static_cast<int>(2 + (10 - quality) * 2.9));
        else if (selected_codec == "h264_nvenc" || selected_codec == "hevc_nvenc")
            args << "-cq" << QString::number(static_cast<int>(18 + (10 - quality) * 1.7));
        else if (selected_codec == "h264_qsv" || selected_codec == "hevc_qsv")
            args << "-global_quality"
                 << QString::number(static_cast<int>(18 + (10 - quality) * 1.7));
        else if (selected_codec == "h264_videotoolbox" || selected_codec == "hevc_videotoolbox")
            args << "-q:v" << QString::number(30 + quality * 5);
        else if (selected_codec == "h264_vaapi")
            args << "-qp" << QString::number(static_cast<int>(18 + (10 - quality) * 1.7));
    }

    const auto logging = qEnvironmentVariable("RENDERKIT_FFMPEG_LOG", "1").trimmed().toLower();
    if (logging != "0" && logging != "false" && logging != "no" && logging != "off") {
        report_.setFileTemplate(QDir::tempPath() + "/renderkit-ffmpeg-XXXXXX.log");
        if (report_.open()) {
            auto report_path = QDir::fromNativeSeparators(report_.fileName());
            report_.close();
            report_path.replace(":", "\\:");
            auto environment = QProcessEnvironment::systemEnvironment();
            environment.insert("FFREPORT", "file=" + report_path + ":level=48");
            process_.setProcessEnvironment(environment);
            args << "-report"
                 << "-loglevel"
                 << "info";
        }
    }
    {
        const QString suffix =
            destination.suffix().isEmpty() ? profile.container_ext.mid(1) : destination.suffix();
        QTemporaryFile output(destination.dir().filePath(".renderkit-XXXXXX." + suffix));
        if (!output.open())
            throw VideoEncodingError("Could not create temporary output: " +
                                     output.errorString().toStdString());
        temporary_path_ = output.fileName();
        output.setAutoRemove(false);
    }
    args << temporary_path_;
    process_.setProcessChannelMode(QProcess::SeparateChannels);
    process_.setStandardOutputFile(QProcess::nullDevice());
    QObject::connect(&process_, &QProcess::readyReadStandardError, &process_,
                     [this] { drain_stderr(); });
    process_.start(executable, args, QIODevice::ReadWrite);
    if (!process_.waitForStarted(10000)) {
        QFile::remove(temporary_path_);
        throw VideoEncodingError("Could not start FFmpeg: " + process_.errorString().toStdString());
    }
}

VideoEncoder::~VideoEncoder() {
    cleanup_process_and_temp();
}

void VideoEncoder::write_frame(const OIIO::ImageBuf &frame) {
    if (finished_)
        throw VideoEncodingError("FFmpeg is not running");
    if (process_.state() == QProcess::NotRunning)
        throw VideoEncodingError(failure_message("FFmpeg is not running"));
    auto image = frame.spec().width == width_ && frame.spec().height == height_
                     ? frame
                     : ImageScaler::scale_buf(frame, width_, height_);

    const int out_channels = needs_alpha_ ? 4 : 3;
    if (image.nchannels() == 1) {
        if (needs_alpha_) {
            const std::array<int, 4> order{0, 0, 0, -1};
            const std::array<float, 4> values{0.0f, 0.0f, 0.0f, 1.0f};
            image = OIIO::ImageBufAlgo::channels(image, 4, order, values);
        } else {
            const std::array<int, 3> order{0, 0, 0};
            image = OIIO::ImageBufAlgo::channels(image, 3, order);
        }
    } else if (image.nchannels() < 3) {
        throw VideoEncodingError("Frame needs one or at least three channels");
    } else if (needs_alpha_ && image.nchannels() == 3) {
        const std::array<int, 4> order{0, 1, 2, -1};
        const std::array<float, 4> values{0.0f, 0.0f, 0.0f, 1.0f};
        image = OIIO::ImageBufAlgo::channels(image, 4, order, values);
    }

    if (image.has_error())
        throw VideoEncodingError(image.geterror());

    const auto &spec = image.spec();
    const OIIO::ROI roi(spec.x, spec.x + width_, spec.y, spec.y + height_, spec.z, spec.z + 1, 0,
                        out_channels);

    qint64 written = 0;
    qint64 expected_bytes = 0;

    if (bit_depth_ > 8) {
        const std::size_t sample_count = static_cast<std::size_t>(width_) *
                                         static_cast<std::size_t>(height_) *
                                         static_cast<std::size_t>(out_channels);
        std::vector<float> floats(sample_count);
#if OIIO_VERSION_MAJOR >= 3
        if (!image.get_pixels(roi, OIIO::span<float>(floats.data(), floats.size())))
#else
        if (!image.get_pixels(roi, OIIO::TypeDesc::FLOAT, floats.data()))
#endif
            throw VideoEncodingError("Could not extract float frame: " + image.geterror());

        std::vector<std::uint8_t> bytes(sample_count * 2);
        for (std::size_t i = 0; i < sample_count; ++i) {
            float v = floats[i];
            if (std::isnan(v))
                v = 0.0f;
            else if (std::isinf(v))
                v = v > 0.0f ? 1.0f : 0.0f;
            v = std::clamp(v, 0.0f, 1.0f);
            const auto u16 = static_cast<std::uint16_t>(v * 65535.0f + 0.5f);
            bytes[i * 2] = static_cast<std::uint8_t>(u16 & 0xFFu);
            bytes[i * 2 + 1] = static_cast<std::uint8_t>((u16 >> 8) & 0xFFu);
        }
        expected_bytes = static_cast<qint64>(bytes.size());
        written = process_.write(reinterpret_cast<const char *>(bytes.data()), expected_bytes);
    } else {
        image = OIIO::ImageBufAlgo::clamp(image, 0.0f, 1.0f);
        if (image.has_error())
            throw VideoEncodingError(image.geterror());
        std::vector<unsigned char> bytes(static_cast<std::size_t>(width_) *
                                         static_cast<std::size_t>(height_) *
                                         static_cast<std::size_t>(out_channels));
#if OIIO_VERSION_MAJOR >= 3
        if (!image.get_pixels(roi, OIIO::span<unsigned char>(bytes.data(), bytes.size())))
#else
        if (!image.get_pixels(roi, OIIO::TypeDesc::UINT8, bytes.data()))
#endif
            throw VideoEncodingError("Could not extract RGB frame: " + image.geterror());
        expected_bytes = static_cast<qint64>(bytes.size());
        written = process_.write(reinterpret_cast<const char *>(bytes.data()), expected_bytes);
    }

    if (written != expected_bytes) {
        if (process_.state() != QProcess::NotRunning)
            process_.waitForFinished(1000);
        const auto err = process_.errorString().toStdString();
        throw VideoEncodingError(
            failure_message(err.empty() ? "Could not write frame to FFmpeg"
                                        : "Could not write frame to FFmpeg (" + err + ")"));
    }
    drain_stderr();
    while (process_.bytesToWrite() > 4 * 1024 * 1024) {
        if (!process_.waitForBytesWritten(30000)) {
            if (process_.error() != QProcess::Timedout && process_.state() != QProcess::NotRunning)
                process_.waitForFinished(1000);
            throw VideoEncodingError(failure_message("FFmpeg stopped accepting frames (" +
                                                     process_.errorString().toStdString() + ")"));
        }
        drain_stderr();
    }
}

void VideoEncoder::finish() {
    if (finished_)
        return;
    if (process_.state() != QProcess::NotRunning) {
        process_.closeWriteChannel();
        if (!process_.waitForFinished(120000) && process_.state() != QProcess::NotRunning) {
            const auto message = failure_message("FFmpeg did not finish (" +
                                                 process_.errorString().toStdString() + ")");
            cleanup_process_and_temp();
            throw VideoEncodingError(message);
        }
    }
    if (process_.exitStatus() != QProcess::NormalExit || process_.exitCode() != 0) {
        const auto status =
            process_.exitStatus() == QProcess::CrashExit
                ? std::string("FFmpeg failed (crashed)")
                : "FFmpeg failed (exit code " + std::to_string(process_.exitCode()) + ")";
        const auto message = failure_message(status);
        cleanup_process_and_temp();
        throw VideoEncodingError(message);
    }
#ifdef Q_OS_WIN
    if (!MoveFileExW(reinterpret_cast<const wchar_t *>(temporary_path_.utf16()),
                     reinterpret_cast<const wchar_t *>(destination_.utf16()),
                     MOVEFILE_REPLACE_EXISTING)) {
        const auto error_code = GetLastError();
        cleanup_process_and_temp();
        throw VideoEncodingError("Could not replace output file (Windows error " +
                                 std::to_string(error_code) + ")");
    }
#else
    std::error_code error;
    std::filesystem::rename(temporary_path_.toStdString(), destination_.toStdString(), error);
    if (error) {
        cleanup_process_and_temp();
        throw VideoEncodingError("Could not replace output file: " + error.message());
    }
#endif
    temporary_path_.clear();
    finished_ = true;
}

void VideoEncoder::drain_stderr() {
    constexpr qsizetype kMaxStderrTailBytes = 16 * 1024;
    const auto chunk = process_.readAllStandardError();
    if (chunk.isEmpty())
        return;
    stderr_tail_.append(chunk);
    if (stderr_tail_.size() > kMaxStderrTailBytes)
        stderr_tail_.remove(0, stderr_tail_.size() - kMaxStderrTailBytes);
}

std::string VideoEncoder::failure_message(const std::string &prefix) {
    drain_stderr();
    QByteArray detail = stderr_tail_.trimmed();
    if (!report_.fileName().isEmpty()) {
        QFile log(report_.fileName());
        if (log.open(QIODevice::ReadOnly)) {
            constexpr qint64 kMaxReportReadBytes = 64 * 1024;
            if (log.size() > kMaxReportReadBytes)
                log.seek(log.size() - kMaxReportReadBytes);
            const auto lines = log.readAll().split('\n');
            const int start = std::max(0, static_cast<int>(lines.size()) - 80);
            for (int i = start; i < lines.size(); ++i) {
                const auto trimmed = lines[i].trimmed();
                if (!trimmed.isEmpty()) {
                    if (!detail.isEmpty())
                        detail += '\n';
                    detail += trimmed;
                }
            }
        }
    }
    if (detail.isEmpty())
        return prefix;
    return prefix + ": " + detail.toStdString();
}

void VideoEncoder::cleanup_process_and_temp() {
    if (process_.state() != QProcess::NotRunning) {
        process_.kill();
        process_.waitForFinished(5000);
    }
    if (!temporary_path_.isEmpty())
        QFile::remove(temporary_path_);
}
} // namespace rk
