#include "Version.h"

#if __has_include("VersionInfo.h")
#include "VersionInfo.h"
#else
namespace xtype_build {
inline constexpr const char* kFirmware = "dev";
inline constexpr const char* kCommit = "unknown";
inline constexpr const char* kBuild = "unknown";
inline constexpr const char* kEnv = "unknown";
}  // namespace xtype_build
#endif

namespace version {

const char* firmware() { return xtype_build::kFirmware; }
const char* commit() { return xtype_build::kCommit; }
const char* build() { return xtype_build::kBuild; }
const char* environment() { return xtype_build::kEnv; }

}  // namespace version
