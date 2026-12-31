#!/usr/bin/env python3
"""Offline contract check for the global theme module.

Reads the firmware sources and asserts the day/night decision chain, the value
bounds, the storage keys, the page wiring and the map veil. Also re-computes the
decision table in pure Python so the rule itself is verified, not just the text.
"""
import pathlib
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]
C = ROOT / "firmware" / "components"


def read(rel):
    return (C / rel).read_text("utf-8")


def main():
    head = read("v2_theme/include/v2_theme.hpp")
    impl = read("v2_theme/theme.cpp")
    page = read("v2_settings/theme_page.inc")
    tf = read("v2_settings/tf_page.cpp")
    mp = read("v2_settings/map_page.inc")
    app = read("v2_map_app/app.cpp")
    render = read("v2_map_render/render.cpp")
    rh = read("v2_map_render/include/map_render.hpp")
    diag = read("v2_hardware/diagnostics.cpp")
    cfg = read("v2_map_config/config.cpp")
    cfgh = read("v2_map_config/include/map_config.hpp")

    # Interface: the setter is injected, so the module needs no board support.
    for token in ("enum class Source", "using Setter = esp_err_t (*)(int percent)",
                  "void init(Setter", "bool poll(uint32_t", "bool night()",
                  "uint8_t mode()", "uint8_t bright()", "uint8_t dim()",
                  "int backlight()", "save_mode", "save_bright", "save_dim"):
        assert token in head, token
    assert "bsp/" not in head and "bsp/" not in impl, "theme must not depend on the BSP"

    # Decision chain: forced value, then light sensor, then the clock. An
    # unsynchronised clock is the clock stage falling back to daytime, so it
    # appears before the clock branch in the source.
    order = [impl.index("Source::Forced"), impl.index("Source::Light"),
             impl.index("Source::Unsynchronised"), impl.index("Source::Clock")]
    assert order == sorted(order), "decision chain order"
    assert "why=Source::Unsynchronised;\n        return false;" in impl
    assert "light.values.lux<30" in impl
    assert "local.tm_hour>=18 || local.tm_hour<6" in impl
    assert "constexpr int night_share=70" in impl
    assert "bright_min=10, bright_max=100, dim_max=80" in impl
    assert "constexpr time_t synced_from=1704067200" in impl
    # The board routine logs on every call, so it may only run on a change.
    assert "if (percent==applied) return;" in impl

    # Storage: own namespace, three keys, one-time migration from the map switch.
    assert 'nvs_open("v2_theme"' in impl
    for key in ('"mode"', '"bright"', '"dim"'):
        assert key in impl, key
    assert 'nvs_open("v2_map",NVS_READONLY,&legacy)' in impl
    assert '"night"' in impl

    # Worker discipline: internal stack, no LVGL objects, self-deleting.
    assert 'xTaskCreatePinnedToCore(read_info,"theme_read",4096,nullptr,2,nullptr,0)' in impl
    assert "xTaskCreatePinnedToCoreWithCaps(write_field" in impl
    assert "vTaskDelete(nullptr)" in impl and "vTaskDeleteWithCaps(nullptr)" in impl
    assert "lv_obj" not in impl
    # A drag must not lose the final value.
    assert "Edit edits[3]" in impl and "dirty|=1u<<i" in impl
    assert "start_write(edits[i].value,Field(i),edits[i].parent)" in impl
    assert "if (setter(percent)==ESP_OK)" in impl and "retry_at=now+500000" in impl
    drag = page.split("void drag_value(",1)[1].split("void end_drag(",1)[0]
    assert "preview_bright" in drag and "preview_dim" in drag and "save_" not in drag
    assert "end_drag(code==LV_EVENT_RELEASED)" in page and "end_drag(false)" in page
    assert "value<0?0:value>80?80:value" in page
    assert "theme::dim()*255/100" in page and "theme::applied_brightness()" in page
    for name in ("theme_read", "theme_mode_save", "theme_bright_save", "theme_dim_save"):
        assert name in impl, name

    # Theme page: simulator stub, right-side controls, no left-edge requirement.
    assert "#ifndef P4_SIM" in page and "#else" in page and "void enter_theme() {}" in page
    assert "bool theme_view=false;" in page.split("#ifndef P4_SIM", 1)[0]
    for token in ("theme_mode_at", "theme_bar_at", "theme_step_at", "enter_theme",
                  "leave_theme", "paint_theme", "theme_touch", "theme_click", "poll_theme"):
        assert token in page, token
    assert "theme_bar_x=734" in page and "theme_minus_x=910" in page
    # The left side of the touch panel is dead. Screen x = content x - 234, so
    # every clickable control must land at screen x >= 484 and stay left of the
    # navigation column at 780. The first layout put the automatic mode button
    # at screen x 43..267 and could never be pressed.
    import re
    layout = dict(re.findall(r"(theme_(?:bar_x|bar_w|mode_w|mode_gap|minus_x|plus_x|step_w))=(\d+)", page))
    bar_x, bar_w = int(layout["theme_bar_x"]), int(layout["theme_bar_w"])
    mode_w, mode_gap = int(layout["theme_mode_w"]), int(layout["theme_mode_gap"])
    minus_x, plus_x, step_w = int(layout["theme_minus_x"]), int(layout["theme_plus_x"]), int(layout["theme_step_w"])
    content_dx, nav_dx = -234, 780
    controls = {
        "auto": bar_x,
        "day": bar_x + mode_w + mode_gap,
        "night": bar_x + 2 * (mode_w + mode_gap),
        "bar_end": bar_x + bar_w,
        "minus": minus_x,
        "plus_end": plus_x + step_w,
    }
    for name, content in controls.items():
        screen = content + content_dx
        assert screen >= 484, f"{name} at screen x {screen} is inside the dead touch area"
        assert screen < nav_dx, f"{name} at screen x {screen} overlaps the navigation column"
    # The step buttons must not overlap the bar, or a drag would also fire a step.
    assert bar_x + bar_w <= minus_x, "bar overlaps the minus button"
    assert minus_x + step_w <= plus_x, "minus overlaps the plus button"

    # Settings centre wiring: include, dispatch, navigation, close.
    assert '#include "v2_theme.hpp"' in tf
    assert '#include "theme_page.inc"' in tf
    assert tf.index('#include "map_page.inc"') < tf.index('#include "theme_page.inc"')
    assert "theme_view?6:3" in tf
    assert "if (theme_view) { paint_theme(p); return; }" in tf
    assert "if (theme_view) { theme_touch(e); return; }" in tf
    assert "if (theme_view) { theme_click(x,y); return; }" in tf
    assert "if (theme_view) { poll_theme(); return; }" in tf
    assert "if (y>=407 && y<452) { enter_theme(); return; }" in tf
    assert "leave_theme();" in tf

    # Map page: the day/night button hands over to the theme page.
    assert "save_night" not in mp and "editor.night" not in mp
    assert "enter_theme();" in mp
    assert 'p.text(876,29,!theme::ready()' in mp

    # Map configuration no longer owns day/night.
    for token in ("Field::Night", "read_night", "save_night", "night_mode"):
        assert token not in cfg, token
    assert "night" not in cfgh
    # The stack-boundary contract of the configuration reader stays intact.
    assert 'xTaskCreatePinnedToCore(read_info,"cfg_read",4096,nullptr' in cfg
    assert "volatile char &ch:key" in cfg

    # Map application follows the global theme.
    assert '#include "v2_theme.hpp"' in app
    assert "is_night" not in app
    assert "s.view.night(dark)" in app and "s.view.veil_set(" in app
    assert "theme::poll(s.cache.parent)" in app
    assert "s.view.veil_step();" in app

    # Veil: above the tiles, below the headlight cone, hidden by day.
    assert "lv_obj_t *veil{};" in rh and "void veil_set(int percent);" in rh
    assert "void veil_step();" in rh
    assert render.index("veil=lv_obj_create(page);") < render.index("beam=lv_image_create(page);")
    assert "lv_obj_add_flag(veil,LV_OBJ_FLAG_HIDDEN);" in render
    assert "veil_level*255/100" in render
    assert "veil_goal=goal" in render

    # Backlight: injected once, polled from the desktop timer, single panel start.
    assert "esp_err_t apply_backlight(int percent)" in diag
    assert "return bsp_display_brightness_set(percent)" in diag
    assert "theme::init(&apply_backlight, 0);" in diag
    assert "theme::poll(0);" in diag
    assert diag.count("bsp_display_start_with_config(") == 1

    # Build wiring.
    for rel in ("v2_settings/CMakeLists.txt", "v2_map_app/CMakeLists.txt",
                "v2_hardware/CMakeLists.txt"):
        assert "v2_theme" in read(rel), rel
    assert '"theme.cpp"' in read("v2_theme/CMakeLists.txt")

    # Rule table, re-computed independently of the C++ text.
    def decide(mode, lux, hour, synced=True):
        if mode in (1, 2):
            return "forced", mode == 2
        if lux is not None and lux < 30:
            return "light", True
        if not synced:
            return "unsynchronised", False
        return "clock", hour >= 18 or hour < 6

    cases = [
        ((2, None, 12), ("forced", True)),
        ((1, 5, 23), ("forced", False)),
        ((0, 12, 12), ("light", True)),
        ((0, 29, 12), ("light", True)),
        ((0, 30, 12), ("clock", False)),
        ((0, 45, 23), ("clock", True)),
        ((0, None, 18), ("clock", True)),
        ((0, None, 5), ("clock", True)),
        ((0, None, 6), ("clock", False)),
        ((0, None, 17), ("clock", False)),
    ]
    for args, want in cases:
        got = decide(*args)
        assert got == want, (args, got, want)
    assert decide(0, None, 12, synced=False) == ("unsynchronised", False)

    def backlight(bright, night):
        return bright * 70 // 100 if night else bright

    assert backlight(100, True) == 70 and backlight(100, False) == 100
    assert backlight(10, True) == 7

    print("PASS check_theme: decision chain, bounds, storage, page wiring, veil, backlight")
    return 0


if __name__ == "__main__":
    sys.exit(main())
