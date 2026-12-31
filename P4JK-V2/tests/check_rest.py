"""Offline source contracts and independent timing examples. Does not run firmware."""
from pathlib import Path
import re

base = Path(__file__).resolve().parents[1] / "firmware"
def read(name):
    return (base / "components" / name).read_text(encoding="utf8")

rules = read("v2_rest/rules.hpp")
service = read("v2_rest/rest.cpp")
card = read("v2_map_render/rest_card.inc")
settings = read("v2_settings/map_page.inc")
marks = list(map(int, re.search(r"alerts\[\]=\{([^}]+)", rules)[1].split(",")))
assert marks == [3600,7200,10800,11400,12000,12600,13200,13500,13800,14100,14400]
assert "s.drive+margin>=10800 || now<state.popup" in service
assert "s.drive>=limit && int(s.drive)+delta<int(limit)" in rules
assert "s.mode==Park && s.rest>=valid_rest" in rules
assert "s.rest>=extra_rest" in rules and "extra_rest=1380" in rules
assert "if (!suspect_before)" in rules and "now-f.ms<=3500" in rules
assert "crc(pending)!=pending.crc" in service and "pending.seq%2" in service
assert "rest_gps(false)" in service and "storage::release_files" in service
assert "v.count>=5 && v.sum>0" in rules and "120u" in rules
assert "accepted>=50" in settings and "rest_press(accepted)" in settings
assert "LV_EVENT_CLICKED" not in card and "lv_obj_invalidate(v.rest_card)" in card
assert "CONFIG_ESP_VBAT_USE_RECHARGEABLE_BATTERY=y" not in (base/"sdkconfig.defaults").read_text()

def expanded(t):
    return t>=marks[2] or any(0<=t-m<30 for m in marks)
assert expanded(3600) and not expanded(3630) and not expanded(10799)
assert all(expanded(t) for t in range(10800,15000))
for step in (500, 900, 1000, 1100, 2500):
    seconds, carry = 30, 0
    for ms in range(30000+step, 1200000+step, step):
        add, carry = divmod(carry+step,1000)
        seconds += add
        assert (seconds>=1200) == (ms>=1200000)
print("PASS rest source contracts and timing examples")
