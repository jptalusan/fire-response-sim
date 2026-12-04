#include "utils/error.h"

int exitCodeFor(const std::exception& e, Phase phase) {
    if (dynamic_cast<const OSRMError*>(&e) != nullptr) return 3;
    return phase == Phase::Running ? 3 : 2;
}
