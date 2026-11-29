// What a remote operator may operate inside FeliDesk's own windows on the controlled
// computer. Everything is reserved to the person at that computer unless listed here, so a
// control added later starts out protected.
#pragma once
#include <string_view>

namespace fd::ui {

// `widget` is the identifier given to the immediate mode widget that was activated.
bool remoteMayUse(std::string_view widget);

}  // namespace fd::ui
