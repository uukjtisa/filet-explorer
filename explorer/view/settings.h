#pragma once
#include <functional>

#include "protocol/settings.h"

namespace settings {

int get(Id id);
// At once here, and soon in Windhawk. `failed` is called when it can't be kept.
void set(Id id, int value, std::function<void()> failed);
// Calls back on a thread of its own when any of them changed, for as long as
// `wanted` says so.
void watch(std::function<void()> changed, std::function<bool()> wanted);
bool inWindhawk();  // Whether the mod is there to keep them.

}  // namespace settings
