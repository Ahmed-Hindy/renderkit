#include "workers.hpp"
#include "core/converter.hpp"
#include "core/exceptions.hpp"
#include "core/path_utils.hpp"
#include "core/sequence_names.hpp"
#include "io/image_reader.hpp"
#include "preview_image.hpp"
#include "processing/slate.hpp"
#include <algorithm>
#include <cmath>

namespace rk {
ConversionWorker::ConversionWorker(ConversionConfig config, std::filesystem::path ocio_config,
                                   QObject *parent)
    : QThread(parent), config_(std::move(config)), ocio_config_(std::move(ocio_config)) {}
void ConversionWorker::run() {
    try {
        SequenceConverter(config_, ocio_config_).convert([this](int current, int total) {
            emit progress_changed(current, total);
            return !cancelled_.load();
        });
        emit conversion_finished(QString::fromStdString(config_.output_path));
    } catch (const ConversionCancelledError &) {
        emit conversion_cancelled();
    } catch (const std::exception &error) {
        emit conversion_failed(QString::fromUtf8(error.what()));
    }
}
PreviewWorker::PreviewWorker(FramePreparationOptions options, QObject *parent) : QThread(parent) {
    request_.options = std::move(options);
}
PreviewWorker::PreviewWorker(Request request, QObject *parent)
    : QThread(parent), request_(std::move(request)) {}
void PreviewWorker::run() {
    try {
        FramePreparationOptions options = request_.options;
        if (request_.ocio_options.display)
            options.ocio_options.display = request_.ocio_options.display;
        if (request_.ocio_options.view)
            options.ocio_options.view = request_.ocio_options.view;
        if (request_.ocio_options.output_space)
            options.ocio_options.output_space = request_.ocio_options.output_space;
        if (request_.ocio_options.exposure != 0.0)
            options.ocio_options.exposure = request_.ocio_options.exposure;
        if (request_.ocio_options.gamma != 1.0)
            options.ocio_options.gamma = request_.ocio_options.gamma;
        if (request_.watermark)
            options.watermark = request_.watermark;

        if (request_.preview_slate && request_.slate) {
            int base_width = 1280;
            int base_height = 720;
            if (!options.frame_path.empty()) {
                try {
                    const auto info = OIIOReader().get_file_info(options.frame_path);
                    if (info.width > 0 && info.height > 0) {
                        base_width = info.width;
                        base_height = info.height;
                    }
                } catch (const std::exception &) {
                }
            }
            const double scale = (std::isfinite(options.output_scale) && options.output_scale > 0.0)
                                     ? options.output_scale
                                     : 1.0;
            const int width = options.output_width.value_or(
                std::max(1, static_cast<int>(std::lround(base_width * scale))));
            const int height = options.output_height.value_or(
                std::max(1, static_cast<int>(std::lround(base_height * scale))));
            emit preview_ready(preview_image(
                render_slate_frame(*request_.slate, width, height, options.metadata)));
            return;
        }

        emit preview_ready(preview_image(prepare_frame_buffer(options).buffer));
    } catch (const std::exception &error) {
        emit preview_failed(QString::fromUtf8(error.what()));
    }
}
FileInfoWorker::FileInfoWorker(QString path, QObject *parent)
    : QThread(parent), path_(std::move(path)) {}
void FileInfoWorker::run() {
    try {
#ifdef Q_OS_WIN
        const std::filesystem::path path(path_.toStdWString());
#else
        const std::filesystem::path path(path_.toStdString());
#endif
        const auto pattern = build_pattern_from_path(path).value_or(path_to_utf8(path));
        auto sequence = SequenceDetector::detect_sequence(pattern);
        auto info =
            OIIOReader().get_file_info(sequence.get_file_path(sequence.frame_numbers.front()));
        emit info_ready(QString::fromStdString(pattern), sequence, info);
    } catch (const std::exception &error) {
        emit info_failed(QString::fromUtf8(error.what()));
    }
}
} // namespace rk
