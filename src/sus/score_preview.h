#pragma once

#include "sus/sus_loader.h"

class QString;
class QWidget;

namespace psh {

QString ShowSusScorePreview(std::shared_ptr<const SusLoader::SusResult> chart, QWidget* parent);

} // namespace psh
