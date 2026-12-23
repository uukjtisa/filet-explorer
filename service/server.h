#pragma once
#include <windows.h>

#include <string>

#include "service/index.h"

namespace service {

// Answers questions until `stop` is set. Only the user with the given SID, and
// the system itself, may connect, and only from this PC: the index knows the
// names of files that other accounts aren't allowed to see.
bool serve(Index& index, const std::wstring& sid, HANDLE stop);

}  // namespace service
