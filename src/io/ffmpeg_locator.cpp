#include "ffmpeg_locator.hpp"
#include "core/exceptions.hpp"
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QStandardPaths>
#include <QStringList>

namespace rk {
namespace {
QString executable_name(const QString &base) {
#ifdef Q_OS_WIN
    return base + ".exe";
#else
    return base;
#endif
}

QString platform_dir_name() {
#ifdef Q_OS_WIN
    return "windows";
#elif defined(Q_OS_MACOS)
    return "macos";
#else
    return "linux";
#endif
}

bool is_usable_executable(const QString &path) {
    if (path.isEmpty())
        return false;
    const QFileInfo info(path);
    if (!info.exists() || !info.isFile())
        return false;
#ifdef Q_OS_WIN
    return true;
#else
    return info.isExecutable();
#endif
}

QString check_dir_candidate(const QDir &dir, const QString &name) {
    const QString direct = dir.filePath(name);
    if (is_usable_executable(direct))
        return direct;
#ifndef Q_OS_WIN
    const QString script = dir.filePath(name + ".sh");
    if (is_usable_executable(script))
        return script;
#endif
    return {};
}

QString search_app_and_vendor_candidates(const QString &base_name) {
    const QString name = executable_name(base_name);

    if (QCoreApplication::instance()) {
        const QString app_dir_path = QCoreApplication::applicationDirPath();
        if (!app_dir_path.isEmpty()) {
            const QDir app_dir(app_dir_path);
            for (const QString &candidate :
                 {app_dir.filePath("ffmpeg/" + name), app_dir.filePath(name),
                  QDir::cleanPath(app_dir.filePath("../Resources/ffmpeg/" + name))}) {
                if (is_usable_executable(candidate))
                    return candidate;
#ifndef Q_OS_WIN
                const QString script = candidate + ".sh";
                if (is_usable_executable(script))
                    return script;
#endif
            }
        }
    }

    const QString platform = platform_dir_name();
    auto search_vendor_parents = [&](const QString &start_dir) -> QString {
        if (start_dir.isEmpty())
            return {};
        QDir current(start_dir);
        for (int depth = 0; depth < 6; ++depth) {
            const QDir vendor_dir(current.filePath("vendor/ffmpeg/" + platform));
            if (const QString found = check_dir_candidate(vendor_dir, name); !found.isEmpty())
                return found;
            if (!current.cdUp())
                break;
        }
        return {};
    };

    if (const QString from_cwd = search_vendor_parents(QDir::currentPath()); !from_cwd.isEmpty())
        return from_cwd;

    if (QCoreApplication::instance()) {
        if (const QString from_app = search_vendor_parents(QCoreApplication::applicationDirPath());
            !from_app.isEmpty())
            return from_app;
    }

    return QStandardPaths::findExecutable(name);
}

QString resolve_env_executable(const char *env_var) {
    const QString configured = qEnvironmentVariable(env_var).trimmed();
    if (configured.isEmpty())
        return {};
    if (is_usable_executable(configured))
        return configured;
    if (const QString found = QStandardPaths::findExecutable(configured); !found.isEmpty())
        return found;
    return configured;
}
} // namespace

QString discover_ffmpeg() {
    if (const QString configured = resolve_env_executable("IMAGEIO_FFMPEG_EXE");
        !configured.isEmpty())
        return configured;

    if (const QString found = search_app_and_vendor_candidates("ffmpeg"); !found.isEmpty())
        return found;

    throw VideoEncodingError("FFmpeg executable not found");
}

QString discover_ffprobe(bool required) {
    if (const QString configured = resolve_env_executable("RENDERKIT_FFPROBE_EXE");
        !configured.isEmpty()) {
        if (is_usable_executable(configured))
            return configured;
        if (const QString found = QStandardPaths::findExecutable(configured); !found.isEmpty())
            return found;
        if (required)
            return configured;
    }

    const QString probe_name = executable_name("ffprobe");
    try {
        const QString ffmpeg_exe = discover_ffmpeg();
        if (!ffmpeg_exe.isEmpty()) {
            const QFileInfo ffmpeg_info(ffmpeg_exe);
            if (const QString sibling = check_dir_candidate(ffmpeg_info.dir(), probe_name);
                !sibling.isEmpty())
                return sibling;
            const QString canonical_dir = ffmpeg_info.canonicalPath();
            if (!canonical_dir.isEmpty() && canonical_dir != ffmpeg_info.dir().path()) {
                if (const QString canonical_sibling =
                        check_dir_candidate(QDir(canonical_dir), probe_name);
                    !canonical_sibling.isEmpty())
                    return canonical_sibling;
            }
        }
    } catch (const RenderKitError &) {
    }

    if (const QString found = search_app_and_vendor_candidates("ffprobe"); !found.isEmpty())
        return found;

    if (required)
        throw VideoReadError("FFprobe executable not found");
    return {};
}
} // namespace rk
