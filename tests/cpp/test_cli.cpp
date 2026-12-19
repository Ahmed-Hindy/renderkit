#include <OpenImageIO/imagebufalgo.h>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QProcessEnvironment>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <cstdio>
#include <source_location>
#include <stdexcept>
#include <string>

namespace {
void check(bool condition, const std::source_location &loc = std::source_location::current()) {
    if (!condition)
        throw std::runtime_error("CLI test check failed at line " + std::to_string(loc.line()));
}

struct CmdOutput {
    int exit_code = -1;
    QString stdout_text;
    QString stderr_text;
};

CmdOutput run_cli(const QStringList &args,
                  const QProcessEnvironment &env = QProcessEnvironment::systemEnvironment()) {
    QProcess proc;
    proc.setProcessEnvironment(env);
    proc.start(QString::fromUtf8(RENDERKIT_TEST_BINARY), args);
    check(proc.waitForStarted(15000));
    check(proc.waitForFinished(60000));
    return {proc.exitCode(), QString::fromUtf8(proc.readAllStandardOutput()),
            QString::fromUtf8(proc.readAllStandardError())};
}
} // namespace

int main(int argc, char **argv) try {
    QCoreApplication app(argc, argv);
    check(QFileInfo::exists(QString::fromUtf8(RENDERKIT_TEST_BINARY)));

    // 1. --version and --help across top-level and subcommands.
    const auto ver = run_cli({"--version"});
    check(ver.exit_code == 0 && ver.stdout_text.contains("2.0.0"));

    const auto help = run_cli({"--help"});
    check(help.exit_code == 0);
    for (const char *cmd :
         {"convert-exr-sequence", "batch-convert", "contact-sheet", "replace-sequence-with-mp4",
          "batch-replace", "video-to-exr", "transcode", "proxy"}) {
        check(help.stdout_text.contains(cmd));
    }

    QTemporaryDir temp_dir;
    check(temp_dir.isValid());
    const auto seq_dir = temp_dir.filePath("shot");
    check(QDir().mkpath(seq_dir));
    OIIO::ImageBuf exr(OIIO::ImageSpec(32, 16, 3, OIIO::TypeDesc::FLOAT));
    const float rgb[] = {0.2f, 0.6f, 0.8f};
    check(OIIO::ImageBufAlgo::fill(exr, rgb));
    check(exr.write((seq_dir + "/clip.1001.exr").toStdString()));
    check(exr.write((seq_dir + "/clip.1002.exr").toStdString()));

    // 2. contact-sheet CLI (does not need ffmpeg)
    const auto sheet_out = temp_dir.filePath("sheet.png");
    const auto cs_res = run_cli({"contact-sheet", seq_dir + "/clip.%04d.exr", sheet_out,
                                 "--columns", "2", "--thumb-width", "16", "--overwrite"});
    check(cs_res.exit_code == 0 && QFileInfo(sheet_out).size() > 0);

    // 3. batch-convert --dry-run CLI
    const auto batch_out = temp_dir.filePath("batch_out");
    const auto manifest = temp_dir.filePath("batch_manifest.json");
    const auto batch_res = run_cli({"batch-convert", seq_dir, "--output-dir", batch_out,
                                    "--dry-run", "--manifest-json", manifest});
    check(batch_res.exit_code == 0 && QFileInfo(manifest).size() > 0);

    // 4. convert-exr-sequence, video-to-exr, transcode, proxy, replace-sequence-with-mp4 via CLI.
    const auto mp4_out = temp_dir.filePath("clip.mp4");
    const auto conv_res =
        run_cli({"convert-exr-sequence", seq_dir + "/clip.%04d.exr", mp4_out, "--fps", "24",
                 "--codec", "libx264", "--slate", "--slate-title", "CLI Test", "--watermark",
                 "CLI WM", "--burnin-frame", "--burnin-zone", "top_left", "--overwrite"});
    if (conv_res.exit_code != 0)
        throw std::runtime_error("convert-exr-sequence CLI failed: " +
                                 conv_res.stderr_text.toStdString());
    check(QFileInfo(mp4_out).size() > 0);

    // Overwrite protection check without --overwrite
    const auto no_ow = run_cli({"convert-exr-sequence", seq_dir + "/clip.%04d.exr", mp4_out});
    check(no_ow.exit_code != 0);

    const auto ingest_pattern = temp_dir.filePath("plates/pl.%04d.exr");
    const auto v2e = run_cli({"video-to-exr", mp4_out, ingest_pattern, "--start-frame", "101",
                              "--compression", "zip", "--overwrite"});
    if (v2e.exit_code != 0)
        throw std::runtime_error("video-to-exr CLI failed: " + v2e.stderr_text.toStdString());
    check(QFileInfo::exists(temp_dir.filePath("plates/pl.0101.exr")));

    const auto proxy_out = temp_dir.filePath("clip_proxy.mp4");
    const auto proxy_res = run_cli(
        {"proxy", mp4_out, proxy_out, "--scale", "0.5", "--watermark", "PROXY", "--overwrite"});
    if (proxy_res.exit_code != 0)
        throw std::runtime_error("proxy CLI failed: " + proxy_res.stderr_text.toStdString());
    check(QFileInfo(proxy_out).size() > 0);

    const auto audit = temp_dir.filePath("rep_audit.jsonl");
    const auto rep_res = run_cli({"replace-sequence-with-mp4", seq_dir + "/clip.%04d.exr", mp4_out,
                                  "--dry-run", "--audit-report", audit});
    if (rep_res.exit_code != 0)
        throw std::runtime_error("replace-sequence-with-mp4 CLI failed: " +
                                 rep_res.stderr_text.toStdString());
    check(QFileInfo(audit).size() > 0);

    return 0;
} catch (const std::exception &err) {
    std::fprintf(stderr, "%s\n", err.what());
    return 1;
}
