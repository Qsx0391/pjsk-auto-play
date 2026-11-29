#pragma once

#include <QWheelEvent>

namespace psh {

template <typename Widget>
class NoWheelWidget final : public Widget {
public:
    using Widget::Widget;

protected:
    void wheelEvent(QWheelEvent* event) override {
        event->ignore();
    }
};

} // namespace psh
