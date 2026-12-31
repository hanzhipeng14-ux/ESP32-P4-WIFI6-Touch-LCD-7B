#pragma once
#include "map_cache.hpp"
#include "lvgl.h"
namespace v2::track { struct Dot; }
namespace v2::maps {
struct View {
    struct Pan;
    Pan *pan{};
    uint32_t pan_retry{},pan_used{};
    void pan_frame(Cache &,Camera,bool,bool,int);
    static esp_err_t copy_crop(void *,const uint8_t *,int,uint8_t *,int,int,int);
    uint32_t cruise_tick{},cruise_base{},cruise_hits{},cruise_moves{},cruise_wait{},cruise_cpu{};
    Camera cruise_last{};
    void report_cruise(Cache &);
    void drop_pan(Cache &);
    struct Parallel;
    Parallel *parallel{};
    bool parallel_failed{};
    void compose(Cache &,Camera);
    void detach_frame();
    void stop_frames(Cache &);
    lv_obj_t *page{},*info{},*rest_card{};
    uint32_t rest_tick{},rest_value{},rest_flags{},rest_distance{};
    lv_image_dsc_t images[limit]{};
    lv_obj_t *marker{},*trail{};
    track::Dot *dots{};
    Camera trail_center{};
    unsigned dot_count{};
    uint32_t trail_revision{};
    bool create_trail();
    void refresh_trail(Camera,bool);
    void release_trail();
    // Pre-baked truck cab frames, 22.5 degree steps. No runtime rotation.
    lv_image_dsc_t truck[16]{};
    lv_obj_t *cab{},*beam{};
    // Night headlight cone. Additive blending on an RGB888 target adds the
    // source colour and then mixes by alpha, so the image opacity style drives
    // the brightness and the transform path needs no runtime buffer.
    lv_image_dsc_t cone{};
    int frame{-1};
    uint32_t tint{};
    int icon_course{-1};
    double kmh{};
    int beam_level{},beam_goal{},beam_from{};
    uint32_t beam_tick{};
    void vehicle(int course,double kmh);
    void refresh_vehicle();
    void night(bool on);
    void beam_step();
    // Night veil over the tiles and the trail, below the headlight cone so the
    // beam still lights the map. Independent of the fix, so an unlocated map
    // still dims. percent: 0..80, 0 hides the object completely.
    lv_obj_t *veil{};
    int veil_level{},veil_goal{},veil_from{};
    uint32_t veil_tick{};
    void veil_set(int percent);
    void veil_step();
    // V1 cruise widgets: speed gauge, bearing and altitude strips.
    lv_obj_t *gauge{},*speed{},*direction{},*altitude{};
    // Last drawn values, so unchanged telemetry costs no redraw.
    int shown_kmh{-1},shown_course{-1},shown_alt{-1};
    bool speed_known{},course_known{},alt_known{};
    void telemetry(int kmh,int course,bool has_speed,bool has_course,bool has_alt,float alt);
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
    uint8_t *buffer{},*spare{};
    void init_accelerator(Cache &);
    void stage(Cache &);
    void trim(Cache &);
    int packed{},left{},top{};
    bool prior_complete{};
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
