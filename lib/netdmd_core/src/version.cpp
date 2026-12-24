#include "netdmd/frame.h"

namespace netdmd {

namespace {
const char* g_version = "0.2.0";
}

const char* version() { return g_version; }
void setVersion(const char* text) { g_version = text; }

}  // namespace netdmd
