// What the session log's header says about the build and the computer it runs on: the release version and build id (stamped
// by the build script; a developer build says "dev"), the operating system, the processor and the memory. Read once, at the
// start; the OpenGL renderer is printed separately, once the context exists.
#pragma once
#include <string>

namespace platform {

const char* BuildVersion();   // "0.1.0", or "dev" when the build script was not given one
const char* BuildId();        // the source commit, "+changes" when the tree had uncommitted edits; "unknown" without git

std::string OperatingSystemName();   // e.g. "Distribution Name (kernel 6.1.0)", "Windows 10.0.26100"
std::string ProcessorName();         // the processor's model name, or "" when it cannot be read

}  // namespace platform
