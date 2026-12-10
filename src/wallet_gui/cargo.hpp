// Cargo logic moved to the shared wallet library in v1.0.3 (wallet/cargo.hpp)
// so q512-wallet can use it. This header keeps the q512::gui names working.
#pragma once

#include "wallet/cargo.hpp"

namespace q512::gui {
using namespace q512::cargo;
} // namespace q512::gui
