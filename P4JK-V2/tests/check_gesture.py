"""Offline integration contracts only. No compiler, device or UI required."""
from pathlib import Path
import re
import sys

root = Path(__file__).resolve().parents[1]
sys.path.insert(0,str(root / "monitor"))
from operations import NAMES

components = root / "firmware/components"
hw = components / "v2_hardware"


def read(p):
    return p.read_text(encoding="utf-8-sig")


header = read(hw / "include/v2_gesture.hpp")
gesture = read(hw / "gesture.cpp")
manager = read(components / "v2_taskmgr/task_manager.cpp")
page = read(hw / "diagnostics.cpp")
wifi = read(hw / "wifi_page.cpp")
monitor = read(components / "v2_monitor/monitor.cpp")
assert "v2_system" not in read(hw / "CMakeLists.txt")
assert "v2_taskmgr" not in read(hw / "CMakeLists.txt")
assert "v2_app" not in header+gesture
assert not re.search(r"\b(?:xTaskCreate\w*|malloc|calloc|new|vTaskDelay|lv_snapshot_take)\b",header+gesture+manager)
assert "lv_display_get_layer_top" in gesture and "LV_OBJ_FLAG_PRESS_LOCK" in gesture
assert "!first_point" in gesture and "gesture::contact" in page
assert "lv_indev_wait_release" in gesture and "LV_EVENT_PRESS_LOST" in gesture
assert "distance = 80" in header and "hold_ms = 350" in header
assert "timeout_ms = 2000" in header and "strip = 36" in header
for source,name in [(page,"button"),(wifi,"keys"),(manager,"button")]:
    def coords(method):
        match = re.search(rf"lv_obj_set_{method}\({name},\s*[^,]+,\s*(\d+)\)",source)
        return int(match[1])
    assert coords("pos") + coords("size") <= 564
assert "manager_visible() ? 2u : 1u" in monitor
assert "app::suspend" in manager and "app::end" not in manager
assert "No running apps" in manager and "leave_settings(parent)" in manager
for action in ("swipe_home","swipe_hold","gesture_cancel","manager_home",
               "manager_open","manager_close","app_suspend","switch_failed"):
    assert action in NAMES and f'"{action}"' in gesture+manager
print("PASS: gesture wiring, layout bounds, trace names and scene isolation (source only)")
