#include "ui/main_window.hpp"
#include <OpenImageIO/imagebufalgo.h>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QMimeData>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QSettings>
#include <QSlider>
#include <QSpinBox>
#include <QSplitter>
#include <QStandardPaths>
#include <QStyleFactory>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QUrl>
#include <cstdio>
#include <source_location>
#include <spdlog/spdlog.h>
#include <stdexcept>
#include <thread>
#ifdef _MSC_VER
#include <crtdbg.h>
#endif

void check(bool value, const std::source_location &location = std::source_location::current()) {
    if (!value)
        throw std::runtime_error("Main window check failed at line " +
                                 std::to_string(location.line()));
}

void capture_loaded_sequence(const QString &directory) {
    rk::MainWindow window(QDir(directory).filePath("parity.1001.exr"));
    window.setAttribute(Qt::WA_DontShowOnScreen);
    window.show();

    auto *tabs = window.findChild<QTabWidget *>("SettingsTabs");
    auto *timeline = window.findChild<QSlider *>("TimelineSlider");
    auto *layer = window.findChild<QComboBox *>("layer_combo");
    auto *sheet = window.findChild<QCheckBox *>("cs_enable_check");
    auto *burnin = window.findChild<QCheckBox *>("BurninEnableCheck");
    auto *expand = window.findChild<QPushButton *>("PreviewExpandButton");
    check(tabs && timeline && layer && sheet && burnin && expand);
    const auto capture = [&](QWidget &widget, const QString &state) {
        QElapsedTimer timer;
        timer.start();
        bool busy;
        do {
            QApplication::processEvents();
            busy = false;
            for (auto *thread : window.findChildren<QThread *>())
                busy |= thread->isRunning();
            QThread::msleep(10);
        } while (timer.elapsed() < 15000 && (timer.elapsed() < 200 || busy || expand->isHidden()));
        check(!busy && !expand->isHidden());
        check(widget.grab().save(QDir(directory).filePath("native-" + state + ".png")));
    };
    capture(window, "beauty");
    check(timeline->maximum() == 1 && layer->findText("depth") >= 0);
    timeline->setValue(1);
    layer->setCurrentText("depth");
    capture(window, "depth");
    sheet->setChecked(true);
    tabs->setCurrentIndex(2);
    capture(window, "sheet");
    burnin->setChecked(false);
    window.resize(780, 620);
    capture(window, "compact");
    expand->click();
    auto *fullscreen = window.findChild<QDialog *>();
    check(fullscreen);
    fullscreen->setAttribute(Qt::WA_DontShowOnScreen);
    capture(*fullscreen, "fullscreen");
    fullscreen->close();
}

int main(int argc, char **argv) try {
#ifdef _MSC_VER
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
#endif
    QApplication app(argc, argv);
    QApplication::setStyle(QStyleFactory::create("Fusion"));
    QTemporaryDir settings_dir;
    check(settings_dir.isValid());
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settings_dir.path());
    QSettings::setPath(QSettings::IniFormat, QSettings::SystemScope, settings_dir.path());
    if (const auto fixture = qEnvironmentVariable("RENDERKIT_UI_PARITY_FIXTURE");
        !fixture.isEmpty()) {
        capture_loaded_sequence(fixture);
        return 0;
    }
    {
        rk::MainWindow window;
        window.setAttribute(Qt::WA_DontShowOnScreen);
        check(window.size() == QSize(1350, 860));
        check(window.minimumSize() == QSize(650, 500));
        auto *tabs = window.findChild<QTabWidget *>("SettingsTabs");
        check(tabs && tabs->count() == 4);
        check(tabs->tabText(0) == "Sequence" && tabs->tabText(1) == "Transcode" &&
              tabs->tabText(2) == "Overlays" && tabs->tabText(3) == "Advanced");
        auto *main_splitter = window.findChild<QSplitter *>("MainSplitter");
        auto *left_splitter = window.findChild<QSplitter *>("LeftSplitter");
        check(main_splitter && left_splitter && main_splitter->widget(0) == left_splitter);
        check(window.findChild<QPushButton *>("PrimaryButton") &&
              !window.findChild<QPushButton *>("PrimaryButton")->isEnabled());
        check(window.findChild<QSpinBox *>("start_frame_spin")->minimum() == 1);
        check(window.findChild<QSpinBox *>("start_frame_spin")->maximum() == 999999);
        check(window.findChild<QSpinBox *>("width_spin")->value() == 1920);
        check(window.findChild<QDoubleSpinBox *>("fps_spin")->value() == 24);
        check(window.findChild<QDoubleSpinBox *>("fps_spin")->suffix() == " fps");
        check(window.findChild<QCheckBox *>("BurninEnableCheck")->isChecked());
        check(window.findChild<QCheckBox *>("burnin_layer_check")->isChecked());
        check(window.findChild<QCheckBox *>("burnin_fps_check")->isChecked());
        check(window.findChild<QComboBox *>("color_space_combo")->currentText() ==
              "Utility - Linear - sRGB");
        if (qEnvironmentVariableIsSet("RENDERKIT_UI_SNAPSHOT")) {
            window.setAttribute(Qt::WA_DontShowOnScreen);
            window.show();
            app.processEvents();
            const auto snapshot = qEnvironmentVariable("RENDERKIT_UI_SNAPSHOT");
            auto *tabs = window.findChild<QTabWidget *>("SettingsTabs");
            check(tabs && tabs->count() == 4);
            for (int index = 0; index < tabs->count(); ++index) {
                tabs->setCurrentIndex(index);
                app.processEvents();
                window.grab().save(snapshot + QString("-tab-%1.png").arg(index));
            }
            tabs->setCurrentIndex(0);
        }
        auto *layer = window.findChild<QComboBox *>("layer_combo");
        auto *sheet = window.findChild<QCheckBox *>("cs_enable_check");
        auto *width = window.findChild<QSpinBox *>("width_spin");
        auto *keep = window.findChild<QCheckBox *>("keep_resolution_check");
        auto *quality = window.findChild<QSlider *>("quality_slider");
        check(layer && sheet && width && keep && quality);
        auto *output = window.findChild<QLineEdit *>("output_path_edit");
        auto *progress_status = window.findChild<QLabel *>("ProgressStatusLabel");
        check(progress_status && !progress_status->isHidden() &&
              progress_status->text() == "Ready");
        QPushButton *play = nullptr;
        QPushButton *folder = nullptr;
        for (auto *button : window.findChildren<QPushButton *>()) {
            if (button->toolTip() == "Play Output Video")
                play = button;
            if (button->toolTip() == "Open Output Folder")
                folder = button;
        }
        check(output && play && folder);
        output->setText(settings_dir.filePath("missing.mp4"));
        check(!play->isEnabled() && !folder->isEnabled() && play->isHidden() && folder->isHidden());
        check(output->property("validationState").toString() == "valid");
        output->setText(settings_dir.path());
        check(!play->isEnabled() && !folder->isEnabled());
        QFile video(settings_dir.filePath("existing.mp4"));
        check(video.open(QIODevice::WriteOnly));
        video.close();
        output->setText(video.fileName());
        check(play->isEnabled() && folder->isEnabled() && !play->isHidden() && !folder->isHidden());
        auto *cs_cols = window.findChild<QSpinBox *>("cs_columns_spin");
        check(cs_cols && !cs_cols->isEnabled() &&
              cs_cols->toolTip().contains("Enable Contact Sheet"));
        sheet->setChecked(true);
        check(!layer->isEnabled() && cs_cols->isEnabled() &&
              cs_cols->toolTip().contains("columns"));
        sheet->setChecked(false);
        check(!layer->isEnabled() && !cs_cols->isEnabled());
        keep->setChecked(false);
        width->setValue(1000);
        quality->setValue(7);
        auto *quality_label = window.findChild<QLabel *>("QualityLabel");
        check(quality_label && quality_label->text() == "7");
        quality->setValue(8);
        check(quality_label->text() == "8 (VFX)");
        quality->setValue(7);
        window.close();
    }
    {
        rk::MainWindow window;
        window.setAttribute(Qt::WA_DontShowOnScreen);
        check(window.findChild<QSlider *>("quality_slider")->value() == 7);
        check(window.findChild<QSpinBox *>("width_spin")->value() == 1000);
        auto *reset = window.findChild<QPushButton *>("reset_settings_btn");
        check(reset);
        QTimer::singleShot(0, [] {
            for (auto *widget : QApplication::topLevelWidgets())
                if (auto *dialog = qobject_cast<QMessageBox *>(widget))
                    if (auto *yes = dialog->button(QMessageBox::Yes))
                        yes->click();
        });
        reset->click();
        check(window.findChild<QSlider *>("quality_slider")->value() == 10);
        check(window.findChild<QSpinBox *>("width_spin")->value() == 1920);
        check(window.findChild<QCheckBox *>("BurninEnableCheck")->isChecked());
        check(window.findChild<QCheckBox *>("keep_resolution_check")->isChecked());
        window.resize(700, 600);
        window.show();
        app.processEvents();
        check(window.findChild<QPushButton *>("PreviewExpandButton")->parentWidget()->isVisible());
    }
    QTemporaryDir images;
    check(images.isValid());
    OIIO::ImageSpec spec(32, 16, 3, OIIO::TypeDesc::FLOAT);
    spec.attribute("colorSpace", "test_input_space");
    OIIO::ImageBuf frame(spec);
    check(OIIO::ImageBufAlgo::fill(frame, 0.5f));
    const auto first_frame = images.filePath("render.1001.exr");
    check(frame.write(first_frame.toStdString()));
    check(frame.write(images.filePath("render.1002.exr").toStdString()));
    {
        rk::MainWindow window;
        window.setAttribute(Qt::WA_DontShowOnScreen);
        auto *input = window.findChild<QComboBox *>("input_pattern_combo");
        auto *color = window.findChild<QComboBox *>("color_space_combo");
        auto *timeline = window.findChild<QSlider *>("TimelineSlider");
        input->setEditText(first_frame);
        QMetaObject::invokeMethod(input->lineEdit(), "editingFinished");
        QElapsedTimer timer;
        timer.start();
        while (!timeline->isEnabled() && timer.elapsed() < 20000) {
            app.processEvents();
            QThread::msleep(20);
        }
        check(timeline->isEnabled());
        check(color->currentText() == "test_input_space");
        check(color->currentData(Qt::UserRole + 1).toString() == "test_input_space");
        auto *info = window.findChild<QLabel *>("SequenceInfoLabel");
        check(info && info->text() ==
                          "Detected 2 frames\nFrame range: 1001-1002\nPattern: render.%04d.exr");
        auto *start = window.findChild<QSpinBox *>("start_frame_spin");
        auto *end = window.findChild<QSpinBox *>("end_frame_spin");
        check(start && end && start->minimum() == 1001 && end->minimum() == 1001);
        check(start->maximum() == 1002 && end->maximum() == 1002);
        auto *convert = window.findChild<QPushButton *>("PrimaryButton");
        auto *output = window.findChild<QLineEdit *>("output_path_edit");
        check(convert && output && convert->isEnabled());
        output->setText(images.filePath("unsupported.avi"));
        check(!convert->isEnabled() && output->toolTip().contains(".avi"));
        output->setText(images.filePath("valid.mp4"));
        check(convert->isEnabled());
        auto *log = window.findChild<QPlainTextEdit *>("LogBox");
        auto *clear_log = window.findChild<QPushButton *>("clear_logs_btn");
        check(log && log->isReadOnly() && log->toPlainText().contains("Loaded sequence:"));
        check(clear_log);
        clear_log->click();
        check(log->toPlainText().isEmpty());
        auto logger = spdlog::get("renderkit");
        check(static_cast<bool>(logger));
        std::thread writer([logger] { logger->info("background log delivery"); });
        writer.join();
        app.processEvents();
        check(log->toPlainText().contains("background log delivery"));
        color->setCurrentIndex(0);
        check(color->currentText() == "Utility - Linear - sRGB");
    }
    {
        rk::MainWindow window;
        window.setAttribute(Qt::WA_DontShowOnScreen);
        auto *input = window.findChild<QComboBox *>("input_pattern_combo");
        auto *timeline = window.findChild<QSlider *>("TimelineSlider");
        input->setEditText(first_frame);
        QMetaObject::invokeMethod(input->lineEdit(), "editingFinished");
        QKeyEvent end_key(QEvent::KeyPress, Qt::Key_End, Qt::NoModifier);
        QApplication::sendEvent(input->lineEdit(), &end_key);
        QKeyEvent character(QEvent::KeyPress, Qt::Key_X, Qt::NoModifier, "x");
        QApplication::sendEvent(input->lineEdit(), &character);
        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed() < 500) {
            app.processEvents();
            QThread::msleep(10);
        }
        check(input->currentText().endsWith("exrx"));
        check(!timeline->isEnabled());
    }
    {
        rk::MainWindow window;
        window.setAttribute(Qt::WA_DontShowOnScreen);
        auto *input = window.findChild<QComboBox *>("input_pattern_combo");
        input->setEditText(first_frame);
        QMetaObject::invokeMethod(input->lineEdit(), "editingFinished");
        window.show();
        auto *timeline = window.findChild<QSlider *>("TimelineSlider");
        auto *expand = window.findChild<QPushButton *>("PreviewExpandButton");
        check(timeline && expand);
        QElapsedTimer timer;
        timer.start();
        while (timeline->maximum() != 1 && timer.elapsed() < 20000) {
            app.processEvents();
            QThread::msleep(20);
        }
        check(timeline->maximum() == 1);
        window.findChild<QComboBox *>("color_space_combo")->setCurrentIndex(0);
        auto *current_label = window.findChild<QLabel *>("TimelineCurrentLabel");
        check(current_label && current_label->text() == "Frame: 1001");
        timeline->setValue(1);
        check(current_label->text() == "Frame: 1002");
        timeline->setValue(0);
        timer.restart();
        while (expand->isHidden() && timer.elapsed() < 20000) {
            app.processEvents();
            QThread::msleep(20);
        }
        check(!expand->isHidden());
        check(input->property("validationState").toString() == "valid");
        auto *line_edit = input->lineEdit();
        QKeyEvent end_key(QEvent::KeyPress, Qt::Key_End, Qt::NoModifier);
        QApplication::sendEvent(line_edit, &end_key);
        QKeyEvent character(QEvent::KeyPress, Qt::Key_X, Qt::NoModifier, "x");
        QApplication::sendEvent(line_edit, &character);
        check(!timeline->isEnabled());
        check(!window.findChild<QPushButton *>("PrimaryButton")->isEnabled());
        check(input->property("validationState").toString().isEmpty());

        for (int index = 1; index <= 3; ++index) {
            QFile sidecar(images.filePath(QString("notes.%1.txt").arg(index, 4, 10, QChar('0'))));
            check(sidecar.open(QIODevice::WriteOnly));
        }
        QMimeData mime;
        mime.setUrls({QUrl::fromLocalFile(images.path())});
        QDragEnterEvent drag(QPoint(10, 10), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(&window, &drag);
        check(drag.isAccepted());
        QDropEvent drop(QPointF(10, 10), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(&window, &drop);
        timer.restart();
        while (!timeline->isEnabled() && timer.elapsed() < 20000) {
            app.processEvents();
            QThread::msleep(20);
        }
        check(timeline->isEnabled());
        check(input->currentText().endsWith("render.%04d.exr"));
        check(input->property("validationState").toString() == "valid");
        window.close();
    }
    {
#ifdef RENDERKIT_TEST_FFMPEG
        const auto ffmpeg = QString::fromUtf8(RENDERKIT_TEST_FFMPEG);
#else
        const auto ffmpeg = QStandardPaths::findExecutable("ffmpeg");
#endif
        if (!ffmpeg.isEmpty()) {
            QTemporaryDir aces_sequence;
            check(aces_sequence.isValid());
            const auto aces_first_frame = aces_sequence.filePath("render.1001.exr");
            frame.specmod().attribute("colorSpace", "ACES - ACEScg");
            check(frame.write(aces_first_frame.toStdString()));
            check(frame.write(aces_sequence.filePath("render.1002.exr").toStdString()));
            qputenv("IMAGEIO_FFMPEG_EXE", ffmpeg.toUtf8());
            rk::MainWindow window;
            window.setAttribute(Qt::WA_DontShowOnScreen);
            window.show();
            auto *input = window.findChild<QComboBox *>("input_pattern_combo");
            auto *color = window.findChild<QComboBox *>("color_space_combo");
            auto *timeline = window.findChild<QSlider *>("TimelineSlider");
            auto *output = window.findChild<QLineEdit *>("output_path_edit");
            auto *convert = window.findChild<QPushButton *>("PrimaryButton");
            auto *log = window.findChild<QPlainTextEdit *>("LogBox");
            check(input && color && timeline && output && convert && log);
            input->setEditText(aces_first_frame);
            QMetaObject::invokeMethod(input->lineEdit(), "editingFinished");
            QElapsedTimer timer;
            timer.start();
            while (!timeline->isEnabled() && timer.elapsed() < 20000) {
                app.processEvents();
                QThread::msleep(20);
            }
            check(timeline->isEnabled());
            check(color->currentText() == "rendering (ACES - ACEScg)");
            const auto movie = images.filePath("ui-conversion.mp4");
            output->setText(movie);
            QTimer dismiss_errors;
            QObject::connect(&dismiss_errors, &QTimer::timeout, &window, [] {
                for (auto *widget : QApplication::topLevelWidgets())
                    if (auto *dialog = qobject_cast<QMessageBox *>(widget);
                        dialog && dialog->objectName() != "ConversionSuccess")
                        dialog->reject();
            });
            dismiss_errors.start(100);
            convert->click();
            check(convert->text() == "Cancel");
            timer.restart();
            while (!log->toPlainText().contains("Conversion complete:") &&
                   !log->toPlainText().contains("Conversion failed:") && timer.elapsed() < 60000) {
                app.processEvents();
                QThread::msleep(20);
            }
            if (!log->toPlainText().contains("Conversion complete:"))
                throw std::runtime_error("GUI conversion did not complete: " +
                                         log->toPlainText().toStdString());
            check(QFileInfo(movie).size() > 0);
            auto *progress = window.findChild<QProgressBar *>();
            check(progress && progress->value() == 100);
            auto *success = window.findChild<QMessageBox *>("ConversionSuccess");
            check(success && success->informativeText() == "Output: " + movie);
            check(success->buttons().size() == 3);
            success->button(QMessageBox::Ok)->click();
            app.processEvents();
            check(convert->text() == "Convert" && convert->isEnabled());

            // A long range with a gap allows the cancel action to run before FFmpeg finishes.
            check(QFile::copy(aces_first_frame, aces_sequence.filePath("render.1300.exr")));
            QMetaObject::invokeMethod(input->lineEdit(), "editingFinished");
            timer.restart();
            while ((!timeline->isEnabled() || timeline->maximum() != 2) &&
                   timer.elapsed() < 20000) {
                app.processEvents();
                QThread::msleep(20);
            }
            check(timeline->isEnabled() && timeline->maximum() == 2);
            const auto cancelled_movie = images.filePath("ui-cancelled.mp4");
            output->setText(cancelled_movie);
            dismiss_errors.stop();
            convert->click();
            check(convert->text() == "Cancel");
            bool accepted_cancel = false;
            QTimer::singleShot(0, &window, [&] {
                if (auto *dialog = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
                    if (auto *yes = dialog->button(QMessageBox::Yes)) {
                        accepted_cancel = true;
                        yes->click();
                    } else {
                        dialog->reject();
                    }
                }
            });
            convert->click();
            check(accepted_cancel);
            timer.restart();
            while (convert->text() != "Convert" && timer.elapsed() < 20000) {
                app.processEvents();
                QThread::msleep(20);
            }
            check(convert->text() == "Convert" && convert->isEnabled());
            check(progress->value() == 0 && !QFileInfo::exists(cancelled_movie));
            check(log->toPlainText().contains("Conversion cancelled"));
            window.close();
            qunsetenv("IMAGEIO_FFMPEG_EXE");
        }
    }
    {
        rk::MainWindow window;
        window.setAttribute(Qt::WA_DontShowOnScreen);
        auto *codec = window.findChild<QComboBox *>("codec_combo");
        auto *output = window.findChild<QLineEdit *>("output_path_edit");
        auto *exposure = window.findChild<QDoubleSpinBox *>("exposure_spin");
        auto *gamma = window.findChild<QDoubleSpinBox *>("gamma_spin");
        auto *display = window.findChild<QComboBox *>("ocio_display_combo");
        auto *view = window.findChild<QComboBox *>("ocio_view_combo");
        auto *zone = window.findChild<QComboBox *>("burnin_zone_combo");
        auto *slate_enable = window.findChild<QCheckBox *>("slate_enable_check");
        auto *slate_title = window.findChild<QLineEdit *>("slate_title_edit");
        auto *wm_enable = window.findChild<QCheckBox *>("watermark_enable_check");
        auto *wm_text = window.findChild<QLineEdit *>("watermark_text_edit");
        check(codec && output && exposure && gamma && display && view && zone && slate_enable &&
              slate_title && wm_enable && wm_text);
        check(codec->count() == 10);
        check(display->count() >= 1 && display->itemText(0) == "(Default / Automatic)");

        output->setText(images.filePath("dailies.mp4"));
        const int prores_idx = codec->findData("prores_422");
        check(prores_idx >= 0);
        codec->setCurrentIndex(prores_idx);
        check(output->text().endsWith(".mov"));
        codec->setCurrentIndex(0);
        check(output->text().endsWith(".mp4"));

        const std::filesystem::path presets_dir(RENDERKIT_TEST_PRESETS_DIR);
        check(window.apply_preset(presets_dir / "client_review_watermarked.json"));
        check(slate_enable->isChecked());
        check(slate_title->text() == "Client Review");
        check(wm_enable->isChecked());
        check(wm_text->text().contains("CONFIDENTIAL"));

        const auto saved_preset =
            std::filesystem::path(images.filePath("ui_saved_preset.json").toStdString());
        exposure->setValue(0.5);
        gamma->setValue(1.2);
        check(window.save_preset(saved_preset));
        check(std::filesystem::is_regular_file(saved_preset));
        window.close();
    }
} catch (const std::exception &error) {
    std::fprintf(stderr, "%s\n", error.what());
    return 1;
}
