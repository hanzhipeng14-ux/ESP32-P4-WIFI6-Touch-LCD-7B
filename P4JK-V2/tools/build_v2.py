"""Build only. Each run owns a fresh output directory and IDF build tree."""
from datetime import datetime
from pathlib import Path
import os
import re
import shutil
import subprocess
import sys
import traceback


def main():
    root = Path(__file__).resolve().parents[1]
    stamp = (sys.argv[1] if len(sys.argv) > 1 else "") or datetime.now().strftime("%Y%m%d-%H%M%S-%f")
    if not re.fullmatch(r"\d{8}-\d{6}(-\d{6})?", stamp):
        raise ValueError("Invalid build timestamp")
    out = root / "output" / ("编译-" + stamp)
    out.mkdir(parents=True, exist_ok=False)
    # Keep the CMake binary directory ASCII-only, independent of the report path.
    build = root / "output" / ("build-" + stamp)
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

        try:
            emit(f"P4JK-V2 | ESP32-P4 | BUILD ONLY\nResults: {out}\nBuild: {build}")
            for path in (python, idf / "export.bat", idf / "tools/idf.py", root / "firmware/CMakeLists.txt"):
                if not path.is_file():
                    raise FileNotFoundError(path)
            build.mkdir(exist_ok=False)
            env = os.environ.copy()
            for name in ("PYTHONPATH", "PYTHONHOME", "VIRTUAL_ENV", "MSYSTEM", "IDF_TARGET", "ESP_IDF_VERSION"):
                env.pop(name, None)
            env.update(IDF_PATH=str(idf), IDF_TOOLS_PATH=str(tools), IDF_PYTHON_ENV_PATH=str(venv),
                       PYTHONUTF8="1", PYTHONIOENCODING="utf-8", PYTHONUNBUFFERED="1",
                       IDF_COMPONENT_CACHE_PATH=str(sdk / "component-cache"))
            command = ('chcp 65001 >nul && call "%IDF_PATH%\\export.bat" && '
                       '"%IDF_PYTHON_ENV_PATH%\\Scripts\\python.exe" -u "%IDF_PATH%\\tools\\idf.py" '
                       f'-B "{build}" -DIDF_TARGET=esp32p4 build')
            with subprocess.Popen(f'"{env["COMSPEC"]}" /d /s /c "{command}"',
                                  cwd=root / "firmware", env=env, stdout=subprocess.PIPE,
                                  stderr=subprocess.STDOUT, encoding="utf-8", errors="replace") as proc:
                for line in proc.stdout:
                    emit(line.rstrip("\r\n"))
                code = proc.wait()
            if code:
                raise RuntimeError(f"ESP-IDF activation or build failed (exit {code}). See progress.log")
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
            emit("BUILD PASSED. No flash or device test performed.")
            (out / "任务已完成").touch(exist_ok=False)
            return 0
        except (Exception, KeyboardInterrupt):
            details = traceback.format_exc()
            emit(details)
            log.flush()
            shutil.copyfile(progress, out / "error.txt")
            (out / "任务失败").touch(exist_ok=False)
            return 1


if __name__ == "__main__":
    sys.exit(main())
