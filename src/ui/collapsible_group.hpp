#pragma once
#include <QWidget>

class QVBoxLayout;
class QFrame;
class QLabel;
namespace rk {
class CollapsibleGroup : public QWidget {
  public:
    explicit CollapsibleGroup(const QString &title, bool expanded = false,
                              QWidget *parent = nullptr);
    QVBoxLayout *content_layout() const {
        return content_layout_;
    }
    void set_expanded(bool expanded);
    bool is_expanded() const;

  private:
    QFrame *header_;
    QLabel *indicator_;
    QWidget *content_;
    QVBoxLayout *content_layout_;
    bool expanded_;
};
} // namespace rk
