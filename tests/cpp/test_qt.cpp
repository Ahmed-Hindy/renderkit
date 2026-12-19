#include "ui/collapsible_group.hpp"
#include "ui/preview_widget.hpp"
#include <QApplication>
#include <QClipboard>
#include <QDialog>
#include <QFrame>
#include <QGraphicsView>
#include <QImage>
#include <QLabel>
#include <QPointer>
#include <QPushButton>
#include <QSignalSpy>
#include <QTest>
#include <QWheelEvent>
#include <cmath>

class WidgetTest : public QObject {
    Q_OBJECT
  private slots:
    void headerTogglesContent() {
        rk::CollapsibleGroup group("Settings", false);
        group.resize(300, 100);
        group.show();
        auto *header = group.findChild<QFrame *>("CollapsibleHeader");
        QVERIFY(header);

        QTest::mouseClick(header, Qt::LeftButton);
        QVERIFY(group.is_expanded());

        QTest::mouseClick(header, Qt::LeftButton);
        QVERIFY(!group.is_expanded());
    }
    void fullscreenPreviewInteraction() {
        QImage image(1600, 1200, QImage::Format_RGB32);
        image.fill(QColor(10, 20, 30));
        image.setPixelColor(image.width() - 1, image.height() - 1, QColor(200, 150, 100));

        rk::PreviewWidget preview;
        preview.resize(320, 240);
        preview.set_image(image);
        preview.show();

        auto *expand = preview.findChild<QPushButton *>("PreviewExpandButton");
        QVERIFY(expand);
        QVERIFY(expand->isVisible());
        QTest::mouseClick(expand, Qt::LeftButton);

        QPointer<QDialog> dialog = preview.findChild<QDialog *>();
        QVERIFY(dialog);
        QCOMPARE(dialog->windowTitle(), QString("RenderKit - Preview"));
        QCOMPARE(dialog->minimumSize(), QSize(800, 600));
        QCOMPARE(dialog->size(), QSize(800, 600));

        auto *view = dialog->findChild<QGraphicsView *>();
        QVERIFY(view);
        QTRY_VERIFY(view->viewport()->width() > 100 && view->transform().m11() < 0.9);
        const double fitScale = view->transform().m11();

        auto *footer = dialog->findChild<QFrame *>("FullscreenFooter");
        QVERIFY(footer);
        QLabel *resLabel = nullptr;
        QLabel *zoomLabel = nullptr;
        for (auto *label : footer->findChildren<QLabel *>()) {
            if (label->text().startsWith("Resolution: "))
                resLabel = label;
            else if (label->text().startsWith("Zoom: "))
                zoomLabel = label;
        }
        QVERIFY(resLabel);
        QVERIFY(zoomLabel);
        QCOMPARE(resLabel->text(), QString("Resolution: 1600 x 1200"));
        const QString fitZoomText = QString("Zoom: %1%").arg(static_cast<int>(fitScale * 100.0));
        QCOMPARE(zoomLabel->text(), fitZoomText);

        auto sendWheel = [&](const QPoint &pos, int deltaY) {
            QWheelEvent event(pos, view->viewport()->mapToGlobal(pos), QPoint(), QPoint(0, deltaY),
                              Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
            QApplication::sendEvent(view->viewport(), &event);
        };
        const QPoint center = view->viewport()->rect().center();
        QTest::mouseMove(view->viewport(), center);
        for (int i = 0; i < 8 && view->transform().m11() <= 1.0; ++i)
            sendWheel(center, 120);
        QVERIFY(view->transform().m11() > 1.0);
        QCOMPARE(zoomLabel->text(),
                 QString("Zoom: %1%").arg(static_cast<int>(view->transform().m11() * 100.0)));

        const QPoint anchor(view->viewport()->width() * 3 / 4, view->viewport()->height() / 4);
        QTest::mouseMove(view->viewport(), anchor);
        QApplication::processEvents();
        const double zoomBefore = view->transform().m11();
        const QPointF sceneBefore = view->mapToScene(anchor);
        sendWheel(anchor, 120);
        QVERIFY(view->transform().m11() > zoomBefore);
        QCOMPARE(zoomLabel->text(),
                 QString("Zoom: %1%").arg(static_cast<int>(view->transform().m11() * 100.0)));
        const QPointF mappedDelta = view->mapFromScene(sceneBefore) - QPointF(anchor);
        QVERIFY(std::abs(mappedDelta.x()) <= 2.0 && std::abs(mappedDelta.y()) <= 2.0);

        const double zoomedScale = view->transform().m11();
        QTest::keyClick(dialog, Qt::Key_F);
        QVERIFY(view->transform().m11() < zoomedScale);
        QVERIFY(std::abs(view->transform().m11() - fitScale) < 0.05);
        QCOMPARE(resLabel->text(), QString("Resolution: 1600 x 1200"));
        QCOMPARE(zoomLabel->text(), fitZoomText);

        QPushButton *copy = nullptr;
        for (auto *button : dialog->findChildren<QPushButton *>()) {
            if (button->text() == "Copy Image") {
                copy = button;
                break;
            }
        }
        QVERIFY(copy);
        QTest::mouseClick(copy, Qt::LeftButton);
        QCOMPARE(copy->text(), QString("Copied!"));
        if (const QImage copied = QApplication::clipboard()->image(); !copied.isNull()) {
            QCOMPARE(copied.size(), image.size());
            QCOMPARE(copied.pixelColor(0, 0), image.pixelColor(0, 0));
            QCOMPARE(copied.pixelColor(image.width() - 1, image.height() - 1),
                     image.pixelColor(image.width() - 1, image.height() - 1));
        }

        QTest::keyClick(dialog, Qt::Key_Escape);
        QTRY_VERIFY(dialog.isNull());

        QTest::mouseClick(expand, Qt::LeftButton);
        QPointer<QDialog> closeDialog = preview.findChild<QDialog *>();
        QVERIFY(closeDialog);
        QPushButton *closeButton = nullptr;
        for (auto *button : closeDialog->findChildren<QPushButton *>()) {
            if (button->text() == "Close") {
                closeButton = button;
                break;
            }
        }
        QVERIFY(closeButton);
        QTest::mouseClick(closeButton, Qt::LeftButton);
        QTRY_VERIFY(closeDialog.isNull());
    }
};
QTEST_MAIN(WidgetTest)
#include "test_qt.moc"
