/**
 * @file main.c
 * @brief 墨水屏打字机 —— 主流程：初始化屏幕/UI 状态机/USB 键盘，按键交状态机处理。
 *        首版：ASCII 输入、内存存储；全屏局刷，每 PARTIAL_MAX 次基底全刷清残影。
 */
#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "esp_err.h"
#include "esp_coexist.h"
#include "esp_system.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_sleep.h"
#include "driver/gpio.h"
#include "nvs_flash.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"

#include "epd5in79.h"
#include "oled1322.h"
#include "board_config.h"
#include "display.h"
#include "editor.h"
#include "render.h"
#include "font_provider.h"
#include "oled_view.h"
#include "upload_progress.h"
#include "oled_game.h"
#include "hid_kb.h"
#include "key_btn.h"
#include "sd_card.h"
#include "battery.h"
#include "mic_capture.h"
#include "voice_session.h"
#include "app_ms.h"
#include "app_yz.h"
#include "app_ink_over.h"
#include "app_adv_over.h"
#include "ble_kb.h"
#include "ui.h"
#include "i18n.h"
#include "doc_store.h"
#include "dict.h"
#include "dict_sd.h"
#include "wifi_sta.h"
#include "wifi_ap.h"
#include "time_sync.h"
#include "fw_version.h"
#include "diag_log.h"
#include "feedback.h"
#include "usb_msc.h"
#include "settings_store.h"
#include "rng.h"
#include "weather.h"
#include "oled_fx.h"
#include "app_todo.h"
#include "app_dict.h"
#include "ime_history.h"
#include "app_book.h"
#include "asr_client.h"
#include "llm_client.h"
#include "wallpaper.h"

static uint8_t *s_live_fb;               /* 主屏活动帧缓冲（诊断导出用） */

static const char *TAG = "typewriter";

/* 固件版本号集中在 fw_version.h（MAJOR.MINOR.BUILD），启动日志与关于页共用。 */
#define FW_VERSION FW_VERSION_STR

/* 连续局刷多少次后强制一次基底全刷清残影（残影可接受时可调大；越大全闪越少、残影越重）。
   #403 起改为按面积折算的全局债务，见下方 GC_DEBT_LIMIT_SCREENS。 */
/* #125-R1 打字路原独立帧数预算 180，已并入上面的全局面积债务。 */

/* D366：按键合并窗口已取消（原来首个按键后固定等 30ms 再刷，实测每键白等 23ms）。 */
#define SAVED_HINT_MS   1800   /* “文档已保存”提示条停留时长，超时自动消失重绘 */
#define VOICE_FAIL_MS   2200   /* 语音失败/未听清提示在下屏停留时长，超时自动消失（#264） */
#define DICT_NOTICE_MS  4000   /* SD 词库回退板上库的下屏提示停留时长，超时自动消失 */
#define OTA_NOTICE_MS   3000   /* 在线升级检查结果下屏提示停留时长，超时自动消失 */
#define TODO_NOTICE_MS  4000   /* #425 待办提醒/解析结果下屏停留时长，超时自动消失 */
/* #408 写稿停顿自动存盘：空闲达到该时长、且距上次尝试超过重试间隔，内容有变化就落盘。 */
#define AUTOSAVE_IDLE_MS  20000
#define AUTOSAVE_RETRY_MS  5000
#define AUTOSAVE_PERIOD_MS 240000   /* #411 写作页后台周期存盘：每 4 分钟覆盖写一次 */
#define AUTOSAVE_PERIOD_GAP_MS 300  /* 优先挑手停 300ms 的缝里落盘，避免卡在连打中间 */
#define AUTOSAVE_PERIOD_MAX_DEFER_MS 5000  /* 但最多只等 5s：连打不停也照落，防丢优先 */

/* #123 窗口局刷总开关：0=全屏局部刷新（兜底，当前启用）；1=把脏行区间交后端窗口实推。
 * 窗口化（#123-B）上机实测：仅省 ~20ms SPI 推送，wave ~490ms 压不下去，且引入窗口外残留、
 * 菜单/弹窗色块残影；整体回退全屏 partial。保留参考 RAM 滚动基准（驱动 PARTIAL_REF_ROLLBACK）。
 * 脏行 CRC/窗口推导仅留日志，不参与推屏。 */
#define WINDOW_PARTIAL  0
/* 脏区间上下各扩 N 行，吸收反色块 padding 与字形行距溢出。 */
#define DIRTY_PAD_ROWS  2
/* 脏区间行数达到该阈值即退全屏局部刷新（接近整屏变化时窗口化无收益、差分风险高）。
 * 同页内：组句底部两行约 53 行保留窗口；跨半屏重绘/多行光标散布退全屏 partial（new 整屏覆盖、整屏波形，终点收敛）。 */
#define DIRTY_FULL_ROWS 96

/* ── 残影债务（#403 重做：全局、按面积折算、不因跨页清零） ──────────────────
   旧实现是两本帧数账（界面 120 / 打字 180），且 page_changed / modal_transition
   两个分支把两本账同时清零——进出写作页、开关弹窗一次就抹零，阈值永远攒不满，
   GC 全刷实际上一次都不会触发（用户实测"始终没有全刷"）。

   新口径：单一债务计数器，单位是"满屏"。
     · OTP 整屏局刷（跨页 / 弹窗开合 / 界面整屏）记 1.0；
     · 窗口局刷按实际刷新行数折算 rows/EPD_HEIGHT（打字一帧约 28/272 ≈ 0.10）；
     · 只有真正跑过 0xF7 GC 全刷才归零。
   阈值 150 屏 ≈ 翻页 150 次，或纯打字约 1450 帧。

   到阈值不立刻刷，而是转成 pending，等"用户自己停手"再执行，避免打断书写：
     第 1 档 空闲 ≥ 2 s          （句子之间的自然停顿，最无感）
     第 2 档 到期 ≥ 60 s 且空闲 ≥ 1 s
     第 3 档 到期 ≥ 180 s 且空闲 ≥ 400 ms （极端连续输入兜底，防止债务无限涨）
   强制执行不看窗口：进屏保待机、双 Shift 手动 GC、开机首帧、退出写作存盘后。 */
#define GC_DEBT_LIMIT_SCREENS   150.0f
/* #413 快刷档的债务上限：快刷一帧 0.10 屏，8 屏 ≈ 78 次打字局刷就还一次债。
   业界经验值 5~20 屏，取中下 8；默认档（OTP 局刷，本身清墨强）仍用 150。 */
#define GC_DEBT_LIMIT_FAST      8.0f
/* #413/#414 快刷累计欠债提醒：按**面积**记账，而不是按键/帧数。
   1 帧打字局刷 ≈ 28/272 = 0.103 屏，1000 屏 ≈ 9700 帧。
   阈值取 3000 屏：重度写作（3000 字/天 ≈ 3000 帧/天）约 10 天一次，
   中度约一个月一次；对面板寿命的成本仍只有 60 帧/次（0.006%）。
   二次提示不用日历间隔——机器不一定对过时，时钟不可靠；
   改用"剂量滞回"：上一次提示后再攒 NOTICE_GAP 屏才允许下一次。 */
#define FAST_DEBT_NOTICE_MSCREENS  (FAST_DEBT_HINT_SCREENS * 1000u)   /* 单位：千分之一屏 */
#define FAST_DEBT_NOTICE_GAP_MS    (1000u * 1000u)   /* 再攒 1000 屏才重提 */
/* #413 快刷计数落 NVS 的粒度：每累计这么多次写一次，避免每帧都动 flash。 */
#define FAST_DEBT_FLUSH_EVERY   64u
/* 提示不打断打字：跨过阈值后先挂 pending，等停手这么久再显示到下屏。 */
#define FAST_NOTICE_IDLE_MS     1500
#define GC_STAGE1_IDLE_MS       2000
#define GC_STAGE2_IDLE_MS       1000
#define GC_STAGE2_AFTER_MS      60000
#define GC_STAGE3_IDLE_MS       400
#define GC_STAGE3_AFTER_MS      180000

static float      s_gc_debt = 0.0f;                    // 残影债务（单位：满屏）
static bool       s_gc_due = false;                    // 债务已到阈值，等停顿执行
static TickType_t s_gc_due_tick = 0;                   // 到阈值的时刻（分档计时起点）
static ui_page_t s_prev_page = UI_PAGE_HOME;  // 上一帧页面：跨页跳转强制全刷消影
static bool s_prev_modal_open = false;        // 上一帧模态弹窗是否弹出：弹窗开合那帧走 OTP 局刷

/* D359：阅读页残影抑制。阅读翻页走 OTP 局刷，单次偏置很小，但要攒到 150 屏
   债务才轮到 GC 全刷——读一部长篇能看到整屏发灰。这里按翻页次数另记一本账：
   每 10 次翻页排一次 GC，交给主循环在用户停手 2s 后执行，不打断视线。 */
#define BOOK_GC_EVERY  10
static int s_book_flips = 0;

/* #413/#414 快刷欠债（NVS 持久化，跨会话累计）：
   s_fast_debt  自上次极化平衡以来的快刷**面积**，单位千分之一屏（≈0.103 屏/帧）；
   s_fast_total 终身累计帧数（只显示/评估）。
   RAM 里累加，定期与洗屏/待机时落盘。 */
static uint32_t s_fast_debt = 0;
static uint32_t s_fast_total = 0;
static uint32_t s_fast_since_flush = 0;
/* 提示滞回：上次提示时的欠债值 + 是否有待发的提示（跨阈值后等停手再弹）。 */
static uint32_t s_fast_notice_mark = 0;
static bool     s_fast_notice_pending = false;

#if EPD_FAST_DIFF
/* T194 快刷真差分基准帧（OLD plane 软件副本）：与硬件参考 RAM 并行，仅快刷路径使用。
 * 基底全刷后与 fb 对齐；每帧快刷后由驱动内部滚动为当前帧。 */
static uint8_t *s_fb_prev = NULL;
/* D335 锁屏补刷专用 OLD plane：整帧全白，让快刷 LUT 把锁屏里的每个黑像素都当成
 * 「白→黑」跃迁重新驱动一遍（放 PSRAM，理由同 s_fb_prev）。 */
static uint8_t *s_lock_white = NULL;
#endif

/* #81-A 常驻 OLED 副屏实例：4bpp fb 随结构体静态分配，渲染由 oled_view 模块驱动。 */
static oled1322_t oled;

/* #123 脏区探测：逐行 CRC16 指纹比对上一帧，定位本次变化行区间。
 * 档位 1：仅把脏行区间记入日志，推屏仍走全屏局部刷新，显示行为不变；
 * 待上机确认脏区圈定合理后，档位 2 再把区间交给后端窗口实推。 */
static uint16_t s_prev_hash[EPD_HEIGHT];
static bool s_has_prev = false;

/* 上机结论（D172 已回退）：把打字路局刷攒批到"停手 400ms / 满一行"再推，手感反而更差——
 * 主屏长时间一动不动、然后整块跳一下，主观上就是"延迟更严重"，而且总等待时间一点没少
 * （690ms 只是从按键路径挪到了停手那一帧）。这条路不走，正文改动仍逐次推屏。
 * 真要提升观感只能缩短单次波形时间（快刷 LUT 路线），不是改推送时机。 */

/* D457：CRC16 改查表（反射多项式 0xA001、init 0xFFFF），与逐位实现逐字节等价——
 * PC 端随机 3000 组（长度 1/7/99）对拍 0 差异。整屏 272 行 × 99 字节由 ~12ms/帧
 * 降到 ~0.6ms，脏行判定结果与旧实现完全一致（不是近似，不含误判变化）。 */
static uint16_t s_crc16_tab[256];
static bool s_crc16_tab_ready = false;

static void crc16_tab_init(void)
{
    for (int i = 0; i < 256; i++) {
        uint16_t c = (uint16_t)i;
        for (int b = 0; b < 8; b++)
            c = (c & 1) ? (uint16_t)((c >> 1) ^ 0xA001) : (uint16_t)(c >> 1);
        s_crc16_tab[i] = c;
    }
    s_crc16_tab_ready = true;
}

static uint16_t row_crc16(const uint8_t *row, int len)
{
    if (!s_crc16_tab_ready) crc16_tab_init();
    uint16_t crc = 0xFFFF;
    for (int i = 0; i < len; i++)
        crc = (uint16_t)((crc >> 8) ^ s_crc16_tab[(crc ^ row[i]) & 0xFF]);
    return crc;
}

/* 直接推了整屏（GC 全刷 / 屏保 / 唤醒基底）之后重对脏行基准：这些路径不经过 refresh，
 * 不重对会让下一帧拿旧指纹比对，误判出一大片脏行再白刷一次 690ms。 */
static void epd_baseline_commit(const uint8_t *fb)
{
    const int row_bytes = g_display.m.width / 8;
    for (int y = 0; y < EPD_HEIGHT; y++)
        s_prev_hash[y] = row_crc16(fb + y * row_bytes, row_bytes);
    s_has_prev = true;
}

/* 阶段水位探针：定位内部 RAM 在哪个初始化阶段被吃干（#198 内部堆临界排查）。 */
static void heap_probe(const char *where)
{
    size_t fi = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    size_t fd = heap_caps_get_free_size(MALLOC_CAP_DMA);
    size_t lg = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    ESP_LOGI(TAG, "heap[%s] internal=%u DMA=%u largest=%u", where, (unsigned)fi, (unsigned)fd, (unsigned)lg);
}

static void render_page(uint8_t *fb, const ui_t *ui)
{
    switch (ui->page) {
    case UI_PAGE_HOME:
        render_home(fb, ui);
        break;
    case UI_PAGE_WRITE:
        render_editor(fb, ui);
        break;
    case UI_PAGE_WRITE_MENU:
        render_write_menu(fb, ui->write_menu_focus);
        break;
    case UI_PAGE_LIBRARY:
        render_library(fb, ui);
        break;
    case UI_PAGE_EXPORT:
        render_export(fb, ui);
        break;
    case UI_PAGE_QR:
        render_qr_page(fb, ui);
        break;
    case UI_PAGE_WIFI_EXPORT:
        render_wifi_export(fb, ui);
        break;
    case UI_PAGE_USB:
        render_usb(fb, ui);
        break;
    case UI_PAGE_VOICE_AP:
        render_voice_ap(fb, ui);
        break;
    case UI_PAGE_SETTINGS:
        render_settings(fb, ui);
        break;
    case UI_PAGE_CONN:
        render_conn(fb, ui);
        break;
    case UI_PAGE_INPUT:
        render_input(fb, ui);
        break;
    case UI_PAGE_INPUTADV:      /* [D565] 输入 → 输入习惯 */
        render_inputadv(fb, ui);
        break;
    case UI_PAGE_SCREEN:
        render_screen(fb, ui);
        break;
    case UI_PAGE_VOICEKEY:
        render_voicekey(fb, ui);
        break;
    case UI_PAGE_APPCFG:
        render_appcfg(fb, ui);
        break;
    case UI_PAGE_SYS:
        render_sys(fb, ui);
        break;
    case UI_PAGE_WIFI:
        render_wifi_page(fb, ui);
        break;
    case UI_PAGE_BT:
        render_bt_page(fb, ui->bt_focus, ui->bt_confirm, ui->bt_listed);
        break;
    case UI_PAGE_USER_WORDS:
        render_user_words(fb, ui);
        break;
    case UI_PAGE_SYSINFO:
        render_sysinfo(fb, ui);
        break;
    case UI_PAGE_DIAG:
        render_diag(fb, ui);
        break;
    case UI_PAGE_OTA:
        render_ota(fb, ui);
        break;
    case UI_PAGE_FONT:
        render_font(fb, ui);
        break;
    case UI_PAGE_EXPERIMENT:
        render_experiment(fb, ui);
        break;
    case UI_PAGE_APPS:
        render_apps(fb, ui);
        break;
    case UI_PAGE_TAROT:
        render_tarot(fb, ui);
        break;
    case UI_PAGE_WEATHER:
        render_weather(fb, ui);
        break;
    case UI_PAGE_SHIFT:
        render_shift(fb, ui);
        break;
    case UI_PAGE_SSAVER:
        render_ssaver(fb, ui);
        break;
    case UI_PAGE_LOCKMODE:
        render_lockmode(fb, ui);
        break;
    case UI_PAGE_KEYS:
        render_keys(fb, ui);
        break;
    case UI_PAGE_TODO:
        render_todo(fb, ui);
        break;
    case UI_PAGE_DICT:
        render_dict(fb, ui);
        break;
    case UI_PAGE_BOOK:
        render_book(fb, ui);
        break;
    case UI_PAGE_GAME:
        render_game(fb, ui);
        break;
    case UI_PAGE_GAMES:
        render_games(fb, ui);
        break;
    case UI_PAGE_YZ:
        render_yz(fb, ui);
        break;
    case UI_PAGE_MS:
        render_ms(fb, ui);
        break;
    case UI_PAGE_ADV:
        render_adv(fb, ui);
        break;
    case UI_PAGE_INK:
        render_ink(fb, ui);
        break;
    }
    /* #416 排版偏移：整屏按 NVS 里的 px 平移，适配前后两批外壳的开窗差。
       排版偏移页自身不参与——否则一边按一边整屏跟着动，刻度尺就没法当参照。 */
    if (ui->page != UI_PAGE_SHIFT) render_shift_x(fb, ui->xshift);
    render_saved_hint(fb, ui->saved_hint);
}

/* ── 后端适配：把 epd5in79 操作包成 display_backend_t 回调；换屏时只替换这组胶水。 ── */
/* D447 协作式局刷收尾：任何"要独占面板"的操作（全刷 / 快刷 / 清屏 / 深睡 / 洗屏 /
   U 盘交卡）进来前，先把还在跑的 0xFF 波形等完并回写参考 RAM。 */
static void epd_coop_settle(void *ctx)
{
    if (!epd_partial_pending()) return;
    int64_t t0 = esp_timer_get_time();
    while (epd_partial_busy((epd_t *)ctx)) {
        if (esp_timer_get_time() - t0 > 3000000) {   /* 面板 BUSY 卡死不拖死主循环 */
            /* [D456] 这里不能再调 win_end：它内部 wait_busy_tight(8000)，卡死时等于
               3s + 8s = 11s 全堵在这。改走 abort——不写参考帧（脏帧进基线只会更糟）。 */
            ESP_LOGW(TAG, "coop partial: busy stuck >3s, abort");
            epd_partial_win_abort((epd_t *)ctx);
            return;
        }
        vTaskDelay(pdMS_TO_TICKS(5));
    }
    epd_partial_win_end((epd_t *)ctx);
}
static void be_clear(void *ctx) { epd_coop_settle(ctx); epd_clear((epd_t *)ctx); }
static esp_err_t be_base(void *ctx, const uint8_t *fb)
{
    epd_coop_settle(ctx);
    return epd_display_base((epd_t *)ctx, fb);
}
/* 界面路局刷：走厂商 OTP 局刷波形（0xFF），清墨能力强于快刷短波形；菜单/列表同页移动用。
   D447 起只发命令不阻塞——波形 487ms 在面板里跑，主循环回按键队列继续干活。 */
static esp_err_t be_partial(void *ctx, const uint8_t *fb, int y0, int y1)
{
    return epd_partial_win_begin((epd_t *)ctx, fb, y0, y1);
}
/* 打字路后端：#413 起改为运行期分派——ui->refresh_fast=1 走双平面差分 + 裸 0x0C 快刷，
 * 0 走厂商 OTP 全屏局刷（0xFF）。编译期 EPD_FAST_DIFF 只决定这段代码是否编进来。
 * 仅写作页同页打字/挪光标使用。 */
static esp_err_t be_fast(void *ctx, const uint8_t *fb, bool fast)
{
#if EPD_FAST_DIFF
    if (fast) {
        epd_coop_settle(ctx);
        return epd_display_fast((epd_t *)ctx, fb, s_fb_prev);
    }
#endif
    (void)fast;
    return epd_partial_win_begin((epd_t *)ctx, fb, -1, -1);
}
/* #202-C2 跨页专用：强制走 OTP 全屏局刷（0xFF），不经快刷差分。复刻 V1.1 跨页行为。 */
static esp_err_t be_partial_otp(void *ctx, const uint8_t *fb)
{
    return epd_partial_win_begin((epd_t *)ctx, fb, -1, -1);
}
static void be_sleep(void *ctx) { epd_coop_settle(ctx); epd_sleep((epd_t *)ctx); }

/* D365 分段计时：slow batch 日志里拆出 render/oled 两段，剩余即脏行扫描 + 推屏。
   用来定位"上屏慢"到底卡在哪一段，而不是再靠猜。 */
static uint32_t s_prof_render_us = 0;
static uint32_t s_prof_oled_us = 0;

/* D437：U 盘模式只允许推一帧墨水屏（进页面把状态说明画上去），之后把 SPI3 让给 SD。 */
static bool s_usb_fb_pushed = false;
static void s_usb_frame_allow(void) { s_usb_fb_pushed = false; }
/* D447：上一帧已发出去、波形还在面板里跑，这一帧被推迟（等波形落地再推最新帧）。 */
static bool s_push_deferred = false;

static void refresh(uint8_t *fb, ui_t *ui)
{
    /* D447 协作式局刷：0xFF 波形约 487ms 跑在面板里，这段不再让主循环干等。
       波形没落地就只刷下屏（按键 → 候选/光标即时可见）然后返回，主循环照常吃
       按键；落地后由主循环补推最新帧。这样"按一下没反应、再按一下跳两格"就不
       再出现——中间那次按键会被合并进同一帧。 */
    if (epd_partial_pending()) {
        if (epd_partial_busy(g_display.be.ctx)) {
            oled_view_update(ui);
            s_push_deferred = true;
            return;
        }
        epd_partial_win_end((epd_t *)g_display.be.ctx);
    }
    /* D506 快艇骰子：上屏是静态计分表。只有模块置了 dirty（掷骰 / 记分 / 移动光标）
       才渲染+推帧；1-5 锁定这类只改下屏的键直接跳过 EPD —— 否则每按一下都吃一次
       约 490ms 的局刷波形，手感就是"按了没反应"。 */
    if (ui->page == UI_PAGE_YZ && s_prev_page == UI_PAGE_YZ && !yz_take_epd_dirty()) {
        oled_view_update(ui);
        return;
    }
    /* D508 扫雷：方向键只动下屏放大镜，翻格/插旗才刷上屏，同一个道理。 */
    if (ui->page == UI_PAGE_MS && s_prev_page == UI_PAGE_MS && !ms_take_epd_dirty()) {
        oled_view_update(ui);
        return;
    }
    int64_t t_r = esp_timer_get_time();
    render_page(fb, ui);
    s_prof_render_us = (uint32_t)(esp_timer_get_time() - t_r);

    bool typing = (ui->page == UI_PAGE_WRITE);
    /* #81-A 会话态：拼音/候选只在 OLED 快屏刷新，正文未变，跳过墨水屏推帧，
       避免候选被墨水屏整帧波形（约数百 ms）拖住；选词上屏后会话结束，下一帧再推正文。
       [D574] 但"联想态"必须算正文已变：选完词后 active 仍为真、只是 assoc 置位，
       原来这条会把刚上屏的词一起挡在屏外——现场就是"选了词上屏不变，再按一次才推上去"，
       空格选词和数字选词都是同一个原因。 */
    bool ime_busy = typing && ui->ime.active && !ui->ime.assoc;

    // #123 脏行探测：逐行 CRC16 比对上一帧，记录变化行 [dirty0,dirty1]（档位1 仅日志，推屏仍全屏）。
    // 会话态正文未变、本来就跳过墨水屏推帧，跳过整屏 CRC 扫描（省 ~12ms/帧）；基准哈希保留到下一非会话帧再比对。
    const int row_bytes = g_display.m.width / 8;
    int dirty0 = -1, dirty1 = -1;
    /* 本帧指纹先算到本地：只有真推屏才提交为基准（#412 延后推屏靠这一点攒批）。 */
    static uint16_t s_hrow[EPD_HEIGHT];
    bool scanned = false;
    if (!ime_busy) {
        for (int y = 0; y < EPD_HEIGHT; y++) {
            s_hrow[y] = row_crc16(fb + y * row_bytes, row_bytes);
            if (s_has_prev && s_hrow[y] != s_prev_hash[y]) {
                if (dirty0 < 0) dirty0 = y;
                dirty1 = y;
            }
        }
        scanned = true;
    }

    // 由脏行区间推导保守窗口：上下扩 DIRTY_PAD_ROWS 行、裁剪到屏内；过宽退全屏。
    int win0 = -1, win1 = -1;
    if (dirty0 >= 0) {
        win0 = dirty0 - DIRTY_PAD_ROWS;
        win1 = dirty1 + DIRTY_PAD_ROWS;
        if (win0 < 0) win0 = 0;
        if (win1 > EPD_HEIGHT - 1) win1 = EPD_HEIGHT - 1;
        if (win1 - win0 + 1 >= DIRTY_FULL_ROWS) { win0 = -1; win1 = -1; }
    }
    if (dirty0 < 0) {
        ESP_LOGD(TAG, "dirty: none, win [-1,-1]");
    } else {
        ESP_LOGD(TAG, "dirty rows [%d,%d] win [%d,%d]", dirty0, dirty1, win0, win1);
    }

    /* #81-A 副屏先刷：候选/拼音即时上快屏，不等墨水屏波形。 */
    int64_t t_o = esp_timer_get_time();
    oled_view_update(ui);
    s_prof_oled_us = (uint32_t)(esp_timer_get_time() - t_o);

    /* D437：U 盘模式下 SD 卡和墨水屏共用 SPI3。主机读卡的请求和 EPD 推屏撞在
       一条总线上：实测主机 READ(10) 报 0x107 超时（Windows 就把卷撤掉，盘符一闪
       就没），反过来 EPD 也可能在 SD 长期占用时挂住、屏停在"正在断开"不再动。
       U 盘页是静态的，进页面推一帧说明状态就够，之后把 SPI3 完整让给 SD。 */
    if (usb_msc_active()) {
        if (s_usb_fb_pushed) return;
        s_usb_fb_pushed = true;
    }

    /* 会话态且正文无脏行（纯移动高亮/翻页/改拼音）才跳过墨水屏；
       选词上字后正文已变（dirty0>=0）必须推帧，否则新字留在帧缓冲不上屏。 */
    if (ime_busy && dirty0 < 0) {
        return;
    }

    /* 脏行跨度统计：原本用于把满屏重绘拉回 GC 大擦洗；方案 A 后满屏变化也走 OTP 局刷，
       dirty_rows/full_rows 仅留日志与窗口退化参考，不再触发大擦洗。残影由债务计数兜底。 */
    int dirty_rows = (dirty0 >= 0) ? (dirty1 - dirty0 + 1) : 0;
    bool page_changed = (s_prev_page != ui->page);
    /* #202-C2 彻底版：跨页一律走 OTP 全屏局刷（提示页同款，快、少闪），不再因脏行铺满
       拉回 GC 全刷；仅同页内整屏重绘 / 残影计数到上限才回 GC 全刷消影。
       #202-BUILD40：脏行跨度全刷判定只用于写作页正文。界面页焦点上下移动时，高亮条回绕会
       旧条在底、新条在顶，行号跨度横跨整屏（中间列表文字并未变），被误判成整屏重绘、
       触发 1.86s 全刷黑闪；界面导航改由局刷次数上限兜底消影。
       #202-BUILD41：模态弹窗（保存确认窗/删除确认/条目小菜单/导出方式弹窗）覆盖期间同样
       不按跨度全刷——大块黑底白字叠在下层页面上，跨度横跨整屏会误触全刷黑闪；弹窗按界面
       局刷逻辑走，残影由计数兜底。 */
    bool modal_open = ui->write_confirm_open || ui->lib_menu_open ||
                      ui->lib_confirm >= 0 || ui->exp_menu_open ||
                      ui->bt_confirm >= 0 || ui->uw_confirm >= 0;
    /* 弹窗刚关闭：遮罩/框线从下层页面褪去，正文整段恢复，脏行横跨弹窗高度会被误判成
       整屏重绘而拉回 GC 全刷黑闪；这一帧豁免 full_rows 判定，交由下方 modal_transition
       走 OTP 全屏局刷即可。 */
    bool modal_closing = !modal_open && s_prev_modal_open;
    bool full_rows = typing && !modal_open && !modal_closing && dirty_rows >= DIRTY_FULL_ROWS;
    (void)full_rows;   /* 仅留作脏区跨度参考：方案 A 后满屏变化不再拉 GC 全刷 */
    /* 方案 A（2026-11-25，D85）：满屏变化（滚动一行 / 翻页 / 整屏重绘）不再拉 GC 大擦洗，
       统一落到下方 OTP 局刷分支；残影由债务计数兜底。
       #403：不再在这里判 need_base —— 债务到阈值只置 pending，由主循环在用户停手时执行。 */
    bool modal_transition = (modal_open != s_prev_modal_open);
    /* 本帧实际要刷的面积（单位：满屏）：窗口局刷按行折算，整屏 OTP 记 1.0。
       债务只在这里记账，跨页 / 弹窗一律不清零（这正是旧实现的缺陷）。 */
    float debt;
    /* #416 债务单价：快刷档的 8 屏预算只该由快刷波形消费。OTP 全序列波形（跨页 /
       弹窗 / 界面导航 / 默认档打字）每次都是完整黑→白往返，DC 偏置远小于裸快刷差分，
       按 1/16 屏计价；否则进几趟设置页就把 8 屏预算吃光，回写作页打几个字就莫名全刷。 */
    const bool fast_ui = (ui->refresh_fast != 0);
    const float otp_unit = fast_ui ? (1.0f / 16.0f) : 1.0f;
    int   area_rows = (win0 < 0 || !typing) ? EPD_HEIGHT : (win1 - win0 + 1);
    /* #225 手动 GC 全刷：最高优先级，无视页面/债务，走原厂黑白长刷(0xF7)清墨。
       触发源：双 Shift 同按 / 外接两键同按（key_btn）。 */
    if (ui->force_base) {
        ESP_LOGI(TAG, "FORCE_BASE manual GC full refresh");
        g_display.be.display_base(g_display.be.ctx, fb);
#if EPD_FAST_DIFF
        memcpy(s_fb_prev, fb, EPD_FB_BYTES);   // 全刷后软件差分基准重新对齐屏上帧
#endif
        s_gc_debt = 0.0f;
        s_gc_due  = false;
        debt = 0.0f;
        ui->force_base = false;
    } else if (page_changed) {
        ESP_LOGI(TAG, "page-change OTP partial refresh ui#%d", ui->page);
        be_partial_otp(g_display.be.ctx, fb);
#if EPD_FAST_DIFF
        memcpy(s_fb_prev, fb, EPD_FB_BYTES);   // 局刷后差分基准对齐屏上帧
#endif
        debt = otp_unit;
    } else if (modal_transition) {
        /* 弹窗刚弹出/刚关闭：大块黑底白字叠换下层页面，裸快刷偏科擦不净，走 OTP 全屏
           局刷（0xFF，无全屏往复黑闪）；弹窗内选项高亮移动仍走下方快刷。 */
        ESP_LOGI(TAG, "modal open/close OTP partial refresh ui#%d", ui->page);
        be_partial_otp(g_display.be.ctx, fb);
#if EPD_FAST_DIFF
        memcpy(s_fb_prev, fb, EPD_FB_BYTES);
#endif
        debt = otp_unit;
    } else if (typing) {
        /* 正文与屏上完全一致（含改动被改回）：没有可推的东西，别再白刷一帧 690ms。 */
        if (dirty0 < 0) return;
        bool fast = (ui->refresh_fast != 0);
        /* #417 大范围变化禁止走快刷。
           快刷（drive12，13 帧）只做部分跃迁，适合少量像素翻转；换行滚动会让整屏
           内容平移一个行高，等于全屏像素都要翻转，快刷下每个像素都没走完跃迁、立
           不住，屏上立刻是一整块重影——这是快刷档最刺眼的问题，不是调参能救的。
           判据沿用脏行跨度 DIRTY_FULL_ROWS：窄窗口打字帧只有 26~28 行，远小于 96；
           滚动/首屏整屏重绘是整屏 272 行，界线很清楚。
           这类帧回 OTP 完整序列（690ms，不黑闪，一次写干净），代价是换行那一下慢
           一点，换来画面干净。 */
        const bool big_move = (dirty_rows >= DIRTY_FULL_ROWS);
#if EPD_FAST_DIFF
        if (fast && big_move) fast = false;
#endif
#if EPD_FAST_DIFF
        ESP_LOGD(TAG, "%s refresh type rows=%d%s",
                 fast ? "fast" : "partial(OTP)", area_rows,
                 (ui->refresh_fast && !fast && big_move) ? " big-move" : "");
#else
        ESP_LOGD(TAG, "partial refresh type rows=%d (OTP)", area_rows);
#endif
        be_fast(g_display.be.ctx, fb, fast);
#if EPD_FAST_DIFF
        /* OTP 局刷也动了屏，快刷差分基准要跟上，否则下次切快刷第一帧会整屏错位。 */
        if (!fast) memcpy(s_fb_prev, fb, EPD_FB_BYTES);
#endif
        if (fast) {
            /* #413/#414 快刷欠债：按面积记（8 屏自动还债上限 → 约 78 次打字局刷），
               同时累计"自上次极化平衡以来的快刷面积"，到门槛只挂 pending，
               等停手由主循环弹到下屏（不在打字中途打断）。 */
            debt = (float)area_rows / (float)EPD_HEIGHT;
            s_fast_debt += ((uint32_t)area_rows * 1000u) / (uint32_t)EPD_HEIGHT;
            if (s_fast_total < 0xFFFFFFFFu) s_fast_total++;
            if (++s_fast_since_flush >= FAST_DEBT_FLUSH_EVERY) {
                s_fast_since_flush = 0;
                settings_set_fast_debt(s_fast_debt);
                settings_set_fast_total(s_fast_total);
            }
            /* >= 而不是 ==：从 NVS 读回来的值可能已经越过阈值，等号会永远不响。 */
            if (s_fast_debt >= FAST_DEBT_NOTICE_MSCREENS &&
                s_fast_debt >= s_fast_notice_mark + FAST_DEBT_NOTICE_GAP_MS) {
                if (!s_fast_notice_pending) {
                    s_fast_notice_pending = true;
                    ESP_LOGW(TAG, "fast debt %lu/1000 screens, queue balance hint",
                             (unsigned long)s_fast_debt);
                }
            }
        } else {
            debt = otp_unit;   /* OTP 局刷是整屏面积波形，单价按档位 */
        }
    } else if (ui->page == UI_PAGE_BOOK && ui->book_mode == 1) {
        /* D359 阅读正文：仍是 OTP 局刷（清墨优于快刷短波形），但每 10 页排一次 GC。 */
        ESP_LOGI(TAG, "partial refresh book page (OTP)");
        g_display.be.display_partial(g_display.be.ctx, fb, -1, -1);
        debt = otp_unit;
        if (++s_book_flips >= BOOK_GC_EVERY) {
            s_book_flips = 0;
            if (!s_gc_due) {
                s_gc_due = true;
                s_gc_due_tick = xTaskGetTickCount();
                ESP_LOGW(TAG, "book: %d flips, gc queued", BOOK_GC_EVERY);
            }
        }
    } else {
        /* 界面路：同页菜单/列表移动走 OTP 原厂局刷，清墨优于快刷短波形，减少交叉残影。 */
        ESP_LOGI(TAG, "partial refresh ui (OTP)");
        s_book_flips = 0;                /* 离开阅读正文就重记账 */
        g_display.be.display_partial(g_display.be.ctx, fb, -1, -1);
        debt = otp_unit;
    }

    /* 债务记账：只加不减，唯一归零点是真正跑过 0xF7 全刷。 */
    if (debt > 0.0f) {
        s_gc_debt += debt;
        /* #413/#416 快刷档债务上限 8 屏（≈78 次打字局刷）；默认档维持 150。
       阈值只跟档位走、不看当前页面：账只有一本，单价已按波形区分（见 otp_unit），
       再让阈值随"这一帧是不是打字帧"跳变，就会出现"在菜单里攒了 8 屏却等到回写作页
       才还"的滞后。 */
        float limit = fast_ui ? GC_DEBT_LIMIT_FAST : GC_DEBT_LIMIT_SCREENS;
        if (!s_gc_due && s_gc_debt >= limit) {
            s_gc_due = true;
            s_gc_due_tick = xTaskGetTickCount();
            ESP_LOGW(TAG, "gc due: debt=%.1f/%.0f screens, wait for pause", s_gc_debt,
                     (double)limit);
        }
    }
    /* 真推了这一帧：把本帧指纹提交为脏行基准（只推才算数，避免跳帧时基准超前）。
     */
    if (scanned) {
        memcpy(s_prev_hash, s_hrow, sizeof(s_hrow));
        s_has_prev = true;
    }
    s_prev_page = ui->page;
    s_prev_modal_open = modal_open;
}

/* ── #413 极化平衡洗屏 ─────────────────────────────────────────────────────
 * 洗屏要阻塞 1 分钟量级（30 轮 × 黑白两帧），跑在 UI 之外：主循环看到
 * ui->wash_request 就先处理它；期间只有 Esc 有意义（其余按键连积压一起丢掉，
 * 免得洗完后一堆字母涌进正文）。OLED 用 dict_notice 显示"平衡中/完成"。
 *
 * 中断语义：Esc 只停止"继续加轮"，收尾的 OTP 全刷照做——面板必须落回白 + 原厂电压，
 * 否则会停在半程波形的状态上。 */
static bool wash_cancel_poll(void)
{
    kb_event_t e;
    bool cancel = false;
    /* 顺手把洗屏期间的所有按键吃掉（含 Esc），不让它们进输入法。 */
    while (hid_kb_get_event(&e, 0)) {
        if (e.action == KB_ACT_ESC || e.action == KB_ACT_BACKSPACE) cancel = true;
    }
    if (cancel) ESP_LOGI(TAG, "wash cancel requested");
    return cancel;
}

/* #422 洗屏门槛：只看电量，要求 ≥90%。药量本身耗电不到 1%，风险在低电时电池内阻
   升高、大电流驱动把电压拉塌导致复位（面板会停在半程波形上）。不再要求接入供电——
   纯充电头/充电宝枚举不到 USB 主机，那个判据在现场太容易误拒。 */
#define WASH_SOC_MIN  90

static void run_wash(uint8_t *fb, ui_t *ui)
{
    int rounds = ui->wash_request;
    ui->wash_request = 0;
    if (rounds <= 0) return;

#if EPD_FAST_DIFF
    if (!s_fb_prev) {
        ESP_LOGW(TAG, "wash skipped: no fb_prev");
        return;
    }
    /* #422 开跑前过门槛：电量 ≥90% 才继续，不看是否插电。
       拒绝时不动欠债账，只在下屏报原因。 */
    battery_poll();
    const battery_state_t *bat = battery_get_state();
    int soc = (bat && bat->valid) ? bat->soc : -1;
    if (soc >= 0 && soc < WASH_SOC_MIN) {
        ESP_LOGW(TAG, "wash refused: soc=%d%% < %d%%", soc, WASH_SOC_MIN);
        snprintf(ui->dict_notice, sizeof(ui->dict_notice), "%s",
                 i18n_str(I18N_WASH_LOW_BATT));
        ui->dict_notice_tick = xTaskGetTickCount();
        oled_view_update(ui);
        return;
    }
    epd_coop_settle(g_display.be.ctx);   /* D447：洗屏独占面板，先把在跑的波形收尾 */
    ui->wash_running = true;
    snprintf(ui->dict_notice, sizeof(ui->dict_notice), "%s",
             i18n_str(I18N_WASH_RUNNING));
    ui->dict_notice_tick = xTaskGetTickCount();
    ESP_LOGI(TAG, "wash start rounds=%d debt=%lu", rounds, (unsigned long)s_fast_debt);

    int done = epd_wash((epd_t *)g_display.be.ctx, fb, s_fb_prev, rounds, wash_cancel_poll);

    /* #421 欠债按实际完成份额清偿。epd_wash 的收尾无条件做一次 0xF7 全刷（屏与参考帧
       回白、电压回原厂），所以 GC 那本账可以清零；但快刷债务是靠黑白往返一笔笔还掉的，
       只做了 3/30 就 Esc 走人时不能记成干净账——那段偏置会永久漏掉，下次提示要再等
       3000 屏。中断时按 done/rounds 比例扣减，剩下的留给下次。 */
    s_gc_debt = 0.0f;
    s_gc_due  = false;
    if (done >= rounds) {
        s_fast_debt = 0;
        s_fast_notice_mark = 0;
        s_fast_notice_pending = false;
    } else {
        uint32_t keep = (uint32_t)((uint64_t)s_fast_debt * (uint32_t)(rounds - done) /
                                   (uint32_t)rounds);
        s_fast_debt = keep;
        /* 滞回基准跟着剩余欠债走：刚洗过一部分，不该立刻又弹"建议平衡"。 */
        s_fast_notice_mark = keep;
        s_fast_notice_pending = false;
        ESP_LOGW(TAG, "wash partial done=%d/%d, debt kept=%lu/1000 screens",
                 done, rounds, (unsigned long)keep);
    }
    s_fast_since_flush = 0;
    settings_set_fast_debt(s_fast_debt);
    settings_set_fast_total(s_fast_total);

    ui->wash_running = false;
    snprintf(ui->dict_notice, sizeof(ui->dict_notice), "%s", i18n_str(I18N_WASH_DONE));
    ui->dict_notice_tick = xTaskGetTickCount();
    ESP_LOGI(TAG, "wash end done=%d/%d", done, rounds);

    /* 屏上已被洗成白、屏内基线也重建过，当前页面必须重新画一帧（走全刷分支对齐）。 */
    ui->force_base = true;
    refresh(fb, ui);
#else
    (void)fb;
    ESP_LOGW(TAG, "wash unavailable: built without fast path");
#endif
}

/* #271 待机：IDLE_TIMEOUT_MS 无操作（或两键长同按）进屏保——墨水屏正中画 retrofolio、
   关 OLED 显示、挂起 Wi-Fi；MCU 仍轻量轮询，任意键唤醒。唤醒那一下不交给状态机，避免误触打字。 */
#define IDLE_TIMEOUT_MS  600000  /* 默认 10 分钟；D361 起实际值取 ui.idle_min（0 = 永不） */
static bool s_sleeping = false;
static TickType_t s_last_active = 0;
/* D375：唤醒后给蓝牙一个"独占窗口"——WiFi/热点延后 1.2s 再起，
   否则 WiFi 扫信道 + 关联会把 BLE 回连和"键盘已连接"提示一起拖慢。0 = 无待办。 */
static TickType_t s_wifi_resume_at = 0;

/* D376：待机浅睡统计（只用于唤醒后打一行日志，确认真的睡下去、省了多少） */
static uint32_t  s_ls_sleep_ms = 0;
static int64_t   s_ls_enter_us = 0;
static bool      s_ls_settle = false;   /* D377：本次待机还没等过 EPD 波形收尾 */
static int       s_ls_vbase_mv = 0;     /* [D465] 进待机时的电压基线（0=未取） */
static int       s_ls_vhit = 0;         /* [D465] 连续高于基线 120mV 的命中次数 */
static bool      s_panel_asleep = false; /* D378：待机里已把墨水屏送进 deep sleep，唤醒须 reinit */

/* D359：当前生效的待机超时（毫秒）；ui.idle_min = 0 返回 0 表示不待机。 */
static uint32_t idle_timeout_ms(const ui_t *ui)
{
    if (!ui) return IDLE_TIMEOUT_MS;
    if (ui->idle_min <= 0) return 0;
    return (uint32_t)ui->idle_min * 60000u;
}

/* 债务到期后按阶梯等待用户停手再刷：2s 停顿 → 60s 后放宽到 1s → 180s 后放宽到 400ms。
   返回 true 表示本帧真的跑了 GC 全刷。 */
static bool gc_try_run_due(uint8_t *fb)
{
    if (!s_gc_due) return false;

    TickType_t now = xTaskGetTickCount();
    uint32_t due_ms  = (uint32_t)(now - s_gc_due_tick) * portTICK_PERIOD_MS;
    uint32_t idle_ms = (uint32_t)(now - s_last_active) * portTICK_PERIOD_MS;

    uint32_t need_ms;
    int stage;
    if (due_ms >= GC_STAGE3_AFTER_MS)      { need_ms = GC_STAGE3_IDLE_MS; stage = 3; }
    else if (due_ms >= GC_STAGE2_AFTER_MS) { need_ms = GC_STAGE2_IDLE_MS; stage = 2; }
    else                                   { need_ms = GC_STAGE1_IDLE_MS; stage = 1; }
    if (idle_ms < need_ms) return false;

    int64_t t0 = esp_timer_get_time();
    g_display.be.display_base(g_display.be.ctx, fb);   // 帧缓冲就是当前画面，直接整屏长刷
#if EPD_FAST_DIFF
    memcpy(s_fb_prev, fb, EPD_FB_BYTES);
#endif
    int64_t cost_ms = (esp_timer_get_time() - t0) / 1000;
    /* GC 全刷把当前帧整屏推上去了，顺手把攒批的改动一并兑现并重对基准。 */
    epd_baseline_commit(fb);
    ESP_LOGW(TAG, "gc run stage=%d due=%ums idle=%ums cost=%lldms debt=%.1f",
             stage, (unsigned)due_ms, (unsigned)idle_ms, (long long)cost_ms, (double)s_gc_debt);
    s_gc_debt = 0.0f;
    s_gc_due  = false;
    return true;
}

static void enter_standby(uint8_t *fb, ui_t *ui)
{
    /* 正在录音/识别则先收尾；后台回填任务自然结束，唤醒后再刷新上屏。 */
    if (voice_session_busy()) voice_session_stop();

    /* [D493] 待机前收掉首页小恐龙跑酷：回到时钟漫步态，唤醒后不会停在"打到一半"。 */
    oled_game_exit();

    /* #408 待机前强制存盘：写作页还有内容就先落盘再进屏保，避免放着待机后断电丢整篇。 */
    if (ui != NULL && ui->page == UI_PAGE_WRITE) {
        if (ui_write_autosave_force(ui)) ESP_LOGI(TAG, "standby: draft saved");
    }

    /* D241 锁屏内容按设置分派（1 综合 / 2 只待办 / 3 只天气 / 4 壁纸 / 0 默认 logo）。
       用户口径：不再「有待办就自动上待办锁屏」，一律手动设定。 */
    const int lm = (ui != NULL) ? ui->lockmode : 0;
    if (lm == 4) {
        /* 壁纸：SD 卡 /wallpapers 里的 1bit PNG 满屏铺开；解不出来就退回默认 logo */
        int wi = settings_get_wp_index();
        if (wp_render(fb, wi)) {
            ESP_LOGI(TAG, "standby: wallpaper #%d", wi);
        } else {
            render_splash(fb);
            ESP_LOGW(TAG, "standby: wallpaper #%d failed, splash instead", wi);
        }
    } else if (lm >= 1 && lm <= 3) {
        render_todo_lock(fb, lm);
        ESP_LOGI(TAG, "standby: lock mode %d (pending %d)", lm, todo_pending());
    } else {
        render_splash(fb);
        ESP_LOGI(TAG, "standby: splash");
    }
    /* 基底全刷把屏保干净推上墨水屏，避免旧页面残影叠在字模下。 */
    g_display.be.display_base(g_display.be.ctx, fb);
    /* D335 锁屏改走写作页同款自定义波形快刷（取代 D334 的 OTP 局刷补刀）。
       D334 的 0xFF 全屏局刷实测无效；随后 9 项诊断卡实拍取证推翻"笔画太细"假设——
       GC(0xF7) 之后连 22px 粗体 "retrofolio" 和 2px 横线都只到 ~50% 灰，只有成片
       大块墨能到纯黑，说明 OTP 波形对本帧的驱动力整体不足，跟图里笔画多细无关。
       写作页日常走 epd_display_fast（自定义 LUT、±17V 轨），字形一直锐利纯黑，
       所以锁屏也走同一条路：OLD plane 填全白，帧内每个黑像素都是 白→黑 跃迁，
       全部按快刷波形重打一遍。代价 ~110ms + 一次 26.9KB 全推。 */
#if EPD_FAST_DIFF
    if (!s_lock_white)
        s_lock_white = (uint8_t *)heap_caps_aligned_alloc(4, EPD_FB_BYTES, MALLOC_CAP_SPIRAM);
    if (s_lock_white) {
        memset(s_lock_white, 0xFF, EPD_FB_BYTES);
        esp_err_t lbe = epd_display_fast((epd_t *)g_display.be.ctx, fb, s_lock_white);
        ESP_LOGW(TAG, "standby: lock boost (fast LUT) -> %d", (int)lbe);
    } else {
        ESP_LOGE(TAG, "standby: lock_white alloc failed, fallback otp");
        be_partial_otp(g_display.be.ctx, fb);
    }
    memcpy(s_fb_prev, fb, EPD_FB_BYTES);
#else
    be_partial_otp(g_display.be.ctx, fb);
#endif
    s_gc_debt = 0.0f;   // 屏保已经是整屏长刷，残影债务一并清零
    s_gc_due  = false;
    /* #413 快刷欠债落盘：待机是天然的"停机点"，顺手把 RAM 计数写回 NVS。 */
    settings_set_fast_debt(s_fast_debt);
    settings_set_fast_total(s_fast_total);
    s_fast_since_flush = 0;
    epd_baseline_commit(fb);   // 屏保整屏上屏：脏行基准重对，积压改动作废

    /* D378：屏保落定后把面板自己送进 deep sleep——待机省电真正的大头。
       之前只有 esp_light_sleep 关数字域：面板由常开 LDO 供电、控制器仍在扫描，
       而数字域一关它的复位/片选浮空，屏上内容反而褪灰（D377 现象）。
       主动 epd_sleep 后升压关断，面板电流降到 µA 级，画面靠墨水双稳态保持；
       唤醒时 epd_reinit 重新复位 + 重发 init，再整屏全刷重建基线。 */
    /* [D455] 走 settle 版深睡：上面回退分支（EPD_FAST_DIFF=0 或 s_lock_white 分配失败）
       调的是非阻塞 be_partial_otp，0xFF 波形还在面板里跑，裸 epd_sleep 只发 0x10/0x01
       会把它腰斩，而且 s_part_on 收不干净。be_sleep = epd_coop_settle + epd_sleep。 */
    be_sleep(g_display.be.ctx);
    s_panel_asleep = true;

    /* D379：先推一帧黑再熄屏，GDDRAM 里不留装饰帧，唤醒开屏时不会闪出旧画面。 */
    oled_view_blank();
    oled_view_set_suspended(true);
    oled1322_display_off(&oled);
    wifi_sta_suspend();
    /* D375：待机连蓝牙一起关。键盘放着不用自己会睡，被动扫描既不省电也扫不到人，
       等到点亮屏幕（leave_standby）再打开，赶在键盘醒来的那几秒把它抓住。 */
    ble_kb_radio_off(true);
    s_wifi_resume_at = 0;   /* 若唤醒后 1.2s 内又回待机，别留着残余的 WiFi 恢复 */
    s_ls_sleep_ms = 0;
    s_ls_enter_us = esp_timer_get_time();
    s_ls_settle = true;
    s_ls_vbase_mv = 0;   /* [D465] 充电判据基线重新取 */
    s_ls_vhit = 0;
    s_sleeping = true;
    /* D545：进待机时留一条带电压的账。待机期间每 10s 的 battery_poll 只在 SOC
       变化 ≥2 度时打日志，中间过程可能全被吃掉；这条给续航实测一个确定的起点。 */
    battery_poll();
    {
        const battery_state_t *bs = battery_get_state();
        ESP_LOGI(TAG, "enter standby: splash, oled off, wifi+ble suspended (vbat=%dmV soc=%d%%)",
                 bs ? bs->voltage_mv : -1, bs ? bs->soc : -1);
        /* D562：这一对电压记进 RTC 保留内存——待机整夜 WiFi 是停的，唤醒后按需
           模式也不自动连，靠日志捎带在"没人联网"时根本读不到；落这里之后
           什么时候联网、什么时候读 /bat 都行，中途 OTA 软重启也不丢。 */
        battery_mark_standby_in();
    }
}

static void leave_standby(uint8_t *fb, ui_t *ui)
{
    s_sleeping = false;
    s_last_active = xTaskGetTickCount();

    /* D545：唤醒第一刻先采一次电——此时 WiFi 还没起（延后 1.2s）、BLE 也还没
       放出来，读数是不带射频负载的静置电压，跟 enter 那条相减就是真实压降。
       必须放在 ble_kb_radio_off(false) 之前，否则扫描电流会把读数拉低。 */
    battery_poll();
    {
        const battery_state_t *bw = battery_get_state();
        if (bw && bw->valid)
            ESP_LOGI(TAG, "batt edge: vbat=%dmV soc=%d%% (wake)", bw->voltage_mv, bw->soc);
    }
    /* D562：终点也落 RTC。此刻 WiFi/BLE 都还没放出来，是不带射频负载的静置电压，
       与 enter 那一对相减就是这一夜的真实压降。 */
    battery_mark_standby_out();
    /* D378：面板在待机里被 epd_sleep 关过升压，唤醒必须先复位重建，
       否则后续所有刷新都是"对着睡着的面板发命令"，只会一路灰下去。 */
    if (s_panel_asleep) {
        s_panel_asleep = false;
        int64_t t0 = esp_timer_get_time();
        esp_err_t re = epd_reinit((const epd_t *)g_display.be.ctx);
        ESP_LOGW(TAG, "epd reinit after standby -> %d (%lldms)", (int)re,
                 (long long)((esp_timer_get_time() - t0) / 1000));
    }
    /* D376：报一行浅睡账——本次待机到底睡了多少毫秒 / 总共过了多少毫秒。
       睡不下去（被控制器电源锁挡住）时这块会是 0，一眼能看出来。 */
    if (s_ls_enter_us > 0) {
        int64_t wall = (esp_timer_get_time() - s_ls_enter_us) / 1000;
        int pct = (wall > 0) ? (int)((int64_t)s_ls_sleep_ms * 100 / wall) : 0;
        ESP_LOGI(TAG, "standby sleep: %lums / %lldms (%d%%)",
                 (unsigned long)s_ls_sleep_ms, (long long)wall, pct);
        diag_crumb("ls %lu/%lu", (unsigned long)(s_ls_sleep_ms / 1000), (unsigned long)(wall / 1000));
        s_ls_enter_us = 0;
    }
    /* D375：唤醒先把蓝牙放出来（高占空比扫 20s 抓键盘广播），WiFi/热点延后 1.2s，
       两者不再抢射频；"键盘已连接"反馈在 BLE 连上那一刻立刻弹出。 */
    ble_kb_radio_off(false);
    oled1322_display_on(&oled);
    oled_view_set_suspended(false);
    s_wifi_resume_at = xTaskGetTickCount() + pdMS_TO_TICKS(1200);
    /* 唤醒首帧强制基底全刷：屏保整屏与原页面差异大，避免局刷把字模残影叠回正文。 */
    ui->force_base = true;
    ESP_LOGI(TAG, "wake from standby (ble first, wifi +1.2s)");
    refresh(fb, ui);
    /* [D424] 首帧全刷要 1.9s，这期间按下的键会排在队列里，刷完一次性回放——
       用户看到的是"按一下没动，再按一下图标跳两格"。刷完把唤醒窗口里积压的
       按键丢掉：屏幕刚亮，这些键本来也没给过任何视觉反馈，丢掉比回放更符合直觉。 */
    {
        kb_event_t junk;
        int dropped = 0;
        while (xQueueReceive(hid_kb_event_queue(), &junk, 0) == pdTRUE) dropped++;
        if (dropped) ESP_LOGI(TAG, "wake: dropped %d queued key(s)", dropped);
    }
}

/* D375：唤醒后延时的射频恢复（主循环里跑，不阻塞亮屏与蓝牙回连）。 */
static void wifi_resume_poll(TickType_t now)
{
    if (s_wifi_resume_at == 0) return;
    if ((int32_t)(now - s_wifi_resume_at) < 0) return;
    s_wifi_resume_at = 0;
    wifi_sta_resume();
    /* #342 待机射频已停，唤醒后重新下发 SoftAP 配置恢复热点广播（httpd 句柄保留）。 */
    wifi_ap_restore();
    /* [D438] 天气不再在唤醒这里硬拉：按需模式下 STA 可能还没连，
       等真拿到 IP 时由主循环的"IP 上升沿"补一次（自带 1 小时新鲜度判定）。 */
    ESP_LOGI(TAG, "wifi resumed after wake");
}

/* D377：浅睡期间把墨水屏的电源/信号脚"钉住"。
   esp_light_sleep 会关掉数字域，GPIO 若不加 hold，PWR(6)/RST(8)/CS/DC 会浮空——
   面板等于被随手断电，屏上内容当场褪成灰，醒来再刷也因为面板内部 RAM/电压全丢而刷不回来。
   hold 只锁输出脚；BUSY(7) 是输入，不锁。 */
static void standby_epd_hold(bool on)
{
    static const gpio_num_t pins[] = {
        (gpio_num_t)EPD_PIN_PWR, (gpio_num_t)EPD_PIN_RST, (gpio_num_t)EPD_PIN_CS,
        (gpio_num_t)EPD_PIN_DC,  (gpio_num_t)EPD_PIN_SCK, (gpio_num_t)EPD_PIN_MOSI,
        /* OLED 的复位/片选也钉住：浮空误复位会让 display_on 之后画面停在旧帧 */
        (gpio_num_t)OLED_PIN_RST, (gpio_num_t)OLED_PIN_CS, (gpio_num_t)OLED_PIN_DC,
    };
    if (on) gpio_deep_sleep_hold_en();
    for (size_t i = 0; i < sizeof(pins) / sizeof(pins[0]); i++) {
        if (on) gpio_hold_en(pins[i]);
        else    gpio_hold_dis(pins[i]);
    }
    if (!on) gpio_deep_sleep_hold_dis();
}

/* D376：待机浅睡。只在电池供电时进（插着 USB 不睡，保住 USB-Serial 日志与烧录口）；
   板载确认键/下一键按到低电平立刻醒来，10s 定时唤醒兜底（刷电量、查是否插上充电）。
   [D464] 原来定时 500ms、且醒来什么也没查（待机时 oled_decor_task 直接 continue，
   不调 battery_poll，那句 bat->charging 读的是上一次的旧值）。现在改成：
   每次进睡之前先采一次电，插上 USB 就直接返回 true 让主循环退待机；
   定时拉到 10s，待机唤醒开销按数量级往下掉。 */
static bool standby_light_sleep(void)
{
    battery_poll();
    const battery_state_t *bat = battery_get_state();
    if (bat && bat->charging) {
        ESP_LOGI(TAG, "standby: charger plugged, leave standby");
        return true;
    }
    /* [D465] 板上 HX6610S 的 CHRG/STDBY 没引到主控（BAT_CHRG_PIN=-1），
       固件只能靠 USJ 收到主机 SOF 判"接了电脑"——插充电器/充电宝根本不枚举，
       所以"插电自动亮屏"用原判据永远不触发。这里补一条电压抬升兜底：
       以进待机时的电压为基线，比基线高 ≥120mV 且连续两次（≈20s）命中才认。
       代价是误判时待机会自己亮一次；阈值取得偏保守，宁可慢一点。 */
    if (bat && bat->valid) {
        if (s_ls_vbase_mv == 0) {
            s_ls_vbase_mv = bat->voltage_mv;
        } else {
            int d = bat->voltage_mv - s_ls_vbase_mv;
            if (d >= 120) {
                if (++s_ls_vhit >= 2) {
                    ESP_LOGI(TAG, "standby: vbat +%dmV (base %d), assume charger, leave standby",
                             d, s_ls_vbase_mv);
                    return true;
                }
            } else {
                s_ls_vhit = 0;
            }
        }
    }
    /* D377：进睡第一拍先等 400ms——待机屏保最后那一下是 ±17V 快刷，
       波形刚收尾就断数字域，像素会立不住（整屏发灰）。 */
    if (s_ls_settle) {
        s_ls_settle = false;
        vTaskDelay(pdMS_TO_TICKS(600));
    }
    standby_epd_hold(true);
    int64_t t0 = esp_timer_get_time();
    esp_sleep_enable_timer_wakeup(10ULL * 1000 * 1000);
    gpio_wakeup_enable((gpio_num_t)KEY_CONFIRM_PIN, GPIO_INTR_LOW_LEVEL);
    gpio_wakeup_enable((gpio_num_t)KEY_NEXT_PIN, GPIO_INTR_LOW_LEVEL);
    esp_sleep_enable_gpio_wakeup();
    esp_light_sleep_start();
    /* 先撤唤醒源：按键还按着时留着会立刻再触发一轮 */
    gpio_wakeup_disable((gpio_num_t)KEY_CONFIRM_PIN);
    gpio_wakeup_disable((gpio_num_t)KEY_NEXT_PIN);
    int64_t t1 = esp_timer_get_time();
    if (t1 > t0) s_ls_sleep_ms += (uint32_t)((t1 - t0) / 1000);
    standby_epd_hold(false);
    /* 被按键叫醒：给 key_btn 一点时间去完抖入队，别马上又睡回去 */
    if (gpio_get_level((gpio_num_t)KEY_CONFIRM_PIN) == 0 ||
        gpio_get_level((gpio_num_t)KEY_NEXT_PIN) == 0) {
        vTaskDelay(pdMS_TO_TICKS(60));
    }
    return false;
}

/* 装饰独立任务：绑 CPU1，50ms 节拍轮询；过渡动画优先推进，非写作页按 500ms 节拍
   推进恐龙/时钟。与主循环按键/墨水屏刷新并行，fb/SPI 互斥由 oled_view 层锁保护。

   D207：下屏屏保（ssaver_focus 1..N）是连续动效，原来跟恐龙共用 500ms 一步 →
   实际 2fps，肉眼看就是卡。屏保激活时改成 25ms 一步（40fps 目标），并把电池采样
   从「每帧」改成「每 20 帧」（≈500ms，口径不变），顺带跳过没人看的恐龙 tick。
   每 40 帧打一条平均帧耗时，用来判断 25ms 预算够不够。 */
static void oled_decor_task(void *arg)
{
    const ui_t *ui = (const ui_t *)arg;
    int decor_div = 0;
    int batt_div = 0;
    int fx_n = 0;
    int64_t fx_us = 0;
    int sleep_div = 0;
    TickType_t last = xTaskGetTickCount();
    static int ink_over_fr = -1;   /* D531 王朝覆灭：上一帧帧号，变了才推屏 */
    static int adv_over_fr = -1;   /* D531 巨洞结算：同上，30fps 4.0s 循环 */
    for (;;) {
        const bool fx = (ui->ssaver_focus > 0 && ui->ssaver_focus < OLED_FX_COUNT);
        /* [D492] 首页小恐龙跑酷：装饰任务要按 50fps 走，否则 500ms 一帧就是幻灯片。 */
        const bool dino_play = (ui->page == UI_PAGE_HOME && ui->ssaver_focus == 0 &&
                                oled_game_active());
        /* [D464] 写作页不播屏保，下屏只有闪烁光标/声纹：屏保开着也不能把写作页
           拖到 100Hz（原来 fx 不看页面，选了屏保后写作页 oled_view_idle_poll 一直按
           10ms 刷）。写作页统一 50ms——声纹本来也是这一档。 */
        const bool fx_pace = (fx && ui->page != UI_PAGE_WRITE) ||
                             oled_view_settings_tree(ui->page);
        /* 绝对节拍：屏保 10ms（tick=100Hz 下一拍，约 100fps 上限，实测单帧 1.3~3.5ms
           够用），其它 50ms。vTaskDelayUntil 会自动扣掉本帧绘制耗时，绘制快不会白等、
           绘制慢也不会叠着跑。D380：从 20ms 提到 10ms——矩阵雨这类位移场景在 50fps
           下仍有台阶感，和亚行插值配合才真的顺。
           D376：待机时降到 500ms——这个任务每 50ms 醒一次会把浅睡切得太碎。 */
        vTaskDelayUntil(&last, pdMS_TO_TICKS(s_sleeping ? 500
                          : ((dino_play || ui->page == UI_PAGE_YZ || ui->page == UI_PAGE_MS ||
                              ui->page == UI_PAGE_GAMES ||
                              (ui->page == UI_PAGE_INK && ui->ink.state == 1))
                                ? 20 : (fx_pace ? 10 : 50))));

        /* D241：待机期间下屏要真的熄。display_off 由主循环发一次，碰上装饰任务
           正持 SPI 锁就会丢，屏幕停在最后一帧——用户看到的就是"OLED 没熄、画面卡住"。
           这里待机态每 2s 幂等补发一次关屏命令（成本一条 SPI 命令），绘制全部跳过。 */
        if (s_sleeping) {
            if (++sleep_div >= 40) {
                sleep_div = 0;
                oled1322_display_off(&oled);
            }
            continue;
        }
        sleep_div = 0;

        weather_flush_cache();   /* 天气任务栈在 PSRAM，NVS 落盘只能在主循环（内部栈）做 */
        oled_view_anim_poll();   /* 进写作页过渡：忙则推下一帧，空闲立即返回 */

        if (ui->page != UI_PAGE_WRITE) {
        /* D506 快艇骰子：骰子滚动按 20ms 推进，模块说不用重画就不推帧
           （下屏 8KB 全帧 + SPI 每次约 4ms，没必要空转）。 */
        if (ui->page == UI_PAGE_YZ) {
            const uint32_t yz_ms = (uint32_t)(esp_timer_get_time() / 1000);
            if (yz_tick(yz_ms)) {
                if (++batt_div >= 40) { batt_div = 0; battery_poll(); }
                oled_view_decor_frame(ui);
            }
            continue;
        }

        /* D508 扫雷：计时每秒变一次、方向键改放大镜，快帧只推下屏。 */
        if (ui->page == UI_PAGE_MS) {
            const uint32_t ms_ms = (uint32_t)(esp_timer_get_time() / 1000);
            if (ms_tick(ms_ms)) {
                if (++batt_div >= 40) { batt_div = 0; battery_poll(); }
                oled_view_decor_frame(ui);
            }
            continue;
        }

        /* D522 游戏二级页：下屏是暗夜篝火营地（30fps / 4.0s 循环），20ms 一问，
           帧号没变就不重画不推屏（8KB 全帧 SPI 只在该推的时候推）。 */
        if (ui->page == UI_PAGE_GAMES) {
            if (oled_view_games_tick()) {
                if (++batt_div >= 40) { batt_div = 0; battery_poll(); }
                oled_view_decor_frame(ui);
            }
            continue;
        }

        /* D531 巨洞冒险终局：下屏换成石刻结算牌匾（探险终了 / 迷失洞穴），
           30fps / 4.0s 循环，帧号变了才推屏。未结束时不拦，走常规装饰帧。 */
        if (ui->page == UI_PAGE_ADV && adv_over_active(ui->adv)) {
            const uint32_t ao_ms = (uint32_t)(esp_timer_get_time() / 1000);
            const int afr = adv_over_frame_from_ms(ao_ms);
            if (afr != adv_over_fr) {
                adv_over_fr = afr;
                if (++batt_div >= 40) { batt_div = 0; battery_poll(); }
                oled_view_decor_frame(ui);
            }
            continue;
        }
        adv_over_fr = -1;

        /* D531 王座（墨铁王朝）死亡态：下屏是「王朝覆灭」结算场景，同样帧号变了才推。 */
        if (ui->page == UI_PAGE_INK) {
            if (ui->ink.state == 1) {
                const uint32_t ik_ms = (uint32_t)(esp_timer_get_time() / 1000);
                const int fr = ink_over_frame_from_ms(ik_ms);
                if (fr != ink_over_fr) {
                    ink_over_fr = fr;
                    if (++batt_div >= 40) { batt_div = 0; battery_poll(); }
                    oled_view_decor_frame(ui);
                }
            } else {
                ink_over_fr = -1;
            }
            continue;
        }

            /* 上传进行中 / 屏保动效 50ms→25ms 一步；塔罗提示要呼吸，压到 100ms 保证灰度变化连贯；
           否则 500ms 一步装饰（#376）。 */
            int div = (fx || dino_play || upload_prog_active() || feedback_active()) ? 1 : 10;
            /* D377：反馈徽标（键盘已连接/保存/删除…）必须当拍就画。
               原来非写作页 500ms 才出一帧，键盘明明已经能移动图标了，
               徽标还要等一拍，看上去就是"提示比操作晚"。 */
            /* 应用页的单行提示是灰度呼吸：塔罗/待办/词典压到 100ms 一步。
               D348：书架页拿掉了常驻呼吸提示（正文态是静态状态，列表态走装饰帧），
               不再进这一档——否则下屏恐龙按 10 倍速跑。 */
            if ((ui->page == UI_PAGE_TAROT && ui->tarot_hint) ||
                ui->page == UI_PAGE_TODO || ui->page == UI_PAGE_DICT) div = 2;
            /* [D480] 下屏在画灰度呼吸提示的页面统一 100ms 一拍。这些页原来走
               500ms 装饰帧，而呼吸表是 2600ms/24 档 ≈ 108ms 一档——每帧要跳 4~5
               档，看着就是"跳闪"而不是呼吸。导出/文库/书架列表/天气关怀都走这套。 */
            const bool breathe_page =
                ui->page == UI_PAGE_EXPORT || ui->page == UI_PAGE_LIBRARY ||
                ui->page == UI_PAGE_WEATHER ||
                (ui->page == UI_PAGE_BOOK && ui->book_mode == 0 && !ui->book_find);
            if (breathe_page) div = 2;
            /* D383 对话页：信号柱和等待进度条要连续动，压到 50ms 一拍（20fps）。 */
            if (ui->page == UI_PAGE_GAME) div = 1;
            /* 墨铁王朝：纯静态卡面，不动 div，走默认 500ms 装饰帧。 */
            /* D229：待办页/写作页录音中要跑声纹，回到 50ms 一帧（和写作页同一档）。
               D230：只在会画声纹的页面提速——原来没限定页面，录音态一卡住，
               下屏恐龙和电量采样都跟着 10 倍速跑。 */
            if (ui->voice_recording &&
                (ui->page == UI_PAGE_WRITE || ui->page == UI_PAGE_TODO)) div = 1;
            if (++decor_div >= div) {
                decor_div = 0;
                /* [D480] 呼吸页 100ms 一拍，电量采样按 10 帧（≈1s）一次，别把
                   ADC/I2C 也跟着提 5 倍。 */
                if (++batt_div >= (fx ? 20 : ((breathe_page || dino_play) ? 10 : 1))) {
                    batt_div = 0;
                    battery_poll();
                }
                if (!fx && ui->page != UI_PAGE_INK) oled_game_tick(ui->page);
                int64_t t0 = esp_timer_get_time();
                oled_view_decor_frame(ui);
                if (fx) {
                    fx_us += esp_timer_get_time() - t0;
                    if (++fx_n >= 40) {
                        ESP_LOGI(TAG, "fx frame %.1f ms (budget 10)", (double)fx_us / fx_n / 1000.0);
                        fx_n = 0;
                        fx_us = 0;
                    }
                }
            }
        } else {
            decor_div = 0;
            /* #425 待办到点提醒压在写作页之上：先占几秒下屏，再回输入光标/声纹。 */
            if (ui->todo_notice[0]) {
                oled_view_todo_notice(ui);
                continue;
            }
            bool fail_stuck = ui->voice_rc < 0 && ui->voice_text[0] &&
                (int32_t)(xTaskGetTickCount() - ui->voice_fail_tick) < pdMS_TO_TICKS(VOICE_FAIL_MS);
            if (ui->voice_recording || ui->voice_busy || fail_stuck)
                oled_view_voice_poll(ui);   /* 录音/识别/失败停留：声纹或提示，50ms 一帧 */
            else
                oled_view_idle_poll(ui);    /* 写作页空屏：闪烁输入光标 */
        }
    }
}

/* D417：把"先键盘后 WiFi"拆成两段。
   第一段（点火，立即）：起 WiFi 核心 + SoftAP + HTTP。AP 的 beacon 很轻，不抢连接建立；
   STA 关联（全信道扫描 + 四次握手 + DHCP，1~3s 满功率发射）先挂住不动。
   第二段（放行）：等 BLE 进 CONNECTED（最多 180s）再放行 STA 关联。
   于是"WiFi 已连接"的提示在时间上必然晚于"键盘已连接"，键盘建链那一刻射频也是干净的。
   180s 还没连上就照常放行，不把设备卡在无网状态。 */
static void wifi_boot_task(void *arg)
{
    (void)arg;
    /* [D438] 网络按需：开机不再无条件连路由器（PS_NONE 下射频常开 ≈ +90mA）。
       这里只把 WiFi 核心/AP/HTTP 起起来，然后开一个 3 分钟的开机联网窗口
       （对时、天气预热、OTA 可达）；窗口过后无需求自动断开，写作/塔罗/天气/
       在线升级页再抬起来。键盘优先：连之前先让 BLE 把连接参数落定。 */
    wifi_sta_hold_connect(true);
    time_sync_init();
    wifi_sta_init();
    wifi_ap_start();

    /* [D441] 调试模式：跳过"等键盘"这一步，直接常连并把 PS 锁在高性能档，
       这样电脑随时能访问 /diag /fb /ota。省电口径在调试期无意义。 */
    if (settings_get_dbg()) {
        wifi_sta_set_debug(true);
        ESP_LOGI(TAG, "net: DEBUG mode, STA always on");
        vTaskDelete(NULL);
        return;
    }

    vTaskDelay(pdMS_TO_TICKS(1200));   /* 让 BLE 首轮扫描先抓到键盘 */
    wifi_sta_net_demand();
    ESP_LOGI(TAG, "net: boot window open (lazy), ble_state=%d", (int)ble_kb_state());
    vTaskDelete(NULL);
}

void wifi_boot_deferred_start(void)
{
    /* 栈放内部 RAM（wifi_sta_init 里读 NVS 会关 cache，PSRAM 栈会断言） */
    xTaskCreate(wifi_boot_task, "wifi_boot", 6144, NULL, 3, NULL);
}

void app_main(void)
{
    /* 诊断日志缓冲先接管 vprintf（链式保留原串口输出），尽量早以覆盖启动链路。 */
    diag_log_init();

    /* D240：MBEDTLS_DEBUG 是编译期开的（排 TLS 握手问题用），运行时默认等级 3
       会把每次握手的细节一路打到 115200 串口——几百字节就是几百毫秒，语音识别
       整条链路都跟着慢。这里开机把 mbedtls / esp-tls 压回 WARN，只有 /dns 诊断
       端点自己临时开到 VERBOSE。 */
    esp_log_level_set("mbedtls", ESP_LOG_WARN);
    esp_log_level_set("esp-tls", ESP_LOG_WARN);

    /* 诊断：打印本次复位原因，区分上电/欠压(brownout)/看门狗/软复位/panic，
       用于定性"静止时像重启"到底是掉电、WDT 还是固件 panic。 */
    {
        esp_reset_reason_t rr = esp_reset_reason();
        const char *rn = "?";
        switch (rr) {
        case ESP_RST_POWERON:    rn = "POWERON"; break;
        case ESP_RST_SW:         rn = "SW"; break;
        case ESP_RST_PANIC:      rn = "PANIC"; break;
        case ESP_RST_INT_WDT:    rn = "INT_WDT"; break;
        case ESP_RST_TASK_WDT:   rn = "TASK_WDT"; break;
        case ESP_RST_WDT:        rn = "WDT"; break;
        case ESP_RST_DEEPSLEEP:  rn = "DEEPSLEEP"; break;
        case ESP_RST_BROWNOUT:   rn = "BROWNOUT"; break;
        case ESP_RST_SDIO:       rn = "SDIO"; break;
        default: break;
        }
        ESP_LOGI(TAG, "reset reason: %d (%s); heap free=%u largest=%u",
                 (int)rr, rn, (unsigned)esp_get_free_heap_size(),
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    }

    // NVS：保存 BLE 配对/绑定密钥（首次或版本变更时擦除重建）。
    esp_err_t nvs_ret = nvs_flash_init();
    if (nvs_ret == ESP_ERR_NVS_NO_FREE_PAGES || nvs_ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        nvs_ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(nvs_ret);

    /* 记录本次启动到复位历史环形缓冲（NVS 持久化，供诊断页/网页导出回看）。 */
    diag_boot_record();

    /* D362 开机响应提前：下屏 OLED 走独立 SPI2，只依赖 GPIO + 面板电源，
       把它和开机仪式提到 WiFi/SD/词典之前——原来要等 7.7s 才播 logo，
       现在 ≈0.4s 屏上就有反应，用户按键也不会觉得"没开机"。 */
    {
        oled1322_pins_t opins = {
            .sck  = OLED_PIN_SCK,
            .mosi = OLED_PIN_MOSI,
            .cs   = OLED_PIN_CS,
            .dc   = OLED_PIN_DC,
            .rst  = OLED_PIN_RST,
        };
        if (oled1322_init(&oled, &opins, SPI2_HOST) == ESP_OK) {
            oled_view_init(&oled);
            oled_view_boot_sequence();
            ESP_LOGI(TAG, "boot: oled up at %lldms", (long long)(esp_timer_get_time() / 1000));
        } else {
            ESP_LOGE(TAG, "oled1322 init failed");
        }
    }

    /* D249 修好 nvs_async 的队列句柄竞态后，落盘任务不必开机常驻（D248 的
       "开机就建"只是绕开当时误判的堆碎片，代价是常驻 4KB 内部 RAM）。 */

    // WiFi 核心初始化（APSTA 共存）：STA 读 NVS 凭据自动连路由器，供 NTP 对时；
    // SoftAP 热点 + 内置 HTTP 服务开机自起（文稿导出 / 凭证填写 / SD 词库 bundle 上传复用）。
    /* D415：这里不再直接起网。开机改成"先 BLE 键盘、后 WiFi"——WiFi 关联那一两秒
       会把 2.4G 射频整个抢过去（coex 偏 WiFi），键盘刚连上时按下去要等广播/连接事件
       让位，主观上就是"不跟手"。见下方 wifi_boot_task。 */
    heap_probe("before wifi(deferred)");
    /* D237：先把 ASR Key/Secret 从 NVS 预热到 RAM——录音任务栈在 PSRAM，
       读 NVS 会关 cache 断言崩，只能在内部栈的这里做。 */
    asr_client_refresh_keys();
    /* D237：同理把 LLM 服务商与和风天气配置预热进 RAM，供 PSRAM 栈的
       AI/天气任务只读（否则任务内读 NVS 会关 cache 断言重启）。 */
    llm_client_preload();
    weather_preload_cfg();
    /* #416 占卜随机池：开机混一次硬件熵，之后靠按键/时刻持续掺入。 */
    rng_init();
    heap_probe("after wifi");

    /* [D440] 射频再提前：BLE 键盘 Host 挪到 SD 挂载 / 字库 / 词库之前。
       [D543 实测订正] 原来这里写"7.3s 全耗在 sd_card_init(rw test)"是错的。
       冷启动串口时间戳（D542 实测）：[M1] 5385ms 开始挂载 → 5465ms ESP_OK（80ms），
       rw test 5465→5495ms（30ms），sd_card_init 全程仅 110ms。
       真正的大头：oled 初始化 + boot logo 到 3279ms、font_provider(582KB SD bundle)
       ~1.3s、doc_store SPIFFS 挂载 ~0.4s、dict_sd(274KB) ~0.6s、wifi 起 AP ~1s+。
       所以别再往 SD 那一百毫秒上做文章。
       原来 D438 把 BLE 提到 1.95s 全刷之前只省下 2s，键盘仍在第 7 秒才能收到广播。
       现在 BLE 在第 1 秒级就起，后面的存储初始化期间键盘已经在回连/可连。
       内部 RAM 只影响"谁先吃"，总量不变（BLE 占 ~59KB，之后字体/词库照样跑得住）。 */
    esp_err_t bleErr = hid_kb_start();
    if (bleErr != ESP_OK) {
        ESP_LOGE(TAG, "hid kb start failed: %s", esp_err_to_name(bleErr));
    }
    heap_probe("before ble (early)");
    bleErr = ble_kb_start(hid_kb_event_queue());
    if (bleErr != ESP_OK) {
        ESP_LOGE(TAG, "ble kb start failed: %s", esp_err_to_name(bleErr));
    }
    heap_probe("after ble (early)");

    epd_t epd;
    epd_pins_t pins = {
        .mosi = EPD_PIN_MOSI,
        .sck  = EPD_PIN_SCK,
        .cs   = EPD_PIN_CS,
        .dc   = EPD_PIN_DC,
        .rst  = EPD_PIN_RST,
        .busy = EPD_PIN_BUSY,
        .pwr  = EPD_PIN_PWR,
        .miso = SD_CARD_ENABLE ? SD_PIN_MISO : -1,
    };

    esp_err_t err = epd_init(&epd, &pins);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "epd init failed: %s", esp_err_to_name(err));
        return;
    }
    /* 挂载后端回调：运行期刷新经 g_display.be 走具体屏幕驱动。 */
    g_display.be.ctx = &epd;
    heap_probe("after epd init");
    g_display.be.clear = be_clear;
    g_display.be.display_base = be_base;
    g_display.be.display_partial = be_partial;
    g_display.be.sleep = be_sleep;

    /* SD 卡最小挂载（复用 SPI3 大屏总线）；失败仅记日志，不阻塞主流程。 */
    sd_card_init();
    heap_probe("after sd card");
    book_boot_init();       /* D343：/sdcard/books 建目录（放主任务里做，httpd 里 mkdir 曾报 EIO） */

    /* 写作页字体/字号偏好：读 NVS 并尝试加载当前档 SD 字库 bundle，失败回退内置。 */
    font_provider_init();
    heap_probe("after font provider");

    /* 文稿索引（SPIFFS）读回 + 内置样本注入；须在 SD 挂载之后，正文文件落 SD。 */
    doc_store_load_all();
    doc_store_seed_sample();

    /* 电池电量 ADC（IO3/ADC1_CH2）；失败仅记日志，不阻塞主流程。 */
    battery_init();
    heap_probe("after battery");

    /* INMP441 I2S 麦克风采集（#253）；失败仅记日志，不阻塞主流程。 */
    mic_capture_init();
    heap_probe("after mic init");

    /* D362：下屏 OLED 已在开机最前面点起来（见 app_main 开头），这里不再重复 init。 */

    static ui_t ui;
#if INK_AUTOTEST
    ink_autotest();   /* 临时：上机自检，跑完看串口 inkat 日志 */
#endif
    ui_init(&ui);
    /* D359：待机时长从 NVS 读（0 = 永不待机）；ui_init 里给的是默认 10。 */
    ui.idle_min = settings_get_idle_min();
    /* [D441] 调试模式：不自动待机（待机会停 WiFi/BLE 射频，远程调试就断了）。 */
    if (settings_get_dbg()) {
        ui.idle_min = 0;
        ESP_LOGI(TAG, "debug mode: auto-standby disabled");
    }
    /* #425 待办：开机读一次 NVS 整表，后面读槽位都走内存副本。 */
    todo_init();
    /* #426 词典：只探测 SD 上 dict_en/dict_cn 两个文件头，不预读内容。 */
    pdict_init();
    /* #413 快刷欠债计数：从 NVS 读回（跨会话累计，洗屏后清零）。 */
    s_fast_debt  = settings_get_fast_debt();
    s_fast_total = settings_get_fast_total();
    /* 欠债在上次关机前就已越过阈值：本次开机的第一次停手提示一次，然后按滞回等量再提。 */
    if (s_fast_debt >= FAST_DEBT_NOTICE_MSCREENS) {
        s_fast_notice_pending = true;
        s_fast_notice_mark = s_fast_debt - FAST_DEBT_NOTICE_GAP_MS;
    }
    ESP_LOGI(TAG, "fast debt=%lu/1000 screens total=%lu mode=%d", (unsigned long)s_fast_debt,
             (unsigned long)s_fast_total, ui.refresh_fast);
    /* SD 扩容词库主备均不可用/校验失败 → 下屏短暂提示已回退板上库（#322）。
       D454：文案按原因分开，别再让"卡没挂上"和"词库文件缺失"长成同一句
       （2 号机那次「SD词库不可用」实际是卡上缺 ime/dict.bin，被误读成卡坏了）。 */
    if (dict_sd_fallback()) {
        const char *msg;
        switch (sd_dict_fallback_code()) {
        case SD_DICT_R_NO_MOUNT: msg = "SD卡未挂载";      break;
        case SD_DICT_R_MISSING:  msg = "SD词库文件缺失";  break;
        case SD_DICT_R_CORRUPT:  msg = "SD词库校验失败";  break;
        case SD_DICT_R_IO:       msg = "SD词库读取失败";  break;
        default:                 msg = "SD词库不可用";    break;
        }
        strncpy(ui.dict_notice, msg, sizeof(ui.dict_notice) - 1);
        ui.dict_notice_tick = xTaskGetTickCount();
    }
    oled_game_init();
    heap_probe("after oled/ui");
    /* D362：开机仪式已在 app_main 开头播完（下屏提前点亮），这里不再重复播，
       避免 logo 在 ui_init 之后又闪一次。 */
    /* 装饰任务绑 CPU1，与主循环并行；开机首帧仍由下面 oled_view_update 先画。
       栈 4096：渲染链含 localtime_r/snprintf/ESP_LOGI，2048 偏紧。 */
    xTaskCreatePinnedToCoreWithCaps(oled_decor_task, "oled_decor", 4096, &ui, 1, NULL, 1,
                                     MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    heap_probe("after decor task");
    ESP_LOGI(TAG, "firmware %s booting", FW_VERSION);

    oled_view_update(&ui);   // 开机首帧：非写作页，副屏清屏。

    uint8_t *fb = display_fb_alloc();
    s_live_fb = fb;                 /* /fb 导出当前帧用（只读） */
    if (!fb) {
        ESP_LOGE(TAG, "fb alloc failed");
        return;
    }
    heap_probe("after fb alloc");
#if EPD_FAST_DIFF
    /* 快刷基准帧 OLD plane 只被读一次推给 DMA，源缓冲不必在内部 DMA RAM；
       放 PSRAM，避免再占 26.9KB 内部 RAM 挤掉 BLE HID 堆（实测内部 RAM 临界 OOM）。 */
    s_fb_prev = (uint8_t *)heap_caps_aligned_alloc(4, EPD_FB_BYTES, MALLOC_CAP_SPIRAM);
    if (!s_fb_prev) {
        ESP_LOGE(TAG, "fb_prev alloc failed");
        return;
    }
#endif
    /* [D440] 射频已挪到 app_main 早段（"after wifi" 之后），这里不再启动 BLE。 */

    // 先 GC 全刷清白一次，清除上一版固件/旧波形留下的残留墨点
    g_display.be.clear(g_display.be.ctx);
    // 首次基底全刷：把当前帧同时写入新图/参考 RAM，建立局刷基线（主屏不再另刷 logo）
    render_page(fb, &ui);
    g_display.be.display_base(g_display.be.ctx, fb);
#if EPD_FAST_DIFF
    /* 快刷软件基准与屏上当前帧对齐：首帧 OLD==NEW，不驱动任何像素。 */
    memcpy(s_fb_prev, fb, EPD_FB_BYTES);
#endif
    epd_init_partial(&epd);
    s_gc_debt = 0.0f;
    s_gc_due  = false;

#if EPD_BLACK_HOLD
    /* 调试：推一整屏纯黑并固定停留，不进 UI 状态机。基底全刷把黑帧干净上屏，
       便于验全黑均匀度 / 查残留墨点。验完把 board_config.h 的 EPD_BLACK_HOLD 改回 0。 */
    display_fb_clear(fb, false);
    g_display.be.display_base(g_display.be.ctx, fb);
#if EPD_FAST_DIFF
    memcpy(s_fb_prev, fb, EPD_FB_BYTES);
#endif
    ESP_LOGI(TAG, "BLACK HOLD: full-black frame pushed, main loop halted");
    while (true) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
#endif

#if EPD_FAST_PROBE
    /* T192 只读诊断：基底建立后跑一轮探针，串口读数；结束自动恢复 OTP 基线。 */
    epd_fast_probe_run(&epd);
#endif

    // 外接操作键：复用同一按键队列；KEY_BTN_ENABLE=0 时直接返回不初始化。
    err = key_btn_start(hid_kb_event_queue());
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "key btn start failed: %s", esp_err_to_name(err));
    }

    /* BLE 控制器已初始化完，内部堆不会再被它一次性吃掉 60KB+，
       这时才放开天气/LLM 的联网取数（启动期联网会撞 BLE_INIT malloc 失败 → 重启）。 */
    weather_set_ready(true);

    /* [D438] 原来这里等键盘 CONNECTED 最多 180s 才放行 WiFi，键盘没开就等于
       整整 3 分钟没有网络。现在 WiFi 交给"网络按需"（见 wifi_sta.c）：
       开机只开一个 3 分钟窗口做对时/天气/OTA，之后按页面需求抬降。 */
    extern void wifi_boot_deferred_start(void);
    wifi_boot_deferred_start();

    kb_event_t ev;
    bool archived = false;
    bool prev_voice_busy = false;
    bool prev_tarot_busy = false;   /* #416 塔罗 AI 请求完成沿：算完要主动重绘 */
    bool prev_weather_busy = false; /* #419 天气取数完成沿 */
    bool prev_todo_ai_busy = false; /* #425 待办解析完成沿 */
    TickType_t s_todo_scan_tick = xTaskGetTickCount(); /* #425 到点提醒每秒扫描 */
    TickType_t s_last_autosave = xTaskGetTickCount();   /* #408 空闲自动存盘节流 */
    TickType_t s_last_period  = xTaskGetTickCount();    /* #411 后台周期存盘节拍 */
    s_last_active = xTaskGetTickCount();
    while (true) {
        /* [D496] 小恐龙最高分落盘：装饰任务的栈在 PSRAM，那里写 NVS 会 PANIC
           （assert esp_task_stack_is_sane_cache_disabled）。改成主循环在这里补写，
           一局只写一次，主循环本来就是内部 RAM 栈。 */
        {
            uint32_t dino_hi = 0;
            if (oled_game_take_dirty_hi(&dino_hi)) settings_set_dino_hi(dino_hi);
        }
        /* [D427] 原来这里把 WiFi 徽标压住、等键盘那条播完再播——结果是"键盘已连接"
           刚落幕 2.8s，"WiFi已连接"就跟上来，看着像两条一起蹦。现在 WiFi 成功
           提示只在真断过 60s 以上时由 wifi_sta 置位（见 wifi_sta.c），这里拿到
           就直接播，不做排队。 */
        if (wifi_sta_take_conn_notice()) {
            feedback_notify(FB_CONN_WIFI);
        }
        /* [D438] 网络按需：只有联网页面才抬 STA；连接期间按"是否在取数"切省电档；
           连续 3 分钟无需求就断开（AP 与凭据保留，重新进页面即回）。 */
        {
            const ui_page_t pg = ui.page;
            const bool net_page = (pg == UI_PAGE_WRITE   ||
                                   pg == UI_PAGE_TAROT   ||
                                   pg == UI_PAGE_WEATHER ||
                                   pg == UI_PAGE_TODO    ||
                                   pg == UI_PAGE_OTA);
            const bool busyNow = weather_busy() || llm_busy() || voice_session_busy();
            /* [D438b] 写作页是长期停留页：只在"进入"的边沿抬一次 STA，之后靠
               3 分钟空闲自然断开——否则写作全程射频常开，省电白做。
               塔罗/天气/待办/在线升级是交互页，停留期间保持网络就绪。 */
            static ui_page_t s_netPg   = UI_PAGE_WRITE;
            static bool      s_netPgOk = false;
            const bool entered = (!s_netPgOk || s_netPg != pg);
            if (net_page && (pg != UI_PAGE_WRITE || entered)) {
                wifi_sta_net_demand();
            }
            if (entered) { s_netPg = pg; s_netPgOk = true; }
            if (busyNow) wifi_sta_net_demand();   /* 真在取数就别让它断在半路 */
            wifi_sta_net_policy_tick(busyNow);
        }
        /* [D438] IP 上升沿：切 WiFi 优先共存并预热天气。原来这两件事写死在
           开机任务里等 IP，现在网络会按需抬降，改成每次重新拿到 IP 都做一次。 */
        {
            static bool s_had_ip = false;
            const bool has_ip = wifi_sta_has_ip();
            if (has_ip && !s_had_ip) {
                /* [D448] BLE 正在建链/已连时先不抢共存偏好：Connecting 阶段把射频让给 WiFi
                   会挤掉连接事件、把建链拖慢。链路稳下来后由 ble_kb 自己切回 WiFi 优先。 */
                if (!ble_kb_link_busy()) esp_coex_preference_set(ESP_COEX_PREFER_WIFI);
                weather_start(false);
            }
            s_had_ip = has_ip;
        }
        // 对时有效后，一次性把对时前的占位旧稿时间戳归档到今天。
        if (!archived && time_sync_synced()) {
            doc_store_archive_legacy_time();
            archived = true;
        }
        // 主动补位长按阈值判定：不重复发报告的键盘也能识别空格长按（#258）。
        hid_kb_poll_long_press();
        /* #413 极化平衡洗屏：阻塞 1 分钟量级，优先于一切按键处理；
           期间只有 Esc 生效（由 wash_cancel_poll 内部轮询）。 */
        if (ui.wash_request > 0) {
            run_wash(fb, &ui);
            s_last_active = xTaskGetTickCount();
            continue;
        }
        // 短超时轮询：无按键时也能及时退出等待，不阻塞在长超时上。
        /* [D464] 待机态 BLE 已断开停扫，事件队列不可能有东西：不空等 20ms，
           直接取一次就走浅睡，省掉每一次定时唤醒的 20ms 活跃占空。 */
        bool got = hid_kb_get_event(&ev, s_sleeping ? 0 : pdMS_TO_TICKS(20));
        TickType_t now = xTaskGetTickCount();

        /* D447：上帧波形落地 → 收尾并补推最新帧（推迟期间攒的按键已经处理进 ui 了）。
           没有推迟帧时也顺手收尾：把参考 RAM 基线尽早落下来，别让 pending 状态挂着过夜。 */
        if (!epd_partial_busy(g_display.be.ctx) &&
            (s_push_deferred || epd_partial_pending())) {
            bool need = s_push_deferred;
            s_push_deferred = false;
            epd_partial_win_end((epd_t *)g_display.be.ctx);   /* 未 pending 时自身空转 */
            if (need) refresh(fb, &ui);
        }

        /* D336b USB 文件传输：SD 卡此刻交给电脑当 U 盘介质，/sdcard 不存在，
           所以整段常规逻辑（自动存盘、待机、刷屏）都要让路。
           卸卡/装 USB 栈改成在这里**同步阻塞**执行：起停各 0.3~2s、一次性的，
           换确定性——之前用临时任务+互斥，任务一失败就"点关闭没反应"卡死在页面上。 */
        if (ui.page == UI_PAGE_USB) {
            if (ui.usb_start_req) {
                ui.usb_start_req = false;
                ESP_LOGI(TAG, "usb start (blocking)");
                /* [D455] 顺序改为"先画完再交卡"：原先是 settle → 交卡 → refresh，
                   而 refresh 起的是非阻塞 0xFF 波形，~490ms 后主循环收尾会往 SPI3 推 26.9KB
                   参考 RAM——SD 与墨水屏共用 SPI3（board_config.h:71），这一下正好撞在
                   主机刚开始读盘的时刻。现在先在 SD 还归自己时把整帧画完、等波形收尾，
                   再交出卡，交卡后不再有任何墨水屏事务。代价是"已连接"页早 ~0.5s 出现。 */
                refresh(fb, &ui);
                epd_coop_settle(g_display.be.ctx);   /* D447：交卡前把 SPI3 让干净 */
                usb_msc_start();
                s_last_active = xTaskGetTickCount();
                continue;
            }
            if (ui.usb_close_req) {
                /* 屏上先落到"正在断开…"（refresh 已在上一次按键批里画过），再收栈。 */
                ui.usb_close_req = false;
                ESP_LOGI(TAG, "usb stop (blocking)");
                usb_msc_stop();
                ui.page = UI_PAGE_CONN;     /* D338：USB 在"连接"组里 */
                ui.conn_focus = 2;
                ui.usb_warn = false;
                s_usb_frame_allow();        /* D437：退出后恢复墨水屏推帧 */
                s_last_active = xTaskGetTickCount();
                refresh(fb, &ui);
                continue;
            }
            /* 还在 U 盘模式（或上次失败停在页面上）：只收键，不碰 SD、不刷常规页面。 */
            if (got) {
                s_last_active = now;
                ui_handle(&ui, &ev);
                refresh(fb, &ui);
            }
            continue;
        }

        /* D235：语音会话挂死兜底（录音任务没退、界面被"录音中"锁住）。 */
        voice_session_watchdog(&ui);

        /* #271 待机态：只轮询按键，收到任意键即唤醒；该事件不交给状态机，避免误触打字。 */
        if (s_sleeping) {
            if (got) { leave_standby(fb, &ui); prev_voice_busy = voice_session_busy(); continue; }
            /* D376：没键就浅睡到下一次按键或定时；[D464] 定时拉到 10s，且醒来先查充电 */
            if (standby_light_sleep()) {
                leave_standby(fb, &ui);
                prev_voice_busy = voice_session_busy();
                continue;
            }
            prev_voice_busy = voice_session_busy();
            continue;
        }

        /* D375：唤醒后 WiFi 延后到位就恢复（蓝牙先有 1.2s 独占窗口）。 */
        wifi_resume_poll(now);

        if (got) {
            s_last_active = now;
            /* #416 占卜熵：把每个按键的码位与到达微秒掺进随机池，
               同一秒里点下去两次，牌也不会一样。 */
            tarot_add_entropy(((uint32_t)(unsigned char)ev.ch * 2654435761u) ^
                              (uint32_t)esp_timer_get_time());
            /* 两键长同按（#271）：直接进屏保待机。 */
            if (ev.action == KB_ACT_SLEEP) {
                enter_standby(fb, &ui);
                continue;
            }
            /* [D492] 首页时钟态无缝小恐龙：把按键先交给跑酷，吃掉就整批吞掉、
               不碰 ui_handle() 也不刷墨水屏（0 刷新 = 不闪）。 */
            {
                const bool dino_can_start = (ui.page == UI_PAGE_HOME && ui.ssaver_focus == 0);
                if (oled_game_handle_key(&ev, dino_can_start)) {
                    while (hid_kb_get_event(&ev, 0)) oled_game_handle_key(&ev, dino_can_start);
                    continue;
                }
            }
            int64_t t_ev = esp_timer_get_time();
            ui_prof_reset();
            int n_ev = 1;
            ui_handle(&ui, &ev);

            // 把已经排队的后续按键一次排空，只刷新一次。
            // D366：这里原来是"等 30ms 看有没有下一个键"——每个键都白等 30ms，实测
            // handle≈30ms/键 里 23ms 全是这段空等。改成零等待只排空现有队列：
            // 打字页字母本来就不推 EPD（只刷下屏 OLED，4.5ms），合并窗口没有收益。
            // 保留上限：一次最多 8 键 / 60ms，避免长按方向键攒成一坨再蹦。
            while (hid_kb_get_event(&ev, 0)) {
                ui_handle(&ui, &ev);
                n_ev++;
                if (n_ev >= 16 || (esp_timer_get_time() - t_ev) > 60000) break;
            }

            int64_t t_h = esp_timer_get_time();
            refresh(fb, &ui);
            /* 单批处理超过 40ms 就值得看一眼（打点常驻但只在慢批时出声，不再每键一条）。 */
            int64_t batch_ms = (esp_timer_get_time() - t_ev) / 1000;
            if (batch_ms >= 20) {
                ESP_LOGI(TAG, "slow batch n=%d handle=%lldus ime=%uus render=%uus oled=%uus rest=%lldus total=%lldus",
                         n_ev, (long long)(t_h - t_ev), (unsigned)ui_prof_ime_us(),
                         (unsigned)s_prof_render_us, (unsigned)s_prof_oled_us,
                         (long long)(batch_ms * 1000 - (t_h - t_ev) - s_prof_render_us - s_prof_oled_us),
                         (long long)batch_ms);
            }
            /* 触发保存的那一下按键（fresh）不清提示；提示出现后的后续按键才清除。 */
            if (ui.saved_hint_fresh) {
                ui.saved_hint_fresh = false;
            } else {
                ui.saved_hint = false;
            }
            /* #264 失败提示不随按键清除：按键即清会让提示刚挂上就被下一个按键抹掉、驻留不住；
               只由下方超时段到时自动消失。 */
        } else {
            /* #271 无操作超时：自动进屏保待机（D361 时长按设置，0 = 永不）。
               D486：游戏页（二级菜单/巨洞）不自动待机——一边看正文一边想下一步，
               停手一分钟就跳锁屏，按任意键又闪回游戏页，看着就是"老在闪"。
               真要睡按唤醒键（两键长同按）仍然立刻进待机。 */
            const bool game_page =
                ui.page == UI_PAGE_GAMES || ui.page == UI_PAGE_ADV ||
                ui.page == UI_PAGE_YZ || ui.page == UI_PAGE_MS;
            if (!game_page && idle_timeout_ms(&ui) > 0 &&
                (int32_t)(now - s_last_active) >= pdMS_TO_TICKS(idle_timeout_ms(&ui))) {
                ESP_LOGI(TAG, "idle timeout (%d min), enter standby", ui.idle_min);
                enter_standby(fb, &ui);
                continue;
            }

            /* #414 快刷欠债提示：跨阈值后不打断打字，等停手 1.5s 再在下屏提一句
               "建议平衡"。只弹一次，弹完按剂量滞回记账（再攒 1000 屏才允许下一次）。 */
            if (s_fast_notice_pending &&
                (int32_t)(now - s_last_active) >= pdMS_TO_TICKS(FAST_NOTICE_IDLE_MS)) {
                s_fast_notice_pending = false;
                s_fast_notice_mark = s_fast_debt;
                strncpy(ui.dict_notice, i18n_str(I18N_WASH_HINT), sizeof(ui.dict_notice) - 1);
                ui.dict_notice[sizeof(ui.dict_notice) - 1] = '\0';
                ui.dict_notice_tick = xTaskGetTickCount();
                ESP_LOGW(TAG, "fast debt hint shown: %lu/1000 screens", (unsigned long)s_fast_debt);
            }

            /* #403 残影债务到期：按阶梯等停手再 GC 全刷（2s → 60s 后 1s → 180s 后 400ms）。 */
            if (s_gc_due && gc_try_run_due(fb)) {
                /* 全刷已把当前帧推到屏上，无需再走 render/局刷。 */
            }

            /* D365 输入法学习表落盘：停手 1.5s 就把 dirty 交出去。主任务只做序列化，
               NVS 写丢给 nvs_wr 任务——按键路径上不再有 flash 写（之前每个字都要写一次
               4–5KB blob，是"按空格上屏卡一下"的根因）。 */
            if ((int32_t)(now - s_last_active) >= pdMS_TO_TICKS(1500)) hist_flush();

            /* D360 唤醒时堆不足被推迟的射频启动：空闲时每 4s 补试一次。 */
            wifi_sta_resume_poll();

            /* D362 epub 后台预转换：停在书架列表页且停手 5s 才开跑，按键/进书即收手。 */
            book_preconv_poll(ui.page == UI_PAGE_BOOK && ui.book_mode == 0 &&
                              !book_opened(),
                              (uint32_t)(now - s_last_active) * portTICK_PERIOD_MS);

            /* #408 写稿停顿自动存盘：空闲 ≥20s 且距上次尝试 ≥5s，内容有变化才落盘（静默）。 */
            if (ui.page == UI_PAGE_WRITE &&
                (int32_t)(now - s_last_active) >= pdMS_TO_TICKS(AUTOSAVE_IDLE_MS) &&
                (int32_t)(now - s_last_autosave) >= pdMS_TO_TICKS(AUTOSAVE_RETRY_MS)) {
                s_last_autosave = now;
                ui_write_autosave_idle(&ui);
            }

            /* #411 后台周期存盘：写作页每 4 分钟覆盖写一次，断电/崩溃最多丢 4 分钟。
               优先挑手停 300ms 且非拼音会话的空档落盘（不卡连打）；但连打不停时
               最多再等 5s 就照落——防丢优先级高于那一下可能的顿感。
               不在写作页时把节拍钉在 now，进稿后从头算 4 分钟。 */
            if (ui.page != UI_PAGE_WRITE) {
                s_last_period = now;
            } else if ((int32_t)(now - s_last_period) >= pdMS_TO_TICKS(AUTOSAVE_PERIOD_MS)) {
                bool quiet   = (int32_t)(now - s_last_active) >= pdMS_TO_TICKS(AUTOSAVE_PERIOD_GAP_MS) &&
                               !ui.ime.active;
                bool overdue = (int32_t)(now - s_last_period) >=
                               pdMS_TO_TICKS(AUTOSAVE_PERIOD_MS + AUTOSAVE_PERIOD_MAX_DEFER_MS);
                if (quiet || overdue) {
                    s_last_period = now;
                    ui_write_autosave_period(&ui);
                }
            }

            if (ui.saved_hint &&
                (int32_t)(now - ui.saved_hint_tick) >= pdMS_TO_TICKS(SAVED_HINT_MS)) {
                /* 无按键时提示条停留超时后自动消失，重绘干净的主页/文库。 */
                ui.saved_hint = false;
                ui.saved_hint_fresh = false;
                ESP_LOGI(TAG, "saved hint auto-dismiss");
                refresh(fb, &ui);
            }
        }
        /* #264 语音失败提示下屏停留超时：清文案，下屏 decor 下一帧回常态（上屏不重绘）。 */
        if (ui.voice_rc < 0 && ui.voice_text[0] &&
            (int32_t)(xTaskGetTickCount() - ui.voice_fail_tick) >= pdMS_TO_TICKS(VOICE_FAIL_MS)) {
            ESP_LOGI(TAG, "voice fail timeout, elapsed=%d ticks",
                     (int)(xTaskGetTickCount() - ui.voice_fail_tick));
            ui.voice_rc = -1;
            ui.voice_text[0] = '\0';
            ui.voice_fail_tick = 0;
        }
        /* D223 塔罗下屏提示：牌义页「空格」/ 解读页「← →」，随 AI 正文到货自动切换。 */
        ui_tarot_hint_sync(&ui);
        /* D383 对话：等待回应到点 → 推进下一节点并重绘上屏。主循环 20ms 一拍，
           比装饰任务的 50ms 更细，进度条到满那一下就切页，不拖半拍。 */
        if (ui.page == UI_PAGE_GAME && ui.game.state == 1 &&
            game_tick(&ui.game, esp_timer_get_time())) {
            ESP_LOGI(TAG, "game advance -> node %d life=%d trust=%d",
                     ui.game.node, ui.game.life, ui.game.trust);
            refresh(fb, &ui);
        }
        /* #322 SD 词库降级提示停留超时：清文案，下屏 decor 下一帧回常态（上屏不重绘）。 */
        if (ui.dict_notice[0] &&
            (int32_t)(xTaskGetTickCount() - ui.dict_notice_tick) >= pdMS_TO_TICKS(DICT_NOTICE_MS)) {
            ui.dict_notice[0] = '\0';
            ui.dict_notice_tick = 0;
        }
        /* 在线升级检查结果提示停留超时：清文案，下屏回常态。 */
        if (ui.ota_notice[0] &&
            (int32_t)(xTaskGetTickCount() - ui.ota_notice_tick) >= pdMS_TO_TICKS(OTA_NOTICE_MS)) {
            ui.ota_notice[0] = '\0';
            ui.ota_notice_tick = 0;
        }
        /* #261 语音会话结束（busy true→false）：回填文字已落编辑器，主循环无按键也主动刷一次上屏，
           不必再按一次键才显示。 */
        bool vbusy = voice_session_busy();
        if (prev_voice_busy && !vbusy) {
            ESP_LOGI(TAG, "voice session done, auto refresh");
            /* #425 待办目标：把识别文本交给待办解析（原文永不丢），再刷一次页面。 */
            if (ui.voice_target == VOICE_TARGET_TODO && ui.voice_rc == ASR_OK &&
                ui.voice_text[0]) {
                todo_ai_start(ui.todo_voice_slot, ui.voice_text);
                /* D251：本地解析当场出结果（不发 LLM）时不会出现 running→idle 的
                   翻转，这里直接把结果/失败原因交给下屏，随下面的 refresh 一起上屏。 */
                if (!todo_ai_busy()) {
                    snprintf(ui.todo_notice, sizeof(ui.todo_notice), "%s", todo_ai_msg());
                    ui.todo_notice_tick = xTaskGetTickCount();
                    ESP_LOGI(TAG, "todo ai done(fast): %s", todo_ai_msg());
                }
            }
            ui.voice_target = VOICE_TARGET_EDITOR;
            refresh(fb, &ui);
        }
        prev_voice_busy = vbusy;
        /* D290 蓝牙"扫描"是异步的（3 秒一轮跑在扫描任务里），扫完没有任何按键事件，
           原来要再按一下键才把结果画出来——用户看到的就是"点扫描没反应、必须再点一次"。
           这里在"用户扫描"结束沿、以及连接状态变化沿主动刷一次。 */
        {
            static bool prev_scan;
            static int  prev_bt_st = -1;
            static uint32_t prev_dev_gen;
            bool scanning = ble_kb_user_scanning();
            int  bt_st = (int)ble_kb_state();
            uint32_t gen = ble_kb_dev_gen();
            bool need = false;
            if (prev_scan && !scanning) need = true;
            if (prev_bt_st >= 0 && bt_st != prev_bt_st) need = true;
            /* D298 持续扫描期间扫到新设备就刷一次：列表是增量的，新键盘追加在下面。 */
            if (gen != prev_dev_gen) { prev_dev_gen = gen; need = true; }
            prev_scan = scanning;
            prev_bt_st = bt_st;
            if (need && ui.page == UI_PAGE_BT) {
                ESP_LOGI(TAG, "bt page auto refresh (scan=%d st=%d)", (int)scanning, bt_st);
                refresh(fb, &ui);
            }
        }
        /* #425 待办解析完成（busy true→false）：人在待办页就重绘，并把结果/失败原因交下屏。 */
        bool abusy = todo_ai_busy();
        if (prev_todo_ai_busy && !abusy) {
            snprintf(ui.todo_notice, sizeof(ui.todo_notice), "%s", todo_ai_msg());
            ui.todo_notice_tick = xTaskGetTickCount();
            if (ui.page == UI_PAGE_TODO) refresh(fb, &ui);
            ESP_LOGI(TAG, "todo ai done: %s", todo_ai_msg());
        }
        prev_todo_ai_busy = abusy;
        /* #425 到点提醒：每秒扫一次；命中只下发下屏（提示有待办），切待机时再上屏。 */
        if ((int32_t)(xTaskGetTickCount() - s_todo_scan_tick) >= pdMS_TO_TICKS(1000)) {
            s_todo_scan_tick = xTaskGetTickCount();
            /* D235 心跳：每 5s 一条，卡死时看最后一条就能判断卡在哪个页面/哪一步。 */
            static int hb;
            if (++hb >= 5) {
                hb = 0;
                ESP_LOGI(TAG, "hb page=%d vbusy=%d vrec=%d int_heap=%u lg=%u ilow=%u",
                         (int)ui.page, (int)ui.voice_busy, (int)ui.voice_recording,
                         (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                         (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
                         (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));
            }
            char due_text[TODO_TEXT_MAX];
            if (todo_due_check(due_text, sizeof(due_text))) {
                snprintf(ui.todo_notice, sizeof(ui.todo_notice), "%s",
                         i18n_str(I18N_TODO_ALERT));
                ui.todo_notice_tick = xTaskGetTickCount();
                ESP_LOGI(TAG, "todo due: %s", due_text);
            }
        }
        /* #425 提醒/结果提示超时：清文案，下屏回常态（DECOR_NOTICE_MS 与词库提示同口径）。 */
        if (ui.todo_notice[0] &&
            (int32_t)(xTaskGetTickCount() - ui.todo_notice_tick) >= pdMS_TO_TICKS(TODO_NOTICE_MS)) {
            ui.todo_notice[0] = '\0';
            ui.todo_notice_tick = 0;
        }
        /* #416 塔罗 AI 解读算完（busy true→false）：人停在解读页就自动重绘一次，
           不必再按一个键才看见结果。 */
        bool tbusy = tarot_ai_busy();
        if (prev_tarot_busy && !tbusy &&
            ui.page == UI_PAGE_TAROT && ui.tarot.stage == TAROT_STAGE_READ &&
            ui.tarot.read_page == 1) {
            ESP_LOGI(TAG, "tarot ai done, auto refresh");
            refresh(fb, &ui);
        }
        prev_tarot_busy = tbusy;
        /* #419 天气取数完成（busy true→false）：人在天气页就自动重绘一次。 */
        bool wbusy = weather_busy();
        if (prev_weather_busy && !wbusy && ui.page == UI_PAGE_WEATHER) {
            ESP_LOGI(TAG, "weather done, auto refresh");
            refresh(fb, &ui);
        }
        prev_weather_busy = wbusy;
        /* 装饰帧由独立任务 oled_decor_task 按 500ms 节拍并行推进；
           主循环无按键时只轮询事件，不再推 OLED，避免与墨水屏局刷/按键路抢主循环。 */
    }
}

/* 诊断：当前主屏帧缓冲指针（可能为 NULL，调用方判空） */
const uint8_t *app_live_fb(void)
{
    return s_live_fb;
}
