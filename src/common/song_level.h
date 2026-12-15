#pragma once

#include <optional>
#include <QString>

namespace psh {

struct SongLevel {
    int number = 0;
    std::optional<bool> is_plus;

    QString ToString() const {
        return QString::number(number) + (is_plus.value_or(false) ? QStringLiteral("+") : QString());
    }
};

} // namespace psh
