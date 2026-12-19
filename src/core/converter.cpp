#include "converter.hpp"
#include "exceptions.hpp"
#include "io/image_reader.hpp"
#include "path_utils.hpp"
#include "processing/burnin.hpp"
#include "processing/color_space.hpp"
#include "processing/contact_sheet.hpp"
#include "processing/frame_pipeline.hpp"
#include "processing/slate.hpp"
#include "processing/video_encoder.hpp"
#include "sequence.hpp"
#include "sequence_names.hpp"
#include <QDate>
#include <QString>
#include <QtGlobal>
#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <exception>
#include <limits>
#include <mutex>
#include <optional>
#include <set>
#include <stop_token>
#include <thread>
#include <utility>
#include <vector>

namespace rk {
namespace {
std::string preset_label(ColorSpacePreset preset) {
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
    return "linear_to_srgb";
}

std::string resolve_current_user() {
    QString user = qEnvironmentVariable("USER", qEnvironmentVariable("USERNAME", "artist"));
    if (user.trimmed().isEmpty())
        user = qEnvironmentVariable("USERNAME", "artist");
    if (user.trimmed().isEmpty())
        user = QStringLiteral("artist");
    return user.toStdString();
}

std::string format_smpte_timecode(int frame_number, double fps) {
    const long long timebase = std::max<long long>(1, std::llround(fps));
    const long long total_frames = std::max<long long>(0, static_cast<long long>(frame_number));
    const long long ff = total_frames % timebase;
    const long long total_seconds = total_frames / timebase;
    const long long ss = total_seconds % 60;
    const long long total_minutes = total_seconds / 60;
    const long long mm = total_minutes % 60;
    const long long hh = (total_minutes / 60) % 24;
    return QStringLiteral("%1:%2:%3:%4")
        .arg(hh, 2, 10, QChar('0'))
        .arg(mm, 2, 10, QChar('0'))
        .arg(ss, 2, 10, QChar('0'))
        .arg(ff, 2, 10, QChar('0'))
        .toStdString();
}

template <typename PrepareFn> class FramePrefetchPool {
  public:
    FramePrefetchPool(int workers, const std::vector<int> &frames, PrepareFn &prepare)
        : frames_(frames), prepare_(prepare),
          slots_(std::min<std::size_t>(workers, frames.size())) {
        const auto thread_count = slots_.size();
        threads_.reserve(thread_count);
        for (std::size_t i = 0; i < thread_count; ++i)
            threads_.emplace_back([this](std::stop_token stop_token) { worker_loop(stop_token); });
    }

    ~FramePrefetchPool() {
        for (auto &thread : threads_)
            thread.request_stop();
        threads_.clear();
    }

    FramePrefetchPool(const FramePrefetchPool &) = delete;
    FramePrefetchPool &operator=(const FramePrefetchPool &) = delete;

    OIIO::ImageBuf next() {
        std::unique_lock lock(mutex_);
        auto &slot = slots_[next_consume_ % slots_.size()];
        consumer_cv_.wait(lock, [&] { return slot.ready; });
        auto error = std::move(slot.error);
        auto buffer = std::move(slot.buffer);
        slot.ready = false;
        slot.error = nullptr;
        slot.buffer.reset();
        ++next_consume_;
        lock.unlock();
        worker_cv_.notify_one();
        if (error)
            std::rethrow_exception(error);
        return std::move(*buffer);
    }

  private:
    struct Slot {
        std::optional<OIIO::ImageBuf> buffer;
        std::exception_ptr error;
        bool ready = false;
    };

    void worker_loop(std::stop_token stop_token) {
        while (true) {
            std::size_t index = 0;
            {
                std::unique_lock lock(mutex_);
                worker_cv_.wait(lock, stop_token, [&] {
                    return next_assign_ < frames_.size() &&
                           (next_assign_ - next_consume_) < slots_.size();
                });
                if (stop_token.stop_requested() || next_assign_ >= frames_.size())
                    return;
                index = next_assign_++;
            }

            std::optional<OIIO::ImageBuf> buffer;
            std::exception_ptr error;
            try {
                buffer.emplace(prepare_(frames_[index]));
            } catch (...) {
                error = std::current_exception();
            }

            {
                std::lock_guard lock(mutex_);
                auto &slot = slots_[index % slots_.size()];
                slot.buffer = std::move(buffer);
                slot.error = std::move(error);
                slot.ready = true;
            }
            consumer_cv_.notify_one();
        }
    }

    const std::vector<int> &frames_;
    PrepareFn &prepare_;
    std::vector<Slot> slots_;
    std::mutex mutex_;
    std::condition_variable_any worker_cv_;
    std::condition_variable consumer_cv_;
    std::size_t next_assign_ = 0;
    std::size_t next_consume_ = 0;
    std::vector<std::jthread> threads_;
};
} // namespace

void SequenceConverter::convert(const ProgressCallback &progress) const {
    config_.validate();
    auto sequence = SequenceDetector::detect_sequence(config_.input_pattern);
    std::vector<int> frames;
    for (auto frame : sequence.frame_numbers)
        if ((!config_.start_frame || frame >= *config_.start_frame) &&
            (!config_.end_frame || frame <= *config_.end_frame))
            frames.push_back(frame);
    if (frames.empty())
        throw std::invalid_argument("No frames found in specified range");
    const auto sample = sequence.get_file_path(frames.front());
    OIIOReader reader;
    auto info = reader.get_file_info(sample);
    auto fps = config_.fps ? config_.fps : SequenceDetector::auto_detect_fps(frames, {}, sample);
    if (!fps || *fps <= 0)
        throw std::invalid_argument("Could not determine FPS");

    const auto resolved_ocio = resolve_ocio_config_path(config_.ocio_config_path, ocio_config_);

    auto input_space = config_.explicit_input_color_space;
    auto preset = config_.color_space_preset;
    if (config_.ocio_config_path || config_.ocio_display || config_.ocio_view ||
        config_.ocio_output_space) {
        preset = ColorSpacePreset::OcioConversion;
    }
    if (!input_space && info.color_space &&
        (preset == ColorSpacePreset::LinearToSrgb || preset == ColorSpacePreset::OcioConversion)) {
        input_space = info.color_space;
        preset = ColorSpacePreset::OcioConversion;
    }

    const int first = config_.start_frame.value_or(frames.front());
    const int last = config_.end_frame.value_or(frames.back());
    const auto count = static_cast<long long>(last) - first + 1;
    if (count <= 0 || count > std::numeric_limits<int>::max())
        throw ConfigurationError("Invalid frame range");
    const std::set<int> existing(frames.begin(), frames.end());

    int output_width = config_.width.value_or(info.width);
    int output_height = config_.height.value_or(info.height);
    auto sheet_config = config_.contact_sheet_mode ? config_.contact_sheet_config : std::nullopt;
    if (sheet_config) {
        if (!sheet_config->layer_width && !sheet_config->layer_height) {
            sheet_config->layer_width = config_.width;
            sheet_config->layer_height = config_.height;
        }
        const auto size =
            ContactSheetGenerator(*sheet_config)
                .canvas_size(static_cast<int>(info.layers.size()), info.width, info.height);
        output_width = size.first;
        output_height = size.second;
    }

    std::string shot = derive_sequence_stem(config_.input_pattern);
    if (shot.empty() && config_.slate_config && !config_.slate_config->shot.empty())
        shot = config_.slate_config->shot;
    const std::string show = config_.slate_config ? config_.slate_config->show : std::string{};
    const std::string artist = config_.slate_config ? config_.slate_config->artist : std::string{};
    const std::string user = resolve_current_user();
    const std::string date = QDate::currentDate().toString(Qt::ISODate).toStdString();
    const std::string resolution =
        std::to_string(output_width) + "x" + std::to_string(output_height);
    const std::string frame_range = std::to_string(first) + "-" + std::to_string(last);
    const std::string layer_name =
        sheet_config
            ? std::string("Contact Sheet")
            : (config_.layer && !config_.layer->empty() ? *config_.layer : std::string("RGBA"));
    const std::string colorspace_name = input_space.value_or("");
    const OcioTransformOptions ocio_options{
        config_.ocio_display, config_.ocio_view, config_.ocio_output_space,
        config_.exposure,     config_.gamma,
    };

    auto build_metadata = [&](int frame_number, const std::filesystem::path &frame_path) {
        BurnInMetadata meta;
        meta.frame = frame_number;
        meta.file = path_to_utf8(frame_path.filename());
        meta.fps = *fps;
        meta.layer = layer_name;
        meta.colorspace = colorspace_name;
        meta.shot = shot;
        meta.show = show;
        meta.artist = artist;
        meta.user = user;
        meta.date = date;
        meta.resolution = resolution;
        meta.frame_range = frame_range;
        meta.timecode = format_smpte_timecode(frame_number, *fps);
        return meta;
    };

    auto prepare = [this, &sequence, &resolved_ocio, preset, &input_space, output_width,
                    output_height, sheet_config, &ocio_options, &build_metadata](int frame_number) {
        auto frame_path = sequence.get_file_path(frame_number);
        FramePreparationOptions options;
        options.frame_path = frame_path;
        options.ocio_config = resolved_ocio;
        options.preset = preset;
        options.input_space = input_space;
        options.layer = config_.layer;
        options.contact_sheet = sheet_config;
        options.burnin = config_.burnin_config;
        options.output_width = output_width;
        options.output_height = output_height;
        options.metadata = build_metadata(frame_number, frame_path);
        options.ocio_options = ocio_options;
        options.watermark = config_.watermark_config;
        return prepare_frame_buffer(options).buffer;
    };

    const QString audio_source = config_.audio_path && !config_.audio_path->empty()
                                     ? QString::fromStdString(*config_.audio_path)
                                     : QString{};
    VideoEncoder encoder(QString::fromStdString(config_.output_path), output_width, output_height,
                         *fps, QString::fromStdString(config_.codec), config_.quality,
                         config_.bitrate, QString{}, audio_source, config_.copy_audio);

    if (config_.slate_config && config_.slate_config->enabled) {
        if (progress && !progress(0, static_cast<int>(count)))
            throw ConversionCancelledError("Conversion cancelled by user");
        auto slate_meta = build_metadata(first, sample);
        slate_meta.resolution =
            std::to_string(encoder.width()) + "x" + std::to_string(encoder.height());
        if (slate_meta.colorspace.empty())
            slate_meta.colorspace = preset_label(preset);
        auto slate_frame = render_slate_frame(*config_.slate_config, encoder.width(),
                                              encoder.height(), slate_meta);
        encoder.write_frame(slate_frame);
    }

    const int workers = std::max(1, config_.prefetch_workers);
    std::optional<FramePrefetchPool<decltype(prepare)>> pool;
    if (workers > 1)
        pool.emplace(workers, frames, prepare);
    std::size_t next_frame = 0;
    std::optional<OIIO::ImageBuf> previous;
    for (long long frame = first; frame <= last; ++frame) {
        const int index = static_cast<int>(frame - first);
        if (progress && !progress(index, static_cast<int>(count)))
            throw ConversionCancelledError("Conversion cancelled by user");
        if (existing.contains(static_cast<int>(frame))) {
            if (pool)
                previous = pool->next();
            else
                previous = prepare(frames[next_frame++]);
        }
        if (previous)
            encoder.write_frame(*previous);
    }
    pool.reset();
    encoder.finish();
    if (progress)
        progress(static_cast<int>(count), static_cast<int>(count));
}
} // namespace rk
