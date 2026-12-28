"""Share the Ninja tree across runs, but never share result markers."""
import argparse
import hashlib
import json
from datetime import datetime
from pathlib import Path
import msvcrt
import os
import re
import shutil
import subprocess
import time
import traceback


def prepare_build(cache, build, out, full):
    if cache.resolve() != cache or build.resolve() != build:
        raise RuntimeError("Unexpected build cache link. Refusing to change it.")
    if full and build.exists():
        # Preserve the old tree intact; never clean a user-supplied directory.
        backup = out / "previous-build"
        if build != cache / "build" or backup.exists() or out.resolve() != out:
            raise RuntimeError("Unexpected cache or backup location")
        build.rename(backup)
    build.mkdir(exist_ok=True)


def config_key(firmware, idf):
    # Ninja tracks C/C++ sources and headers. Include new component manifests
    # here too, since the old graph cannot know about newly added components.
    files = [firmware / name for name in ("CMakeLists.txt", "sdkconfig",
             "sdkconfig.defaults", "dependencies.lock", "partitions.csv")]
    files += [idf / "version.txt", idf / "tools/idf.py"]
    for folder in ("main", "components"):
        files.extend(p for p in (firmware / folder).rglob("*")
                     if p.name in ("CMakeLists.txt", "idf_component.yml")
                     or p.name.startswith("Kconfig") or p.suffix == ".cmake")
    key = hashlib.sha256()
    for path in sorted(files):
        key.update(str(path).encode() + b"\0")
        key.update(hashlib.sha256(path.read_bytes()).digest() if path.is_file() else b"-")
    return key.hexdigest()


def sdk_version(idf):
    # Match idf_tools.get_idf_version(): Kconfig expects major.minor.
    version = idf / "version.txt"
    if version.is_file():
        match = re.match(r"v(\d+\.\d+)", version.read_text("utf-8"))
        if match:
            return match.group(1)
    header = idf / "components/esp_common/include/esp_idf_version.h"
    parts = dict(re.findall(r"^#define\s+ESP_IDF_VERSION_(MAJOR|MINOR)\s+(\d+)",
                            header.read_text("utf-8"), re.M))
    return parts["MAJOR"] + "." + parts["MINOR"]


def cached_ninja(build, idf, python, env):
    try:
        desc = json.loads((build / "project_description.json").read_text("utf-8"))
        if (desc["target"] != "esp32p4" or desc["project_name"] != "p4jk_v2"
                or Path(desc["idf_path"]) != idf or Path(desc["build_dir"]) != build
                or Path(desc["project_path"]) != idf.parents[1] / "firmware"):
            return None
        cache = dict(re.findall(r"^(\w+):\w+=(.*)$",
                                (build / "CMakeCache.txt").read_text("utf-8"), re.M))
        ninja = Path(cache["CMAKE_MAKE_PROGRAM"])
        tools = [python, ninja, Path(cache["CMAKE_COMMAND"]), Path(cache["CCACHE_FOUND"]),
                 Path(desc["c_compiler"])]
        if (Path(cache["PYTHON"]) != python or cache["CCACHE_ENABLE"].lower() not in ("true", "on", "1")
                or any(not t.is_relative_to(idf.parent / "tools") or not t.is_file() for t in tools)
                or not (build / "build.ninja").is_file()
                or not (build / "CMakeFiles/rules.ninja").is_file()
                or any(not Path(p).is_dir() for p in desc["build_component_paths"] if "managed_components" in p)):
            return None
        # Ninja can regenerate CMake without running export.bat.
        env["ESP_IDF_VERSION"] = sdk_version(idf)
        env["PATH"] = os.pathsep.join([str(t.parent) for t in tools] + [env["PATH"]])
        env["IDF_COMPONENT_CHECK_NEW_VERSION"] = "0"
        return ninja
    except (OSError, ValueError, KeyError, TypeError):
        return None


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("timestamp", nargs="?", default="")
    parser.add_argument("--full", action="store_true")
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[1]
    stamp = args.timestamp or datetime.now().strftime("%Y%m%d-%H%M%S-%f")
    if not re.fullmatch(r"\d{8}-\d{6}(-\d{6})?", stamp):
        raise ValueError("Invalid build timestamp")
    out = root / "output" / ("编译-" + stamp)
    out.mkdir(parents=True, exist_ok=False)
    # Keep the CMake binary directory ASCII-only, independent of the report path.
    cache = root / ".cache"
    build = cache / "build"
    sdk = root / ".sdk"
    idf = sdk / "esp-idf"
    tools = sdk / "tools"
    venv = tools / "python_env" / "idf6.0_py3.12_env"
    python = venv / "Scripts" / "python.exe"
    progress = out / "progress.log"
    with progress.open("x", encoding="utf-8", buffering=1) as log:
        def emit(line):
            print(line, flush=True)
            print(line, file=log)

        lock = None
        start = time.monotonic()
        try:
            emit(f"P4JK-V2 | ESP32-P4 | BUILD ONLY\nResults: {out}\nBuild: {build}")
            cache.mkdir(exist_ok=True)
            lock = (cache / "build.lock").open("a+b")
            lock.seek(0)
            try:
                msvcrt.locking(lock.fileno(), msvcrt.LK_NBLCK, 1)
            except OSError as exc:
                raise RuntimeError("Another V2 build owns the cache or the lock is unavailable") from exc
            for path in (python, idf / "export.bat", idf / "tools/idf.py", root / "firmware/CMakeLists.txt"):
                if not path.is_file():
                    raise FileNotFoundError(path)
            prepare_build(cache, build, out, args.full)
            jobs = min(os.cpu_count() or 1, 8)
            emit(f"Mode: {'FULL' if args.full else 'INCREMENTAL'} | jobs: {jobs}")
            emit(f"Existing Ninja graph: {(build / 'build.ninja').is_file()}")
            env = os.environ.copy()
            for name in ("PYTHONPATH", "PYTHONHOME", "VIRTUAL_ENV", "MSYSTEM", "IDF_TARGET", "ESP_IDF_VERSION"):
                env.pop(name, None)
            env.update(IDF_PATH=str(idf), IDF_TOOLS_PATH=str(tools), IDF_PYTHON_ENV_PATH=str(venv),
                       PYTHONUTF8="1", PYTHONIOENCODING="utf-8", PYTHONUNBUFFERED="1",
                       IDF_PY_BUILD_JOBS=str(jobs), CCACHE_DIR=str(cache / "ccache"),
                       IDF_COMPONENT_CACHE_PATH=str(sdk / "component-cache"))
            env.pop("CCACHE_DISABLE", None)
            if args.full:
                env["CCACHE_DISABLE"] = "1"
            state = build / "v2-config.sha256"
            key = config_key(root / "firmware", idf)
            ninja = None
            if not args.full and state.is_file() and state.read_bytes() == key.encode():
                ninja = cached_ninja(build, idf, python, env)
            if ninja:
                emit("Direct Ninja: cached SDK tools, automatic CMake regeneration enabled")
                command = [str(ninja), "-C", str(build), "-j", str(jobs)]
            else:
                emit("ESP-IDF: initial setup, changed configuration or unavailable cache")
                state.unlink(missing_ok=True)
                action = "reconfigure build" if (build / "build.ninja").exists() else "build"
                script = ('chcp 65001 >nul && call "%IDF_PATH%\\export.bat" && '
                          '"%IDF_PYTHON_ENV_PATH%\\Scripts\\python.exe" -u "%IDF_PATH%\\tools\\idf.py" '
                          f'--ccache -B "{build}" -DIDF_TARGET=esp32p4 {action}')
                command = f'"{env["COMSPEC"]}" /d /s /c "{script}"'
            with subprocess.Popen(command,
                                  cwd=root / "firmware", env=env, stdout=subprocess.PIPE,
                                  stderr=subprocess.STDOUT, encoding="utf-8", errors="replace") as proc:
                for line in proc.stdout:
                    emit(line.rstrip("\r\n"))
                code = proc.wait()
            if code:
                state.unlink(missing_ok=True)
                raise RuntimeError(f"Build failed (exit {code}). See progress.log")
            if not (build / "build.ninja").is_file():
                raise RuntimeError("Missing Ninja build graph")
            artifacts = ["p4jk_v2.bin", "p4jk_v2.elf", "bootloader/bootloader.bin",
                         "partition_table/partition-table.bin"]
            for rel in artifacts:
                src = build / rel
                if not src.is_file() or not src.stat().st_size:
                    raise RuntimeError(f"Missing or empty artifact: {src}")
                with src.open("rb") as stream:
                    header = stream.read(16)
                if rel.endswith(".elf"):
                    valid = header.startswith(b"\x7fELF")
                elif rel.startswith("partition_table/"):
                    valid = header.startswith(b"\xaa\x50")
                else:
                    valid = len(header) == 16 and header[0] == 0xE9
                if not valid:
                    raise RuntimeError(f"Invalid artifact header: {src}")
                dest = out / src.name
                shutil.copyfile(src, dest)
                if dest.stat().st_size != src.stat().st_size:
                    raise RuntimeError(f"Incomplete copy: {dest}")
                emit(f"Verified {rel}: {dest.stat().st_size} bytes")
            if not ninja and key == config_key(root / "firmware", idf):
                state.write_bytes(key.encode())
            emit(f"BUILD PASSED in {time.monotonic()-start:.1f}s. No flash or device test performed.")
            (out / "任务已完成").touch(exist_ok=False)
            return 0
        except (Exception, KeyboardInterrupt):
            details = traceback.format_exc()
            emit(details)
            log.flush()
            shutil.copyfile(progress, out / "error.txt")
            (out / "任务失败").touch(exist_ok=False)
            return 1
        finally:
            if lock is not None:
                lock.close()  # releases the Windows byte-range lock even on failure


if __name__ == "__main__":
    raise SystemExit(main())
