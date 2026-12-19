#pragma once
#include <OpenImageIO/imagebuf.h>
#include <QByteArray>
#include <QProcess>
#include <QString>
#include <QTemporaryFile>
#include <optional>
#include <string>

namespace rk {
class VideoEncoder {
  public:
    VideoEncoder(const QString &output_path, int width, int height, double fps,
                 QString codec = "libx264", int quality = 10, std::optional<int> bitrate = {},
                 const QString &ffmpeg_executable = {});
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
    bool finished_ = false;
};
} // namespace rk
