/* SPDX-License-Identifier: Apache-2.0
 * 中文：运行真实主循环，用确定性触摸和任务延时退出验证调度。
 * English: Run the real loop with deterministic touch and task-delay exit.
 */
#include "app_loop.h"
#include "ui_gesture.h"
#include "ui_menu.h"
#include "weread.h"
#include <assert.h>
#include <setjmp.h>
#include <stdio.h>
#include <string.h>

static jmp_buf done;
typedef struct { int x, y, count, error; } sample_t;
static sample_t samples[32];
static int sample_count, step, ticks, enters, exits, touch_calls, keys[3], events[8];
static int fulls, mode, tick_consumed[32];
static unsigned scenarios;
static int long_keys;
static app_redraw_t long_key(app_ctx_t* c, int k) { assert(k==UI_KEY_2); ++long_keys; c->request_home=true; return APP_REDRAW_NONE; }
static app_redraw_t response;
static bool request_on_touch, request_on_tick, direct_on_tick, direct_on_touch, cancel_clobber;
static bool home_on_touch, home_on_tick, home_on_key, start_second;
static int home_enters, home_renders, rendered_leaf, second_leaf;
static app_desc_t first, second, third;
static bool full_tick, lock_due, font_due;
static bool network_busy, pmu_short, late_reader_receipt;
static bool has_network_io(void) { return true; }
static bool no_network_io(void) { return false; }
static int standbys, shutdowns, standby_prepares, standby_resumes, upload_waits;
static app_power_action_t requested_power, rendered_power_failure;
static int64_t time_offset, time_step;
static int du_areas, gl_areas;
static bool media_test, sd_font, saved_sd_font;
static bool mounted_steps[32];
static int media_lost, builtin_opens, font_opens, probes, loss_step;
int E0470_WAVEFORM;
int cst836u_read(void* h, cst836u_touch_t* t) {
    (void)h;
    sample_t s = samples[step];
    *t = (cst836u_touch_t){ .touched=s.count>0, .count=s.count, .x=s.x, .y=s.y };
    t->points[0].active=s.count>0;
    return s.error;
}
int cst836u_get_info(void* h,cst836u_info_t* i) {(void)h;(void)i;return 0;}
const char* esp_err_to_name(int e) {(void)e;return "test";}
int64_t esp_timer_get_time(void) {return time_offset+(int64_t)(step+1)*time_step;}
void vTaskDelay(int ms) {(void)ms;if (++step>=sample_count) longjmp(done,1);}
bool continuous_du_init(void) {return true;}
void guard_draw_result(EpdiyHighlevelState* h,enum EpdDrawError e) {(void)h;assert(e==0);}
enum EpdDrawError update_display_area_with(EpdiyHighlevelState*h,const void*w,int m,EpdRect a) {(void)h;(void)w;(void)a;if(m==MODE_DU)du_areas++;else if(m==MODE_GL16)gl_areas++;return 0;}
enum EpdDrawError update_display_full(EpdiyHighlevelState*h) {(void)h;fulls++;return 0;}
enum EpdDrawError update_display_mode(EpdiyHighlevelState*h,int m) {(void)h;(void)m;mode++;return 0;}
enum EpdDrawError update_display_white(EpdiyHighlevelState*h) {(void)h;return 0;}
bool display_take_white_exit(void) {return false;}
void display_set_bulk_io(bool enabled) {(void)enabled;}
bool weread_net_is_up(void) {return false;}
void weread_sync_pump(void) {}
void weread_wait_upload(uint32_t ms) {assert(ms == WR_UPLOAD_WAIT_MS);upload_waits++;}
bool weread_prepare_standby(void) {standby_prepares++;lock_due=false;return !network_busy;}
bool weread_prepare_reader_lock(void) {assert(!upload_waits);return weread_prepare_standby();}
bool weread_poll_reader_lock(bool user_input) {
    if (!late_reader_receipt || !standby_prepares) return false;
    late_reader_receipt = false;
    network_busy = false;
    return !user_input;
}
void weread_resume_standby(void) {standby_resumes++;}
void rails_idle_check(int64_t n) {(void)n;}
bool read_pico_pmu_ready(void) {return lock_due;}
bool read_pico_pmu_take_key_short(void) {return pmu_short;}
bool enter_lock_and_sleep(EpdiyHighlevelState*h,int64_t*t,bool power_off) {
    (void)h;(void)t;time_offset+=1000000;
    if (power_off) shutdowns++;
    else standbys++;
    return !power_off;
}
const char* app_settings_font_path(void) {return "builtin";}
bool ttf_font_path_is_builtin(const char*p) {(void)p;return !font_due&&!saved_sd_font;}
bool ttf_font_ready(void) {return true;}
bool ttf_font_is_builtin(void) {return !font_due&&!sd_font;}
const char* ttf_font_path(void) {return "other";}
int ttf_font_open(const char*p) {(void)p;font_opens++;sd_font=true;return 0;}
int ttf_font_open_builtin(void) {assert(media_lost>0);builtin_opens++;sd_font=font_due=false;return 0;}
int read_pico_sd_get_info(read_pico_sd_info_t*i) {i->mounted=media_test?mounted_steps[step]:font_due;return media_test&&!i->mounted?ESP_ERR_INVALID_STATE:0;}
void read_pico_sd_start_probe(void) {probes++;}
static void lost(app_ctx_t*c) {(void)c;media_lost++;loss_step=step;}
EpdRect ui_content_refresh_area(void) {return (EpdRect){0,0,684,1000};}
const app_desc_t* app_home_page(void) {return &first;}
int ui_key_hit_test(uint16_t x,uint16_t y) {return y>=1300 && x<480?x/160:-1;}
bool ui_home_arrow_hit_test(uint16_t x,uint16_t y) {return x>600 && y>1100 && y<1300;}
static void enter(app_ctx_t*c) {(void)c;enters++;}
static void leave(app_ctx_t*c) {(void)c;exits++;}
static void render(app_ctx_t*c,uint8_t*f) {(void)f;rendered_power_failure=c->failed_power;}
static void home_enter(app_ctx_t*c) {c->leaf=0;enters++;home_enters++;}
static void home_render(app_ctx_t*c,uint8_t*f) {(void)f;rendered_leaf=c->leaf;home_renders++;}
static app_redraw_t touch(app_ctx_t*c,const cst836u_touch_t*t) {
    (void)t;touch_calls++;assert(c->pressed&&c->consumed);
    c->request_power=requested_power;
    if(request_on_touch)c->request_app=&second;
    if(direct_on_touch)c->request_home=true;
    if(home_on_touch)c->request_return=true;
    return response;
}
static app_redraw_t gesture(app_ctx_t*c,const ui_gesture_event_t*e) {
    events[e->type]++;
    if(e->type==UI_GESTURE_CANCEL&&cancel_clobber) {c->request_app=NULL;c->request_home=true;c->request_return=false;}
    if(e->type==UI_GESTURE_PRESS&&request_on_touch)c->request_app=&second;
    if(e->type==UI_GESTURE_PRESS&&home_on_touch)c->request_return=true;
    return response;
}
static app_redraw_t key(app_ctx_t*c,int k) {keys[k]++;if(home_on_key)c->request_return=true;return APP_REDRAW_NONE;}
static app_redraw_t tick(app_ctx_t*c) {
    ticks++;tick_consumed[step]=c->consumed;
    if(request_on_tick)c->request_app=&second;
    if(direct_on_tick)c->request_home=true;
    if(home_on_tick){c->request_return=true;home_on_tick=false;}
    return full_tick ? APP_REDRAW_FULL : APP_REDRAW_NONE;
}
static void reset(void) {
    media_test=sd_font=saved_sd_font=false;media_lost=builtin_opens=font_opens=probes=0;loss_step=-1;
    memset(mounted_steps,0,sizeof(mounted_steps));
    long_keys=0;
    late_reader_receipt=false;
    home_on_touch=home_on_tick=home_on_key=start_second=false;
    ++scenarios;
    home_enters=home_renders=0;rendered_leaf=-1;second_leaf=-1;
    full_tick=lock_due=font_due=false;time_offset=0;time_step=10000;du_areas=gl_areas=0;
    network_busy=false;standbys=shutdowns=standby_prepares=standby_resumes=upload_waits=0;
    pmu_short=true;
    requested_power=rendered_power_failure=APP_POWER_NONE;
    memset(samples,0,sizeof(samples));memset(keys,0,sizeof(keys));memset(events,0,sizeof(events));memset(tick_consumed,0,sizeof(tick_consumed));
    sample_count=step=ticks=enters=exits=touch_calls=fulls=mode=0;
    request_on_touch=request_on_tick=direct_on_tick=direct_on_touch=cancel_clobber=false;response=APP_REDRAW_NONE;
    first=(app_desc_t){.title="first",.render=render,.on_enter=enter,.on_exit=leave,.on_touch=touch,.on_tick=tick,.on_key=key};
    second=(app_desc_t){.title="second",.render=render,.on_enter=enter,.on_exit=leave};
    third=(app_desc_t){.title="third",.render=render,.on_enter=enter,.on_exit=leave};
}
static void add(int x,int y,int count,int error) {samples[sample_count++]=(sample_t){x,y,count,error};}
static void run(void) {app_loop_config_t cfg={.first_app=start_second?&second:&first};if(!setjmp(done))app_loop_run(&cfg);}
static app_redraw_t return_tick(app_ctx_t*c) { c->request_return=true; return APP_REDRAW_NONE; }
static app_redraw_t origin_tick(app_ctx_t*c) { c->leaf=7; if(step==0 && request_on_tick)c->request_app=&second; return APP_REDRAW_NONE; }
static void home_case(void) {
    reset();start_second=true;
    second=first;second.title="transfer";
    first.on_enter=home_enter;first.render=home_render;first.on_tick=NULL;first.on_touch=NULL;
}
static void second_return_enter(app_ctx_t* c) {
    if (step == 2) assert(c->returning && c->leaf == 11);
    else assert(!c->returning && c->leaf == 0);
    c->leaf = 0;
    ++enters;
}
static void second_render(app_ctx_t* c, uint8_t* fb) {
    (void)fb;
    assert(!c->returning);
    second_leaf = c->leaf;
}
static app_redraw_t second_chain_tick(app_ctx_t* c) {
    if (step == 1) {
        c->leaf = 11;
        c->request_app = &third;
    } else c->request_return = true;
    return APP_REDRAW_NONE;
}
static app_redraw_t home_after_arrow_tick(app_ctx_t* c) {
    if (step == 3) return return_tick(c);
    return origin_tick(c);
}

int main(void) {
    reset();add(100,400,1,0);add(110,400,1,0);add(0,0,0,0);run();
    assert(touch_calls==1&&ticks==3&&!tick_consumed[0]);
    reset();response=APP_REDRAW_AREA;add(100,400,1,0);run();assert(touch_calls==1&&tick_consumed[0]);
    reset();first.on_gesture=gesture;response=APP_REDRAW_AREA;add(100,400,1,0);add(0,0,0,0);run();
    assert(!touch_calls&&events[UI_GESTURE_PRESS]==1&&events[UI_GESTURE_TAP]==1&&tick_consumed[0]&&du_areas>0);
    reset();first.on_gesture=gesture;add(100,400,1,0);add(0,0,0,9);add(100,400,1,0);add(0,0,0,0);run();
    assert(events[UI_GESTURE_PRESS]==1&&events[UI_GESTURE_CANCEL]==1&&!events[UI_GESTURE_TAP]);
    reset();request_on_touch=true;direct_on_touch=true;add(100,400,1,0);run();assert(enters==2&&exits==1&&ticks==0);
    reset();request_on_tick=true;direct_on_tick=true;add(0,0,0,0);run();assert(enters==2&&exits==1&&ticks==1);
    reset();first.on_gesture=gesture;request_on_touch=true;cancel_clobber=true;add(100,400,1,0);run();
    assert(enters==2&&events[UI_GESTURE_CANCEL]==1);
    reset();first.owns_keys=true;for(int k=0;k<3;k++){add(k*160+80,1500,1,0);add(0,0,0,0);}run();
    assert(keys[0]==1&&keys[1]==1&&keys[2]==1&&fulls==1);
    reset();add(240,1500,1,0);add(0,0,0,0);run();assert(!keys[1]&&fulls==2);
    home_case();add(650,1150,1,0);add(0,0,0,0);run();assert(exits==1&&home_enters==1&&home_renders==1&&ticks==0);
    home_case();add(400,1500,1,0);run();assert(exits==1&&home_enters==1&&!keys[2]);
    home_case();second.owns_keys=true;add(400,1500,1,0);add(0,0,0,0);add(650,1150,1,0);run();
    assert(exits==1&&home_enters==1&&keys[2]==1);
    reset();first.render=home_render;add(650,1150,1,0);add(0,0,0,0);add(400,1500,1,0);run();
    assert(home_renders==1&&enters==1&&exits==0);
    reset();first.on_gesture=gesture;full_tick=true;add(100,400,1,0);add(0,0,0,0);run();
    assert(events[UI_GESTURE_CANCEL]==1&&!events[UI_GESTURE_TAP]);
    reset();first.on_gesture=gesture;font_due=true;time_offset=4000000;add(100,400,1,0);add(0,0,0,0);run();
    assert(events[UI_GESTURE_CANCEL]==1&&!events[UI_GESTURE_TAP]&&tick_consumed[0]);
    reset();first.on_gesture=gesture;time_step=1000000;lock_due=true;
    add(100,400,1,0);add(100,400,1,0);add(100,400,1,0);add(0,0,0,0);run();
    assert(!lock_due&&standbys==1&&exits==0&&events[UI_GESTURE_CANCEL]==1&&!events[UI_GESTURE_TAP]);
    reset();time_step=3000000;lock_due=true;
    add(0,0,0,0);add(0,0,0,0);run();
    assert(standbys==1&&standby_prepares==1);
    reset();time_step=60000000;lock_due=true;pmu_short=false;
    for (int minute=0; minute<=4; ++minute) add(0,0,0,0);
    run();
    assert(!standbys);
    reset();time_step=60000000;lock_due=true;pmu_short=false;
    for (int minute=0; minute<=5; ++minute) add(0,0,0,0);
    run();
    assert(standbys==1&&standby_prepares==1);
    reset();time_step=60000000;lock_due=true;pmu_short=false;
    for (int minute=0; minute<=8; ++minute) add(100,400,minute==4,0);
    run();
    assert(!standbys);
    reset();requested_power=APP_POWER_STANDBY;add(100,400,1,0);run();
    assert(standbys==1&&standby_prepares==1&&standby_resumes==1&&!shutdowns&&!exits&&!upload_waits);
    assert(fulls == 2 && mode == 0 && enters == 1);
    reset();network_busy=late_reader_receipt=true;requested_power=APP_POWER_STANDBY;
    add(100,400,1,0);add(0,0,0,0);add(0,0,0,0);run();
    assert(!standbys&&standby_prepares==1);
    reset();network_busy=late_reader_receipt=true;time_step=3000000;lock_due=true;
    add(0,0,0,0);add(0,0,0,0);add(0,0,0,0);add(0,0,0,0);run();
    assert(standbys==1&&standby_prepares==2&&standby_resumes==1);
    reset();first.blocks_idle_sleep=true;requested_power=APP_POWER_STANDBY;add(100,400,1,0);run();
    assert(standbys==1&&enters==2&&exits==1&&standby_resumes==1);
    reset();first.has_active_io=has_network_io;requested_power=APP_POWER_STANDBY;add(100,400,1,0);run();
    assert(standbys==1&&enters==2&&exits==1);
    reset();first.has_active_io=no_network_io;requested_power=APP_POWER_STANDBY;add(100,400,1,0);run();
    assert(standbys==1&&enters==1&&exits==0);
    reset();first.has_active_io=has_network_io;time_step=((int64_t)APP_AUTO_SLEEP_MS+1)*1000;lock_due=true;pmu_short=false;
    add(0,0,0,0);add(0,0,0,0);run();assert(!standbys&&!exits);
    reset();network_busy=true;requested_power=APP_POWER_STANDBY;add(100,400,1,0);run();
    assert(!standbys&&!shutdowns&&standby_prepares==1&&!standby_resumes&&rendered_power_failure==APP_POWER_STANDBY);
    assert(fulls == 1 && mode == 1);
    reset();requested_power=APP_POWER_OFF;add(100,400,1,0);run();
    assert(!standbys&&shutdowns==1&&upload_waits==1&&enters==2&&exits==1&&rendered_power_failure==APP_POWER_OFF);
    reset();network_busy=true;requested_power=APP_POWER_OFF;add(100,400,1,0);run();
    assert(!standbys&&!shutdowns&&upload_waits==1&&standby_prepares==1&&rendered_power_failure==APP_POWER_OFF);
    home_case();second.owns_keys=true;second.on_key_long=long_key;time_step=200000;
    add(240,1500,1,0);add(240,1500,1,0);add(240,1500,1,0);add(240,1500,1,0);add(240,1500,1,0);add(0,0,0,0);run();
    assert(keys[1]==1&&long_keys==1&&home_enters==1&&exits==1);
    reset();first.owns_keys=true;first.on_key_long=long_key;time_step=200000;
    add(240,1500,1,0);add(0,0,0,0);run();assert(keys[1]==1&&!long_keys);
    reset();first.owns_keys=true;first.on_key_long=long_key;time_step=300000;
    add(240,1500,1,0);add(80,1500,1,0);add(240,1500,1,0);add(240,1500,1,0);run();assert(!long_keys);
    reset();first.owns_keys=true;first.on_key_long=long_key;time_step=300000;
    add(240,1500,1,0);add(0,0,0,9);add(240,1500,1,0);add(240,1500,1,0);run();assert(!long_keys);
    reset();first.owns_keys=true;first.on_key_long=long_key;time_step=1000000;lock_due=true;
    add(0,0,0,0);add(240,1500,1,0);add(240,1500,1,0);add(240,1500,1,0);add(0,0,0,0);run();assert(!lock_due&&!long_keys);
    home_case();home_on_tick=true;add(0,0,0,0);add(0,0,0,0);run();
    assert(exits==1&&home_enters==1&&home_renders==1&&ticks==1);
    home_case();direct_on_tick=true;add(0,0,0,0);run();
    assert(exits==1&&home_enters==1&&ticks==1);
    home_case();home_on_touch=true;request_on_touch=true;direct_on_touch=true;add(100,400,1,0);run();
    assert(exits==1&&home_enters==1&&home_renders==1&&ticks==0);
    home_case();second.on_gesture=gesture;home_on_touch=true;cancel_clobber=true;response=APP_REDRAW_PAGE;add(100,400,1,0);run();
    assert(exits==1&&home_enters==1&&events[UI_GESTURE_CANCEL]==1&&home_renders==1);
    home_case();second.owns_keys=true;second.on_key_long=long_key;home_on_key=true;time_step=300000;
    add(240,1500,1,0);add(240,1500,1,0);add(240,1500,1,0);add(240,1500,1,0);run();
    assert(exits==1&&home_enters==1&&!long_keys&&ticks==0);
    // 逐层返回，保留每个页面的页码。/ Back restores each previous page and its leaf.
    reset();request_on_tick=true;first.render=home_render;first.on_tick=origin_tick;first.on_enter=home_enter;
    second.on_tick=second_chain_tick;second.on_enter=second_return_enter;second.render=second_render;third.on_tick=return_tick;
    add(0,0,0,0);add(0,0,0,0);add(0,0,0,0);add(0,0,0,0);run();
    assert(exits==4&&enters==5&&home_enters==2&&rendered_leaf==7&&second_leaf==11);
    // 回首页后不能返回旧页面。/ Home clears older navigation history.
    reset();request_on_tick=true;first.render=home_render;first.on_tick=home_after_arrow_tick;first.on_enter=home_enter;
    second.on_tick=second_chain_tick;second.on_enter=second_return_enter;third.on_tick=return_tick;
    add(0,0,0,0);add(0,0,0,0);add(650,1150,1,0);add(0,0,0,0);run();
    assert(exits==3&&enters==4&&home_enters==2&&home_renders==2);
    // 拔卡先关资源再回退字体，取消本轮按键，持续无卡不重复通知。
    // Removal closes consumers before fallback, drops the current key and notifies only once.
    reset();media_test=sd_font=true;mounted_steps[0]=true;time_step=600000;first.on_media_lost=lost;
    add(0,0,0,0);add(80,1500,1,0);add(0,0,0,0);run();
    assert(media_lost==1&&loss_step==1&&builtin_opens==1&&!keys[0]&&fulls==2);
    // 延迟挂载后拔卡同样被捕获，使用内置字体无需再打开一次。
    // Removal after a late mount is detected without reopening an already built-in font.
    reset();media_test=true;mounted_steps[1]=true;time_step=600000;first.on_media_lost=lost;
    add(0,0,0,0);add(0,0,0,0);add(0,0,0,0);run();
    assert(media_lost==1&&loss_step==2&&!builtin_opens);
    // 手势和长按在拔卡边界取消，不能把旧按住状态变成新的动作。
    // Removal cancels gestures and holds without turning an old contact into another action.
    reset();media_test=true;mounted_steps[0]=true;time_step=600000;first.on_media_lost=lost;first.on_gesture=gesture;
    add(100,400,1,0);add(100,400,1,0);add(0,0,0,0);run();
    assert(media_lost==1&&events[UI_GESTURE_CANCEL]==1&&!events[UI_GESTURE_TAP]);
    reset();media_test=true;mounted_steps[0]=true;time_step=600000;first.on_media_lost=lost;first.owns_keys=true;first.on_key_long=long_key;
    add(240,1500,1,0);add(240,1500,1,0);add(240,1500,1,0);run();
    assert(media_lost==1&&keys[1]==1&&!long_keys);
    // 失效后不自动探测；显式恢复的挂载可重新加载保存字体并再次检测拔卡。
    // No automatic probing after invalidation; an explicit remount restores saved-font loading and loss detection.
    reset();media_test=sd_font=saved_sd_font=true;mounted_steps[0]=true;time_step=4000000;first.on_media_lost=lost;
    add(0,0,0,0);add(0,0,0,0);add(0,0,0,0);run();
    assert(media_lost==1&&builtin_opens==1&&!probes&&font_opens==1);
    reset();media_test=sd_font=saved_sd_font=true;mounted_steps[0]=mounted_steps[2]=true;time_step=4000000;first.on_media_lost=lost;
    add(0,0,0,0);add(0,0,0,0);add(0,0,0,0);add(0,0,0,0);run();
    assert(media_lost==2&&builtin_opens==2&&!probes&&font_opens==2);
    printf("app_loop: %u input, navigation, and lifecycle scenarios passed\n", scenarios);
    return 0;
}
