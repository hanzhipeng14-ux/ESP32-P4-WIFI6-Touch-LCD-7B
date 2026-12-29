"""Read-only V2 source checks. Does not run CMake, a compiler or a device."""
from pathlib import Path
import re
import yaml

root = Path(__file__).resolve().parents[1] / "firmware"
components = root / "components"


def check(value, message):
    if not value:
        raise ValueError(message)


def read(path):
    return path.read_text(encoding="utf-8-sig")


def manifest(path):
    return yaml.safe_load(read(path / "idf_component.yml"))["dependencies"]


main = root / "main"
hardware = components / "v2_hardware"
check(manifest(main) == {
    "idf": ">=6.0,<6.1",
    "espressif/brookesia_lib_utils": "0.8.5",
}, "Review IDF/Brookesia versions")
check(manifest(hardware) == {
    "waveshare/esp32_p4_wifi6_touch_lcd_7b": "3.0.1",
    "espressif/esp_lvgl_adapter": "0.6.*",
    "lvgl/lvgl": "9.5.0",
}, "Review 7B and LVGL versions")
check("set(IDF_TARGET esp32p4)" in read(root / "CMakeLists.txt"), "Wrong target")
config = set(read(root / "sdkconfig.defaults").splitlines())
check({"CONFIG_BSP_LCD_COLOR_FORMAT_RGB888=y", "CONFIG_LV_COLOR_DEPTH_24=y",
       "CONFIG_SPIRAM=y", "CONFIG_BSP_LCD_DPI_BUFFER_NUMS=3"} <= config,
      "Review color depth and BSP buffer mode")

sources = []
for folder in [main, *sorted(p for p in components.iterdir() if p.is_dir())]:
    cmake = read(folder / "CMakeLists.txt")
    listed = set(re.findall(r'"([^"]+\.cpp)"', cmake))
    check(listed and listed == {p.name for p in folder.glob("*.cpp")}, folder)
    for dep in re.findall(r'\bv2_\w+', cmake):
        check((components / dep / "CMakeLists.txt").is_file(), dep)
    for name in listed:
        sources.append(read(folder / name))
    sources.extend(read(p) for p in (folder / "include").glob("*.hpp"))

code = "\n".join(sources)
for header in re.findall(r'#include "(v2_\w+\.hpp)"', code):
    check(len(list(components.glob("*/include/" + header))) == 1, header)
check(code.count("void app_main(") == 1, "Single entry point required")
check(len(re.findall(r"\bbsp_display_start(?:_with_config)?\s*\(", code)) == 1,
      "Check adapter ownership")
check(not re.search(r'\b(lv_demo_\w+|lv_init|esp_lv_adapter_init)\(', code),
      "Unexpected demo or duplicate initialization")
page = read(hardware / "diagnostics.cpp")
check("bsp_display_start_with_config(&config)" in page and
      ".rotation = ESP_LV_ADAPTER_ROTATE_180" in page and
      ".touch_flags = {.swap_xy = 0, .mirror_x = 0, .mirror_y = 0}" in page,
      "Keep 7B display rotation independent of touch orientation")
check(page.index("owner.track(page_lease") < page.index("owner.track(timer_lease"),
      "Timer must unwind before page")
check("lv_timer_delete(" in page and "lv_obj_delete(" in page, "Missing page cleanup")
wifi = read(components/"v2_wifi/wifi.cpp")
boot = wifi.split("esp_err_t start(Resources &)",1)[1].split("esp_err_t acquire(",1)[0]
check(not re.search(r"\b(?:xTaskCreate\w*|init|esp_wifi_init|esp_wifi_start)\s*\(", boot),
      "Do not initialize radio hardware synchronously during boot")
check("if (restore_power())" in boot and "acquire(manual)" in boot and
      'nvs_get_u8(handle, "power"' in wifi and 'nvs_set_u8(storage, "power"' in wifi and
      'flush_power();\n    auto off' in wifi, "Check startup preference and shutdown flush")
check(not re.search(r"\besp_hosted_(?:de)?init\s*\(", wifi),
      "WiFi sessions must not initialize or tear down the resident Hosted transport")
acquire = wifi.split("esp_err_t acquire(", 1)[1].split("void release(", 1)[0]
check("xTaskCreate(worker," in acquire and "if (running) return ESP_OK;" in acquire,
      "Start the WiFi worker on demand and reuse it across clients")
check(wifi.index("esp_wifi_init(&cfg)") < wifi.index("esp_wifi_start()") <
      wifi.index("esp_wifi_stop()") < wifi.index("esp_wifi_deinit()"),
      "Review WiFi session startup and shutdown order")
check("if (--users == 0)" in wifi and "if (client.session != session) return;" in wifi,
      "Review last-user stop and stale lease protection")
check("include(components/v2_wifi/hosted.cmake)" in read(root/"CMakeLists.txt"),
      "Missing Hosted OS port adaptation")
print("PASS: manifest declarations, target, display defaults, sources, local headers, entry and cleanup markers")
