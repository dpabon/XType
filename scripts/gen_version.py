"""Generate build/generated/VersionInfo.h with the firmware version and build stamp.

The version comes from git describe (tags + distance + commit), falling back to
a plain commit hash or "dev". The build time is UTC so the About screen and
`xt version` report the same value regardless of the build machine's timezone.
"""
import subprocess
from datetime import datetime, timezone
from pathlib import Path

Import("env")  # noqa: F821  (provided by PlatformIO/SCons)


def _git(project_dir: Path, *args: str) -> str:
    try:
        out = subprocess.run(
            ["git", "-C", str(project_dir), *args],
            capture_output=True,
            text=True,
            timeout=10,
        )
    except (OSError, subprocess.SubprocessError):
        return ""
    if out.returncode != 0:
        return ""
    return out.stdout.strip()


def _c_string(value: str) -> str:
    escaped = value.replace("\\", "\\\\").replace('"', '\\"')
    return f'"{escaped}"'


def _main() -> None:
    project_dir = Path(env.subst("$PROJECT_DIR"))
    build_dir = Path(env.subst("$BUILD_DIR"))
    pio_env = env.subst("$PIOENV") or "unknown"
    gen_dir = build_dir / "generated"
    gen_dir.mkdir(parents=True, exist_ok=True)
    header_path = gen_dir / "VersionInfo.h"

    commit = _git(project_dir, "rev-parse", "--short", "HEAD")
    describe = _git(project_dir, "describe", "--tags", "--always")
    firmware = describe or commit or "dev"
    if not commit:
        commit = "unknown"
    build_stamp = datetime.now(timezone.utc).strftime("%Y-%m-%d %H:%M UTC")

    content = f"""#pragma once

namespace xtype_build {{
inline constexpr const char* kFirmware = {_c_string(firmware)};
inline constexpr const char* kCommit = {_c_string(commit)};
inline constexpr const char* kBuild = {_c_string(build_stamp)};
inline constexpr const char* kEnv = {_c_string(pio_env)};
}}  // namespace xtype_build
"""

    if not header_path.is_file() or header_path.read_text(encoding="utf-8") != content:
        header_path.write_text(content, encoding="utf-8")

    env.Append(CPPPATH=[str(gen_dir)])
    print(f"[gen_version] Firmware {firmware} (commit {commit}, {pio_env}, {build_stamp})")


_main()
