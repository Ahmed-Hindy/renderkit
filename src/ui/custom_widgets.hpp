#pragma once
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QLineEdit>
#include <QListView>
#include <QMouseEvent>
#include <QSlider>
#include <QSpinBox>
#include <QStyle>
#include <QStyleOptionSlider>
#include <QWheelEvent>

namespace rk {
class NoWheelSpinBox : public QSpinBox {
  public:
    explicit NoWheelSpinBox(QWidget *parent = nullptr) : QSpinBox(parent) {
        setFocusPolicy(Qt::StrongFocus);
        lineEdit()->setFocusPolicy(Qt::StrongFocus);
    }
    QSize sizeHint() const override {
        auto size = QSpinBox::sizeHint();
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
        // Match the Python Qt 6.8 form metrics with the shared 8px input padding.
        size.rwidth() -= 16;
#endif
        return size;
    }
    QSize minimumSizeHint() const override {
        auto size = QSpinBox::minimumSizeHint();
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
        size.rwidth() -= 16;
#endif
        return size;
    }

  protected:
    void wheelEvent(QWheelEvent *event) override {
        if (!hasFocus())
            event->ignore();
        else
            QSpinBox::wheelEvent(event);
    }
};
class NoWheelDoubleSpinBox : public QDoubleSpinBox {
  public:
    explicit NoWheelDoubleSpinBox(QWidget *parent = nullptr) : QDoubleSpinBox(parent) {
        setFocusPolicy(Qt::StrongFocus);
        lineEdit()->setFocusPolicy(Qt::StrongFocus);
    }
    QSize sizeHint() const override {
        auto size = QDoubleSpinBox::sizeHint();
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
        size.rwidth() -= 16;
#endif
        return size;
    }
    QSize minimumSizeHint() const override {
        auto size = QDoubleSpinBox::minimumSizeHint();
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
        size.rwidth() -= 16;
#endif
        return size;
    }

  protected:
    void wheelEvent(QWheelEvent *event) override {
        if (!hasFocus())
            event->ignore();
        else
            QDoubleSpinBox::wheelEvent(event);
    }
};
class NoWheelComboBox : public QComboBox {
  public:
    explicit NoWheelComboBox(QWidget *parent = nullptr) : QComboBox(parent) {
        auto *popup = new QListView(this);
        popup->setObjectName("ComboBoxPopup");
        setView(popup);
        setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        setMinimumContentsLength(12);
    }

  protected:
    void wheelEvent(QWheelEvent *event) override {
        if (!hasFocus() && !(isEditable() && lineEdit() && lineEdit()->hasFocus()))
            event->ignore();
        else
            QComboBox::wheelEvent(event);
    }
};
class NoWheelSlider : public QSlider {
  public:
    using QSlider::QSlider;

  protected:
    void wheelEvent(QWheelEvent *event) override {
        if (!hasFocus())
            event->ignore();
        else
            QSlider::wheelEvent(event);
    }
};
class JumpToClickSlider : public NoWheelSlider {
  public:
    using NoWheelSlider::NoWheelSlider;

  protected:
    void mousePressEvent(QMouseEvent *event) override {
        if (event->button() == Qt::LeftButton) {
            QStyleOptionSlider option;
            initStyleOption(&option);
            const auto groove =
                style()->subControlRect(QStyle::CC_Slider, &option, QStyle::SC_SliderGroove, this);
            const auto handle =
                style()->subControlRect(QStyle::CC_Slider, &option, QStyle::SC_SliderHandle, this);
            const int length = orientation() == Qt::Horizontal ? handle.width() : handle.height();
            const int span =
                (orientation() == Qt::Horizontal ? groove.width() : groove.height()) - length;
            const int position = orientation() == Qt::Horizontal
                                     ? event->pos().x() - groove.x() - length / 2
                                     : event->pos().y() - groove.y() - length / 2;
            if (span > 0)
                setValue(QStyle::sliderValueFromPosition(minimum(), maximum(), position, span,
                                                         option.upsideDown));
        }
        NoWheelSlider::mousePressEvent(event);
    }
};
} // namespace rk
