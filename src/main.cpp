#include "cli/cli_runner.hpp"
#include "core/constants.hpp"
#include "core/logging.hpp"
#include "core/path_utils.hpp"
#include "ui/main_window.hpp"
#include "ui/splash_screen.hpp"
#include <QApplication>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QIcon>
#include <QSplashScreen>
#include <QStyleFactory>
#include <QTimer>
#include <algorithm>
#include <cstdio>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {
#ifdef _WIN32
void attach_parent_console_if_needed() {
    const HANDLE out_handle = GetStdHandle(STD_OUTPUT_HANDLE);
    if ((out_handle == nullptr || out_handle == INVALID_HANDLE_VALUE ||
         GetFileType(out_handle) == FILE_TYPE_UNKNOWN) &&
        AttachConsole(ATTACH_PARENT_PROCESS)) {
        FILE *stream = nullptr;
        freopen_s(&stream, "CONOUT$", "w", stdout);
        freopen_s(&stream, "CONOUT$", "w", stderr);
        freopen_s(&stream, "CONIN$", "r", stdin);
    }
}
#endif
} // namespace

int main(int argc, char **argv) {
    if (rk::should_launch_gui_for_args(argc, argv)) {
        QApplication application(argc, argv);
        try {
            rk::setup_logging();
        } catch (const std::exception &) { /* The interface can still run without a log file. */
        }
        application.setOrganizationName(QStringLiteral("RenderKit"));
        application.setApplicationName(QStringLiteral("RenderKit"));
        QApplication::setStyle(QStyleFactory::create(QStringLiteral("Fusion")));
        Q_INIT_RESOURCE(renderkit);
        application.setWindowIcon(QIcon(QStringLiteral(":/icons/app-icon.svg")));

        const auto cli = rk::dispatch_cli(argc, argv);
        if (!cli.launch_gui)
            return cli.exit_code;

        QElapsedTimer elapsed;
        elapsed.start();
        const QString version = QString::fromUtf8(
            rk::constants::kAppVersion.data(), static_cast<int>(rk::constants::kAppVersion.size()));
        QSplashScreen splash(rk::build_splash_pixmap(version));
        splash.show();
        application.processEvents();

        rk::MainWindow window(cli.initial_path);
        if (!cli.initial_preset.isEmpty())
            window.apply_preset(rk::path_from_utf8(cli.initial_preset.toStdString()));

        QTimer::singleShot(
            std::max(0, rk::kSplashMinDurationMs - static_cast<int>(elapsed.elapsed())),
            &application, [&] {
                window.show();
                splash.finish(&window);
            });
        return application.exec();
    }

#ifdef _WIN32
    attach_parent_console_if_needed();
#endif
    QCoreApplication application(argc, argv);
    application.setOrganizationName(QStringLiteral("RenderKit"));
    application.setApplicationName(QStringLiteral("RenderKit"));
    try {
        rk::setup_logging();
    } catch (const std::exception &) {
    }
    return rk::dispatch_cli(argc, argv).exit_code;
}
