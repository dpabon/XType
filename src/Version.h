#pragma once

// Firmware version and build metadata (generated at build time by
// scripts/gen_version.py; see scripts/gen_version.py).
namespace version {

const char* firmware();     // e.g. v2026.12.19-6-g5643aa3
const char* commit();       // short git commit
const char* build();        // UTC date/time of the build
const char* environment();  // PlatformIO environment, e.g. x3

}  // namespace version
