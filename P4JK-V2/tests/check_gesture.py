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
assert "distance = 60" in header and "hold_ms = 350" in header
assert "timeout_ms = 2000" in header and "strip = 36" in header
for source,name in [(page,"button"),(wifi,"keys")]:
    def coords(method):
        match = re.search(rf"lv_obj_set_{method}\({name},\s*[^,]+,\s*(\d+)\)",source)
        return int(match[1])
    assert coords("pos") + coords("size") <= 564
controls = re.findall(r'control\(root,(\d+),(\d+),(\d+),"([^"]+)"',manager)
assert {c[3] for c in controls} == {"Prev","Next","New Test","End","Home","Restore","End All","Retry All"}
assert all(int(x)>=512 and int(x)+int(w)<=1024 and int(y)+64<=564 for x,y,w,_ in controls)
cleanup = page.split("esp_err_t delete_page",1)[1].split("lv_obj_delete",1)[0]
assert cleanup.index("close_wifi()") < cleanup.index("return closed") < cleanup.index("shutdown_desktop()") < cleanup.index("gesture::detach()")
fixture = read(components / "v2_taskmgr/test_app.cpp")
assert "MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT" in fixture
assert fixture.index("app::track(id,c.buffer") < fixture.index("app::track(id,c.view")
assert "app::end(id)" in fixture and "app::query(id,info)" in fixture
assert "lv_snapshot_take" not in fixture and "xTaskCreate" not in fixture
assert "gesture::distance" not in manager
assert "resident ? 3u : 1u" in page
assert "desktop_scene()" in monitor
assert "app::suspend" in manager and "app::resume" in manager
assert "No running apps" in manager and "leave_settings(parent)" in manager
for action in ("swipe_home","swipe_hold","gesture_cancel","manager_home",
               "manager_open","manager_close","app_suspend","switch_failed",
               "new_test","test_alloc","increment","app_start","app_resume","card_prev",
               "card_next","card_restore","card_end","card_cancel","close_audit",
               "end_all","end_instance","retry_cleanup","retry_all","cleanup_failed",
               "batch_complete","fault_mode","fault_normal","fault_stop","fault_view","fault_buffer"):
    assert action in NAMES and f'"{action}"' in gesture+manager+fixture
batch = read(components / "v2_taskmgr/batch_cleanup.hpp")
assert "app::list(items,app::capacity)" in batch and "ids[j-1] < item.id" in batch
assert "retry && item.state != app::State::CleanupFailed" in batch
assert "sizeof(Batch) <= 128" in manager and "lv_timer_delete(batch.timer)" in manager
assert "if (!app::query(id,item)) return ESP_OK" in manager
assert "queue.record(finish_one(" in manager and "if (queue.next < queue.total)" in manager
assert manager.count("if (batch.timer) return") >= 4
assert not re.search(r"vTaskDelete|wifi::|runtime::|ota::",batch+manager+fixture)
assert fixture.index("inject(c,Fault::View)") < fixture.index("lv_obj_delete(")
assert fixture.index("inject(c,Fault::Buffer)") < fixture.index("heap_caps_free(")
assert "resume_client,stop_client" in fixture and "c.fault = Fault::Normal" in fixture
print("PASS: gesture wiring, layout bounds, trace names and scene isolation (source only)")
