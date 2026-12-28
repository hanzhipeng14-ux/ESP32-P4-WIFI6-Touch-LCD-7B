"""Offline 01.36 source contracts. --emit prints a standalone host test TU.

No compiler, build system or device is invoked. Use the production resource
methods and app implementation, replacing only ESP error constants for a host.
"""
from pathlib import Path
import re
import sys

components = Path(__file__).resolve().parents[1] / "firmware/components"
system = components / "v2_system"
memory = components / "v2_memory"


def read(path):
    return path.read_text(encoding="utf-8-sig")


def host_source():
    declarations = read(memory / "include/v2_memory.hpp")
    methods = read(memory / "memory.cpp")
    # Extract the platform-independent final two methods, not heap telemetry.
    methods = methods[methods.index("esp_err_t Resources::track("):]
    assert "Resources::drain()" in methods and methods.rstrip().endswith("}")
    errors = """using esp_err_t = int;
constexpr int ESP_OK=0, ESP_FAIL=-1, ESP_ERR_NO_MEM=0x101, ESP_ERR_INVALID_ARG=0x102,
              ESP_ERR_INVALID_STATE=0x103, ESP_ERR_NOT_FOUND=0x105;"""
    parts = [declarations.replace('#include "esp_err.h"', errors),
             "namespace v2 {", methods,
             read(system / "include/v2_app.hpp").replace('#include "v2_memory.hpp"', ""),
             read(system / "app.cpp").replace('#include "v2_app.hpp"', ""),
             read(components / "v2_taskmgr/batch_cleanup.hpp").replace('#include "v2_app.hpp"', ""),
             read(Path(__file__).with_name("app_cases.cpp"))]
    return "\n".join(parts).replace("#pragma once", "")


def check():
    app = read(system / "app.cpp")
    header = read(system / "include/v2_app.hpp")
    assert '"app.cpp"' in read(system / "CMakeLists.txt")
    assert re.findall(r'#include "([^"]+)"',header+app) == ["v2_memory.hpp","v2_app.hpp"]
    assert not re.search(r"\b(new|malloc|calloc|realloc|xTaskCreate\w*|Module|Runtime)\b",app)
    assert "capacity = 4" in header and "Slot slots[capacity]" in app
    assert app.index("last_id == UINT64_MAX") < app.index("slot.id = ++last_id")
    assert "else cleanup(slot)" in app and "return cleanup(*slot)" in app
    assert "if (!slot.stopped)" in app and "if (slot.stopped) slot.error = slot.resources.drain()" in app
    assert app.index("slot.hooks.stop(") < app.index("slot.resources.drain()") < app.index(
        "slot.state = State::CleanupFailed") < app.index("slot.id = 0")
    assert "State::Foreground, State::Suspending, State::Suspended" in app
    assert "State::Suspended, State::Resuming, State::Foreground" in app
    assert "result == ESP_OK ? to : from" in app
    assert "slot.resources.count()" in app and "slot.resources.bytes()" in app
    assert "if (out && total < limit)" in app
    assert "if (!slot || slot->state == State::Ending) return ESP_OK" in app
    source = host_source()
    assert '#include "' not in source and "int main()" in source
    return source


if __name__ == "__main__":
    source = check()
    if sys.argv[1:] == ["--emit"]:
        print(source)
    else:
        print("PASS: application source contracts and host test assembly (no C++ execution)")
