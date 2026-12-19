#pragma once
#include <OpenImageIO/imagebuf.h>
#include <QByteArray>
#include <QProcess>
#include <QString>
#include <QStringList>
#include <QTemporaryFile>
#include <optional>
#include <string>

namespace rk {
struct CodecProfile {
    QString ffmpeg_codec;
    QString pix_fmt_in = "rgb24";
    QString pix_fmt_out = "yuv420p";
    int bit_depth = 8;
    bool needs_alpha = false;
    QStringList extra_params;
    int macro_block_size = 16;
    QString container_ext = ".mp4";
};

CodecProfile resolve_codec_profile(const QString &codec);

class VideoEncoder {
  public:
    VideoEncoder(const QString &output_path, int width, int height, double fps,
                 QString codec = "libx264", int quality = 10, std::optional<int> bitrate = {},
                 const QString &ffmpeg_executable = {}, const QString &audio_source = {},
                 bool copy_audio = true);
    ~VideoEncoder();
    void write_frame(const OIIO::ImageBuf &frame);
    void finish();
    int width() const {
        return width_;
    }
    int height() const {
        return height_;
    }

  private:
    void drain_stderr();
    std::string failure_message(const std::string &prefix);
    void cleanup_process_and_temp();
    QProcess process_;
    QTemporaryFile report_;
    QString destination_;
    QString temporary_path_;
    QByteArray stderr_tail_;
    int width_;
    int height_;
    int bit_depth_ = 8;
    bool needs_alpha_ = false;
    bool finished_ = false;
};
} // namespace rk
