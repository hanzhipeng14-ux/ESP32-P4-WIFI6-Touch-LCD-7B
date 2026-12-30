#pragma once
#include "map_cache.hpp"
#include "lvgl.h"
namespace v2::maps {
struct View {
    lv_obj_t *page{},*info{};
    lv_image_dsc_t images[limit]{};
    lv_obj_t *marker{};
    Camera point{};
    uint32_t last_marker{};
    int bearing{};
    double cs=1,sn=0;
    void orient(int degrees);
    void position(lv_obj_t *image,int x,int y);
    int heading{-1},quality{},mx{-100},my{-100};
    void locate(Camera center,int status,Camera fix,int course,uint32_t parent);
    void place(Camera center);
    lv_obj_t *objects[limit]{};
    const char *mode="北京示例区";
    lv_obj_t *sheet{},*prior{},*waiting{};
    lv_image_dsc_t history{};
    void show_prior(Cache &,Camera);
    void hide_prior(Cache &);
    void *accelerator{};
    uint8_t *scaled{};
    lv_image_dsc_t zoomed{};
    int last_scale{},crop_x{},crop_y{};
    bool using_zoom{},software{};
    bool scale_sheet(Cache &,int,int,int);
    void restore_sheet(Cache &);
    lv_image_dsc_t raster{};
    uint8_t *buffer{};
    int packed{},left{},top{};
    bool fallback{};
    void reserve_canvas(Cache &);
    void release_canvas(Cache &);
    void pack(Cache &);
    bool covers(const Cache &,Camera) const;
    void prepare(Cache &,Camera);
    void remove_tiles();
    void reset();
    void preview(Cache &,Camera);
    int shown{};
    bool failed{};
    lv_obj_t *activity{},*layers[3]{};
    void highlight(Style style);
    void switch_layer(Cache &c,Style style);
    char last_activity[192]{};
    char line[152]{};
    bool create(lv_event_cb_t retry,lv_event_cb_t locate,lv_event_cb_t select);
    void update(Cache &cache);
    void destroy(Cache &);
};
}
