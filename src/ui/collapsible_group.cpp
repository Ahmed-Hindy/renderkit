#include "collapsible_group.hpp"
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QVBoxLayout>
#include <functional>
#include <utility>

namespace rk {
namespace {
class ClickableFrame final : public QFrame {
  public:
    explicit ClickableFrame(std::function<void()> on_click, QWidget *parent = nullptr)
        : QFrame(parent), on_click_(std::move(on_click)) {}

  protected:
    void mousePressEvent(QMouseEvent *event) override {
        if (on_click_) {
            on_click_();
        }
        event->accept();
    }

  private:
    std::function<void()> on_click_;
};
} // namespace

CollapsibleGroup::CollapsibleGroup(const QString &title, bool expanded, QWidget *parent)
    : QWidget(parent), header_(new ClickableFrame([this]() { set_expanded(!expanded_); }, this)),
      indicator_(new QLabel(header_)), content_(new QWidget(this)),
      content_layout_(new QVBoxLayout(content_)), expanded_(expanded) {
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    header_->setObjectName("CollapsibleHeader");
    header_->setCursor(Qt::PointingHandCursor);
    auto *header_layout = new QHBoxLayout(header_);
    header_layout->setContentsMargins(12, 8, 12, 8);
    indicator_->setObjectName("CollapsibleIndicator");
    auto *label = new QLabel(title, header_);
    label->setObjectName("CollapsibleTitle");
    header_layout->addWidget(indicator_);
    header_layout->addWidget(label);
    header_layout->addStretch();
    content_->setObjectName("CollapsibleContent");
    content_layout_->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(header_);
    layout->addWidget(content_);
    set_expanded(expanded);
}
void CollapsibleGroup::set_expanded(bool expanded) {
    expanded_ = expanded;
    content_->setVisible(expanded);
    indicator_->setText(expanded ? QString::fromUtf8("▼") : QString::fromUtf8("▶"));
}
bool CollapsibleGroup::is_expanded() const {
    return expanded_;
}
} // namespace rk
