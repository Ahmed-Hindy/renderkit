#include "core/batch.hpp"
#include "core/config.hpp"
#include "core/converter.hpp"
#include "core/exceptions.hpp"
#include "core/path_utils.hpp"
#include "core/presets.hpp"
#include "core/sequence.hpp"
#include "core/sequence_replacement.hpp"
#include "core/transcode.hpp"
#include "core/video_ingest.hpp"
#include "io/ffmpeg_locator.hpp"
#include "io/image_reader.hpp"
#include "io/video_reader.hpp"
#include "processing/burnin.hpp"
#include "processing/color_space.hpp"
#include "processing/frame_pipeline.hpp"
#include "processing/slate.hpp"
#include "processing/still_contact_sheet.hpp"
#include "processing/video_encoder.hpp"
#include "processing/watermark.hpp"
#include <OpenImageIO/imagebufalgo.h>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <source_location>
#include <stdexcept>
#include <vector>

namespace {
void check(bool condition, const std::source_location &loc = std::source_location::current()) {
    if (!condition) {
        throw std::runtime_error("VFX pipeline check failed at line " + std::to_string(loc.line()));
    }
}

QString test_ffmpeg() {
#ifdef RENDERKIT_TEST_FFMPEG
    const auto bundled = QString::fromUtf8(RENDERKIT_TEST_FFMPEG);
    if (QFileInfo::exists(bundled))
        return bundled;
#endif
    return QStandardPaths::findExecutable("ffmpeg");
}

QString test_ffprobe() {
#ifdef RENDERKIT_TEST_FFPROBE
    const auto bundled = QString::fromUtf8(RENDERKIT_TEST_FFPROBE);
    if (QFileInfo::exists(bundled))
        return bundled;
#endif
    return QStandardPaths::findExecutable("ffprobe");
}
} // namespace

int main(int argc, char **argv) try {
    QCoreApplication app(argc, argv);
    QTemporaryDir temp_dir;
    check(temp_dir.isValid());
    const std::filesystem::path ocio_path(RENDERKIT_TEST_OCIO_PATH);
    const std::filesystem::path presets_dir(RENDERKIT_TEST_PRESETS_DIR);

    // 1. $OCIO environment variable resolution & explicit override.
    const auto copied_ocio = temp_dir.filePath("custom.ocio");
    check(QFile::copy(QString::fromStdString(rk::path_to_utf8(ocio_path)), copied_ocio));
    qputenv("OCIO", copied_ocio.toUtf8());
    check(rk::resolve_ocio_config_path({}, ocio_path) ==
          std::filesystem::path(copied_ocio.toStdString()));
    check(rk::resolve_ocio_config_path(rk::path_to_utf8(ocio_path), {}) == ocio_path);
    qunsetenv("OCIO");

    // 2. Exposure / gamma grading and OCIO display/view conversion.
    {
        OIIO::ImageBuf source(OIIO::ImageSpec(4, 4, 4, OIIO::TypeDesc::FLOAT));
        const float rgba[] = {0.2f, 0.4f, 0.6f, 0.75f};
        check(OIIO::ImageBufAlgo::fill(source, rgba));

        rk::ColorSpaceConverter converter(rk::ColorSpacePreset::OcioConversion, ocio_path);
        rk::OcioTransformOptions grade;
        grade.exposure = 1.0; // +1 EV -> doubles linear RGB before transform
        grade.gamma = 2.0;
        const auto graded = converter.convert_buf(source, "ACES - ACEScg", grade);
        check(graded.nchannels() == 4);
        check(std::abs(graded.getchannel(0, 0, 0, 3) - 0.75f) < 0.001f);

        rk::OcioTransformOptions ungraded;
        const auto base = converter.convert_buf(source, "ACES - ACEScg", ungraded);
        check(graded.getchannel(0, 0, 0, 0) > base.getchannel(0, 0, 0, 0));

        rk::OcioTransformOptions display_view;
        display_view.display = "sRGB Monitor";
        display_view.view = "sRGB";
        const auto dv = converter.convert_buf(source, "ACES - ACEScg", display_view);
        check(dv.spec().width == 4 && std::isfinite(dv.getchannel(0, 0, 0, 0)));

        const auto direct =
            converter.convert_spaces(source, "Utility - sRGB - Texture", "Utility - Linear - sRGB");
        check(direct.getchannel(0, 0, 0, 0) < source.getchannel(0, 0, 0, 0));
    }

    // 3. Burn-in 6-zone layout, Intro Slate, and Watermark compositing.
    {
        OIIO::ImageBuf frame(OIIO::ImageSpec(320, 180, 3, OIIO::TypeDesc::FLOAT));
        const float mid[] = {0.25f, 0.25f, 0.25f};
        check(OIIO::ImageBufAlgo::fill(frame, mid));

        rk::BurnInMetadata meta{1001, "shot_010.1001.exr", 24.0, "RGBA", "ACEScg"};
        meta.shot = "shot_010";
        meta.user = "artist";
        meta.date = "2026-12-17";
        meta.resolution = "320x180";
        meta.frame_range = "1001-1002";
        meta.timecode = "00:00:41:17";

        rk::BurnInConfig burnin;
        rk::BurnInElement top_left;
        top_left.text_template = "{shot} | {timecode}";
        top_left.zone = "top_left";
        top_left.font_size = 14;
        rk::BurnInElement bottom_right;
        bottom_right.text_template = "Frame {frame} ({frame_range})";
        bottom_right.zone = "bottom_right";
        bottom_right.alignment = "right";
        bottom_right.font_size = 14;
        burnin.elements = {top_left, bottom_right};
        rk::apply_burnins(frame, meta, burnin);
        check(frame.getchannel(0, 179, 0, 0) < 0.24f); // bottom background bar darkened

        rk::WatermarkConfig watermark;
        watermark.text = "CONFIDENTIAL - {user}";
        watermark.opacity = 35;
        watermark.font_size = 22;
        watermark.tiled = true;
        watermark.spacing = 120;
        rk::apply_watermark(frame, watermark, meta);
        bool watermark_brightened = false;
        for (int y = 40; y < 140 && !watermark_brightened; ++y)
            for (int x = 20; x < 300 && !watermark_brightened; ++x)
                watermark_brightened = frame.getchannel(x, y, 0, 0) > 0.30f;
        check(watermark_brightened);

        rk::SlateConfig slate_cfg;
        slate_cfg.enabled = true;
        slate_cfg.title = "Dailies";
        slate_cfg.show = "SHOW";
        slate_cfg.shot = "SH010";
        slate_cfg.artist = "Ahmed";
        slate_cfg.notes = "Check comp";
        const auto slate = rk::render_slate_frame(slate_cfg, 640, 360, meta);
        check(slate.spec().width == 640 && slate.spec().height == 360 && slate.nchannels() == 4);
    }

    // 4. Preset round-trip and repository studio presets.
    {
        for (const auto *name : {"studio_dailies.json", "editorial_prores422.json",
                                 "client_review_watermarked.json"}) {
            const auto cfg = rk::load_preset_file(presets_dir / name, "render.%04d.exr", "out.mp4");
            cfg.validate();
        }
        const auto preset_file =
            std::filesystem::path(temp_dir.filePath("saved.json").toStdString());
        rk::ConversionConfigBuilder builder;
        builder.with_input_pattern("shot.%04d.exr")
            .with_output_path("shot.mov")
            .with_codec("prores_422")
            .with_ocio(std::nullopt, std::string("ACES - ACEScg"), std::string("sRGB Monitor"),
                       std::string("sRGB"))
            .with_grade(0.75, 1.1)
            .with_slate(rk::SlateConfig{true, "Title", "Show", "Shot", "Artist", "Notes"})
            .with_watermark(rk::WatermarkConfig{"CLIENT", 40, 28, true, 180});
        const auto original = builder.build();
        rk::save_preset_file(preset_file, original);
        const auto reloaded = rk::load_preset_file(preset_file, "shot.%04d.exr", "shot.mov");
        check(reloaded.codec == "prores_422");
        check(std::abs(reloaded.exposure - 0.75) < 1e-5);
        check(std::abs(reloaded.gamma - 1.1) < 1e-5);
        check(reloaded.slate_config && reloaded.slate_config->title == "Title");
        check(reloaded.watermark_config && reloaded.watermark_config->text == "CLIENT");
    }

    // 5. Image reader (path, mtime) cache invalidation on file overwrite.
    {
        rk::OIIOReader reader;
        reader.clear_caches();
        const auto img_path = std::filesystem::path(temp_dir.filePath("cache.exr").toStdString());
        OIIO::ImageBuf a(OIIO::ImageSpec(8, 8, 3, OIIO::TypeDesc::FLOAT));
        check(OIIO::ImageBufAlgo::zero(a) && a.write(rk::path_to_utf8(img_path)));
        check(reader.get_file_info(img_path).width == 8);
        check(reader.get_file_info(img_path).width == 8);
        OIIO::ImageBuf b(OIIO::ImageSpec(12, 6, 3, OIIO::TypeDesc::FLOAT));
        check(OIIO::ImageBufAlgo::zero(b) && b.write(rk::path_to_utf8(img_path)));
        const auto modified = std::filesystem::last_write_time(img_path);
        std::filesystem::last_write_time(img_path, modified + std::chrono::seconds(2));
        check(reader.get_file_info(img_path).width == 12);
    }

    // 6. Still sequence contact sheet, batch discovery, ingest, transcode, proxy, replacement.
    {
        const auto seq_dir = temp_dir.filePath("shot_dir");
        check(QDir().mkpath(seq_dir));
        OIIO::ImageBuf exr(OIIO::ImageSpec(32, 16, 3, OIIO::TypeDesc::FLOAT));
        const float color1[] = {0.8f, 0.2f, 0.1f};
        const float color2[] = {0.1f, 0.8f, 0.2f};
        check(OIIO::ImageBufAlgo::fill(exr, color1) &&
              exr.write((seq_dir + "/comp.1001.exr").toStdString()));
        check(OIIO::ImageBufAlgo::fill(exr, color2) &&
              exr.write((seq_dir + "/comp.1002.exr").toStdString()));

        rk::ContactSheetConfig cs_cfg;
        cs_cfg.columns = 2;
        cs_cfg.padding = 2;
        cs_cfg.thumbnail_width = 16;
        const auto cs_out =
            std::filesystem::path(temp_dir.filePath("still_sheet.png").toStdString());
        rk::write_sequence_contact_sheet((seq_dir + "/comp.%04d.exr").toStdString(), cs_out,
                                         cs_cfg);
        check(std::filesystem::is_regular_file(cs_out));

        const auto discovered = rk::discover_frame_sequences(
            std::filesystem::path(temp_dir.path().toStdString()), "exr", true, 2);
        check(discovered.size() == 1 && discovered.front().frame_count() == 2);

        const auto batch_out = temp_dir.filePath("batch_out");
        rk::ConversionConfig tmpl;
        tmpl.codec = "libx264";
        tmpl.fps = 24.0;
        const auto dry_records =
            rk::run_batch_conversion(std::filesystem::path(temp_dir.path().toStdString()),
                                     std::filesystem::path(batch_out.toStdString()), tmpl,
                                     ocio_path, "exr", true, 2, true, true, false);
        check(dry_records.size() == 1 && dry_records.front().status == "dry_run");
        const auto manifest_json =
            std::filesystem::path(temp_dir.filePath("manifest.json").toStdString());
        const auto manifest_csv =
            std::filesystem::path(temp_dir.filePath("manifest.csv").toStdString());
        rk::write_batch_manifest_json(manifest_json, dry_records);
        rk::write_batch_manifest_csv(manifest_csv, dry_records);
        check(std::filesystem::is_regular_file(manifest_json) &&
              std::filesystem::is_regular_file(manifest_csv));
    }

    const auto ffmpeg = test_ffmpeg();
    const auto ffprobe = test_ffprobe();
    if (!ffmpeg.isEmpty()) {
        qputenv("IMAGEIO_FFMPEG_EXE", ffmpeg.toUtf8());
        if (!ffprobe.isEmpty())
            qputenv("RENDERKIT_FFPROBE_EXE", ffprobe.toUtf8());

        // Codec profile resolution including ProRes / DNxHR / 10-bit HEVC.
        check(rk::resolve_codec_profile("prores_422").ffmpeg_codec == "prores_ks");
        check(rk::resolve_codec_profile("prores_422").bit_depth == 10);
        check(rk::resolve_codec_profile("dnxhr_hqx").ffmpeg_codec == "dnxhd");
        check(rk::resolve_codec_profile("hevc_10bit").pix_fmt_out == "yuv420p10le");

        // End-to-end slate + watermark + sequence conversion -> ffprobe + video ingest + transcode
        // + proxy + replacement.
        const auto render_dir = temp_dir.filePath("pipeline_shot");
        check(QDir().mkpath(render_dir));
        OIIO::ImageBuf exr(OIIO::ImageSpec(64, 32, 3, OIIO::TypeDesc::FLOAT));
        const float col[] = {0.3f, 0.5f, 0.2f};
        check(OIIO::ImageBufAlgo::fill(exr, col));
        check(exr.write((render_dir + "/shot.1001.exr").toStdString()));
        check(exr.write((render_dir + "/shot.1002.exr").toStdString()));

        const auto movie_path = temp_dir.filePath("review.mp4");
        rk::ConversionConfigBuilder builder;
        builder.with_input_pattern((render_dir + "/shot.%04d.exr").toStdString())
            .with_output_path(movie_path.toStdString())
            .with_fps(24.0)
            .with_codec("libx264")
            .with_slate(rk::SlateConfig{true, "Review", "PRJ", "SH010", "Artist", "Note"})
            .with_watermark(rk::WatermarkConfig{"WATERMARK", 30, 18, false, 120});
        rk::SequenceConverter(builder.build(), ocio_path).convert();
        check(QFileInfo(movie_path).size() > 0);

        rk::FFmpegVideoReader video_reader;
        const auto vinfo = video_reader.probe(std::filesystem::path(movie_path.toStdString()));
        check(vinfo.width == 64 && vinfo.height == 32);
        if (!ffprobe.isEmpty())
            rk::verify_mp4_readable(std::filesystem::path(movie_path.toStdString()), 3);

        // Video to EXR ingest
        const auto ingest_pattern = (temp_dir.filePath("ingest/plate.%04d.exr")).toStdString();
        rk::VideoToExrConfig ingest_cfg;
        ingest_cfg.input_path = std::filesystem::path(movie_path.toStdString());
        ingest_cfg.output_pattern = ingest_pattern;
        ingest_cfg.start_frame = 1001;
        ingest_cfg.ocio_config_path = rk::path_to_utf8(ocio_path);
        const int ingested = rk::ingest_video_to_exr(ingest_cfg, true);
        check(ingested >= 2);
        check(QFileInfo::exists(temp_dir.filePath("ingest/plate.1001.exr")));

        // Video transcode + proxy generation
        const auto transcoded_path =
            std::filesystem::path(temp_dir.filePath("transcoded.mp4").toStdString());
        rk::VideoTranscodeConfig tx_cfg;
        tx_cfg.input_path = std::filesystem::path(movie_path.toStdString());
        tx_cfg.output_path = transcoded_path;
        tx_cfg.codec = "libx264";
        tx_cfg.quality = 6;
        tx_cfg.watermark_config = rk::WatermarkConfig{"PROXY", 25, 16, false, 100};
        rk::transcode_video(tx_cfg, true);
        check(std::filesystem::file_size(transcoded_path) > 0);

        const auto proxy_path = temp_dir.filePath("proxy.mp4").toStdString();
        rk::generate_proxy(movie_path.toStdString(), proxy_path, 0.5, std::nullopt, "libx264", 6,
                           false, std::string("CONFIDENTIAL"), true);
        check(QFileInfo(QString::fromStdString(proxy_path)).size() > 0);

        // Sequence replacement dry-run & live audit (archival MP4 without slate matches 2 frames)
        const auto archive_mp4 = temp_dir.filePath("archive.mp4");
        rk::ConversionConfigBuilder archive_builder;
        archive_builder.with_input_pattern((render_dir + "/shot.%04d.exr").toStdString())
            .with_output_path(archive_mp4.toStdString())
            .with_fps(24.0)
            .with_codec("libx264");
        rk::SequenceConverter(archive_builder.build(), ocio_path).convert();
        const auto rep_result = rk::replace_sequence_with_mp4(
            (render_dir + "/shot.%04d.exr").toStdString(),
            std::filesystem::path(archive_mp4.toStdString()), true, !ffprobe.isEmpty(), false);
        check(rep_result.deleted_count == 2 &&
              std::filesystem::is_regular_file(rep_result.audit_report));
    }

    return 0;
} catch (const std::exception &err) {
    std::fprintf(stderr, "%s\n", err.what());
    return 1;
}
