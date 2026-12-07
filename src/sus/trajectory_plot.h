#pragma once

#include <QString>

namespace psh {

// Returns an empty string on success, or an error to display to the user.
QString ExportSusTrajectoryPlot(const QString& sus_path, const QString& png_path,
                                int* page_count = nullptr);

} // namespace psh
