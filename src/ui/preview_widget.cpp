#include "preview_widget.hpp"
#include "core/sequence_names.hpp"
#include "icon_manager.hpp"
#include <QApplication>
#include <QClipboard>
#include <QDialog>
#include <QDir>
#include <QFileInfo>
#include <QFrame>
#include <QGraphicsPixmapItem>
#include <QGraphicsScene>
#include <QGraphicsView>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPixmap>
#include <QPushButton>
#include <QResizeEvent>
#include <QScrollBar>
#include <QSizePolicy>
#include <QTimer>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <algorithm>
#include <functional>
#include <utility>

namespace rk {
namespace {
QIcon tint_icon(const QIcon &icon, const QColor &color) {
    QPixmap pixmap = icon.pixmap(16, 16);
    if (pixmap.isNull())
        return icon;
    QPainter painter(&pixmap);
    painter.setCompositionMode(QPainter::CompositionMode_SourceIn);
    painter.fillRect(pixmap.rect(), color);
    painter.end();
    return QIcon(pixmap);
}

class ImageView : public QGraphicsView {
  public:
    explicit ImageView(const QImage &image, QWidget *parent = nullptr) : QGraphicsView(parent) {
        auto *scene = new QGraphicsScene(this);
        setScene(scene);
        item_ = scene->addPixmap(QPixmap::fromImage(image));
        setRenderHint(QPainter::SmoothPixmapTransform);
        setTransformationAnchor(QGraphicsView::NoAnchor);
        setBackgroundBrush(QColor("#111"));
        setStyleSheet("background-color: #111; border: none;");
        setFrameShape(QFrame::NoFrame);
    }
    void set_on_zoom_changed(std::function<void()> callback) {
        on_zoom_changed_ = std::move(callback);
    }
    void fit_image() {
        const auto viewport_size = maximumViewportSize();
        const auto bounds = item_->boundingRect();
        if (viewport_size.isEmpty() || bounds.isEmpty())
            return;
        const auto zoom = 0.95 * std::min(viewport_size.width() / bounds.width(),
                                          viewport_size.height() / bounds.height());
        setTransform(QTransform::fromScale(zoom, zoom));
        centerOn(item_);
        if (on_zoom_changed_)
            on_zoom_changed_();
    }

  protected:
    void wheelEvent(QWheelEvent *event) override {
        const double current = transform().m11();
        const double desired =
            std::clamp(current * (event->angleDelta().y() > 0 ? 1.15 : 1.0 / 1.15), 0.01, 10.0);
        if (desired == current) {
            event->accept();
            return;
        }
        const QPointF cursor_view = event->position();
        const QPointF cursor_scene = viewportTransform().inverted().map(cursor_view);
        scale(desired / current, desired / current);
        const QPointF delta = viewportTransform().map(cursor_scene) - cursor_view;
        horizontalScrollBar()->setValue(horizontalScrollBar()->value() + qRound(delta.x()));
        verticalScrollBar()->setValue(verticalScrollBar()->value() + qRound(delta.y()));
        if (on_zoom_changed_)
            on_zoom_changed_();
        event->accept();
    }
    void mousePressEvent(QMouseEvent *event) override {
        if (event->button() == Qt::MiddleButton) {
            panning_ = true;
            last_ = event->pos();
            setCursor(Qt::ClosedHandCursor);
            event->accept();
        } else
            QGraphicsView::mousePressEvent(event);
    }
    void mouseMoveEvent(QMouseEvent *event) override {
        if (panning_) {
            const auto delta = event->pos() - last_;
            last_ = event->pos();
            translate(delta.x() / transform().m11(), delta.y() / transform().m22());
            event->accept();
        } else
            QGraphicsView::mouseMoveEvent(event);
    }
    void mouseReleaseEvent(QMouseEvent *event) override {
        if (event->button() == Qt::MiddleButton && panning_) {
            panning_ = false;
            unsetCursor();
            event->accept();
        } else
            QGraphicsView::mouseReleaseEvent(event);
    }

  private:
    QGraphicsPixmapItem *item_;
    bool panning_ = false;
    QPoint last_;
    std::function<void()> on_zoom_changed_;
};

class FullscreenPreview : public QDialog {
  public:
    explicit FullscreenPreview(const QImage &image, QWidget *parent = nullptr)
        : QDialog(parent), image_(image) {
        setWindowTitle("RenderKit - Preview");
        setMinimumSize(800, 600);
        resize(800, 600);
        setAttribute(Qt::WA_DeleteOnClose);

        auto *layout = new QVBoxLayout(this);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(0);

        view_ = new ImageView(image, this);
        view_->set_on_zoom_changed([this] { update_labels(); });
        layout->addWidget(view_, 1);

        auto *footer = new QFrame(this);
        footer->setObjectName("FullscreenFooter");
        footer->setStyleSheet("#FullscreenFooter {"
                              "  background-color: #161619;"
                              "  border-top: 1px solid #27272b;"
                              "}");
        auto *footer_layout = new QHBoxLayout(footer);
        footer_layout->setContentsMargins(15, 8, 15, 8);

        res_label_ = new QLabel(
            QString("Resolution: %1 x %2").arg(image_.width()).arg(image_.height()), footer);
        res_label_->setStyleSheet("color: #888; font-family: Consolas; font-size: 11px;");
        footer_layout->addWidget(res_label_);

        zoom_label_ = new QLabel("Zoom: 100%", footer);
        zoom_label_->setStyleSheet("color: #aaa; margin-left: 15px; font-size: 11px;");
        footer_layout->addWidget(zoom_label_);

        footer_layout->addStretch();

        IconManager icons;
        auto *copy = new QPushButton("Copy Image", footer);
        copy->setIcon(tint_icon(icons.icon("check"), QColor("#e4e4e7")));
        copy->setMinimumHeight(28);
        footer_layout->addWidget(copy);

        auto *close_btn = new QPushButton("Close", footer);
        close_btn->setIcon(tint_icon(icons.icon("close"), QColor("#e4e4e7")));
        close_btn->setMinimumHeight(28);
        footer_layout->addWidget(close_btn);

        layout->addWidget(footer, 0);

        connect(copy, &QPushButton::clicked, this, [this, copy] {
            QApplication::clipboard()->setImage(image_);
            copy->setText("Copied!");
            QTimer::singleShot(2000, copy, [copy] { copy->setText("Copy Image"); });
        });
        connect(close_btn, &QPushButton::clicked, this, &QDialog::close);

        QTimer::singleShot(0, this, [this] { view_->fit_image(); });
    }

  protected:
    void keyPressEvent(QKeyEvent *event) override {
        if (event->key() == Qt::Key_F) {
            view_->fit_image();
            event->accept();
        } else if (event->key() == Qt::Key_Escape)
            close();
        else
            QDialog::keyPressEvent(event);
    }

  private:
    void update_labels() {
        res_label_->setText(
            QString("Resolution: %1 x %2").arg(image_.width()).arg(image_.height()));
        zoom_label_->setText(
            QString("Zoom: %1%").arg(static_cast<int>(view_->transform().m11() * 100.0)));
    }

    QImage image_;
    ImageView *view_;
    QLabel *res_label_;
    QLabel *zoom_label_;
};
} // namespace
PreviewWidget::PreviewWidget(QWidget *parent) : QWidget(parent) {
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(5, 5, 5, 5);

    auto *container = new QWidget(this);
    auto *container_layout = new QVBoxLayout(container);
    container_layout->setContentsMargins(0, 0, 0, 0);

    image_label_ = new QLabel("No preview", container);
    image_label_->setAlignment(Qt::AlignCenter);
    image_label_->setMinimumSize(240, 180);
    image_label_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    image_label_->setScaledContents(false);
    image_label_->setStyleSheet("QLabel {"
                                "  background-color: #121215;"
                                "  border: 1px solid #27272b;"
                                "  border-radius: 6px;"
                                "  color: #888888;"
                                "}");
    container_layout->addWidget(image_label_);
    layout->addWidget(container);

    const QString overlay_style = "QPushButton {"
                                  "  background-color: rgba(45, 45, 45, 0.7);"
                                  "  border: 1px solid #555;"
                                  "  border-radius: 4px;"
                                  "}"
                                  "QPushButton:hover {"
                                  "  background-color: rgba(60, 60, 60, 0.9);"
                                  "  border-color: #0078d4;"
                                  "}";

    IconManager icons;
    expand_ = new QPushButton(container);
    expand_->setObjectName("PreviewExpandButton");
    expand_->setFixedSize(30, 30);
    expand_->setToolTip("Fullscreen Preview");
    expand_->setCursor(Qt::PointingHandCursor);
    expand_->setStyleSheet(overlay_style);
    expand_->setIcon(tint_icon(icons.icon("scan"), QColor("#e4e4e7")));
    export_ = new QPushButton(container);
    export_->setObjectName("PreviewExportButton");
    export_->setFixedSize(30, 30);
    export_->setToolTip("Export JPEG thumbnail");
    export_->setCursor(Qt::PointingHandCursor);
    export_->setIcon(tint_icon(icons.icon("file_image"), QColor("#e4e4e7")));
    expand_->hide();
    export_->hide();
    connect(expand_, &QPushButton::clicked, this, [this] {
        if (!image_.isNull())
            (new FullscreenPreview(image_, this))->show();
    });
    connect(export_, &QPushButton::clicked, this, [this] {
        if (image_.isNull()) {
            QMessageBox::information(this, "Thumbnail Export", "No preview available to export.");
            return;
        }
        if (output_path_.trimmed().isEmpty()) {
            QMessageBox::warning(this, "Thumbnail Export",
                                 "Set an output video path before exporting a thumbnail.");
            return;
        }
        const QFileInfo source(source_path_);
        const auto stem = derive_sequence_stem(source.fileName().toStdString());
        const auto output_dir = QFileInfo(output_path_.trimmed()).absoluteDir();
        if (!output_dir.exists() && !QDir().mkpath(output_dir.absolutePath())) {
            QMessageBox::warning(this, "Thumbnail Export", "Could not create the output folder.");
            return;
        }
        const auto output = output_dir.filePath(
            (stem.empty() ? QString("sequence") : QString::fromStdString(stem)) + "_thumb.jpg");
        constexpr int max_dimension = 512;
        const auto thumbnail = std::max(image_.width(), image_.height()) > max_dimension
                                   ? image_.scaled(max_dimension, max_dimension,
                                                   Qt::KeepAspectRatio, Qt::SmoothTransformation)
                                   : image_;
        if (!thumbnail.save(output, "JPEG", 90))
            QMessageBox::warning(this, "Thumbnail Export", "Failed to save thumbnail:\n" + output);
    });
}
void PreviewWidget::set_image(const QImage &image) {
    image_ = image;
    expand_->setVisible(!image.isNull());
    export_->setVisible(!image.isNull());
    if (image_.isNull()) {
        image_label_->clear();
        image_label_->setText("No preview");
    } else {
        image_label_->setText(QString());
        refresh();
    }
}
void PreviewWidget::set_message(const QString &message) {
    image_ = {};
    image_label_->clear();
    image_label_->setText(message);
    expand_->hide();
    export_->hide();
}
void PreviewWidget::refresh() {
    if (!image_.isNull() && image_label_->width() > 0 && image_label_->height() > 0)
        image_label_->setPixmap(QPixmap::fromImage(image_).scaled(
            image_label_->size(), Qt::KeepAspectRatio, Qt::SmoothTransformation));
}
void PreviewWidget::resizeEvent(QResizeEvent *event) {
    QWidget::resizeEvent(event);
    if (layout())
        layout()->setGeometry(rect());
    const QWidget *container = expand_->parentWidget();
    const int btn_x = container->width() - expand_->width() - 8;
    const int btn_y = container->height() - expand_->height() - 8;
    expand_->move(btn_x, btn_y);
    export_->move(btn_x - export_->width() - 6, btn_y);
    refresh();
}
} // namespace rk
