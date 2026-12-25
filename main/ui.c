#include "ui.h"
#include "i18n.h"
#include "esp_timer.h"
#include "ble_kb.h"
#include "doc_store.h"
#include "qr_view.h"
#include "wifi_ap.h"
#include "wifi_sta.h"
#include "settings_store.h"
#include "font_provider.h"
#include "asr_client.h"
#include "xz_client.h"
#include "voice_session.h"
#include "ime_history.h"
#include "ime_adopt.h"
#include "time_sync.h"
#include "feedback.h"
#include "render.h"
#include "weather.h"
#include "wallpaper.h"
#include "oled_fx.h"
#include "diag_log.h"
#include "ota_local.h"
#include "usb_msc.h"
#include "app_dict.h"
#include "app_ms.h"
#include "app_yz.h"
#include "app_book.h"
#include "key_btn.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

/* 载入"连热点 + 打开页面"这对码：0 = WIFI: 语法（系统相机扫了直接连），
   1 = 本机网页入口（path 传 "/" 或 "/setup"）。两页共用，避免各写一份。 */
static void load_ap_qr_pair(const char *path)
{
    static char pass_code[48];
    static char url[64];
    snprintf(pass_code, sizeof(pass_code), "WIFI:T:nopass;S:%s;;", wifi_ap_ssid());
    snprintf(url, sizeof(url), "http://%s%s", wifi_ap_ip(), path);
    const char *arr[2] = { pass_code, url };
    qr_view_load_texts(arr, 2);
}

static const char *TAG = "ui";

/* [D574] 最近一次"空格被当成选词用掉"的时刻。
   空格在键盘层既是普通字符（按下沿立刻上屏）、又是长按语音的触发键（按住够阈值
   会先发 SPACE_UNDO 把那一个空格退回去）。选词时这个空格已经被输入法消费掉了，
   如果撤格照做，就会把刚选中的汉字/拼音一起吃掉——现场感受就是"选了词却少字"。
   这里记一个时间戳，UNDO 到来时若落在窗口内就整条忽略。 */
static TickType_t s_ime_space_tick = 0;

/* [D578] 空格三段计数，用来把"按空格没上屏"拆成三种情况：
     recv   = 输入法会话里收到空格 TYPE 的次数（键到底有没有到这一层）
     commit = 真正提交了候选的次数
     block  = 被"当前页没有候选"挡回去的次数（拼音残串导致 cand_n=0）
     other  = 走了英文补全/联想/纯前缀分支（这些分支的空格不打字，只是结束会话）
   体感上"要按两次"时抓一次 /diag：recv 少于实际按键数 → 键在按键层就没了；
   recv 够而 commit 也够 → 字其实进了正文，是推屏没跟上；block>0 → 候选是空的。 */
static uint32_t s_st_sp_recv = 0, s_st_sp_commit = 0, s_st_sp_block = 0, s_st_sp_other = 0;

/* [D581] "刚提交完中文词、紧接着又来一个空格"的次数。
   现场证据（D580 /diag）：kb_sp.emit=26 而 ime_sp.recv=14、commit=14、block=0 ——
   14 次选词全部成功，多出来的 12 次空格是在会话已经结束之后按的。
   原因不是丢键：局刷波形约 487ms 才把新字推到墨水屏上，用户在这段时间里看不见字，
   就会以为没上屏再按一次；这一下在 IME 已结束时会往正文插一个空格，
   又脏又让人确信"第一次真失败了"。这里把这种重复空格吞掉，并按 dup 记账。 */
#define SP_DUP_WIN_MS 600
static uint32_t s_st_sp_dup = 0;
static TickType_t s_just_commit_tick = 0;

void ui_ime_space_stats(uint32_t *recv, uint32_t *commit, uint32_t *block, uint32_t *other,
                        uint32_t *dup)
{
    if (recv)   *recv   = s_st_sp_recv;
    if (commit) *commit = s_st_sp_commit;
    if (block)  *block  = s_st_sp_block;
    if (other)  *other  = s_st_sp_other;
    if (dup)    *dup    = s_st_sp_dup;
}

/* 主页条目数：关闭应用入口时与历史一致为 4 项；开启后"应用"插在导出与设置之间。 */
#define HOME_ITEM_COUNT      4
#define HOME_ITEM_COUNT_APPS 5

static void write_baseline_reset(ui_t *ui);
static bool write_has_unsaved(ui_t *ui);
static void write_confirm_handle(ui_t *ui, const kb_event_t *ev);
/* #413 实验功能页：切换刷新档位（定义在下方实验页处理函数之后）。 */
static void refresh_mode_apply(ui_t *ui, int fast);

/** 当前主页条目数（随应用入口开关变化）。 */
static int home_count(const ui_t *ui)
{
    return ui->apps_on ? HOME_ITEM_COUNT_APPS : HOME_ITEM_COUNT;
}

/** 主页第 i 项对应的页面：关闭 = 写/文库/导出/设置；开启 = 写/文库/导出/应用/设置。 */
static ui_page_t home_page_at(const ui_t *ui, int i)
{
    static const ui_page_t layout_off[HOME_ITEM_COUNT] = {
        UI_PAGE_WRITE, UI_PAGE_LIBRARY, UI_PAGE_EXPORT, UI_PAGE_SETTINGS,
    };
    static const ui_page_t layout_on[HOME_ITEM_COUNT_APPS] = {
        UI_PAGE_WRITE, UI_PAGE_LIBRARY, UI_PAGE_EXPORT, UI_PAGE_APPS, UI_PAGE_SETTINGS,
    };
    return ui->apps_on ? layout_on[i] : layout_off[i];
}

/* D339：应用页条目可见性由 NVS 掩码决定（设置 → 应用 里逐项开关）。
   顺序固定按位序，应用页与设置页共用这一份映射，别在两处各写一遍。
   掩码 0（全关）时 UI 侧会把"应用"入口从主页收起，这个页基本进不来；
   万一进来了也按默认全集画，不留空页（D340）。 */
int ui_app_visible(int *out)
{
    uint8_t mask = settings_get_app_mask();
    if ((mask & APP_MASK_ALL) == 0) mask = SET_APPS_MASK_DEFAULT;
    int n = 0;
    for (int i = 0; i < APP_SLOT_COUNT; i++) {
        if (mask & (1u << i)) out[n++] = i;
    }
    return n;
}

void ui_init(ui_t *ui)
{
    ui->page       = UI_PAGE_HOME;
    ui->home_focus = 0;
    ui->cur_doc    = -1;
    ui->write_menu_focus = 0;
    editor_init(&ui->ed);
    ime_init(&ui->ime);

    ui->lib_focus  = 0;
    ui->lib_zone   = 0;
    ui->lib_day    = 0;
    ui->cal_day    = 1;
    {
        struct tm now;
        if (time_sync_local_tm(&now)) {
            ui->cal_year  = now.tm_year + 1900;
            ui->cal_month = now.tm_mon + 1;
        } else {
            ui->cal_year  = 2026;
            ui->cal_month = 11;
        }
    }
    ui->lib_menu_open = false;
    ui->lib_menu_focus = 0;
    ui->menu_doc   = 0;
    ui->lib_confirm = -1;
    ui->exp_focus  = 0;
    ui->exp_doc    = 0;
    ui->exp_menu_open = false;
    ui->exp_menu_focus = 0;
    ui->qr_page    = 0;
    ui->set_focus  = 0;
    ui->set_wifi   = false;
    ui->set_bt     = false;
    ui->set_boot   = settings_get_boot();
    ui->idle_min   = 10;            /* D359：main 里再用 NVS 值覆盖 */
    ui->voice_on   = settings_get_voice_on();
    ui->xz_on      = settings_get_xz();
    ui->set_fuzzy  = settings_get_fuzzy();
    ui->iw_sympick = settings_get_ime_sympick();      /* [D565] 默认关 */
    ui->iw_punct   = settings_get_ime_punctfirst();   /* [D565] 默认关 */
    ui->iw_lettersel = settings_get_ime_lettersel();  /* [D586] 默认关 */
    ui->lsel_armed = 0;
    ui->swap_keys  = settings_get_keyswap();
    key_btn_set_swapped(ui->swap_keys != 0);
    ui->dbg_mode   = settings_get_dbg();   /* [D441] 调试模式（WiFi 常连 + 不待机） */
    ui->voice_busy = false;
    ui->voice_recording = false;
    ui->voice_rc   = -1;
    ui->voice_text[0] = '\0';
    ui->voice_fail_tick = 0;
    ui->lang       = LANG_ZH;
    i18n_set((lang_t)ui->lang);
    ui->font_family = font_provider_family();
    ui->font_size   = font_provider_size();
    ui->font_focus  = 0;
    ui->diag_offset = 0;
    ui->ota_focus   = 0;
    ui->ota_state   = 0;
    ui->ota_latest[0] = '\0';
    ui->wifi_focus = 0;
    ui->wifi_zone  = 0;
    ui->wifi_scan_n = 0;
    ui->wifi_pick[0] = '\0';
    ui->wifi_pass[0] = '\0';
    ui->wifi_pass_len = 0;
    ui->bt_focus   = 0;
    ui->bt_confirm = -1;
    ui->uw_focus   = 0;
    ui->uw_confirm = -1;
    ui->saved_hint = false;
    ui->saved_hint_tick = 0;
    ui->saved_hint_fresh = false;
    ui->autosave_fp = 0;
    ui->autosave_new = false;
    ui->dict_notice[0] = '\0';
    ui->dict_notice_tick = 0;
    ui->ota_notice[0] = '\0';
    ui->ota_notice_tick = 0;
    ui->doc_full = false;
    ui->force_base = false;
    /* #413 实验功能：刷新策略与洗屏状态。默认取 NVS 里的档位
       （0=默认 OTP 局刷，1=快刷 109），洗屏请求清零。 */
    ui->lab_focus = 0;    ui->rm_confirm = -1;
    ui->refresh_fast = settings_get_refresh_mode() ? 1 : 0;
    ui->wash_request = 0;
    ui->wash_running = false;

    /* 应用层入口：默认关闭，关闭时首页/设置与历史完全一致。 */
    ui->apps_on = settings_get_apps();
    ui->apps_focus = 0;
    ui->appcfg_focus = 0;
    tarot_reset(&ui->tarot);
    ui->tarot_fresh = 1;

    /* #416 排版偏移：从 NVS 取，超出范围的旧值直接夹回来。 */
    ui->xshift = settings_get_xshift();
    if (ui->xshift > XSHIFT_LIMIT)  ui->xshift = XSHIFT_LIMIT;
    if (ui->xshift < -XSHIFT_LIMIT) ui->xshift = -XSHIFT_LIMIT;

    /* #421 下屏屏保：从 NVS 取场景号，越界（旧版本值）当关闭。 */
    ui->ssaver_focus = settings_get_ssaver();
    if (ui->ssaver_focus >= OLED_FX_COUNT) ui->ssaver_focus = 0;
    ui->ssaver_top = 0;

    /* D241 锁屏内容：0=默认 logo / 1=信息综合 / 2=只待办 / 3=只天气 / 4=壁纸，越界回 0。 */
    ui->lockmode = settings_get_lockmode();
    if (ui->lockmode > 4) ui->lockmode = 0;
    ui->wp_index = settings_get_wp_index();
    ui->wp_count = wp_count();
    if (ui->wp_index >= ui->wp_count) ui->wp_index = 0;
    {
        int f = 0;
        for (int i = 0; i < 5; i++) if (render_lock_row2mode[i] == ui->lockmode) f = i;
        ui->lock_focus = f;
    }

    /* #425 待办：槽位内容走 app_todo 的 NVS，这里只清 UI 侧状态。 */
    ui->todo_focus         = 0;
    ui->todo_scroll        = 0;
    ui->todo_page          = 0;
    ui->todo_confirm       = TODO_CONFIRM_NONE;
    ui->todo_confirm_focus = 0;
    ui->voice_target       = VOICE_TARGET_EDITOR;
    ui->todo_voice_slot    = 0;
    ui->todo_notice[0]     = '\0';
    ui->todo_notice_tick   = 0;

    /* #178 打开时基线快照：PSRAM 一份，供退出时比对改动与放弃回退。 */
    ui->baseline = (undo_snap_t *)heap_caps_malloc(
        sizeof(undo_snap_t), MALLOC_CAP_SPIRAM);
    ui->baseline_valid = false;
    ui->write_confirm_open = false;
    ui->write_confirm_focus = 0;

    /* 按持久化的启动页偏好定首屏：写作 = 直接进新建空白稿；主页 = 四图标菜单。 */
    if (ui->set_boot) {
        editor_clear(&ui->ed);
        ime_cancel(&ui->ime);
        ui->cur_doc = -1;
        write_baseline_reset(ui);
        ui->page = UI_PAGE_WRITE;
    }
}

/* ── 主页 ─────────────────────────────────────────────────────────────────── */

static void lib_enter_reset(ui_t *ui);

static void home_handle(ui_t *ui, const kb_event_t *ev)
{
    const int n = home_count(ui);
    if (ui->home_focus >= n) ui->home_focus = n - 1;
    if (ui->home_focus < 0)  ui->home_focus = 0;

    switch (ev->action) {
    case KB_ACT_TAB:
    case KB_ACT_RIGHT:
    case KB_ACT_DOWN:
        ui->home_focus = (ui->home_focus + 1) % n;
        ESP_LOGI(TAG, "home focus -> %d", ui->home_focus);
        break;
    case KB_ACT_LEFT:
    case KB_ACT_UP:
        ui->home_focus = (ui->home_focus + n - 1) % n;
        ESP_LOGI(TAG, "home focus -> %d", ui->home_focus);
        break;
    case KB_ACT_NEWLINE:   // 回车确认进入
        if (ui->home_focus == 0) {
            // 写作：先进写前菜单（新建 / 打开），不在此清编辑器。
            ui->write_menu_focus = 0;
            ui->page = UI_PAGE_WRITE_MENU;
        } else {
            ui->page = home_page_at(ui, ui->home_focus);
            if (ui->page == UI_PAGE_LIBRARY) lib_enter_reset(ui);
            if (ui->page == UI_PAGE_APPS) ui->apps_focus = 0;
        }
        ESP_LOGI(TAG, "enter page %d", (int)ui->page);
        break;
    default:
        break;   // 退格/Esc/字符在主页忽略
    }
}

/* ── 写前菜单：新建 / 打开 ─────────────────────────────────────────────── */

#define WRITE_MENU_COUNT 2

static void write_menu_handle(ui_t *ui, const kb_event_t *ev)
{
    switch (ev->action) {
    case KB_ACT_TAB:
    case KB_ACT_RIGHT:
    case KB_ACT_DOWN:
        ui->write_menu_focus = (ui->write_menu_focus + 1) % WRITE_MENU_COUNT;
        break;
    case KB_ACT_LEFT:
    case KB_ACT_UP:
        ui->write_menu_focus = (ui->write_menu_focus + WRITE_MENU_COUNT - 1) % WRITE_MENU_COUNT;
        break;
    case KB_ACT_NEWLINE:
        if (ui->write_menu_focus == 0) {
            editor_clear(&ui->ed);
            ime_cancel(&ui->ime);
            ui->cur_doc = -1;          // 新建 = 未保存新稿
            write_baseline_reset(ui);
            ui->page = UI_PAGE_WRITE;
            ESP_LOGI(TAG, "write menu -> new doc");
        } else {
            ui->page = UI_PAGE_LIBRARY; // 打开：进文库选稿
            lib_enter_reset(ui);
            ESP_LOGI(TAG, "write menu -> library");
        }
        break;
    case KB_ACT_BACKSPACE:
    case KB_ACT_ESC:
        ui->page = UI_PAGE_HOME;
        break;
    default:
        break;
    }
}

/* ── 写作页 ───────────────────────────────────────────────────────────────── */

/* 全角标点映射表：半角 ASCII 符号 -> 全角码位；无映射返回 0。 */
static uint32_t fw_map_punct(char ch)
{
    switch (ch) {
    case ',':  return 0xFF0C;
    case '.':  return 0x3002;
    case ';':  return 0xFF1B;
    case ':':  return 0xFF1A;
    case '?':  return 0xFF1F;
    case '!':  return 0xFF01;
    case '(':  return 0xFF08;
    case ')':  return 0xFF09;
    case '<':  return 0x300A;
    case '>':  return 0x300B;
    case '~':  return 0xFF5E;
    case '\'': return 0x2018;
    case '"':  return 0x201C;
    default:   return 0;
    }
}

/* 全角态下把半角标点映射为全角码位；字母/数字/无映射标点原样返回。 */
static uint32_t fw_remap(const ime_t *im, char ch)
{
    if (ime_is_fullwidth(im)) {
        uint32_t m = fw_map_punct(ch);
        if (m) return m;
    }
    return (uint32_t)(uint8_t)ch;
}

/* D365 诊断：IME 计算累计耗时（候选生成 + 上屏提交），供 main 的 slow batch 打点拆账。 */
static uint32_t s_prof_ime_us = 0;
uint32_t ui_prof_ime_us(void) { return s_prof_ime_us; }
void ui_prof_reset(void) { s_prof_ime_us = 0; }
static inline void prof_add_ime(int64_t t0)
{
    s_prof_ime_us += (uint32_t)(esp_timer_get_time() - t0);
}

/* 英文句首自动大写：非中文态、本键是未按 Shift 的小写字母，且前一码位是句末或行首。
   Shift/Caps 已经由 hid 层转成大写，这里只管"该大写但没按"的情况。 */
static bool en_sentence_cap_needed(const ui_t *ui, char ch)
{
    if (ch < 'a' || ch > 'z') return false;
    if (ime_is_cn(&ui->ime) || ime_is_temp_en(&ui->ime)) return false;
    const editor_t *ed = &ui->ed;
    if (ed->caret <= 0) return true;              /* 正文开头 */
    switch (ed->buf[ed->caret - 1]) {
    case '.': case '!': case '?': case CP_NL:
    case 0x3002:   /* 。 */
    case 0xFF01:   /* ！ */
    case 0xFF1F:   /* ？ */
        return true;
    default:
        return false;
    }
}

/* 提交全局候选 slot：词组逐字上屏，单字单字上屏；随后结束会话。 */
static void commit_candidate(ui_t *ui, int slot)
{
    ime_t *im = &ui->ime;
    if (ime_cand_is_word(im, slot)) {
        int n = ime_cand_word_len(im, slot);
        for (int i = 0; i < n; i++)
            editor_type_cp(&ui->ed, ime_cand_word_cp(im, slot, i));
    } else {
        uint32_t cp = ime_cand_at(im, slot);
        if (cp) editor_type_cp(&ui->ed, cp);
    }
    int64_t t_ime = esp_timer_get_time();
    ime_pick(im, slot);
    prof_add_ime(t_ime);
}

/* 拼音会话进行中：处理一个可打印字符。 */
static void write_ime_type(ui_t *ui, char ch)
{
    ime_t *im = &ui->ime;

    /* [D586] 字母选字待选态：把这一次按键重解释成数字。
       映射表只有这一份，"qwertyuio" 顺序即第 1..9 位（与键盘顶排 1..9 对齐）。
       命中不了（按了 a/z/p 这类不在这九个里的字母）就照常往下走——
       待选用完即止，不把会话卡在某个中间态。 */
    if (ui->lsel_armed) {
        ui->lsel_armed = 0;
        static const char kSelKeys[] = "qwertyuio";
        const char lc = (char)tolower((unsigned char)ch);
        for (int i = 0; kSelKeys[i]; i++) {
            if (lc == kSelKeys[i]) { ch = (char)('1' + i); break; }
        }
    }

    /* [D565] 符号选重（默认关）：有候选时 ; 选第 2、' 选第 3，手指不必离开基准行去摸顶排数字。
       关着时 ; ' 仍按下面的"其他标点"出全角标点，与历史手感一致。
       英文补全态不接管——那里字母已经直出正文，符号应当照常当标点用。 */
    if (ui->iw_sympick && im->cand_n > 0 &&
        !ime_en_active(im) && !ime_en_plain(im) && !ime_in_assoc(im) &&
        (ch == ';' || ch == '\'')) {
        int slot = ime_page_start(im) + (ch == ';' ? 1 : 2);
        if (slot < im->cand_n) {
            commit_candidate(ui, slot);
            return;
        }
        /* 本页没有第 2/3 个候选：退回当标点用，不要静默吞键。 */
    }

    // 减号/下划线：上一页；等号/加号：下一页
    if (ch == '-' || ch == '_') { ime_page(im, -1); return; }
    if (ch == '=' || ch == '+') { ime_page(im, +1); return; }

    // 数字 1..9：选当前页第 n 个候选
    if (ch >= '1' && ch <= '9') {
        int slot = ime_page_start(im) + (ch - '1');
        ESP_LOGD(TAG, "en-digit ch='%c' en_active=%d slot=%d cand_n=%d",
                 ch, ime_en_active(im), slot, im->cand_n);
        if (ime_en_active(im)) {
            /* 英文补全：前缀已在正文，只把候选词的后缀追加上去；选词后自动补分隔空格。 */
            char suffix[16];
            int n = ime_en_commit(im, slot, suffix, sizeof(suffix));
            for (int i = 0; i < n; i++)
                editor_type_cp(&ui->ed, (uint8_t)suffix[i]);
            editor_type_cp(&ui->ed, 0x20);
            hist_reset_chain();
        } else if (ime_en_plain(im)) {
            /* 纯前缀态无候选，数字忽略。 */
            return;
        } else {
            /* [D574] 越界保护：本页候选不足 n 个时，原来会带着 slot 直接进
               commit_candidate → ime_cand_word_cp/ime_pick 越界读，表现为
               "按了个不存在的序号，候选乱跳或上屏怪字"。现在直接不吃这个键。 */
            if (slot >= im->cand_n) {
                ESP_LOGD(TAG, "digit slot %d >= cand_n %d, ignored", slot, im->cand_n);
                return;
            }
            commit_candidate(ui, slot);
        }
        return;
    }
    /* [D574] 候选态的 '0'：原来会掉到"其他标点"分支，把整串拼音 cancel 掉、
       再上屏一个全角０——现场就是"想按序号，结果拼音没了"。这里当无效键吞掉。 */
    if (ch == '0' && im->cand_n > 0 &&
        !ime_en_active(im) && !ime_en_plain(im)) {
        return;
    }
    // 空格：英文补全态 = 退出补全并输入空格；联想态 = 退出联想并输入空格；
    //       拼音会话态 = 选当前高亮候选。
    if (ch == ' ') {
        s_st_sp_recv++;
        ESP_LOGD(TAG, "en-space en_active=%d assoc=%d cand_n=%d",
                 ime_en_active(im), ime_in_assoc(im), im->cand_n);
        if (ime_en_active(im)) {
            s_st_sp_other++;
            /* 单字母前缀：空格确认这个字母本身，不接受第一个补全词——字母已直出正文，
               结束补全态并补分隔空格；继续打字母才挂多字母前缀候选。 */
            if (strlen(ime_raw(im)) <= 1) {
                ime_cancel(im);
                hist_reset_chain();
                editor_type_cp(&ui->ed, 0x20);
            } else {
                /* 英文补全态：空格接受高亮候选，只补后缀；选词后自动补分隔空格。 */
                int slot = ime_page_start(im) + im->sel;
                char suffix[16];
                int n = ime_en_commit(im, slot, suffix, sizeof(suffix));
                for (int i = 0; i < n; i++)
                    editor_type_cp(&ui->ed, (uint8_t)suffix[i]);
                editor_type_cp(&ui->ed, 0x20);
                hist_reset_chain();
            }
        } else if (ime_in_assoc(im)) {
            s_st_sp_other++;
            ime_cancel(im);
            hist_reset_chain();
            editor_type_cp(&ui->ed, 0x20);
        } else if (ime_en_plain(im)) {
            s_st_sp_other++;
            /* 英文纯前缀态：前缀已在正文，空格结束回显态并补分隔空格，下屏清屏。 */
            ime_cancel(im);
            hist_reset_chain();
            editor_type_cp(&ui->ed, 0x20);
        } else {
            int slot = ime_page_start(im) + im->sel;
            /* [D576] 会话在、但当前页没有可选候选（cand_n=0 或已翻过页）时，
               原来会带着无效 slot 直接 commit_candidate：既出不来字，
               还会把整串拼音 ime_pick 掉——现场就是"按了空格什么也没发生，
               拼音也没了"。这里先挡掉。 */
            if (slot >= im->cand_n) {
                s_st_sp_block++;
                /* [D586] 原来是直接吞掉：会话还在、但这一页没有任何候选（打了一串
                   对不上任何词的码，或翻过头），按空格什么也不发生、拼音还赖着不走。
                   标准输入法的处理是结束会话、把这次空格如实落屏——至少不白按一下。
                   攒批里已上屏的字不受影响（ime_cancel 只清组词态）。 */
                ESP_LOGW(TAG, "space: slot %d out of range (cand_n=%d), commit plain space",
                         slot, im->cand_n);
                ime_cancel(im);
                hist_reset_chain();
                editor_type_cp(&ui->ed, 0x20);
                return;
            }
            /* [D574] 这个空格马上要被当成"选词"消费掉，先打时间戳：
               万一按住时间偏长被键盘层判成长按语音、发出 SPACE_UNDO，
               ui_handle 那边凭它知道"空格已经用掉了"，不再退格。 */
            s_ime_space_tick = xTaskGetTickCount();
            s_st_sp_commit++;
            commit_candidate(ui, slot);
            /* [D581] 记一次"刚提交完中文词"，用来吞掉紧随其后的重复空格。 */
            s_just_commit_tick = xTaskGetTickCount();
        }
        return;
    }
    // 字母：英文补全/纯前缀态继续累积英文前缀；否则累积拼音
    if (isalpha((unsigned char)ch)) {
        ESP_LOGD(TAG, "en-letter ch='%c' en_active=%d en_plain=%d", ch, ime_en_active(im), ime_en_plain(im));
        if (ime_en_active(im) || ime_en_plain(im)) {
            /* 范式①：每个字母都先直出正文，再挂前缀候选；
               否则会话 active 后后续字母只进前缀不上屏，整词打完 commit 后缀为空就会丢末字母。 */
            hist_reset_chain();
            editor_type_cp(&ui->ed, fw_remap(im, ch));
            ime_en_feed(im, ch);
        } else {
            int64_t t_ime = esp_timer_get_time();
            ime_feed_letter(im, ch);
            prof_add_ime(t_ime);
        }
        return;
    }
    // 其他标点：直接上屏正文并结束会话
    /* [D565] 标点先上屏（默认关）：原来打 , . ! ? 会把半截拼音连同候选一起丢掉，
       等于白打一串拼音。开了之后先把当前高亮候选提交，再跟标点。 */
    if (ui->iw_punct && im->cand_n > 0 &&
        !ime_en_active(im) && !ime_en_plain(im) && fw_map_punct(ch) != 0) {
        /* D586 整串吃完（对齐 Pico 的 drainComposition）：原来只提交当前高亮那一个，
           多音节剩下的余码（im->rest）随后就被下面的 ime_cancel 抹掉——现场是
           "打了一长串拼音、按逗号、只出一个字、剩下的全白打"。这里按首选一路吃到底，
           攒批块也跟着落屏，最后才落标点。 */
        for (int guard = 0; guard < 16 && im->active && im->cand_n > 0; guard++) {
            int slot = ime_page_start(im) + im->sel;
            if (slot >= im->cand_n) break;
            commit_candidate(ui, slot);
        }
    }
    ime_cancel(im);
    hist_reset_chain();
    editor_type_cp(&ui->ed, fw_remap(im, ch));
}

/* 退出写作前自动保存：有内容才入库，避免误触返回丢字。返回是否真的写成功。 */
static bool write_autosave(ui_t *ui)
{
    bool has = (ui->ed.len > 0);
    if (!has) return false;
    int idx = doc_store_save_current(&ui->ed, ui->cur_doc);
    if (idx >= 0) {
        ui->cur_doc = idx;
        /* 主屏"文档已保存"浮层停用：保存结果由下屏反馈徽标「保存成功」提示。 */
        feedback_notify(FB_OK);
        ESP_LOGI(TAG, "autosave doc idx=%d", idx);
        return true;
    }
    feedback_notify(FB_ERR);
    ESP_LOGW(TAG, "autosave failed (store full?)");
    return false;
}

/* #408 内容指纹：FNV-1a 扫码位缓冲，只用于"内容有没有变过"的判断，不要求抗碰撞。 */
static uint32_t ed_fp(const editor_t *ed)
{
    uint32_t h = 2166136261u;
    const uint8_t *p = (const uint8_t *)ed->buf;
    size_t n = (size_t)ed->len * sizeof(uint32_t);
    for (size_t i = 0; i < n; i++) { h ^= p[i]; h *= 16777619u; }
    return h ? h : 1u;   /* 0 保留表示"从未落过盘" */
}

/* #408/#411 自动存盘公共体：内容指纹没变就跳过，覆盖同一篇（cur_doc 已有则原地写）。
   reason 只影响日志前缀（idle / period / standby 走各自的收尾口径）。 */
static bool autosave_commit(ui_t *ui, const char *reason)
{
    if (ui->page != UI_PAGE_WRITE || ui->ed.len <= 0) return false;
    uint32_t fp = ed_fp(&ui->ed);
    if (fp == ui->autosave_fp) return false;   /* 内容与上次落盘一致，省一次 SD 写 */

    bool was_new = (ui->cur_doc < 0);
    int idx = doc_store_save_current(&ui->ed, ui->cur_doc);
    if (idx < 0) {
        ESP_LOGW(TAG, "%s autosave failed", reason);
        return false;
    }
    ui->cur_doc     = idx;
    ui->autosave_fp = fp;
    if (was_new) ui->autosave_new = true;   /* 自动存盘替用户建了稿，记下来供"不保存"回滚 */
    ESP_LOGI(TAG, "%s autosave doc idx=%d", reason, idx);
    return true;
}

/* #408 空闲自动存盘：写稿停顿 20s 以上由主循环调用一次，成功静默不打扰。 */
bool ui_write_autosave_idle(ui_t *ui)
{
    return autosave_commit(ui, "idle");
}

/* #411 后台周期存盘：写作页每 4 分钟覆盖写一次，防断电/崩溃丢整篇。 */
bool ui_write_autosave_period(ui_t *ui)
{
    return autosave_commit(ui, "period");
}

/* #408 待机前强制存盘：不看指纹，有内容就落，防止放着待机再断电丢整篇。 */
bool ui_write_autosave_force(ui_t *ui)
{
    if (ui->page != UI_PAGE_WRITE || ui->ed.len <= 0) return false;

    bool was_new = (ui->cur_doc < 0);
    int idx = doc_store_save_current(&ui->ed, ui->cur_doc);
    if (idx < 0) {
        ESP_LOGW(TAG, "standby autosave failed");
        return false;
    }
    ui->cur_doc     = idx;
    ui->autosave_fp = ed_fp(&ui->ed);
    if (was_new) ui->autosave_new = true;
    ESP_LOGI(TAG, "standby autosave doc idx=%d", idx);
    return true;
}

/* 进稿/保存后：把当前文本存为基线，清空撤销栈与确认窗。 */
static void write_baseline_reset(ui_t *ui)
{
    if (ui->baseline) editor_snap_save(&ui->ed, ui->baseline);
    ui->baseline_valid = (ui->baseline != NULL);
    ui->autosave_fp = ed_fp(&ui->ed);   /* 基线即已落盘内容，空闲存盘据此判"有没有改动" */
    ui->autosave_new = false;           /* 基线与盘上内容一致，此前的自动建稿已成正式稿 */
    editor_undo_clear(&ui->ed);
    ui->write_confirm_open = false;
    ui->write_confirm_focus = 0;
    hist_reset_chain();   /* 换稿/落盘后不把上一份稿的末几字带进下一次成词 */
}

/* 当前文本相对打开时基线是否有未保存改动（无基线时按空稿比对）。 */
static bool write_has_unsaved(ui_t *ui)
{
    if (!ui->baseline_valid || !ui->baseline) {
        return (ui->ed.len > 0);
    }
    return !editor_snap_equal(&ui->ed, ui->baseline);
}

/* 离开写作页：save=true 先自动保存；从文库打开的回文库，新稿回主页。 */
static void write_leave(ui_t *ui, bool save)
{
    ime_set_temp_en(&ui->ime, false);   // 退出写作清临时英文武装，不带进下次进稿
    hist_reset_chain();                 // 离开写作页断字链，回来不接着上一段末尾成词
    bool from_lib = (ui->cur_doc >= 0);   // 保存前判断来源
    if (save) write_autosave(ui);
    ui->write_confirm_open = false;
    if (from_lib) {
        ui->lib_focus = ui->cur_doc;
        lib_enter_reset(ui);   // 回文库归一化：避免上次停在日历区/条目菜单/删除确认态残留
        ui->page = UI_PAGE_LIBRARY;
    } else {
        ui->page = UI_PAGE_HOME;
    }
    ESP_LOGI(TAG, "leave -> %s", from_lib ? "library" : "home");
}

static void write_exit(ui_t *ui)
{
    write_leave(ui, true);
}

/* #178 退出保存确认窗：上下/Tab 循环焦点，回车执行，Esc/退格取消留页。 */
static void write_confirm_handle(ui_t *ui, const kb_event_t *ev)
{
    switch (ev->action) {
    case KB_ACT_UP:
        ui->write_confirm_focus = (ui->write_confirm_focus + 2) % 3;
        break;
    case KB_ACT_DOWN:
    case KB_ACT_TAB:
        ui->write_confirm_focus = (ui->write_confirm_focus + 1) % 3;
        break;
    case KB_ACT_NEWLINE:
        switch (ui->write_confirm_focus) {
        case 0:   // 保存：落盘后基线更新、清撤销栈，再退出
            write_autosave(ui);
            write_baseline_reset(ui);
            write_leave(ui, false);
            break;
        case 1:   // 不保存：回退打开时基线（无基线则清空），不写盘退出
            if (ui->baseline_valid && ui->baseline)
                editor_snap_restore(&ui->ed, ui->baseline);
            else
                editor_clear(&ui->ed);
            editor_undo_clear(&ui->ed);
            /* 自动存盘替新稿建的条目不能留在文库：选了"不保存"就是一格字都不留，
               否则文库多出一份用户没确认过的稿，退出也回不到主页。 */
            if (ui->autosave_new && ui->cur_doc >= 0) {
                if (doc_store_delete(ui->cur_doc))
                    ESP_LOGI(TAG, "discard: drop autosaved doc %d", ui->cur_doc);
                else
                    ESP_LOGW(TAG, "discard: delete autosaved doc %d failed", ui->cur_doc);
                ui->cur_doc = -1;
            }
            ui->autosave_new = false;
            ui->autosave_fp  = 0;
            write_leave(ui, false);
            break;
        default:  // 取消：关窗留写作页
            ui->write_confirm_open = false;
            break;
        }
        break;
    case KB_ACT_ESC:
    case KB_ACT_BACKSPACE:
        ui->write_confirm_open = false;
        break;
    default:
        break;
    }
}

static void write_handle(ui_t *ui, const kb_event_t *ev)
{
    ime_t *im = &ui->ime;

    /* 确认窗优先接管按键，正文区输入/移动全部屏蔽。 */
    if (ui->write_confirm_open) {
        write_confirm_handle(ui, ev);
        return;
    }

    /* #255 语音会话：长按空格开始，松开结束；会话进行中屏蔽正文输入。 */
    if (ev->action == KB_ACT_VOICE_HOLD) {
        ESP_LOGI(TAG, "voice hold: on=%d configured=%d busy=%d",
                 ui->voice_on, asr_client_configured(), voice_session_busy());
        if (ui->voice_on && asr_client_configured() && !voice_session_busy()) {
            ui->voice_target = VOICE_TARGET_EDITOR;   /* #425 从待办页回来别串目标 */
            if (!voice_session_start(ui)) {
                /* D240：起不来时原来完全静默，现场表现就是“长按空格没反应”。
                   记一条 warning，串口能直接看到是任务栈没建起来还是 Key 没读到。 */
                ESP_LOGW(TAG, "voice start refused: stack or keys");
            }
        }
        return;
    }
    if (ev->action == KB_ACT_VOICE_STOP) {
        if (voice_session_busy()) voice_session_stop();
        return;
    }
    if (ui->voice_busy) {
        /* D235：录音/识别期间其它键照旧吞掉，但 ESC 必须随时能脱身——
           卡住时原来是"整个设备按什么都没反应"。 */
        if (ev->action != KB_ACT_ESC) return;
        voice_session_cancel(ui);
        ESP_LOGW(TAG, "voice cancelled by ESC");
    }

    if (ev->action == KB_ACT_IM_TOGGLE) {
        ime_toggle_mode(im);
        hist_reset_chain();   // 切语言断开中文连续字学习链，避免跨语言串链
        ESP_LOGI(TAG, "im mode -> %s", ime_is_cn(im) ? "CN" : "EN");
        return;
    }

    if (ev->action == KB_ACT_CAPS_LOCK) {
        /* Caps 只管英文态大小写锁存；中文态忽略，不干扰拼音。 */
        if (!ime_is_cn(im)) {
            hid_kb_toggle_caps_lock();
            ESP_LOGI(TAG, "caps lock -> %d", hid_kb_caps_lock());
        }
        return;
    }

    if (ev->action == KB_ACT_SHIFT_TAP) {
        /* [D586] 字母选字（输入设置里的开关，默认关）：
           候选态轻点 Shift 进入"待选"，接下来 q w e r t y u i o 依次等于第 1..9 个候选。
           动机是手不必离开基准行去够顶排数字——这是小纸 Pico 的 letterSelArmed 口径，
           待选不是"多了一个模式"，只是把这一次按键重解释成数字。
           只在真的有候选时拦截；没候选时轻点 Shift 仍是原来的临时英文武装，手感不变。 */
        if (ui->iw_lettersel && im->cand_n > 0 &&
            !ime_en_active(im) && !ime_en_plain(im) && !ime_in_assoc(im)) {
            ui->lsel_armed = ui->lsel_armed ? 0 : 1;   /* 开关式：再按一下取消 */
            ESP_LOGI(TAG, "letter-sel armed -> %d", ui->lsel_armed);
            return;
        }
        /* 中文态轻点 Shift：武装临时英文；英文补全态轻点 Shift：放弃候选、
           关闭建议条，正文已打字母原样保留。长按 Shift 配合字母出大写由
           修饰键处理，不会产生本轻点事件。 */
        if (ime_is_cn(im)) {
            ime_set_temp_en(im, true);
            ESP_LOGI(TAG, "temp en armed");
        } else if (ime_en_active(im) || ime_en_plain(im)) {
            ime_cancel(im);
            hist_reset_chain();
            ESP_LOGI(TAG, "en: shift-tap cancel suggestion");
        }
        return;
    }

    /* [D586] 字母选字待选态只对"这一次按键"有效：任何非字符按键（翻页/方向/回车/
       退格/Esc）都就地结束它，免得它漂到下一次输入，把普通字母当成数字选字。 */
    if (ui->lsel_armed && ev->action != KB_ACT_TYPE) ui->lsel_armed = 0;

    switch (ev->action) {
    case KB_ACT_TAB:
        if (im->active) ime_page(im, +1);
        break;

    case KB_ACT_DOWN:
        if (im->active) ime_page(im, +1);
        else            { hist_reset_chain(); editor_move_down(&ui->ed); }
        break;

    case KB_ACT_RIGHT:
        if (im->active) ime_move_sel(im, +1);
        else if (ev->mod & KB_MOD_ALT) { hist_reset_chain(); editor_sel_right(&ui->ed); }
        else                            { hist_reset_chain(); editor_move_right(&ui->ed); }
        break;

    case KB_ACT_UP:
        if (im->active) ime_page(im, -1);
        else            { hist_reset_chain(); editor_move_up(&ui->ed); }
        break;

    case KB_ACT_LEFT:
        if (im->active) ime_move_sel(im, -1);
        else if (ev->mod & KB_MOD_ALT) { hist_reset_chain(); editor_sel_left(&ui->ed); }
        else                            { hist_reset_chain(); editor_move_left(&ui->ed); }
        break;

    case KB_ACT_SELECT_ALL:
        if (!im->active) { hist_reset_chain(); editor_select_all(&ui->ed); }
        break;

    case KB_ACT_COPY:
        editor_copy(&ui->ed);
        break;

    case KB_ACT_UNDO:
        /* 撤销一步：先清半截输入法会话与拆字链，再弹栈恢复上一份快照。 */
        hist_reset_chain();
        ime_cancel(im);
        if (editor_undo_pop(&ui->ed))
            ESP_LOGI(TAG, "undo: restored prev snapshot");
        else
            ESP_LOGI(TAG, "undo: stack empty");
        break;

    case KB_ACT_CUT:
        hist_reset_chain();
        editor_undo_push(&ui->ed);
        editor_cut(&ui->ed);
        break;

    /* #424 Ctrl+S：就地落盘，不退出写作页、也不清半截拼音会话。
       成功后基线跟进，之后 Esc 退出不会再弹"未保存"确认窗。 */
    case KB_ACT_SAVE:
        if (write_autosave(ui)) {
            write_baseline_reset(ui);
            ESP_LOGI(TAG, "ctrl-s: manual save done");
        } else {
            ESP_LOGW(TAG, "ctrl-s: nothing to save");
        }
        break;

    case KB_ACT_PASTE:
        hist_reset_chain();
        editor_undo_push(&ui->ed);
        editor_paste(&ui->ed);
        break;

    case KB_ACT_HOME:
        if (!im->active) { hist_reset_chain(); editor_move_home(&ui->ed); }
        break;

    case KB_ACT_END:
        if (!im->active) { hist_reset_chain(); editor_move_end(&ui->ed); }
        break;

    /* D529：PgUp/PgDn 整页翻页回看——只挪视口不动光标，打字或按方向键即回到光标处。 */
    case KB_ACT_PAGE_UP:
    case KB_ACT_PAGE_DOWN:
        if (im->active) ime_cancel(im);
        {
            const int pdir = (ev->action == KB_ACT_PAGE_UP) ? -1 : +1;
            (void)editor_view_page(&ui->ed, pdir);
        }
        break;

    case KB_ACT_ESC:
        /* Esc 退出写作：半截会话一并清掉。相对打开时基线有改动则弹保存确认窗，
           无改动直接退出；放弃英文候选用轻点 Shift 或直接打标点，不占用 Esc。 */
        ime_cancel(im);
        hist_reset_chain();
        editor_view_follow(&ui->ed);   /* D529：退出前把浏览态复位，下次进写作页从光标处看 */
        if (write_has_unsaved(ui)) {
            ui->write_confirm_open = true;
            ui->write_confirm_focus = 0;
            ESP_LOGI(TAG, "esc: unsaved changes, open confirm");
        } else {
            write_exit(ui);
        }
        break;

    case KB_ACT_TYPE:
        if (im->active) {
            /* 会话内：选词上屏/标点直出才改正文（整词一步）；纯累积拼音、翻页不发正文，
               不压撤销快照——旧写法每键压一份整文快照，且环形栈满后要搬移 1.25MB。 */
            char c = ev->ch;
            bool text_change = true;
            if (isalpha((unsigned char)c))                       text_change = false;
            else if (c == '-' || c == '_' || c == '=' || c == '+') text_change = false;
            /* D450：英文纯前缀态按 1..9 被 write_ime_type 直接忽略（无候选可选），
               别在这儿白压一份 83KB 整文快照——它只会挤掉真正的撤销历史。 */
            else if (c >= '1' && c <= '9' && ime_en_plain(im))     text_change = false;
            if (text_change) editor_undo_push(&ui->ed);
            write_ime_type(ui, c);
        } else if (ime_is_temp_en(im)) {
            ime_set_temp_en(im, false);   // 临时英文：一键上屏后自动回中文
            hist_reset_chain();
            editor_undo_push(&ui->ed);
            editor_type_cp(&ui->ed, fw_remap(im, ev->ch));
        } else if (ime_is_cn(im) && isalpha((unsigned char)ev->ch)) {
            ESP_LOGD(TAG, "cn-feed-letter ch='%c' temp_en=%d", ev->ch, ime_is_temp_en(im));
            int64_t t_ime = esp_timer_get_time();
            ime_feed_letter(im, ev->ch);
            prof_add_ime(t_ime);
        } else if (!ime_is_cn(im) && isalpha((unsigned char)ev->ch)) {
            /* 英文预测补全：字母先直出正文，再挂前缀候选（无匹配则不进会话）。
               句首/句号后自动转大写，省掉专门按 Shift。 */
            ESP_LOGD(TAG, "en-first ch='%c'", ev->ch);
            hist_reset_chain();
            editor_undo_push(&ui->ed);
            uint32_t c = fw_remap(im, ev->ch);
            if (en_sentence_cap_needed(ui, ev->ch)) c = (uint32_t)(ev->ch - 'a' + 'A');
            editor_type_cp(&ui->ed, c);
            ime_en_feed(im, ev->ch);
        } else {
            /* [D581] 重复空格拦截：刚提交完中文词 600ms 内又来一个空格，
               而这个空格既不属于英文补全也不属于联想态——那它就是"没看见字、又按了一次"。
               局刷波形约 487ms，这段时间里主屏看起来毫无反应，用户必然会补按；
               补按出来的字符既弄脏正文、又坐实了"第一次真的失败"的错觉。吞掉它。 */
            if (ev->ch == ' ' && s_just_commit_tick != 0 &&
                (int32_t)(xTaskGetTickCount() - s_just_commit_tick) < (int32_t)pdMS_TO_TICKS(SP_DUP_WIN_MS)) {
                s_st_sp_dup++;
                s_just_commit_tick = 0;   /* 只吞一次，避免把后面真的想打的空格也吃掉 */
                ESP_LOGD(TAG, "space: dup after commit, swallowed");
                break;
            }
            hist_reset_chain();
            editor_undo_push(&ui->ed);
            editor_type_cp(&ui->ed, fw_remap(im, ev->ch));
        }
        break;

    case KB_ACT_BACKSPACE_REP:
        /* [D568] 长按连删只在当前段落内收手：到段首（前一字符是换行）或文首就停。
           否则一口气会把换行删掉、把上一段并过来继续吃，松手才发现毁了两段；
           而并段会让整屏重排，中途卡一下再接着删，手感也像"节奏重新算了一遍"。
           拼音/英文补全会话里删的是缓冲不是正文，不做段落判断。 */
        if (!im->active && !ime_en_active(im) && !ime_en_plain(im) &&
            !ui->ed.sel_active &&
            (ui->ed.caret <= 0 || ui->ed.buf[ui->ed.caret - 1] == '\n')) {
            hid_kb_cancel_backspace_repeat();
            break;
        }
        __attribute__((fallthrough));
    case KB_ACT_BACKSPACE:
        if (ime_en_active(im) || ime_en_plain(im)) {
            /* 英文补全/纯前缀态：撤正文末字母，前缀同步回退；前缀空则结束会话。 */
            hist_reset_chain();
            editor_undo_push(&ui->ed);
            editor_backspace(&ui->ed);
            ime_en_backspace(im);
        } else if (im->active) {
            bool undo = false;
            ime_backspace_ex(im, &undo);
            if (undo) {   // 撤回拆字会话刚上屏的字
                hist_reset_chain();   // 正文少了一字，前一字链不再与后续输入连续
                editor_undo_push(&ui->ed);
                editor_backspace(&ui->ed);
            }
        } else {
            hist_reset_chain();
            editor_undo_push(&ui->ed);
            editor_backspace(&ui->ed);
        }
        break;

    case KB_ACT_DEL:
        if (!im->active) {
            hist_reset_chain();
            editor_undo_push(&ui->ed);
            editor_delete_forward(&ui->ed);
        }
        break;

    /* [D565] Ctrl+Backspace：正文按词退格。拼音/英文补全会话中退回普通退格，
       免得"按词删"把还没上屏的拼音串弄乱；会话外才是真正的整词删除。 */
    case KB_ACT_DEL_WORD:
        if (ime_en_active(im) || ime_en_plain(im)) {
            hist_reset_chain();
            editor_undo_push(&ui->ed);
            editor_backspace(&ui->ed);
            ime_en_backspace(im);
        } else if (im->active) {
            bool undo = false;
            ime_backspace_ex(im, &undo);
            if (undo) {
                hist_reset_chain();
                editor_undo_push(&ui->ed);
                editor_backspace(&ui->ed);
            }
        } else {
            hist_reset_chain();
            editor_undo_push(&ui->ed);
            editor_backspace_word(&ui->ed);
            ESP_LOGI(TAG, "del word");
        }
        break;

    case KB_ACT_NEWLINE:
        editor_undo_push(&ui->ed);
        if (ime_en_active(im) || ime_en_plain(im)) {
            /* 英文补全/纯前缀态：前缀已在正文，回车仅退出会话并换行，不重复上屏。 */
            ime_cancel(im);
            hist_reset_chain();
            editor_newline(&ui->ed);
        } else if (im->active) {
            // 兜底：把拼音串当作英文字母原样上屏，结束会话
            const char *raw = ime_raw(im);
            while (*raw) editor_type_cp(&ui->ed, (uint32_t)*raw++);
            ime_cancel(im);
            hist_reset_chain();
        } else {
            hist_reset_chain();
            editor_newline(&ui->ed);
        }
        break;

    default:
        break;   // 正文区光标移动 / 选区见 #60/#61
    }

    /* ④ 按当前光标前正文尾部刷新上下文字对表（光标移动/增删后跟随更新）。 */
    adopt_context_sync(ui->ed.buf, ui->ed.len, ui->ed.caret);

    ui->doc_full = editor_is_full(&ui->ed);
}

/* ── 文库页：左列表（doc_store 真实条目），右日历（占位） ──────────────────── */

/* 某月天数（含闰年 2 月）。 */
static int days_in_month(int year, int month)
{
    static const int dim[12] = {31,28,31,30,31,30,31,31,30,31,30,31};
    if (month < 1 || month > 12) return 31;
    int d = dim[month - 1];
    if (month == 2 && ((year % 4 == 0 && year % 100 != 0) || year % 400 == 0))
        d = 29;
    return d;
}

/* 日历翻月：delta=-1 上月，+1 下月；跨年进位，选中日超出当月天数则收回月末。 */
static void cal_shift_month(ui_t *ui, int delta)
{
    int m = ui->cal_month + delta;
    int y = ui->cal_year;
    while (m < 1)  { m += 12; y -= 1; }
    while (m > 12) { m -= 12; y += 1; }
    ui->cal_month = m;
    ui->cal_year  = y;
    int dim = days_in_month(y, m);
    if (ui->cal_day > dim) ui->cal_day = dim;
}

/* 日历按天步进：delta 天（上/下键 ±7，左/右键 ±1）。走出月首/月末时跨到相邻月，
 * 上月落月末、下月落 1 号——纯方向键即可翻月，不依赖 Shift 修饰键。 */
static void cal_step_day(ui_t *ui, int delta)
{
    int dim = days_in_month(ui->cal_year, ui->cal_month);
    int nd = ui->cal_day + delta;
    if (nd < 1) {
        cal_shift_month(ui, -1);
        ui->cal_day = days_in_month(ui->cal_year, ui->cal_month);
    } else if (nd > dim) {
        cal_shift_month(ui, +1);
        ui->cal_day = 1;
    } else {
        ui->cal_day = nd;
    }
}

/* 进入文库页时归一化子状态：默认落在列表、无弹出菜单/确认态。 */
static void lib_enter_reset(ui_t *ui)
{
    ui->lib_zone      = 0;
    ui->lib_menu_open = false;
    ui->lib_confirm   = -1;
}

static void library_handle(ui_t *ui, const kb_event_t *ev)
{
    int cnt = doc_store_filtered_count(ui->cal_year, ui->cal_month, ui->lib_day);
    if (ui->lib_focus >= cnt) ui->lib_focus = cnt - 1;
    if (ui->lib_focus < 0)    ui->lib_focus = 0;

    /* ── 删除确认态：回车确认删除，Backspace/Esc 取消 ── */
    if (ui->lib_confirm >= 0) {
        switch (ev->action) {
        case KB_ACT_NEWLINE:
            doc_store_delete(ui->lib_confirm);
            feedback_notify(FB_DEL);
            ui->lib_menu_open = false;
            ui->lib_confirm = -1;
            int c2 = doc_store_filtered_count(ui->cal_year, ui->cal_month, ui->lib_day);
            if (ui->lib_focus >= c2) ui->lib_focus = c2 - 1;
            if (ui->lib_focus < 0)   ui->lib_focus = 0;
            break;
        case KB_ACT_BACKSPACE:
        case KB_ACT_ESC:
            ui->lib_confirm = -1;
            ESP_LOGI(TAG, "lib delete cancelled");
            break;
        default:
            break;
        }
        return;
    }

    /* ── 条目小菜单态：打开 / 删除 ── */
    if (ui->lib_menu_open) {
        switch (ev->action) {
        case KB_ACT_UP:
            ui->lib_menu_focus = (ui->lib_menu_focus + 1) % 2;
            break;
        case KB_ACT_DOWN:
        case KB_ACT_TAB:
            ui->lib_menu_focus = (ui->lib_menu_focus + 1) % 2;
            break;
        case KB_ACT_NEWLINE:
            if (ui->lib_menu_focus == 0) {              // 打开
                int idx = ui->menu_doc;
                if (doc_store_load(idx, &ui->ed)) {
                    ime_cancel(&ui->ime);
                    ui->cur_doc = idx;
                    write_baseline_reset(ui);
                    ui->page    = UI_PAGE_WRITE;
                    ui->lib_menu_open = false;
                    ESP_LOGI(TAG, "open doc %d", idx);
                }
            } else {                                    // 删除 → 二次确认
                ui->lib_confirm = ui->menu_doc;
                ESP_LOGI(TAG, "lib confirm delete doc %d", ui->lib_confirm);
            }
            break;
        case KB_ACT_BACKSPACE:
        case KB_ACT_ESC:
            ui->lib_menu_open = false;
            ESP_LOGI(TAG, "lib menu closed");
            break;
        default:
            break;
        }
        return;
    }

    /* ── 普通列表 / 日历态 ── */
    switch (ev->action) {
    case KB_ACT_TAB:
        ui->lib_zone = !ui->lib_zone;
        if (ui->lib_zone == 1) {
            ui->lib_day = ui->cal_day;   // 进日历：按当前选中日
        } else {
            ui->lib_day = 0;             // 回列表：显示全部文稿，丢弃日期筛选
        }
        ESP_LOGI(TAG, "lib zone -> %d, day %d", ui->lib_zone, ui->lib_day);
        break;

    case KB_ACT_UP:
    case KB_ACT_DOWN:
        if (ui->lib_zone == 0) {
            if (cnt > 0)
                ui->lib_focus = (ui->lib_focus + (ev->action == KB_ACT_UP ? cnt - 1 : 1)) % cnt;
        } else {
            cal_step_day(ui, ev->action == KB_ACT_UP ? -7 : 7);
            ui->lib_day = ui->cal_day;
        }
        break;

    case KB_ACT_LEFT:
    case KB_ACT_RIGHT:
        if (ui->lib_zone == 1) {
            cal_step_day(ui, ev->action == KB_ACT_LEFT ? -1 : 1);
            ui->lib_day = ui->cal_day;   // 选日触发左侧筛选
        }
        break;

    case KB_ACT_NEWLINE:
        if (ui->lib_zone == 0 && cnt > 0) {
            ui->menu_doc = doc_store_filtered_idx(ui->cal_year, ui->cal_month, ui->lib_day, ui->lib_focus);
            ui->lib_menu_open = true;
            ui->lib_menu_focus = 0;
            ESP_LOGI(TAG, "lib menu open doc %d", ui->menu_doc);
        } else if (ui->lib_zone == 1) {
            // 日历态回车：确认选中日，进入当日列表（按该日筛选）
            ui->lib_day  = ui->cal_day;
            ui->lib_zone = 0;
            ESP_LOGI(TAG, "lib calendar confirm -> list, day %d", ui->lib_day);
        }
        break;

    case KB_ACT_ESC:
        ui->page = UI_PAGE_HOME;
        ESP_LOGI(TAG, "back to home");
        break;
    default:
        break;
    }
}

/* ── 导出页：项目列表 + 二维码方式（占位） ──────────────────────────────── */

static void export_handle(ui_t *ui, const kb_event_t *ev)
{
    int cnt = doc_store_count();
    if (ui->exp_focus >= cnt) ui->exp_focus = cnt - 1;
    if (ui->exp_focus < 0)    ui->exp_focus = 0;

    /* ── 方式弹窗态：二维码 / WiFi ── */
    if (ui->exp_menu_open) {
        switch (ev->action) {
        case KB_ACT_UP:
            ui->exp_menu_focus = (ui->exp_menu_focus + 1) % 2;
            break;
        case KB_ACT_DOWN:
        case KB_ACT_TAB:
            ui->exp_menu_focus = (ui->exp_menu_focus + 1) % 2;
            break;
        case KB_ACT_NEWLINE:
            if (ui->exp_menu_focus == 0) {
                qr_view_load_doc(ui->exp_doc);
                ui->exp_menu_open = false;
                ui->qr_page = 0;
                ui->page = UI_PAGE_QR;
                ESP_LOGI(TAG, "export doc %d -> QR page", ui->exp_doc);
            } else {
                wifi_ap_start();
                load_ap_qr_pair("/");
                ui->exp_menu_open = false;
                ui->page = UI_PAGE_WIFI_EXPORT;
                ESP_LOGI(TAG, "export doc %d -> WiFi AP page", ui->exp_doc);
            }
            break;
        case KB_ACT_BACKSPACE:
        case KB_ACT_ESC:
            ui->exp_menu_open = false;
            ESP_LOGI(TAG, "export menu closed");
            break;
        default:
            break;
        }
        return;
    }

    /* ── 文稿列表态 ── */
    switch (ev->action) {
    case KB_ACT_UP:
        if (cnt > 0)
            ui->exp_focus = (ui->exp_focus + cnt - 1) % cnt;
        break;
    case KB_ACT_DOWN:
    case KB_ACT_TAB:
        if (cnt > 0)
            ui->exp_focus = (ui->exp_focus + 1) % cnt;
        break;
    case KB_ACT_NEWLINE:
        if (cnt > 0) {
            ui->exp_doc = ui->exp_focus;
            ui->exp_menu_open = true;
            ui->exp_menu_focus = 0;
            ESP_LOGI(TAG, "export menu open doc %d", ui->exp_doc);
        }
        break;
    case KB_ACT_BACKSPACE:
    case KB_ACT_ESC:
        ui->page = UI_PAGE_HOME;
        ESP_LOGI(TAG, "back to home");
        break;
    default:
        break;
    }
}

/* ── 二维码展示页：左右/上下翻页；Esc/退格返回导出页 ──────────────────────── */

static void qr_handle(ui_t *ui, const kb_event_t *ev)
{
    int pages = qr_view_pages();
    switch (ev->action) {
    case KB_ACT_RIGHT:
    case KB_ACT_DOWN:
    case KB_ACT_TAB:
        if (ui->qr_page < pages - 1) ui->qr_page++;
        break;
    case KB_ACT_LEFT:
    case KB_ACT_UP:
        if (ui->qr_page > 0) ui->qr_page--;
        break;
    case KB_ACT_BACKSPACE:
    case KB_ACT_ESC:
        ui->page = UI_PAGE_EXPORT;
        ESP_LOGI(TAG, "QR page back to export");
        break;
    default:
        break;
    }
}

/* ── D338 设置一级：只放 6 个分组，条目全部下沉一级 ─────────────────────────
 * 原来 12 项被 6 行一页切成两页，"字体 / 语言"这类常改项正好掉在第二页；
 * 分组后根页一屏放下（不再出现翻页角标），每组二级页只有 2~5 行。
 * 校准类（排版偏移 / 反转按键 / 刷新策略 / 洗屏）不在任何日常组里，
 * 只挂在 系统 → 工程模式（需连按确认键 3 次）。 */

#define SET_PAGE_SIZE  6

static void settings_handle(ui_t *ui, const kb_event_t *ev)
{
    switch (ev->action) {
    case KB_ACT_UP:
        ui->set_focus = (ui->set_focus + SET_ITEM_COUNT - 1) % SET_ITEM_COUNT;
        break;
    case KB_ACT_DOWN:
    case KB_ACT_TAB:
        ui->set_focus = (ui->set_focus + 1) % SET_ITEM_COUNT;
        break;
    case KB_ACT_NEWLINE:
        switch (ui->set_focus) {
        case 0: ui->conn_focus   = 0; ui->page = UI_PAGE_CONN;     break;
        case 1: ui->input_focus  = 0; ui->page = UI_PAGE_INPUT;    break;
        case 2: ui->screen_focus = 0; ui->page = UI_PAGE_SCREEN;   break;
        case 3: /* 密钥页：进页即开热点并挂好双码，手机扫码就能填，不必再按回车。 */
            ui->vk_focus = 0;
            wifi_ap_start();
            load_ap_qr_pair("/cfg");
            ui->page = UI_PAGE_VOICEKEY;
            break;
        case 4: ui->appcfg_focus = 0; ui->page = UI_PAGE_APPCFG;   break;
        case 5: ui->sys_focus    = 0; ui->eng_press = 0; ui->page = UI_PAGE_SYS; break;
        }
        ESP_LOGI(TAG, "set -> group %d", ui->set_focus);
        break;
    case KB_ACT_BACKSPACE:
    case KB_ACT_ESC:
        ui->page = UI_PAGE_HOME;
        ESP_LOGI(TAG, "back to home");
        break;
    default:
        break;
    }
}

/* ── D336 USB 文件传输页：唯一操作就是"关闭"───────────────────────────────
 * 卸卡/装 USB 栈是阻塞动作，不在这里做——这里只置请求位，由主循环同步执行，
 * 保证"点关闭"一定会被真正执行（D336 的任务+互斥版本卡死过一次）。
 * Enter = 关闭（READY）/ 重试（失败、无卡）；Esc = 关闭并退回"连接"组（D338）。 */
static void usb_handle(ui_t *ui, const kb_event_t *ev)
{
    if (ev->action != KB_ACT_NEWLINE && ev->action != KB_ACT_ESC &&
        ev->action != KB_ACT_BACKSPACE) {
        return;
    }
    usb_msc_state_t st = usb_msc_state();

    /* 电脑仍"占着"介质（Windows 挂载后未安全弹出）：拒绝断开，屏上换提示。 */
    if (st == USB_MSC_READY && usb_msc_host_hold()) {
        ui->usb_warn = true;
        ESP_LOGW(TAG, "usb close refused: host holds medium");
        return;
    }
    ui->usb_warn = false;

    if (ev->action == KB_ACT_NEWLINE && st != USB_MSC_READY) {
        ui->usb_start_req = true;          /* 上次失败/没卡：回车重试 */
        ESP_LOGI(TAG, "usb retry requested");
        return;
    }
    ui->usb_close_req = true;              /* 断开并退回"连接"组 */
    ESP_LOGI(TAG, "usb close requested (state %d)", (int)st);
}

/* ── D338 六个分组二级页 ──────────────────────────────────────────────────
 * 统一形态：上下移动焦点、回车进下一级、Esc 退回设置根页并把焦点落回本组。
 * 只有"开关型"的行（语言 / 模糊音 / 启动页 / 应用入口 / 语音开关）原地切换。 */

#define CONN_ITEM_COUNT    3
#define INPUT_ITEM_COUNT   6
#define INPUTADV_ITEM_COUNT 3
#define SCREEN_ITEM_COUNT  2
#define VK_ITEM_COUNT      1
#define SYS_ITEM_COUNT     6
#define APPCFG_ITEM_COUNT  (1 + APP_SLOT_COUNT)   /* D339：入口开关 + 5 个应用 */

/* 连接：WiFi / 蓝牙 / USB 文件传输 */
static void conn_handle(ui_t *ui, const kb_event_t *ev)
{
    switch (ev->action) {
    case KB_ACT_UP:
    case KB_ACT_TAB:
        ui->conn_focus = (ui->conn_focus + CONN_ITEM_COUNT - 1) % CONN_ITEM_COUNT;
        break;
    case KB_ACT_DOWN:
        ui->conn_focus = (ui->conn_focus + 1) % CONN_ITEM_COUNT;
        break;
    case KB_ACT_NEWLINE:
        if (ui->conn_focus == 0) {
            ui->wifi_focus = 0;
            ui->wifi_listed = 0;        /* 进页不自动列 AP，点了扫描才出 */
            /* 进页即开热点并挂好双码：不想用屏上键盘时，手机扫码直接配网。 */
            wifi_ap_start();
            load_ap_qr_pair("/setup");
            ui->page = UI_PAGE_WIFI;
        } else if (ui->conn_focus == 1) {
            ui->bt_focus = 0;
            ui->bt_listed = 0;          /* 进页不自动扫描，等用户点"扫描" */
            ui->page = UI_PAGE_BT;
        } else {
            /* USB：只置请求位，卸卡/装栈由主循环同步做（阻塞动作不进按键处理）。 */
            ui->usb_warn = false;
            ui->usb_close_req = false;
            ui->usb_start_req = true;
            ui->page = UI_PAGE_USB;
        }
        ESP_LOGI(TAG, "conn -> %d", ui->conn_focus);
        break;
    case KB_ACT_BACKSPACE:
    case KB_ACT_ESC:
        ui->page = UI_PAGE_SETTINGS;
        ui->set_focus = 0;
        break;
    default:
        break;
    }
}

/* 输入：语言 / 模糊音 / 个人词库 / 字体 / 输入习惯
   [D565] 第 6 行是新增的「输入习惯」子页：会改变打字节奏的开关一律放进去，
   输入页本身保持 6 行一屏放下（屏高 272、行距 35，6 行刚好不溢出）。 */
static void input_handle(ui_t *ui, const kb_event_t *ev)
{
    switch (ev->action) {
    case KB_ACT_UP:
    case KB_ACT_TAB:
        ui->input_focus = (ui->input_focus + INPUT_ITEM_COUNT - 1) % INPUT_ITEM_COUNT;
        break;
    case KB_ACT_DOWN:
        ui->input_focus = (ui->input_focus + 1) % INPUT_ITEM_COUNT;
        break;
    case KB_ACT_NEWLINE:
        switch (ui->input_focus) {
        case 0:
            ui->lang = ui->lang == LANG_ZH ? LANG_EN : LANG_ZH;
            i18n_set((lang_t)ui->lang);
            ESP_LOGI(TAG, "lang -> %d", ui->lang);
            break;
        case 1:
            ui->set_fuzzy = ui->set_fuzzy ? 0 : 1;
            settings_set_fuzzy(ui->set_fuzzy);
            ESP_LOGI(TAG, "fuzzy -> %d", ui->set_fuzzy);
            break;
        case 2:
            /* [D474] 语音输入开关从「密钥」组挪进输入组：它本质是输入法的一个开关。 */
            ui->voice_on = ui->voice_on ? 0 : 1;
            settings_set_voice_on(ui->voice_on);
            ESP_LOGI(TAG, "voice_on -> %d", ui->voice_on);
            break;
        case 3:
            ui->uw_focus = 0;
            ui->uw_confirm = -1;
            ui->page = UI_PAGE_USER_WORDS;
            break;
        case 4:
            ui->font_focus = 0;
            ui->page = UI_PAGE_FONT;
            break;
        case 5:
            /* [D565] 输入习惯子页：符号选重 / 标点先上屏，默认全关。 */
            ui->inputadv_focus = 0;
            ui->page = UI_PAGE_INPUTADV;
            break;
        }
        break;
    case KB_ACT_BACKSPACE:
    case KB_ACT_ESC:
        ui->page = UI_PAGE_SETTINGS;
        ui->set_focus = 1;
        break;
    default:
        break;
    }
}

/* [D565] 输入习惯：只放"会改变打字节奏"的开关，默认全关（历史手感不变）。
   符号选重：有候选时 ; 选第 2、' 选第 3（无候选仍是全角标点）。
   标点先上屏：打 , . ! ? 时先把当前高亮候选上屏，再跟标点（原来会丢弃半截拼音）。 */
static void inputadv_handle(ui_t *ui, const kb_event_t *ev)
{
    switch (ev->action) {
    case KB_ACT_UP:
    case KB_ACT_TAB:
        ui->inputadv_focus = (ui->inputadv_focus + INPUTADV_ITEM_COUNT - 1) % INPUTADV_ITEM_COUNT;
        break;
    case KB_ACT_DOWN:
        ui->inputadv_focus = (ui->inputadv_focus + 1) % INPUTADV_ITEM_COUNT;
        break;
    case KB_ACT_NEWLINE:
        if (ui->inputadv_focus == 0) {
            ui->iw_sympick = ui->iw_sympick ? 0 : 1;
            settings_set_ime_sympick(ui->iw_sympick);
            ESP_LOGI(TAG, "ime sympick -> %d", ui->iw_sympick);
        } else if (ui->inputadv_focus == 1) {
            ui->iw_punct = ui->iw_punct ? 0 : 1;
            settings_set_ime_punctfirst(ui->iw_punct);
            ESP_LOGI(TAG, "ime punctfirst -> %d", ui->iw_punct);
        } else {
            /* [D586] 字母选字：候选态轻点 Shift 后 q..o 选第 1..9 个候选。 */
            ui->iw_lettersel = ui->iw_lettersel ? 0 : 1;
            settings_set_ime_lettersel(ui->iw_lettersel);
            if (!ui->iw_lettersel) ui->lsel_armed = 0;
            ESP_LOGI(TAG, "ime lettersel -> %d", ui->iw_lettersel);
        }
        break;
    case KB_ACT_BACKSPACE:
    case KB_ACT_ESC:
        ui->page = UI_PAGE_INPUT;
        ui->input_focus = 5;      /* 退回时焦点落回「输入习惯」这一行 */
        break;
    default:
        break;
    }
}

/* 屏幕：锁屏内容 / 下屏屏保（只放日常会动的外观项，校准项在 系统→工程模式） */
static void screen_handle(ui_t *ui, const kb_event_t *ev)
{
    switch (ev->action) {
    case KB_ACT_UP:
    case KB_ACT_TAB:
        ui->screen_focus = (ui->screen_focus + SCREEN_ITEM_COUNT - 1) % SCREEN_ITEM_COUNT;
        break;
    case KB_ACT_DOWN:
        ui->screen_focus = (ui->screen_focus + 1) % SCREEN_ITEM_COUNT;
        break;
    case KB_ACT_NEWLINE:
        if (ui->screen_focus == 0) {
            /* D241 锁屏内容：默认 logo / 壁纸 / 信息综合 / 只待办 / 只天气（全靠手动，不自动切） */
            ui->lockmode = settings_get_lockmode();
            if (ui->lockmode > 4) ui->lockmode = 0;
            ui->wp_count = wp_rescan();          /* 进页重扫 SD，拔插卡后不用重启 */
            ui->wp_index = settings_get_wp_index();
            if (ui->wp_index >= ui->wp_count) ui->wp_index = 0;
            for (int i = 0; i < 5; i++)
                if (render_lock_row2mode[i] == ui->lockmode) ui->lock_focus = i;
            ui->page = UI_PAGE_LOCKMODE;
            ESP_LOGI(TAG, "enter lockmode page, mode=%d wp=%d/%d",
                     ui->lockmode, ui->wp_index, ui->wp_count);
        } else {
            /* #421 下屏屏保：进页即在下屏起播当前选中的动效，翻列表换场景 */
            ui->ssaver_focus = settings_get_ssaver();
            if (ui->ssaver_focus >= OLED_FX_COUNT) ui->ssaver_focus = 0;
            ui->ssaver_top = 0;
            if (ui->ssaver_focus >= SSAVER_VISIBLE) ui->ssaver_top = ui->ssaver_focus - SSAVER_VISIBLE + 1;
            ui->page = UI_PAGE_SSAVER;
            ESP_LOGI(TAG, "enter ssaver page, idx=%d", ui->ssaver_focus);
        }
        break;
    case KB_ACT_BACKSPACE:
    case KB_ACT_ESC:
        ui->page = UI_PAGE_SETTINGS;
        ui->set_focus = 2;
        break;
    default:
        break;
    }
}

/* 语音与密钥：所有 Key 只从这里进（屏上只看状态，实际填写走热点网页） */
static void voicekey_handle(ui_t *ui, const kb_event_t *ev)
{
    switch (ev->action) {
    case KB_ACT_UP:
    case KB_ACT_TAB:
        ui->vk_focus = (ui->vk_focus + VK_ITEM_COUNT - 1) % VK_ITEM_COUNT;
        break;
    case KB_ACT_DOWN:
        ui->vk_focus = (ui->vk_focus + 1) % VK_ITEM_COUNT;
        break;
    case KB_ACT_NEWLINE:
        /* [D474] 只剩「密钥」一项，回车直接进密钥页。 */
        ui->page = UI_PAGE_KEYS;         /* 密钥页里回车才开热点 */
        ESP_LOGI(TAG, "enter keys page");
        break;
    case KB_ACT_BACKSPACE:
    case KB_ACT_ESC:
        ui->page = UI_PAGE_SETTINGS;
        ui->set_focus = 3;
        break;
    default:
        break;
    }
}

/* 应用：0 = 主页"应用"入口总开关；1..6 = 各应用在应用页显示 / 隐藏（D339/D383）。
   D340：把最后一项也关掉 = 全关，等价于把主页「应用」入口收起（不留空页）；
   之后再把入口打开，掩码回到默认全集，等于"重新打开就全部显示"。 */

/* 入口开关落地：写 NVS、夹主页焦点；从关到开时若掩码已全空则回默认全集。 */
static void apps_entry_apply(ui_t *ui, int on)
{
    ui->apps_on = on ? 1 : 0;
    settings_set_apps((uint8_t)ui->apps_on);
    if (ui->apps_on && (settings_get_app_mask() & APP_MASK_ALL) == 0) {
        settings_set_app_mask(SET_APPS_MASK_DEFAULT);
        ESP_LOGI(TAG, "app mask reset to default on entry open");
    }
    if (ui->home_focus >= home_count(ui)) ui->home_focus = home_count(ui) - 1;
    feedback_notify(FB_OK);
    ESP_LOGI(TAG, "apps entry -> %d", ui->apps_on);
}

static void appcfg_handle(ui_t *ui, const kb_event_t *ev)
{
    switch (ev->action) {
    case KB_ACT_UP:
    case KB_ACT_TAB:
        ui->appcfg_focus = (ui->appcfg_focus + APPCFG_ITEM_COUNT - 1) % APPCFG_ITEM_COUNT;
        break;
    case KB_ACT_DOWN:
        ui->appcfg_focus = (ui->appcfg_focus + 1) % APPCFG_ITEM_COUNT;
        break;
    case KB_ACT_NEWLINE:
        if (ui->appcfg_focus == 0) {
            apps_entry_apply(ui, !ui->apps_on);
        } else {
            /* 行号 1..6 对应位 0..5 */
            const int bit = ui->appcfg_focus - 1;
            uint8_t mask = settings_get_app_mask();
            uint8_t next = (uint8_t)(mask ^ (1u << bit));
            settings_set_app_mask(next);
            if ((next & APP_MASK_ALL) == 0) {
                /* 全关：连主页入口一起收起，避免留下一个空目录。 */
                apps_entry_apply(ui, 0);
                ESP_LOGI(TAG, "app mask empty -> hide apps entry");
                break;
            }
            feedback_notify(FB_OK);
            /* 可见条目变少时把应用页焦点收进范围 */
            int map[APP_SLOT_COUNT];
            int n = ui_app_visible(map);
            if (ui->apps_focus >= n) ui->apps_focus = n - 1;
            ESP_LOGI(TAG, "app mask -> 0x%02X (bit %d %s)", next, bit,
                     (next & (1u << bit)) ? "on" : "off");
        }
        break;
    case KB_ACT_BACKSPACE:
    case KB_ACT_ESC:
        ui->page = UI_PAGE_SETTINGS;
        ui->set_focus = 4;
        break;
    default:
        break;
    }
}

/* 系统：启动页 / 系统信息 / 在线升级 / 日志诊断 / 工程模式（连按三次才进） */
static void sys_handle(ui_t *ui, const kb_event_t *ev)
{
    switch (ev->action) {
    case KB_ACT_UP:
    case KB_ACT_TAB:
        ui->sys_focus = (ui->sys_focus + SYS_ITEM_COUNT - 1) % SYS_ITEM_COUNT;
        ui->eng_press = 0;
        break;
    case KB_ACT_DOWN:
        ui->sys_focus = (ui->sys_focus + 1) % SYS_ITEM_COUNT;
        ui->eng_press = 0;
        break;
    case KB_ACT_NEWLINE:
        switch (ui->sys_focus) {
        case 0:
            ui->set_boot = ui->set_boot ? 0 : 1;
            settings_set_boot(ui->set_boot);
            break;
        case 1:
            /* D368：待机时长挪到「启动页」下面；0(永不) → 5 → 10 → 20 → 30 → 60 循环。 */
            {
                static const uint8_t steps[6] = { 0, 5, 10, 20, 30, 60 };
                int k = 0;
                for (int i = 0; i < 6; i++) if (steps[i] == ui->idle_min) { k = i; break; }
                k = (k + 1) % 6;
                ui->idle_min = steps[k];
                settings_set_idle_min((uint8_t)ui->idle_min);
                ESP_LOGI(TAG, "idle timeout -> %d min", ui->idle_min);
            }
            break;
        case 2:
            ui->page = UI_PAGE_SYSINFO;
            break;
        case 3:
            ui->ota_focus = 0;
            ui->ota_state = 0;
            ui->ota_latest[0] = '\0';
            ui->ota_notice[0] = '\0';
            ui->ota_notice_tick = 0;
            ui->page = UI_PAGE_OTA;
            break;
        case 4:
            ui->diag_offset = 0;
            ui->page = UI_PAGE_DIAG;
            break;
        default:
            /* 工程模式闸：连按确认键 3 次才进，避免交付后被人当普通设置点开。 */
            ui->eng_press++;
            feedback_notify(FB_OK);
            if (ui->eng_press >= 3) {
                ui->eng_press = 0;
                ui->lab_focus = 0;
                ui->page = UI_PAGE_EXPERIMENT;
                ESP_LOGI(TAG, "enter engineering page");
            }
            break;
        }
        break;
    case KB_ACT_BACKSPACE:
    case KB_ACT_ESC:
        ui->eng_press = 0;
        ui->page = UI_PAGE_SETTINGS;
        ui->set_focus = 5;
        break;
    default:
        break;
    }
}

/* ── #416 排版偏移：左右各移 1px（≈0.33mm），回车归零 ─────────────────────
 * 前后两批外壳的开窗位置差 0.7~0.9mm，折算 2~3px；这里给 ±8px 余量。
 * 落 NVS 之后立刻生效：主循环下一帧 render 完就会整体平移。 */

static void shift_apply(ui_t *ui)
{
    if (ui->xshift > XSHIFT_LIMIT) ui->xshift = XSHIFT_LIMIT;
    if (ui->xshift < -XSHIFT_LIMIT) ui->xshift = -XSHIFT_LIMIT;
    settings_set_xshift((int8_t)ui->xshift);
}

static void shift_handle(ui_t *ui, const kb_event_t *ev)
{
    switch (ev->action) {
    case KB_ACT_LEFT:
        ui->xshift--;
        shift_apply(ui);
        break;
    case KB_ACT_RIGHT:
        ui->xshift++;
        shift_apply(ui);
        break;
    case KB_ACT_NEWLINE:
        ui->xshift = 0;
        shift_apply(ui);
        feedback_notify(FB_OK);
        break;
    case KB_ACT_BACKSPACE:
    case KB_ACT_ESC:
        ui->page = UI_PAGE_EXPERIMENT;      /* 排版偏移现在挂在实验功能里 */
        ui->lab_focus = ui->refresh_fast ? 2 : 1;
        ESP_LOGI(TAG, "shift back to experiment, xshift=%d", ui->xshift);
        break;
    default:
        break;
    }
}

/* ── #421 下屏屏保：0=关闭，1..21=动效 ────────────────────────────────────
 * 上/下直接改选并立刻落盘：下屏同步换播，断电也不丢；回车只做一次"确认"
 * 微反馈，不改变选择。返回键回"其他"。 */

static void ssaver_apply(ui_t *ui)
{
    settings_set_ssaver((uint8_t)ui->ssaver_focus);
    if (ui->ssaver_focus < ui->ssaver_top)
        ui->ssaver_top = ui->ssaver_focus;
    if (ui->ssaver_focus >= ui->ssaver_top + SSAVER_VISIBLE)
        ui->ssaver_top = ui->ssaver_focus - SSAVER_VISIBLE + 1;
}

static void ssaver_handle(ui_t *ui, const kb_event_t *ev)
{
    switch (ev->action) {
    case KB_ACT_UP:
    case KB_ACT_TAB:
        ui->ssaver_focus = (ui->ssaver_focus + OLED_FX_COUNT - 1) % OLED_FX_COUNT;
        ssaver_apply(ui);
        break;
    case KB_ACT_DOWN:
        ui->ssaver_focus = (ui->ssaver_focus + 1) % OLED_FX_COUNT;
        ssaver_apply(ui);
        break;
    case KB_ACT_NEWLINE:
        feedback_notify(FB_OK);
        ESP_LOGI(TAG, "ssaver selected %d", ui->ssaver_focus);
        break;
    case KB_ACT_BACKSPACE:
    case KB_ACT_ESC:
        ui->page = UI_PAGE_SCREEN;
        ui->screen_focus = 1;
        ESP_LOGI(TAG, "ssaver -> screen, idx=%d", ui->ssaver_focus);
        break;
    default:
        break;
    }
}

/* ── D241 锁屏内容：上下移动，回车落盘（不自动切，纯手动设定）──────────────
   行序 默认 / 壁纸 / 综合 / 只待办 / 只天气；焦点落在"壁纸"行时左右键换图，
   换图即时落盘，回车才把锁屏内容真正切成壁纸。 */

#define LOCKMODE_N 5

static void lockmode_handle(ui_t *ui, const kb_event_t *ev)
{
    const int row_mode = render_lock_row2mode[ui->lock_focus];
    switch (ev->action) {
    case KB_ACT_UP:
    case KB_ACT_TAB:
        ui->lock_focus = (ui->lock_focus + LOCKMODE_N - 1) % LOCKMODE_N;
        break;
    case KB_ACT_DOWN:
        ui->lock_focus = (ui->lock_focus + 1) % LOCKMODE_N;
        break;
    case KB_ACT_LEFT:
    case KB_ACT_RIGHT:
        if (row_mode == 4 && ui->wp_count > 0) {
            int step = (ev->action == KB_ACT_RIGHT) ? 1 : -1;
            ui->wp_index = (ui->wp_index + ui->wp_count + step) % ui->wp_count;
            settings_set_wp_index((uint8_t)ui->wp_index);
            feedback_notify(FB_OK);
            char nm[WP_NAME_LEN];
            ESP_LOGI(TAG, "wallpaper -> %d/%d %s", ui->wp_index + 1, ui->wp_count,
                     wp_name(ui->wp_index, nm, sizeof(nm)) ? nm : "?");
        }
        break;
    case KB_ACT_NEWLINE:
        ui->lockmode = row_mode;
        settings_set_lockmode((uint8_t)ui->lockmode);
        feedback_notify(FB_OK);
        ESP_LOGI(TAG, "lockmode -> %d", ui->lockmode);
        break;
    case KB_ACT_BACKSPACE:
    case KB_ACT_ESC:
        ui->page = UI_PAGE_SCREEN;
        ui->screen_focus = 0;
        ESP_LOGI(TAG, "lockmode -> screen");
        break;
    default:
        break;
    }
}

/* ── 字体字号二级页：0=字体族 1=字号档；左右/回车循环切换，返回设置页 ── */

#define FONT_ITEM_COUNT 2

static void font_apply(ui_t *ui)
{
    font_provider_set(ui->font_family, ui->font_size);
    /* 回读归一后的族/档：方正点阵锁 24，越界档已在 provider 侧回退。 */
    ui->font_family = font_provider_family();
    ui->font_size   = font_provider_size();
    editor_ensure_visible(&ui->ed);
}

static void font_handle(ui_t *ui, const kb_event_t *ev)
{
    switch (ev->action) {
    case KB_ACT_UP:
    case KB_ACT_TAB:
        ui->font_focus = (ui->font_focus + FONT_ITEM_COUNT - 1) % FONT_ITEM_COUNT;
        break;
    case KB_ACT_DOWN:
        ui->font_focus = (ui->font_focus + 1) % FONT_ITEM_COUNT;
        break;
    case KB_ACT_LEFT:
        if (ui->font_focus == 0)
            ui->font_family = (ui->font_family + FONT_FAMILY_COUNT - 1) % FONT_FAMILY_COUNT;
        else
            ui->font_size = (ui->font_size + FONT_SIZE_COUNT - 1) % FONT_SIZE_COUNT;
        font_apply(ui);
        break;
    case KB_ACT_RIGHT:
    case KB_ACT_NEWLINE:
        if (ui->font_focus == 0)
            ui->font_family = (ui->font_family + 1) % FONT_FAMILY_COUNT;
        else
            ui->font_size = (ui->font_size + 1) % FONT_SIZE_COUNT;
        font_apply(ui);
        break;
    case KB_ACT_BACKSPACE:
    case KB_ACT_ESC:
        ui->page = UI_PAGE_INPUT;
        ui->input_focus = 3;
        ESP_LOGI(TAG, "font -> input");
        break;
    default:
        break;
    }
}

/* ── #413 实验功能页 ────────────────────────────────────────────────────────
 * 一行直接切换，不设二级页：二级页和一级页长得几乎一样（都是"默认/快刷"两行），
 * 上机第一反应就是"点不进去"，所以干脆同页切换。
 *
 *   [刷新策略]  默认 / 快刷 109     ← 回车切换；切到快刷先弹风险确认
 *   （仅快刷档才出现的条目）
 *   [极化平衡]  30                 ← 回车开洗
 *    快刷欠债: N 屏
 *   底部一句残影提示
 *
 * 默认档只留"刷新策略"一行：极化平衡/欠债对默认档没有意义，摆出来既误导又容易误触。
 * 焦点数量随档位变化，切回默认时把焦点收回到第 0 行。 */

static int exp_item_count(const ui_t *ui)
{
    /* 刷新策略 / 极化平衡（仅快刷档）/ 排版偏移 / 反转实体按键 / 调试模式 */
    return ui->refresh_fast ? 5 : 4;
}

/* 焦点下标 → 行号（极化平衡只在快刷档占一行，后面的行要顺延）。 */
static int exp_row_of(const ui_t *ui, int focus)
{
    if (!ui->refresh_fast && focus >= 1) return focus + 1;
    return focus;
}

static void experiment_handle(ui_t *ui, const kb_event_t *ev)
{
    /* 风险确认框优先：上下选 取消/开启，回车执行，Esc 取消。 */
    if (ui->rm_confirm >= 0) {
        switch (ev->action) {
        case KB_ACT_UP:
        case KB_ACT_DOWN:
        case KB_ACT_TAB:
            ui->rm_confirm = ui->rm_confirm ? 0 : 1;
            break;
        case KB_ACT_NEWLINE:
            if (ui->rm_confirm == 1) {
                refresh_mode_apply(ui, 1);
                ui->lab_focus = 0;
            }
            ui->rm_confirm = -1;
            break;
        case KB_ACT_BACKSPACE:
        case KB_ACT_ESC:
            ui->rm_confirm = -1;
            ESP_LOGI(TAG, "fast mode confirm canceled");
            break;
        default:
            break;
        }
        return;
    }

    int n = exp_item_count(ui);
    if (ui->lab_focus >= n) ui->lab_focus = n - 1;

    switch (ev->action) {
    case KB_ACT_UP:
    case KB_ACT_TAB:
        ui->lab_focus = (ui->lab_focus + n - 1) % n;
        break;
    case KB_ACT_DOWN:
        ui->lab_focus = (ui->lab_focus + 1) % n;
        break;
    case KB_ACT_NEWLINE:
        /* 统一成行号再分派：0=刷新策略 1=极化平衡 2=排版偏移 3=反转实体按键 4=调试模式 */
        switch (exp_row_of(ui, ui->lab_focus)) {
        case 0:
            if (ui->refresh_fast) {
                /* 退出快刷不需要确认：风险只挂在"开启"这一侧。 */
                refresh_mode_apply(ui, 0);
                ui->lab_focus = 0;
            } else {
                ui->rm_confirm = 0;
                ESP_LOGI(TAG, "fast mode confirm opened");
            }
            break;
        case 1:
            if (!ui->wash_running && ui->wash_request <= 0) {
                /* 洗屏请求交给主循环执行（阻塞几十秒以上，期间按键只认 Esc）。 */
                ui->wash_request = WASH_ROUNDS_DEFAULT;
                ESP_LOGI(TAG, "wash requested, rounds=%d", ui->wash_request);
            }
            break;
        case 2:
            ui->page = UI_PAGE_SHIFT;
            ESP_LOGI(TAG, "enter shift page, xshift=%d", ui->xshift);
            break;
        case 3:
            /* 反转实体按键：确认键 ↔ 下一键 动作对调（含长按 返回/上一个）。 */
            ui->swap_keys = ui->swap_keys ? 0 : 1;
            settings_set_keyswap((uint8_t)ui->swap_keys);
            key_btn_set_swapped(ui->swap_keys != 0);
            feedback_notify(FB_OK);
            ESP_LOGI(TAG, "swap keys -> %d", ui->swap_keys);
            break;
        default:
            /* [D441] 调试模式：WiFi 常连（不断网）+ 关掉自动待机，方便电脑随时
               访问 /diag /fb /ota，也方便反复推固件。 */
            ui->dbg_mode = ui->dbg_mode ? 0 : 1;
            settings_set_dbg((uint8_t)ui->dbg_mode);
            wifi_sta_set_debug(ui->dbg_mode != 0);
            ui->idle_min = ui->dbg_mode ? 0 : settings_get_idle_min();
            feedback_notify(FB_OK);
            ESP_LOGI(TAG, "debug mode -> %d (idle_min=%d)", ui->dbg_mode, ui->idle_min);
            break;
        }
        break;
    case KB_ACT_BACKSPACE:
    case KB_ACT_ESC:
        ui->page = UI_PAGE_SYS;
        ui->sys_focus = 5;
        ESP_LOGI(TAG, "engineering back to sys, fast=%d", ui->refresh_fast);
        break;
    default:
        break;
    }
}

/* 切换刷新档位：落 NVS + 请求一次全刷把旧档残影清干净（force_base 是最高优先级分支）。 */
static void refresh_mode_apply(ui_t *ui, int fast)
{
    ui->refresh_fast = fast ? 1 : 0;
    settings_set_refresh_mode((uint8_t)ui->refresh_fast);
    ui->force_base = true;
    ESP_LOGI(TAG, "refresh mode -> %s", fast ? "fast109" : "default");
}

/* 密钥填写提示页：仅 Esc/Backspace 返回密钥页；AP 常驻不关。 */
static void voice_ap_handle(ui_t *ui, const kb_event_t *ev)
{
    switch (ev->action) {
    case KB_ACT_BACKSPACE:
    case KB_ACT_ESC:
        ui->page = UI_PAGE_KEYS;
        ESP_LOGI(TAG, "keys AP -> back to keys page");
        break;
    default:
        break;
    }
}

/* ── 系统信息只读页：Backspace/Esc 返回系统分组。 ────────────────────────── */

static void sysinfo_handle(ui_t *ui, const kb_event_t *ev)
{
    switch (ev->action) {
    case KB_ACT_BACKSPACE:
    case KB_ACT_ESC:
        ui->page = UI_PAGE_SYS;
        ESP_LOGI(TAG, "sysinfo -> sys");
        break;
    default:
        break;
    }
}

/* ── 诊断页：重启记录 + 运行日志，上下滚动；Backspace/Esc 返回关于页。 ──── */

#define DIAG_VISIBLE 5

static void diag_handle(ui_t *ui, const kb_event_t *ev)
{
    int n = diag_log_count();
    int maxoff = n > DIAG_VISIBLE ? n - DIAG_VISIBLE : 0;

    switch (ev->action) {
    case KB_ACT_UP:
        if (ui->diag_offset > 0) ui->diag_offset--;
        break;
    case KB_ACT_DOWN:
    case KB_ACT_TAB:
        if (ui->diag_offset < maxoff) ui->diag_offset++;
        break;
    case KB_ACT_BACKSPACE:
    case KB_ACT_ESC:
        ui->page = UI_PAGE_SYS;
        ui->sys_focus = 4;
        ESP_LOGI(TAG, "diag -> sys");
        break;
    default:
        break;
    }
    if (ui->diag_offset < 0) ui->diag_offset = 0;
    if (ui->diag_offset > maxoff) ui->diag_offset = maxoff;
}

/* ── 在线升级二级页：当前/最新版本 + 检查更新；Backspace/Esc 返回关于菜单。 ──
   焦点项：0=检查更新；1=立即重启（仅检测到待生效镜像）；末项=返回上级。
   任何状态下方向键都在可聚焦项间循环，保证箭头有移动反馈。 */

static void ota_handle(ui_t *ui, const kb_event_t *ev)
{
    int n = (ui->ota_state == 2) ? 3 : 2;

    switch (ev->action) {
    case KB_ACT_UP:
        ui->ota_focus = (ui->ota_focus + n - 1) % n;
        break;
    case KB_ACT_DOWN:
    case KB_ACT_TAB:
        ui->ota_focus = (ui->ota_focus + 1) % n;
        break;
    case KB_ACT_NEWLINE:
        if (ui->ota_focus == n - 1) {
            ui->page = UI_PAGE_SYS;
            ui->sys_focus = 3;
            ESP_LOGI(TAG, "ota -> sys");
            break;
        }
        if (ui->ota_focus == 1 && ui->ota_state == 2) {
            ESP_LOGI(TAG, "reboot to new slot");
            ota_local_reboot_to_new();
            break;
        }
        {
            int r = ota_local_check_update(ui->ota_latest, sizeof(ui->ota_latest));
            const char *msg;
            if (r < 0) {
                ui->ota_state = 3;
                msg = i18n_str(I18N_OTA_FAIL);
            } else if (r == 1) {
                ui->ota_state = 2;
                msg = i18n_str(I18N_OTA_HAS_UPDATE);
            } else {
                ui->ota_state = 1;
                msg = i18n_str(I18N_OTA_UPTODATE);
            }
            snprintf(ui->ota_notice, sizeof(ui->ota_notice), "%s", msg);
            ui->ota_notice_tick = xTaskGetTickCount();
            ESP_LOGI(TAG, "ota check: r=%d latest=%s", r, ui->ota_latest);
        }
        break;
    case KB_ACT_BACKSPACE:
    case KB_ACT_ESC:
        ui->page = UI_PAGE_SYS;
        ui->sys_focus = 3;
        ESP_LOGI(TAG, "ota -> sys");
        break;
    default:
        break;
    }

    if (ui->ota_focus < 0) ui->ota_focus = 0;
    if (ui->ota_focus >= n) ui->ota_focus = n - 1;
}

/* ── 蓝牙二级页：已保存列表 + 可用扫描列表 + Scan（接 BLE Host 真实数据） ─── */

static void bt_handle(ui_t *ui, const kb_event_t *ev)
{
    int sc = ble_kb_saved_count();
    int an = ui->bt_listed ? ble_kb_dev_count() : 0;
    int items = sc + 1 + an;          // 已保存项 → 扫描按钮 → 可用项

    /* 删除确认态：回车确认删除，Backspace/Esc 取消，其余忽略 */
    if (ui->bt_confirm >= 0) {
        switch (ev->action) {
        case KB_ACT_NEWLINE: {
            esp_err_t r = ble_kb_saved_remove(ui->bt_confirm);
            if (r == ESP_OK) {
                feedback_notify(FB_DEL);
                ESP_LOGI(TAG, "bt removed saved %d", ui->bt_confirm);
            } else {
                /* 随机器绑定的键盘（BT18）不许删：给个失败反馈，别让按键像没反应 */
                feedback_notify(FB_ERR);
                ESP_LOGW(TAG, "bt remove refused (%s)", esp_err_to_name(r));
            }
            ui->bt_confirm = -1;
            ui->bt_focus = 0;
            break;
        }
        case KB_ACT_BACKSPACE:
        case KB_ACT_ESC:
            ui->bt_confirm = -1;
            ESP_LOGI(TAG, "bt delete cancelled");
            break;
        default:
            break;
        }
        return;
    }

    if (ui->bt_focus >= items) ui->bt_focus = items - 1;
    if (ui->bt_focus < 0)      ui->bt_focus = 0;

    switch (ev->action) {
    case KB_ACT_UP:
        ui->bt_focus = (ui->bt_focus + items - 1) % items;
        break;
    case KB_ACT_DOWN:
    case KB_ACT_TAB:
        ui->bt_focus = (ui->bt_focus + 1) % items;
        break;
    case KB_ACT_NEWLINE:
        if (ui->bt_focus < sc) {
            ESP_LOGI(TAG, "bt connect saved %d", ui->bt_focus);
            ble_kb_connect_saved(ui->bt_focus);
        } else if (ui->bt_focus == sc) {
            ESP_LOGI(TAG, "bt rescan");
            ui->bt_listed = 1;        // 点了扫描才把结果区打开
            ble_kb_scan_request();
        } else {
            int i = ui->bt_focus - sc - 1;
            ESP_LOGI(TAG, "bt connect avail %d", i);
            ble_kb_connect(i);
        }
        break;
    case KB_ACT_BACKSPACE:
        if (ui->bt_focus < sc) {
            ui->bt_confirm = ui->bt_focus;   // 已保存项：进入删除确认
            ESP_LOGI(TAG, "bt confirm remove saved %d", ui->bt_confirm);
        } else {
            ui->page = UI_PAGE_CONN;
            ui->conn_focus = 1;
            ble_kb_user_release();   /* D296 */
            ESP_LOGI(TAG, "bt -> conn");
        }
        break;
    case KB_ACT_ESC:
        ui->page = UI_PAGE_CONN;
        ui->conn_focus = 1;
        ble_kb_user_release();   /* D296：离开蓝牙页，放开后台自动回连 */
        ESP_LOGI(TAG, "bt -> conn");
        break;
    default:
        break;
    }
}

/* ── 个人自造词库二级页：列表浏览 + 逐条删除 ─────────────────────────────── */
static void user_words_handle(ui_t *ui, const kb_event_t *ev)
{
    int n = hist_user_count();

    /* 删除确认态：回车确认删除，Del/Backspace/Esc 取消。 */
    if (ui->uw_confirm >= 0) {
        switch (ev->action) {
        case KB_ACT_NEWLINE:
            if (ui->uw_confirm < hist_user_count()) {
                hist_user_delete(ui->uw_confirm);
                feedback_notify(FB_DEL);
                ESP_LOGI(TAG, "user word deleted %d", ui->uw_confirm);
            }
            n = hist_user_count();
            ui->uw_focus = ui->uw_focus < n ? ui->uw_focus : (n - 1);
            if (ui->uw_focus < 0) ui->uw_focus = 0;
            ui->uw_confirm = -1;
            break;
        case KB_ACT_DEL:
        case KB_ACT_BACKSPACE:
        case KB_ACT_ESC:
            ui->uw_confirm = -1;
            ESP_LOGI(TAG, "user word delete cancelled");
            break;
        default:
            break;
        }
        return;
    }

    if (n <= 0) {
        if (ev->action == KB_ACT_BACKSPACE || ev->action == KB_ACT_ESC) {
            ui->page = UI_PAGE_INPUT;
            ui->input_focus = 2;
        }
        return;
    }

    if (ui->uw_focus >= n) ui->uw_focus = n - 1;
    if (ui->uw_focus < 0)  ui->uw_focus = 0;

    switch (ev->action) {
    case KB_ACT_UP:
        ui->uw_focus = (ui->uw_focus + n - 1) % n;
        break;
    case KB_ACT_DOWN:
    case KB_ACT_TAB:
        ui->uw_focus = (ui->uw_focus + 1) % n;
        break;
    case KB_ACT_DEL:
    case KB_ACT_NEWLINE:
        ui->uw_confirm = ui->uw_focus;
        ESP_LOGI(TAG, "uw confirm delete %d", ui->uw_confirm);
        break;
    case KB_ACT_BACKSPACE:
    case KB_ACT_ESC:
        ui->page = UI_PAGE_INPUT;
        ui->input_focus = 2;
        ESP_LOGI(TAG, "uw -> input");
        break;
    default:
        break;
    }
}

/* ── 应用首页：天气 / 词典 / 待办 / 塔罗 / 书架（模块0 仅入口，功能逐个接入）── */

/* 应用条目当前是否已上线：接一个改一个。位序/下标口径见 APP_SLOT_COUNT。 */
static bool app_ready(int idx)
{
    switch (idx) {
    case 0: return true;    /* 天气：#419 已上线 */
    case 1: return pdict_available(DICT_DIR_EN) || pdict_available(DICT_DIR_CN);  /* 词典：#426，SD 有词库才放行 */
    case 2: return true;    /* 待办：#425 已上线 */
    case 3: return true;    /* 塔罗：模块1 已上线 */
    case 4: return true;    /* 书架（D343）：书目为空时进页给空态提示，不算未上线 */
    case 5: return true;    /* 对话（D383）：剧情内置，永远可进 */
    default: return false;
    }
}

/* ── 塔罗页：抽牌 / 翻牌 / 解牌 ────────────────────────────────────────
   D223 键位口径：回车和空格在整页里等价，都是「下一步」——翻牌、进牌义、进解读、
   解读翻页（翻完回牌义页）、失败重试。解读页另有 ↑↓←→ 四向翻页可回看。
   ESC / 退格逐级退回并最终离开。
   墨水屏上不再印任何键位提示，提示全部交给下屏 OLED 呼吸：
   翻牌页「按空格翻牌」、牌义页「按空格解牌」、解读正文「← →」、等解读「解读中」。 */
#define TAROT_HINT_NONE   0
#define TAROT_HINT_DRAW   1   /* 按空格翻牌 */
#define TAROT_HINT_LR     2   /* ← → 呼吸箭头 */
#define TAROT_HINT_READ   3   /* 按空格解牌 */
#define TAROT_HINT_WAIT   4   /* 解读中 */
#define TAROT_HINT_RETRY  5   /* 按空格重试 */
#define TAROT_HINT_DETAIL 6   /* D369：单张详解页（下屏显示 第几张/3） */
#define TAROT_HINT_SAVE   7   /* D393：存文库确认页（← → 选，回车定；D428 下屏只写「按回车确认」） */

static void tarot_hint(ui_t *ui)
{
    if (ui->page != UI_PAGE_TAROT) {
        ui->tarot_hint = TAROT_HINT_NONE;
        return;
    }
    if (ui->tarot.stage == TAROT_STAGE_DRAW) {
        ui->tarot_hint = TAROT_HINT_DRAW;      /* 还有牌没翻 / 三张都翻开也还是空格进解牌 */
    } else if (ui->tarot.read_page == 0) {
        ui->tarot_hint = TAROT_HINT_READ;
    } else if (ui->tarot.read_page == 2) {
        ui->tarot_hint = TAROT_HINT_DETAIL;
    } else if (ui->tarot.read_page == 3) {
        ui->tarot_hint = TAROT_HINT_SAVE;
    } else if (tarot_ai_state() == TAROT_AI_READY) {
        ui->tarot_hint = TAROT_HINT_LR;        /* 有正文了才提示左右翻页 */
    } else if (tarot_ai_state() == TAROT_AI_FAIL) {
        ui->tarot_hint = TAROT_HINT_RETRY;
    } else {
        ui->tarot_hint = TAROT_HINT_WAIT;
    }
}

/* 解读正文只在没有缓存时才发请求：READY 直接用，RUNNING 等它回来。
   这样在「三张牌 ↔ 牌义 ↔ 解读」之间来回翻不会重复解牌（D351）。 */
static void tarot_ai_ensure(ui_t *ui)
{
    const int st = tarot_ai_state();
    if (st != TAROT_AI_READY && st != TAROT_AI_RUNNING) {
        tarot_ai_start(&ui->tarot);
        ESP_LOGI(TAG, "tarot ai request (state=%d)", st);
    }
}

/* 从牌义页往右进解读页：保留上次读到的屏号，越界再夹回来。 */
static void tarot_enter_ai(ui_t *ui)
{
    ui->tarot.read_page = 1;
    if (tarot_ai_state() == TAROT_AI_READY) {
        const int pages = render_tarot_ai_pages();
        if (ui->tarot.ai_page >= pages) ui->tarot.ai_page = pages > 0 ? pages - 1 : 0;
        if (ui->tarot.ai_page < 0) ui->tarot.ai_page = 0;
    }
    tarot_ai_ensure(ui);
}

/* 回车 / 空格共用的「下一步」。 */
static void tarot_next(ui_t *ui)
{
    if (ui->tarot.stage == TAROT_STAGE_DRAW) {
        if (ui->tarot.drawn < TAROT_SPREAD) {
            tarot_reveal_next(&ui->tarot);
            /* 三张定死就发请求：用户看牌面、按键进解读这几秒正好等模型。 */
            if (ui->tarot.drawn == TAROT_SPREAD) {
                tarot_ai_start(&ui->tarot);
                tarot_hist_push(&ui->tarot);   /* D356：三张定死即入历史 */
            }
        } else {
            ui->tarot.stage = TAROT_STAGE_READ;
            ui->tarot.read_page = 0;
            ui->tarot.ai_page = 0;
            ESP_LOGI(TAG, "tarot -> read");
        }
    } else if (ui->tarot.read_page == 0) {
        tarot_enter_ai(ui);
        ESP_LOGI(TAG, "tarot read -> ai (state=%d)", tarot_ai_state());
    } else if (tarot_ai_state() == TAROT_AI_FAIL) {
        tarot_ai_start(&ui->tarot);
        ESP_LOGI(TAG, "tarot ai retry");
    } else {
        int pages = render_tarot_ai_pages();
        if (ui->tarot.ai_page + 1 < pages) {
            ui->tarot.ai_page++;
        } else if (tarot_ai_state() == TAROT_AI_READY) {
            /* D393：解读读完不再直接回牌义页，先进"存入文库"确认页。 */
            ui->tarot.read_page = 3;
            ui->tarot_save_sel = ui->tarot_saved ? 1 : 0;
            ESP_LOGI(TAG, "tarot ai -> save prompt");
        } else {
            /* 还在解 / 失败：回牌义页，别把空解读送去存文库。 */
            ui->tarot.read_page = 0;
            ui->tarot.ai_page = 0;
        }
    }
    tarot_hint(ui);
}

/* 主循环调用：解读正文异步到达后，下屏提示要从「空格」切到「← →」。 */
void ui_tarot_hint_sync(ui_t *ui)
{
    if (!ui) return;
    if (ui->page != UI_PAGE_TAROT) {
        ui->tarot_hint = TAROT_HINT_NONE;
        return;
    }
    tarot_hint(ui);
}

static void tarot_handle(ui_t *ui, const kb_event_t *ev)
{
    /* D356：历史列表态优先吃掉按键 */
    if (ui->tarot_hist_open) {
        const int hn = tarot_hist_count();
        switch (ev->action) {
        case KB_ACT_UP:
        case KB_ACT_LEFT:
            if (hn > 0) ui->tarot_hist_sel = (ui->tarot_hist_sel + hn - 1) % hn;
            break;
        case KB_ACT_DOWN:
        case KB_ACT_RIGHT:
            if (hn > 0) ui->tarot_hist_sel = (ui->tarot_hist_sel + 1) % hn;
            break;
        case KB_ACT_NEWLINE: {
            const tarot_hist_t *h = tarot_hist_at(ui->tarot_hist_sel);
            if (h) {
                tarot_ai_cancel();
                ui->tarot.stage = TAROT_STAGE_READ;
                ui->tarot.read_page = 0;
                ui->tarot.ai_page = 0;
                for (int i = 0; i < TAROT_SPREAD; i++) {
                    ui->tarot.idx[i] = h->idx[i];
                    ui->tarot.rev[i] = h->rev[i];
                }
                ui->tarot.drawn = TAROT_SPREAD;
                ui->tarot_hist_open = 0;
                ui->tarot_fresh = 0;   /* 回看旧牌，别当成"该重抽" */
                ESP_LOGI(TAG, "tarot hist -> read (%d)", ui->tarot_hist_sel);
            }
            break;
        }
        case KB_ACT_BACKSPACE:
        case KB_ACT_ESC:
        case KB_ACT_HIST:
            ui->tarot_hist_open = 0;
            break;
        default:
            break;
        }
        tarot_hint(ui);
        return;
    }

    /* D393：存文库确认页 —— 独占按键，避免落进下面的常规页序。 */
    if (ui->tarot.stage == TAROT_STAGE_READ && ui->tarot.read_page == 3) {
        switch (ev->action) {
        case KB_ACT_LEFT:
        case KB_ACT_UP:
            ui->tarot_save_sel = 0;
            break;
        case KB_ACT_RIGHT:
        case KB_ACT_DOWN:
            ui->tarot_save_sel = 1;
            break;
        case KB_ACT_TYPE:
            if (ev->ch != ' ') break;
            /* fall through */   /* 空格与回车同义 */
        case KB_ACT_NEWLINE:
            if (ui->tarot_save_sel == 0) {
                char nm[32] = "";
                if (tarot_save_to_library(&ui->tarot, nm, sizeof(nm))) {
                    snprintf(ui->ota_notice, sizeof(ui->ota_notice), "已存入文库：%.*s",
                             (int)sizeof(ui->ota_notice) - 20, nm);
                    feedback_notify(FB_OK);
                    ui->tarot_saved = 1;
                } else {
                    snprintf(ui->ota_notice, sizeof(ui->ota_notice), "%s", "存入失败：SD 未就绪");
                    feedback_notify(FB_ERR);
                }
                ui->ota_notice_tick = xTaskGetTickCount();
                ui->tarot_hint = 0;
            }
            ui->tarot.read_page = 0;
            ui->tarot.ai_page = 0;
            break;
        case KB_ACT_BACKSPACE:
        case KB_ACT_ESC:
            ui->tarot.read_page = 1;      /* 回解读页，停在最后一屏 */
            break;
        default:
            break;
        }
        tarot_hint(ui);
        return;
    }

    switch (ev->action) {
    case KB_ACT_SAVE: {             /* D372：Ctrl+S 把这一轮导出到 SD 卡 */
        char nm[24];
        if (tarot_export_txt(&ui->tarot, nm, sizeof(nm))) {
            snprintf(ui->ota_notice, sizeof(ui->ota_notice), "已存 SD:tarot/%s", nm);
            feedback_notify(FB_OK);
        } else {
            snprintf(ui->ota_notice, sizeof(ui->ota_notice), "%s",
                     "导出失败：无 SD 卡");
            feedback_notify(FB_ERR);
        }
        ui->ota_notice_tick = xTaskGetTickCount();
        ui->tarot_hint = 0;         /* 让下屏先显示这条提示，下次按键再恢复提示 */
        break;
    }
    case KB_ACT_HIST:               /* D356：Ctrl+H 打开历史 */
        if (tarot_hist_count() > 0) {
            ui->tarot_hist_open = 1;
            ui->tarot_hist_sel = 0;
            ESP_LOGI(TAG, "tarot -> hist (%d)", tarot_hist_count());
        } else {
            feedback_notify(FB_ERR);
        }
        break;
    case KB_ACT_TYPE:
        /* 空格：与回车等价（长按走语音，这里只吃短按的字符事件）。 */
        if (ev->ch == ' ') {
            if (ui->tarot.stage == TAROT_STAGE_READ && ui->tarot.read_page == 2) {
                ui->tarot.read_page = 0;
                tarot_hint(ui);
                break;
            }
            tarot_next(ui);
        }
        break;
    case KB_ACT_NEWLINE:
        /* D369：牌义页回车 = 看当前这张牌的单张详解；详解页回车 = 回牌义页。 */
        if (ui->tarot.stage == TAROT_STAGE_READ && ui->tarot.read_page == 0) {
            ui->tarot.read_page = 2;
            ui->tarot.detail_sel = 0;
            ESP_LOGI(TAG, "tarot -> detail");
            tarot_hint(ui);
            break;
        }
        if (ui->tarot.stage == TAROT_STAGE_READ && ui->tarot.read_page == 2) {
            ui->tarot.read_page = 0;
            tarot_hint(ui);
            break;
        }
        tarot_next(ui);
        break;
    case KB_ACT_UP:
    case KB_ACT_DOWN:
    case KB_ACT_LEFT:
    case KB_ACT_RIGHT: {
        /* D369：详解页 ←/↑ 上一张、→/↓ 下一张；最后一张再按 → 回牌义页。 */
        if (ui->tarot.stage == TAROT_STAGE_READ && ui->tarot.read_page == 2) {
            const bool back = (ev->action == KB_ACT_UP || ev->action == KB_ACT_LEFT);
            int s = ui->tarot.detail_sel + (back ? -1 : 1);
            if (!back && s >= TAROT_SPREAD) {
                ui->tarot.read_page = 0;
            } else {
                if (s < 0) s = 0;
                if (s >= TAROT_SPREAD) s = TAROT_SPREAD - 1;
                ui->tarot.detail_sel = s;
            }
            tarot_hint(ui);
            break;
        }
        /* D351：把三个阶段串成一条可来回翻的页序：
             第 0 页 = 三张牌面 → 第 1 页 = 牌义 → 第 2…N 页 = 解读。
           ←/→ 双向都能走（上下等价），到两端就停；解读文本有缓存，
           往回翻再往前翻不会重新解牌。 */
        const bool back = (ev->action == KB_ACT_UP || ev->action == KB_ACT_LEFT);

        if (ui->tarot.stage == TAROT_STAGE_DRAW) {
            /* 往右：三张牌都翻开才允许进牌义页；往左没有上一页。 */
            if (!back && ui->tarot.drawn >= TAROT_SPREAD) {
                ui->tarot.stage = TAROT_STAGE_READ;
                ui->tarot.read_page = 0;
                ui->tarot.ai_page = 0;
                tarot_hint(ui);
                ESP_LOGI(TAG, "tarot spread -> read (arrow)");
            }
            break;
        }

        if (ui->tarot.read_page == 1) {
            if (!back) {
                if (tarot_ai_state() == TAROT_AI_READY) {
                    int pages = render_tarot_ai_pages();
                    if (ui->tarot.ai_page + 1 < pages) {
                        ui->tarot.ai_page++;
                    } else {
                        ui->tarot.read_page = 3;      /* D393：读完进存文库确认页 */
                        ui->tarot_save_sel = ui->tarot_saved ? 1 : 0;
                    }
                }
            } else if (ui->tarot.ai_page > 0) {
                ui->tarot.ai_page--;
            } else {
                ui->tarot.read_page = 0;      /* 解读首页再往左 → 牌义页 */
            }
        } else if (!back) {
            tarot_enter_ai(ui);               /* 牌义页往右 → 解读页（有缓存不重发） */
        } else {
            ui->tarot.stage = TAROT_STAGE_DRAW;   /* 牌义页往左 → 三张牌面 */
        }
        tarot_hint(ui);
        break;
    }
    case KB_ACT_BACKSPACE:
        /* 退格 = 退一级：详解 → 牌义 → 三张牌 → 应用页（这一轮都保留）。 */
        if (ui->tarot.stage == TAROT_STAGE_READ) {
            if (ui->tarot.read_page == 1) {
                ui->tarot.read_page = 0;
                ui->tarot.ai_page = 0;
            } else if (ui->tarot.read_page == 2) {
                ui->tarot.read_page = 0;
            } else {
                ui->tarot.stage = TAROT_STAGE_DRAW;
            }
            ESP_LOGI(TAG, "tarot back a level");
            tarot_hint(ui);
        } else {
            ui->page = UI_PAGE_APPS;
            ui->tarot_hint = TAROT_HINT_NONE;
            ESP_LOGI(TAG, "tarot -> apps");
        }
        break;
    case KB_ACT_ESC:
        /* D393：ESC 只退到应用页（以前直接跳桌面）；这一轮保留，AI 请求也不取消。 */
        ui->page = UI_PAGE_APPS;
        ui->tarot_hint = TAROT_HINT_NONE;
        ESP_LOGI(TAG, "tarot esc -> apps");
        break;
    default:
        break;
    }
}

static void apps_handle(ui_t *ui, const kb_event_t *ev)
{
    int map[APP_SLOT_COUNT];
    const int n = ui_app_visible(map);          /* D339：只走设置里打开的条目 */
    if (ui->apps_focus >= n) ui->apps_focus = n - 1;
    if (ui->apps_focus < 0)  ui->apps_focus = 0;

    switch (ev->action) {
    case KB_ACT_TAB:
    case KB_ACT_RIGHT:
    case KB_ACT_DOWN:
        ui->apps_focus = (ui->apps_focus + 1) % n;
        break;
    case KB_ACT_LEFT:
    case KB_ACT_UP:
        ui->apps_focus = (ui->apps_focus + n - 1) % n;
        break;
    case KB_ACT_NEWLINE: {
        const int idx = map[ui->apps_focus];
        if (idx == 0) {
            /* 天气：进页即拉一次（30 分钟内用缓存），返回应用页不销毁数据。 */
            ui->page = UI_PAGE_WEATHER;
            wifi_sta_net_demand();   /* [D467] 提前一拍抬网，别等主循环 net_page */
            weather_start(false);
            ESP_LOGI(TAG, "apps -> weather");
        } else if (idx == 1) {
            /* 词典：SD 词库不在就退成「即将上线」提示。 */
            if (!pdict_available(DICT_DIR_EN) && !pdict_available(DICT_DIR_CN)) {
                snprintf(ui->ota_notice, sizeof(ui->ota_notice), "%s", i18n_str(I18N_APP_SOON));
                ui->ota_notice_tick = xTaskGetTickCount();
                ESP_LOGW(TAG, "dict not available (status=%s)", dict_status());
                break;
            }
            ui->dict_mode = 0;
            ui->dict_sel = 0;
            ui->dict_page = 0;
            /* 不再预填字母：空框默认列「最近查过」（D357），键入后才走检索。 */
            if (ui->dict_query[0]) pdict_search(ui->dict_dir, ui->dict_query);
            else                   pdict_hist_fill();
            ui->page = UI_PAGE_DICT;
            ESP_LOGI(TAG, "apps -> dict (%s)", dict_status());
        } else if (idx == 2) {
            /* 待办 D275：第一行固定是「录入待办」，进页焦点落在它上面。 */
            int first = todo_first_pending(0);
            int ntot  = todo_count();
            ui->todo_focus  = 0;
            ui->todo_scroll = 0;
            if (first > 0 && ntot > 4) {   /* 条目多时把第一条未完成滚进视野 */
                ui->todo_scroll = (first <= ntot - 4) ? first : (ntot - 4);
            }
            ui->todo_confirm = TODO_CONFIRM_NONE;
            ui->voice_target = VOICE_TARGET_EDITOR;
            todo_ai_clear_state();
            ui->page = UI_PAGE_TODO;
            ESP_LOGI(TAG, "apps -> todo (pending=%d)", todo_pending());
        } else if (idx == 3) {
            /* 塔罗：只有"从桌面重新进来"才重抽；从应用页回来接着上一轮看。 */
            if (ui->tarot_fresh) {
                tarot_new_reading(&ui->tarot);
                ui->tarot_fresh = 0;
                ui->tarot_saved = 0;      /* D393：新的一轮，存文库提示重新出现 */
            }
            ui->page = UI_PAGE_TAROT;
            ui->tarot_hist_open = 0;
            wifi_sta_net_demand();   /* [D467] 第三张牌会自动解牌，提前把网抬起来 */
            tarot_hint(ui);
            ESP_LOGI(TAG, "apps -> tarot (resume=%d)", !ui->tarot_fresh);
        } else if (idx == 4) {
            /* 书架（D343）：每次进都重扫 SD，插卡/传书后不用重启。 */
            book_close();
            book_scan();
            ui->book_mode = 0;
            ui->book_focus = 0;
            ui->book_tab = 0;        /* D348：默认停在「正在阅读」 */
            ui->book_find = 0;
            ui->book_q[0] = '\0';
            ui->book_hit_n = 0;
            ui->book_toc_focus = 0;
            ui->page = UI_PAGE_BOOK;
            ESP_LOGI(TAG, "apps -> book (%s)", book_status());
        } else if (idx == 5) {
            /* D483：应用页这一格改名「游戏」，进来是二级页（王座 / 巨洞），
               不再直接开墨铁王朝——墨铁挪到二级页第一格。 */
            ui->games_focus = 0;
            ui->page = UI_PAGE_GAMES;
            ESP_LOGI(TAG, "apps -> games");
        } else if (!app_ready(idx)) {
            /* 未上线：下屏短暂提示，不跳页，避免误以为卡死。 */
            snprintf(ui->ota_notice, sizeof(ui->ota_notice), "%s", i18n_str(I18N_APP_SOON));
            ui->ota_notice_tick = xTaskGetTickCount();
            ESP_LOGI(TAG, "app %d not ready", idx);
        }
        break;
    }
    case KB_ACT_BACKSPACE:
    case KB_ACT_ESC:
        ui->page = UI_PAGE_HOME;
        ui->tarot_fresh = 1;   /* 回桌面 = 这一轮结束，下次进塔罗重抽 */
        ui->tarot_saved = 0;   /* D393：下一轮重新问要不要存文库 */
        ESP_LOGI(TAG, "apps -> home");
        break;
    default:
        break;
    }
}

/* ── D489/D490 巨洞：开场说明 / 菜单 / 存档位 ─────────────────────────────
   菜单（Esc 打开）：继续 / 帮助与得分 / 存档 / 读取存档 / 重新开始 / 退出。
   存档分「自动存档」（adv.sav，退出时写）与 4 个手动存档位（adv1..4.ckpt）；
   存档/读取都先落到一页横排 5 个卡位（自动 + 1..4），选位再 Enter 确认，
   不再一键覆盖，误触也不会把旧存档顶掉。 */
#define ADV_SAVE_PATH    "/sdcard/adv.sav"
#define ADV_SLOT_MAX     4          /* 手动存档位 1..4 */
#define ADV_SLOT_ALL     5          /* 含自动存档那一卡位 */
#define ADV_MENU_ITEMS   6

static void adv_notice(ui_t *ui, const char *s)
{
    snprintf(ui->ota_notice, sizeof(ui->ota_notice), "%s", s);
    ui->ota_notice_tick = xTaskGetTickCount();
}

/* 卡位路径：0 = 自动存档，1..4 = 手动存档位。 */
static void adv_slot_path(int idx, char *buf, size_t n)
{
    if (idx <= 0) snprintf(buf, n, "%s", ADV_SAVE_PATH);
    else          snprintf(buf, n, "/sdcard/adv%d.ckpt", idx);
}

static bool adv_slot_exists(int idx)
{
    char p[32];
    adv_slot_path(idx, p, sizeof(p));
    FILE *f = fopen(p, "rb");
    if (!f) return false;
    fclose(f);
    return true;
}

/* 打开存档位页：mode 1=存档 2=读取。顺手记下哪些位已有档，供上屏显示"有档/空位"。 */
static void adv_open_slots(ui_t *ui, int mode)
{
    ui->adv_slot = mode;
    ui->adv_slot_focus = 0;
    uint8_t has = 0;
    for (int i = 0; i < ADV_SLOT_ALL; i++)
        if (adv_slot_exists(i)) has |= (uint8_t)(1u << i);
    ui->adv_slot_has = has;
    ui->adv_menu = 0;
}

/* 新开局先给一页说明（原来是 app_adv 自己那句"欢迎来到…完整汉化版"，已去掉）。 */
static void adv_show_intro(ui_t *ui)
{
    adv_state_t *g = ui->adv;
    if (!g) return;
    snprintf(g->out, sizeof(g->out),
             "1976 年，Will Crowther 照着自己钻过的猛犸洞，\n"
             "用文字搭出了第一个能钻进去的洞穴世界。\n"
             "第二年 Don Woods 把它扩成完整的寻宝冒险——\n"
             "文字冒险就是从这儿开始的。\n"
             "目标 12 件宝藏回小屋，满分 350；先点灯 on 再下洞。");
    g->cmd[0] = '\0';
    g->page = 0;
    ui->adv_intro = true;
}

/* 存档位页：左右选位，Enter 存入/读取，Esc 回菜单。 */
static void adv_slot_handle(ui_t *ui, const kb_event_t *ev)
{
    const int n = (ui->adv_slot == 1) ? ADV_SLOT_MAX : ADV_SLOT_ALL;
    switch (ev->action) {
    case KB_ACT_LEFT:
    case KB_ACT_UP:
        ui->adv_slot_focus = (ui->adv_slot_focus + n - 1) % n;
        return;
    case KB_ACT_RIGHT:
    case KB_ACT_DOWN:
    case KB_ACT_TAB:
        ui->adv_slot_focus = (ui->adv_slot_focus + 1) % n;
        return;
    case KB_ACT_ESC:
        ui->adv_menu_focus = (ui->adv_slot == 1) ? 2 : 3;
        ui->adv_slot = 0;
        ui->adv_menu = 1;
        return;
    case KB_ACT_NEWLINE:
        break;
    default:
        return;
    }

    adv_state_t *g = ui->adv;
    if (!g) { ui->adv_slot = 0; return; }
    /* 存档模式光标 0..3 对应 1..4 号位；读取模式光标直接对应卡位（0=自动）。 */
    const int idx = (ui->adv_slot == 1) ? ui->adv_slot_focus + 1 : ui->adv_slot_focus;
    char path[32], msg[40];
    adv_slot_path(idx, path, sizeof(path));

    if (ui->adv_slot == 1) {
        if (adv_save(g, path)) {
            snprintf(msg, sizeof(msg), "已存入存档 %d", idx);
            adv_notice(ui, msg);
        } else {
            adv_notice(ui, "无 SD 卡，存档失败");
        }
    } else {
        adv_state_t *tmp = heap_caps_malloc(sizeof(*tmp), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!tmp) tmp = heap_caps_malloc(sizeof(*tmp), MALLOC_CAP_8BIT);
        if (!tmp) {
            adv_notice(ui, "内存不足，读档失败");
            return;
        }
        if (adv_load(tmp, path)) {
            memcpy(g, tmp, sizeof(*g));
            snprintf(msg, sizeof(msg), idx ? "已读取存档 %d" : "已读取自动存档", idx);
            adv_notice(ui, msg);
            ui->adv_intro = false;
        } else {
            adv_notice(ui, "这个档位还是空的");
        }
        heap_caps_free(tmp);
    }
    ui->adv_slot = 0;
    ui->adv_menu = 0;
}

static void adv_menu_handle(ui_t *ui, const kb_event_t *ev)
{
    if (ui->adv_menu == 2) {              /* 帮助页：任意键回菜单 */
        if (ev->action == KB_ACT_ESC || ev->action == KB_ACT_NEWLINE ||
            ev->action == KB_ACT_BACKSPACE || ev->action == KB_ACT_LEFT ||
            ev->action == KB_ACT_RIGHT || ev->action == KB_ACT_UP ||
            ev->action == KB_ACT_DOWN || ev->action == KB_ACT_TAB)
            ui->adv_menu = 1;
        return;
    }

    switch (ev->action) {
    case KB_ACT_UP:
    case KB_ACT_LEFT:
        ui->adv_menu_focus = (ui->adv_menu_focus + ADV_MENU_ITEMS - 1) % ADV_MENU_ITEMS;
        return;
    case KB_ACT_DOWN:
    case KB_ACT_RIGHT:
    case KB_ACT_TAB:
        ui->adv_menu_focus = (ui->adv_menu_focus + 1) % ADV_MENU_ITEMS;
        return;
    case KB_ACT_ESC:
        ui->adv_menu = 0;
        return;
    case KB_ACT_NEWLINE:
        break;
    default:
        return;
    }

    adv_state_t *g = ui->adv;
    if (!g) { ui->adv_menu = 0; return; }
    switch (ui->adv_menu_focus) {
    case 0:                                     /* 继续 */
        ui->adv_menu = 0;
        break;
    case 1:                                     /* 帮助与得分 */
        ui->adv_menu = 2;
        break;
    case 2:                                     /* 存档：先进选位页 */
        adv_open_slots(ui, 1);
        break;
    case 3:                                     /* 读取存档：先进选位页 */
        adv_open_slots(ui, 2);
        break;
    case 4:                                     /* 重新开始 */
        adv_init(g);
        adv_show_intro(ui);
        adv_notice(ui, "已重新开始");
        ui->adv_menu = 0;
        break;
    default:                                    /* 退出游戏 */
        adv_save(g, ADV_SAVE_PATH);
        ui->adv_menu = 0;
        ui->page = UI_PAGE_GAMES;
        ui->games_focus = 1;
        ui->force_base = true;   /* D519 局内回二级页：一次 GC 全刷 */
        ESP_LOGI(TAG, "adv -> games (menu exit)");
        break;
    }
}

/* ── D483 游戏二级页：0=王座（墨铁王朝） 1=巨洞（巨洞冒险）──────────────
   应用页那格图标/文案不动（仍是原「王座」图标，文案改成「游戏」），
   真正的游戏入口收进这一层，后面再加游戏只往下长。 */
#define GAMES_ITEM_COUNT 4

static void games_handle(ui_t *ui, const kb_event_t *ev)
{
    switch (ev->action) {
    case KB_ACT_TAB:
    case KB_ACT_RIGHT:
    case KB_ACT_DOWN:
        ui->games_focus = (ui->games_focus + 1) % GAMES_ITEM_COUNT;
        break;
    case KB_ACT_LEFT:
    case KB_ACT_UP:
        ui->games_focus = (ui->games_focus + GAMES_ITEM_COUNT - 1) % GAMES_ITEM_COUNT;
        break;
    case KB_ACT_NEWLINE:
        if (ui->games_focus == 0) {
            /* 王座：有存档续玩，没存档开新王朝（原应用页那套逻辑）。 */
            ink_enter(&ui->ink);
            ui->ink_dirty = true;
            ui->page = UI_PAGE_INK;
            ui->cover = COVER_THRONE;   /* D531 先看封面 */
            ESP_LOGI(TAG, "games -> ink (ki=%d act=%d beat=%d)",
                     ui->ink.ki, ui->ink.act, ui->ink.beat);
        } else if (ui->games_focus == 2) {
            /* 快艇骰子：最高分档延到这里才读——开机时 SD 未必挂好，
               读失败会把 hi 记成 0、退出时再覆盖真纪录。 */
            if (!ui->yz_ready) {
                yz_init();
                ui->yz_ready = true;
            }
            yz_enter();
            ui->page = UI_PAGE_YZ;
            ui->cover = COVER_YZ;       /* D531 先看封面 */
            ESP_LOGI(TAG, "games -> yz");
        } else if (ui->games_focus == 1) {
            /* 巨洞：首次进来才在 PSRAM 里开 1.5KB 状态，init 后读档；
               之后照着当前状态接着玩。PSRAM 不够时退回内部堆。 */
            if (!ui->adv) {
                ui->adv = heap_caps_calloc(1, sizeof(*ui->adv),
                                           MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
                if (!ui->adv) ui->adv = heap_caps_calloc(1, sizeof(*ui->adv),
                                                         MALLOC_CAP_8BIT);
            }
            if (!ui->adv) {
                snprintf(ui->ota_notice, sizeof(ui->ota_notice), "内存不足，巨洞打不开");
                ui->ota_notice_tick = xTaskGetTickCount();
                ESP_LOGW(TAG, "adv alloc failed");
                break;
            }
            if (!ui->adv_ready) {
                adv_init(ui->adv);
                if (!adv_load(ui->adv, ADV_SAVE_PATH)) adv_show_intro(ui);
                ui->adv_ready = true;
            }
            ui->adv_menu = 0;
            ui->adv_slot = 0;
            ui->page = UI_PAGE_ADV;
            ui->cover = COVER_CAVE;     /* D531 先看封面 */
            ESP_LOGI(TAG, "games -> adv (room=%u score=%u turns=%u)",
                     (unsigned)ui->adv->room, (unsigned)ui->adv->score,
                     (unsigned)ui->adv->turns);
        } else if (ui->games_focus == 3) {
            /* 扫雷：纯内存状态（284 B），无文件 IO，init 一次就够。 */
            if (!ui->ms_ready) {
                ms_init();
                ui->ms_ready = true;
            }
            ms_enter();
            ui->page = UI_PAGE_MS;
            ui->cover = COVER_MS;       /* D531 先看封面 */
            ESP_LOGI(TAG, "games -> ms");
        }
        break;
    case KB_ACT_BACKSPACE:
    case KB_ACT_ESC:
        ui->page = UI_PAGE_APPS;
        ESP_LOGI(TAG, "games -> apps");
        break;
    default:
        break;
    }
}

/* ── D506 快艇骰子：键全部交给模块；模块内部按 Esc 会自己落盘并把 active 置 false，
   这里检测到就回二级页（不用模块去动 ui，保持模块自包含）。 */
static void yz_handle(ui_t *ui, const kb_event_t *ev)
{
    (void)yz_key(ev);
    if (!yz_active()) {
        ui->page = UI_PAGE_GAMES;
        ui->games_focus = 2;
        ui->force_base = true;   /* D519 局内回二级页：清掉计分表残留，一次 GC 全刷 */
        ESP_LOGI(TAG, "yz -> games");
    }
}

/* ── D508 扫雷：同上，模块自己吞 Esc 并置 active=false。 */
static void ms_handle(ui_t *ui, const kb_event_t *ev)
{
    (void)ms_key(ev);
    if (!ms_active()) {
        ui->page = UI_PAGE_GAMES;
        ui->games_focus = 3;
        ui->force_base = true;   /* D519 局内回二级页：清掉雷区残留，一次 GC 全刷 */
        ESP_LOGI(TAG, "ms -> games");
    }
}

/* ── 巨洞冒险：命令行式文字冒险（英文指令 + 下屏快捷槽 1..4）
   按键口径：Esc 开菜单；Tab 正文翻页；回车执行（空则 look）；
   命令行空时方向键直接走 N/S/W/E；1..4 触发下屏对应快捷动作；其余可打印
   ASCII 进命令行（汉字不行，游戏只认英文指令）。 */
static void adv_handle(ui_t *ui, const kb_event_t *ev)
{
    adv_state_t *g = ui->adv;
    if (!g) { ui->page = UI_PAGE_GAMES; return; }

    if (ui->adv_slot) { adv_slot_handle(ui, ev); return; }
    if (ui->adv_menu) { adv_menu_handle(ui, ev); return; }

    /* 开场说明页：任意键/回车直接进洞。 */
    if (ui->adv_intro) {
        if (ev->action == KB_ACT_NEWLINE || ev->action == KB_ACT_TYPE ||
            ev->action == KB_ACT_ESC || ev->action == KB_ACT_BACKSPACE) {
            ui->adv_intro = false;
            g->cmd[0] = '\0';
            adv_step(g, "look");
        }
        return;
    }

    const size_t clen = strlen(g->cmd);

    if (ev->action == KB_ACT_ESC) {
        ui->adv_menu = 1;
        ui->adv_menu_focus = 0;
        return;
    }
    if (ev->action == KB_ACT_BACKSPACE) {
        if (clen > 0) g->cmd[clen - 1] = '\0';
        else {
            adv_save(g, ADV_SAVE_PATH);
            ui->page = UI_PAGE_GAMES;
            ui->games_focus = 1;
            ui->force_base = true;   /* D519 局内回二级页：一次 GC 全刷 */
            ESP_LOGI(TAG, "adv -> games (bsp)");
        }
        return;
    }
    if (ev->action == KB_ACT_NEWLINE) {
        if (clen > 0) {
            char tmp[ADV_CMD_CAP];
            memcpy(tmp, g->cmd, sizeof(tmp));
            tmp[ADV_CMD_CAP - 1] = '\0';
            g->cmd[0] = '\0';
            adv_step(g, tmp);
        } else {
            adv_step(g, "look");
        }
        return;
    }
    if (clen == 0) {
        switch (ev->action) {
        case KB_ACT_UP:    adv_move(g, ADV_DIR_N); return;
        case KB_ACT_DOWN:  adv_move(g, ADV_DIR_S); return;
        case KB_ACT_LEFT:  adv_move(g, ADV_DIR_W); return;
        case KB_ACT_RIGHT: adv_move(g, ADV_DIR_E); return;
        case KB_ACT_TAB:   g->page++; return;
        default: break;
        }
    }
    if (ev->action == KB_ACT_TYPE) {
        const char c = ev->ch;
        if (clen == 0 && c >= '1' && c <= '4') {
            adv_quick_t qs[ADV_QUICK_MAX];
            const int nq = adv_build_quicks(g, qs);
            if (c - '1' < nq) adv_step(g, qs[c - '1'].cmd);
            return;
        }
        if (c >= 0x20 && c <= 0x7E && clen + 1 < ADV_CMD_CAP) {
            g->cmd[clen] = c;
            g->cmd[clen + 1] = '\0';
        }
    }
}

/* ── 对话（D383）：上屏信息框 + 下屏仪表板 ────────────────────────────────
   数字键 1/2/3 直选，方向键上下移焦点 + 回车确认，两套并行。
   选完进等待态：本函数不排期，主循环每 20ms 一拍 game_tick，到点自动切节点。 */
/* ── 墨铁王朝：左右选边 + 回车确认；G 图鉴；死亡页回车传位 ────────────── */
static void ink_handle(ui_t *ui, const kb_event_t *ev)
{
    ink_state_t *g = &ui->ink;

    /* 图鉴页：任意键 / G / Esc 关掉 */
    if (g->state == 2) {
        if (ev->action == KB_ACT_ESC || ev->action == KB_ACT_BACKSPACE ||
            ev->action == KB_ACT_NEWLINE ||
            (ev->action == KB_ACT_TYPE && (ev->ch == 'g' || ev->ch == 'G'))) {
            g->state = 0;
            ui->ink_dirty = true;
        }
        return;
    }

    if (ev->action == KB_ACT_ESC || ev->action == KB_ACT_BACKSPACE) {
        ink_save(g);
        /* D483：墨铁已下沉到「游戏」二级页，退出要回二级页，别直接跳回应用页。 */
        ui->page = UI_PAGE_GAMES;
        ui->games_focus = 0;
        ui->force_base = true;   /* D519 局内回二级页：一次 GC 全刷 */
        ESP_LOGI(TAG, "ink -> games (ki=%d act=%d yr=%d)", g->ki, g->act, ink_year(g));
        return;
    }

    if (ev->action == KB_ACT_TYPE && (ev->ch == 'g' || ev->ch == 'G')) {
        g->state = 2;
        ui->ink_dirty = true;
        return;
    }

    /* 死亡 / 王朝终结：回车传位，R 重开本王朝 */
    if (g->state == 1 || g->state == 3) {
        if (ev->action == KB_ACT_NEWLINE) {
            ink_next_king(g);
            ui->ink_dirty = true;
            ESP_LOGI(TAG, "ink next king -> %d", g->ki);
        } else if (ev->action == KB_ACT_TYPE && (ev->ch == 'r' || ev->ch == 'R')) {
            ink_restart(g);
            ui->ink_dirty = true;
        }
        return;
    }

    switch (ev->action) {
    case KB_ACT_LEFT:
    case KB_ACT_UP:
        g->focus = 0; ui->ink_dirty = true; break;
    case KB_ACT_RIGHT:
    case KB_ACT_DOWN:
        g->focus = 1; ui->ink_dirty = true; break;
    case KB_ACT_TAB:
        g->focus = (uint8_t)(g->focus ^ 1); ui->ink_dirty = true; break;
    case KB_ACT_NEWLINE:
        ink_pick(g, g->focus);
        ui->ink_dirty = true;
        break;
    case KB_ACT_TYPE:
        if (ev->ch == '1' || ev->ch == 'a' || ev->ch == 'A') { g->focus = 0; ui->ink_dirty = true; }
        else if (ev->ch == '2' || ev->ch == 'd' || ev->ch == 'D') { g->focus = 1; ui->ink_dirty = true; }
        break;
    default:
        break;
    }
}

static void game_handle(ui_t *ui, const kb_event_t *ev)
{
    game_state_t *g = &ui->game;

    if (ev->action == KB_ACT_BACKSPACE || ev->action == KB_ACT_ESC) {
        game_save(g);
        ui->page = UI_PAGE_APPS;
        ESP_LOGI(TAG, "game -> apps (node=%d)", g->node);
        return;
    }

    if (g->state == 2) {
        /* 终局页：回车从头再来（覆盖存档） */
        if (ev->action == KB_ACT_NEWLINE) {
            game_reset(g);
            ESP_LOGI(TAG, "game restart");
        }
        return;
    }
    if (g->state == 1) return;          /* 等对方回话时按键一律忽略 */

    const game_node_t *n = game_cur(g);
    if (!n || n->nopt == 0) return;

    switch (ev->action) {
    case KB_ACT_DOWN:
    case KB_ACT_TAB:
        g->focus = (g->focus + 1) % n->nopt;
        break;
    case KB_ACT_UP:
        g->focus = (g->focus + n->nopt - 1) % n->nopt;
        break;
    case KB_ACT_NEWLINE:
        game_pick(g, g->focus);
        break;
    case KB_ACT_TYPE:
        if (ev->ch >= '1' && ev->ch < (char)('1' + n->nopt))
            game_pick(g, ev->ch - '1');
        break;
    default:
        break;
    }
}

/* ── 书架（D343 / D348）：两标签列表选书 → 正文左右翻页 / 目录跳章 ─────────
   标签：0=正在阅读（NVS 进度串顺序）1=书架（全部书目）。
   Ctrl+F 进下屏拼音检索，上屏只有命中列表；ESC 逐层退出：正文/目录 → 列表 → 应用页。 */

#define BOOK_LIST_VISIBLE 6

/* 当前列表来源条数：检索态 → 命中数；否则按标签。 */
static int book_sel_count(const ui_t *ui)
{
    if (ui->book_find) return ui->book_hit_n;
    return ui->book_tab == 0 ? book_recent_count() : book_count();
}

/* 当前列表第 k 项对应的书下标（越界 -1）。 */
static int book_sel_index(const ui_t *ui, int k)
{
    if (ui->book_find) return (k >= 0 && k < ui->book_hit_n) ? ui->book_hit[k] : -1;
    return ui->book_tab == 0 ? book_recent_at(k) : (k >= 0 && k < book_count() ? k : -1);
}

static void book_sel_open(ui_t *ui, int k)
{
    const int idx = book_sel_index(ui, k);
    if (idx < 0) return;
    /* 换书前先把上一本的进度落盘，再关掉旧书 */
    book_close();
    if (book_open(idx)) {
        ui->book_mode = 1;
        ui->book_find = 0;
        ESP_LOGI(TAG, "book open [%d] %s (%d pages, toc=%d)", idx,
                 book_open_name(), book_pages(), book_toc_count());
    }
}

/* D353：目录页「书签项 + 章节项」总条数。 */
static int book_toc_total(void)
{
    return book_bm_count() + book_toc_count();
}

static void book_handle(ui_t *ui, const kb_event_t *ev)
{
    /* ① 正文阅读态 */
    if (ui->book_mode == 1) {
        switch (ev->action) {
        case KB_ACT_LEFT:
        case KB_ACT_UP:
            if (book_page() > 0) book_page_set(book_page() - 1);
            break;
        case KB_ACT_RIGHT:
        case KB_ACT_DOWN:
            if (book_page() + 1 < book_pages()) book_page_set(book_page() + 1);
            break;
        case KB_ACT_MARK: {           /* D353 Ctrl+D：当前页加/删书签 */
            const bool on = book_bm_toggle(book_page());
            snprintf(ui->ota_notice, sizeof(ui->ota_notice), "%s",
                     i18n_str(on ? I18N_BOOK_BM_ON : I18N_BOOK_BM_OFF));
            ui->ota_notice_tick = xTaskGetTickCount();
            feedback_notify(on ? FB_OK : FB_DEL);
            ESP_LOGI(TAG, "book mark %s p%d (n=%d)", on ? "add" : "del",
                     book_page(), book_bm_count());
            break;
        }
        case KB_ACT_GOTO:             /* D371 Ctrl+G / Tab：跳到指定页 */
        case KB_ACT_TAB:
            ui->book_mode = 3;
            ui->book_goto_buf[0] = '\0';
            ESP_LOGI(TAG, "book -> goto (%d/%d)", book_page() + 1, book_pages());
            break;
        case KB_ACT_NEWLINE:
            if (book_toc_total() > 0) {
                ui->book_mode = 2;
                const int nb = book_bm_count();
                const int cur = book_toc_current();
                ui->book_toc_focus = (book_toc_count() == 0) ? 0 : nb + (cur < 0 ? 0 : cur);
                ESP_LOGI(TAG, "book -> toc (%d mark(s) + %d chapter(s), at %d)",
                         nb, book_toc_count(), ui->book_toc_focus);
            } else if (book_page() + 1 < book_pages()) {
                book_page_set(book_page() + 1);
            }
            break;
        case KB_ACT_BACKSPACE:
        case KB_ACT_ESC:
            book_close();               /* D348：回列表，不再直接跳应用页 */
            ui->book_mode = 0;
            ESP_LOGI(TAG, "book -> list");
            break;
        default:
            break;
        }
        return;
    }

    /* ② 跳页输入态（D371）：数字键累积页码，回车跳过去，退格删一位/清空退出 */
    if (ui->book_mode == 3) {
        const char ch = ev->ch;
        switch (ev->action) {
        case KB_ACT_BACKSPACE: {
            const int gl = (int)strlen(ui->book_goto_buf);
            if (gl > 0) ui->book_goto_buf[gl - 1] = '\0';
            else        ui->book_mode = 1;      /* 空串再退格 = 退出 */
            break;
        }
        case KB_ACT_ESC:
            ui->book_mode = 1;
            break;
        case KB_ACT_NEWLINE: {
            const int want = atoi(ui->book_goto_buf);
            if (want > 0) {
                int pg = want - 1;
                if (pg < 0) pg = 0;
                if (pg > book_pages() - 1) pg = book_pages() - 1;
                book_page_set(pg);
                ESP_LOGI(TAG, "goto -> %d/%d (asked %d)", book_page() + 1, book_pages(), want);
            }
            ui->book_mode = 1;
            break;
        }
        default:
            if (ch >= '0' && ch <= '9') {
                const int gl = (int)strlen(ui->book_goto_buf);
                if (gl < (int)sizeof(ui->book_goto_buf) - 1) {
                    ui->book_goto_buf[gl] = ch;
                    ui->book_goto_buf[gl + 1] = '\0';
                }
            }
            break;
        }
        return;
    }

    /* ③ 目录菜单态（D353：前 nbm 项是书签，其后是章节） */
    if (ui->book_mode == 2) {
        const int nb = book_bm_count();
        const int nt = book_toc_count();
        const int n  = nb + nt;
        switch (ev->action) {
        case KB_ACT_UP:
        case KB_ACT_LEFT:
            if (n > 0) ui->book_toc_focus = (ui->book_toc_focus + n - 1) % n;
            break;
        case KB_ACT_DOWN:
        case KB_ACT_RIGHT:
            if (n > 0) ui->book_toc_focus = (ui->book_toc_focus + 1) % n;
            break;
        case KB_ACT_MARK:
            /* 光标停在书签项上时 Ctrl+D 删掉它，顺手修正光标。 */
            if (ui->book_toc_focus < nb) {
                book_page_set(book_bm_page(ui->book_toc_focus));
                book_bm_toggle(book_page());
                if (ui->book_toc_focus > 0) ui->book_toc_focus--;
                feedback_notify(FB_DEL);
                ESP_LOGI(TAG, "book mark del from toc (n=%d)", book_bm_count());
            }
            break;
        case KB_ACT_NEWLINE:
            if (n > 0) {
                const int f = ui->book_toc_focus;
                const int pg = (f < nb) ? book_bm_page(f) : book_toc_page(f - nb);
                book_page_set(pg);
                ui->book_mode = 1;
                ESP_LOGI(TAG, "toc jump -> %d/%d (%s)", book_page() + 1, book_pages(),
                         f < nb ? "bookmark" : book_toc_title(f - nb));
            }
            break;
        case KB_ACT_BACKSPACE:
        case KB_ACT_ESC:
            ui->book_mode = 1;
            break;
        default:
            break;
        }
        return;
    }

    /* ③ 列表态（含下屏检索） */
    const int n = book_sel_count(ui);
    if (ev->action != KB_ACT_DEL) ui->book_del_arm = 0;
    if (n > 0) {
        if (ui->book_focus >= n) ui->book_focus = n - 1;
        if (ui->book_focus < 0)  ui->book_focus = 0;
    } else {
        ui->book_focus = 0;
    }

    if (ui->book_find) {
        switch (ev->action) {
        case KB_ACT_UP:
        case KB_ACT_LEFT:
            if (n > 0) ui->book_focus = (ui->book_focus + n - 1) % n;
            return;
        case KB_ACT_DOWN:
        case KB_ACT_RIGHT:
            if (n > 0) ui->book_focus = (ui->book_focus + 1) % n;
            return;
        case KB_ACT_NEWLINE:
            book_sel_open(ui, ui->book_focus);
            return;
        case KB_ACT_BACKSPACE: {
            const int ql = (int)strlen(ui->book_q);
            if (ql > 0) {
                ui->book_q[ql - 1] = '\0';
                ui->book_hit_n = book_search(ui->book_q, ui->book_hit, 64);
                ui->book_focus = 0;
            } else {
                ui->book_find = 0;          /* 空串再退格 = 退出检索 */
            }
            return;
        }
        case KB_ACT_ESC:
            ui->book_find = 0;
            ui->book_focus = 0;
            return;
        default:
            break;
        }
        const char ch = ev->ch;
        if (ch >= 'A' && ch <= 'Z') {
            const int ql = (int)strlen(ui->book_q);
            if (ql < (int)sizeof(ui->book_q) - 1) {
                ui->book_q[ql] = (char)(ch - 'A' + 'a');
                ui->book_q[ql + 1] = '\0';
                ui->book_hit_n = book_search(ui->book_q, ui->book_hit, 64);
                ui->book_focus = 0;
            }
        } else if ((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9')) {
            const int ql = (int)strlen(ui->book_q);
            if (ql < (int)sizeof(ui->book_q) - 1) {
                ui->book_q[ql] = ch;
                ui->book_q[ql + 1] = '\0';
                ui->book_hit_n = book_search(ui->book_q, ui->book_hit, 64);
                ui->book_focus = 0;
            }
        }
        return;
    }

    switch (ev->action) {
    case KB_ACT_TAB:
    case KB_ACT_LEFT:
    case KB_ACT_RIGHT:
        ui->book_tab ^= 1;
        ui->book_focus = 0;
        ui->book_del_arm = 0;
        ESP_LOGI(TAG, "book tab -> %s", ui->book_tab ? "shelf" : "recent");
        break;
    case KB_ACT_SORT:               /* D355：名称 → 大小 → 最近 循环 */
        book_sort_cycle();
        ui->book_focus = 0;
        ui->book_del_arm = 0;
        feedback_notify(FB_OK);
        break;
    case KB_ACT_DEL: {              /* D355：连按两次 Delete 才真删 */
        const int idx = book_sel_index(ui, ui->book_focus);
        if (idx < 0) break;
        if (ui->book_del_arm == idx + 1) {
            ui->book_del_arm = 0;
            if (book_delete(idx)) {
                const int n2 = book_sel_count(ui);
                if (ui->book_focus >= n2 && ui->book_focus > 0) ui->book_focus = n2 - 1;
                feedback_notify(FB_DEL);
            } else {
                feedback_notify(FB_ERR);
            }
        } else {
            ui->book_del_arm = idx + 1;   /* 第一次按下：武装 */
            /* D394：原来这里发 FB_ERR（下屏居中「操作失败」），和下面「再按一次删除」的行文
               叠在一起，看着像是删失败了。武装只是等确认，不是错误，不发反馈。 */
            /* D363：光有提示音听不出是"删了"还是"待确认"，下屏给一行字（4 秒淡出）。
               D369：带上书名（最多 6 个汉字），避免连按删错稿。 */
            {
                const char *nm = book_name(idx);
                char nm6[28];
                int cn = 0, o = 0;
                while (nm[o] && cn < 6 && o < (int)sizeof(nm6) - 4) {
                    const uint8_t c0 = (uint8_t)nm[o];
                    const int l = (c0 >= 0xF0) ? 4 : (c0 >= 0xE0) ? 3 : (c0 >= 0xC0) ? 2 : 1;
                    memcpy(nm6 + o, nm + o, (size_t)l);
                    o += l;
                    cn++;
                }
                nm6[o] = '\0';
                snprintf(ui->dict_notice, sizeof(ui->dict_notice), "%s「%s」",
                         i18n_str(I18N_DEL_AGAIN), nm6);
            }
            ui->dict_notice_tick = xTaskGetTickCount();
            ESP_LOGI(TAG, "delete armed: %s (press Delete again)", book_name(idx));
        }
        break;
    }
    case KB_ACT_UP:
        if (n > 0) ui->book_focus = (ui->book_focus + n - 1) % n;
        break;
    case KB_ACT_DOWN:
        if (n > 0) ui->book_focus = (ui->book_focus + 1) % n;
        break;
    case KB_ACT_NEWLINE:
        book_sel_open(ui, ui->book_focus);
        break;
    case KB_ACT_FIND:
        ui->book_find = 1;
        ui->book_q[0] = '\0';
        ui->book_hit_n = 0;
        ui->book_focus = 0;
        ESP_LOGI(TAG, "book -> find");
        break;
    case KB_ACT_BACKSPACE:
    case KB_ACT_ESC:
        book_close();
        ui->page = UI_PAGE_APPS;
        ESP_LOGI(TAG, "book list -> apps");
        break;
    default:
        break;
    }
}

/* ── 天气页（#419）：只有两个动作，回车强制刷新、ESC 返回应用页 ───────────── */

static void weather_handle(ui_t *ui, const kb_event_t *ev)
{
    switch (ev->action) {
    case KB_ACT_NEWLINE:
        if (!weather_busy()) {
            weather_start(true);
            snprintf(ui->ota_notice, sizeof(ui->ota_notice), "%s", i18n_str(I18N_WX_LOADING));
            ui->ota_notice_tick = xTaskGetTickCount();
            ESP_LOGI(TAG, "weather refresh");
        }
        break;
    case KB_ACT_BACKSPACE:
    case KB_ACT_ESC:
        ui->page = UI_PAGE_APPS;
        ESP_LOGI(TAG, "weather -> apps");
        break;
    default:
        break;
    }
}

/* ── #425 待办页（D275 改版）─────────────────────────────────────────────
   第一行固定是「录入待办」按钮（todo_focus==0），下面 4 行是条目（focus 1..N）。
   条目由 app_todo 按提醒时间排序，列表整体滚动（todo_scroll = 可见首条下标），
   不再有上下页标签。长按空格只在录入按钮上生效，条目上按空格/回车弹确认框。 */
#define TODO_LIST_ROWS 4

static void todo_move(ui_t *ui, int dir)
{
    int n = todo_count();
    int f = ui->todo_focus + dir;
    if (f < 0) f = 0;
    if (f > n) f = n;
    ui->todo_focus = f;
    if (f > 0) {
        int idx = f - 1;
        if (idx < ui->todo_scroll) ui->todo_scroll = idx;
        if (idx > ui->todo_scroll + TODO_LIST_ROWS - 1)
            ui->todo_scroll = idx - (TODO_LIST_ROWS - 1);
    }
    int maxs = n > TODO_LIST_ROWS ? n - TODO_LIST_ROWS : 0;
    if (ui->todo_scroll > maxs) ui->todo_scroll = maxs;
    if (ui->todo_scroll < 0) ui->todo_scroll = 0;
}

static void todo_open_confirm(ui_t *ui)
{
    if (ui->todo_focus <= 0) return;
    const todo_item_t *it = todo_get(ui->todo_focus - 1);
    if (!it || !it->used) return;
    ui->todo_confirm       = it->done ? TODO_CONFIRM_DEL : TODO_CONFIRM_DONE;
    ui->todo_confirm_focus = 0;
}

static void todo_start_voice(ui_t *ui)
{
    int slot = todo_count();
    if (slot >= TODO_N) {
        snprintf(ui->todo_notice, sizeof(ui->todo_notice), "%s", "待办已满，先删一条");
        ui->todo_notice_tick = xTaskGetTickCount();
        return;
    }
    ui->voice_target    = VOICE_TARGET_TODO;
    ui->todo_voice_slot = slot;
    /* 录音中的重复长按（键盘按住会重复出报告）不算错，静默忽略；
       只有真配不上（没 Key / 会话卡住）才给一句提示。 */
    if (voice_session_busy()) return;
    if (!voice_session_start(ui)) {
        ui->voice_target = VOICE_TARGET_EDITOR;
        const char *why = !asr_client_configured() ? "未填语音 Key"
                        : voice_session_lowheap()  ? "内存紧张，稍后再试"
                                                   : "语音忙，稍后再试";
        snprintf(ui->todo_notice, sizeof(ui->todo_notice), "%s", why);
        ui->todo_notice_tick = xTaskGetTickCount();
    } else {
        ESP_LOGI(TAG, "todo voice start slot=%d", slot);
    }
}

static void todo_handle(ui_t *ui, const kb_event_t *ev)
{
    diag_crumb("todo ev=%d ch=%02x f=%d cf=%d", (int)ev->action,
               (unsigned char)ev->ch, ui->todo_focus, (int)ui->todo_confirm);
    /* 确认弹窗优先吃掉按键：←→ 切焦点，空格/回车执行，ESC 撤。 */
    if (ui->todo_confirm != TODO_CONFIRM_NONE) {
        switch (ev->action) {
        case KB_ACT_LEFT:
        case KB_ACT_RIGHT:
        case KB_ACT_TAB:
            ui->todo_confirm_focus ^= 1;
            break;
        case KB_ACT_NEWLINE:
            if (ui->todo_confirm_focus == 0) {
                int idx = ui->todo_focus - 1;      /* D275：焦点 0 是录入按钮 */
                diag_crumb("todo exec k=%d idx=%d", (int)ui->todo_confirm, idx);
                diag_crumb("pre ih=%u lg=%u",
                           (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
                if (ui->todo_confirm == TODO_CONFIRM_DONE) {
                    todo_mark_done(idx, true);
                    ESP_LOGI(TAG, "todo %d done", idx);
                } else {
                    todo_delete(idx);
                    ESP_LOGI(TAG, "todo %d deleted", idx);
                }
                diag_crumb("post ih=%u lg=%u",
                           (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
                diag_crumb("todo exec ok");
            }
            ui->todo_confirm = TODO_CONFIRM_NONE;
            break;
        case KB_ACT_TYPE:
            /* 弹窗里只认 ←→ + 回车；空格不执行，避免连按两下空格误把条目划掉。 */
            break;
        case KB_ACT_BACKSPACE:
        case KB_ACT_ESC:
            ui->todo_confirm = TODO_CONFIRM_NONE;
            break;
        default:
            break;
        }
        return;
    }

    switch (ev->action) {
    case KB_ACT_TYPE: {
        if (ev->ch >= '1' && ev->ch <= '4') {
            int idx = ui->todo_scroll + (ev->ch - '1');
            ui->todo_focus = idx + 1;             /* 行 0 是录入按钮 */
        } else if (ev->ch == ' ') {          /* 空格短按 = 弹确认（非空条目） */
            todo_open_confirm(ui);
        }
        break;
    }
    case KB_ACT_RIGHT:
    case KB_ACT_LEFT:
    case KB_ACT_TAB:
        break;                                   /* D275：不再翻页 */
    case KB_ACT_UP:
        todo_move(ui, -1);
        break;
    case KB_ACT_DOWN:
        todo_move(ui, +1);
        break;
    case KB_ACT_NEWLINE:
        /* 回车：焦点在录入按钮上就等同长按开录，在条目上则弹确认框。 */
        if (ui->todo_focus <= 0) todo_start_voice(ui);
        else todo_open_confirm(ui);
        break;
    case KB_ACT_VOICE_HOLD:
        /* D275：只有顶部「录入待办」这一行接受长按录音；焦点落在已录入条目上
           一律忽略，避免出现「识别中」卡在条目上的假动作。 */
        if (ui->todo_focus <= 0) todo_start_voice(ui);
        break;
    case KB_ACT_VOICE_STOP:
        if (ui->voice_target == VOICE_TARGET_TODO) voice_session_stop();
        break;
    case KB_ACT_BACKSPACE:
    case KB_ACT_ESC:
        ui->page = UI_PAGE_APPS;
        ui->voice_target = VOICE_TARGET_EDITOR;
        ESP_LOGI(TAG, "todo -> apps");
        break;
    default:
        break;
    }
}

/* ── 无线二级页（WiFi 占位）：已保存 + 可用扫描 + Scan 桩 ─────────────────── */

/* ── WiFi 配网页：已保存 / 扫描列表 / 密码输入 ────────────────────────────── */

/* ── 密钥配置页（#416）：只读状态页，实际填写走设备热点的 /cfg 网页 ─────────
   墨水屏键盘逐字敲 50 位 key 不现实（现有百度 ASR key 就是走网页表单），
   所以这页只负责：看清哪几组已填、以及把手机要打开的地址摆出来。 */
static void keys_handle(ui_t *ui, const kb_event_t *ev)
{
    switch (ev->action) {
    case KB_ACT_NEWLINE:
        /* 回车开热点，手机/电脑连上后填密钥；AP 常驻，回退不关。 */
        wifi_ap_start();
        load_ap_qr_pair("/setup");
        ui->page = UI_PAGE_VOICE_AP;
        ESP_LOGI(TAG, "keys -> AP page to fill credentials");
        break;
    case KB_ACT_BACKSPACE:
    case KB_ACT_ESC:
        ui->page = UI_PAGE_VOICEKEY;
        ui->vk_focus = 0;
        ESP_LOGI(TAG, "keys -> voicekey");
        break;
    default:
        break;
    }
}

static int wifi_list_items(const ui_t *ui)
{
    int saved = wifi_sta_configured() ? 1 : 0;
    /* 已保存项 → 扫描按钮 → 扫描结果（没点过扫描就只有前两段） */
    int listed = ui->wifi_listed ? ui->wifi_scan_n : 0;
    return saved + 1 + listed;
}

static void wifi_handle(ui_t *ui, const kb_event_t *ev)
{
    /* 密码输入态：ASCII 输入 / 退格 / 回车确认 / Esc 取消。 */
    if (ui->wifi_zone == 1) {
        switch (ev->action) {
        case KB_ACT_TYPE: {
            char c = ev->ch;
            if (ui->wifi_pass_len < 64 && c >= 0x20 && c <= 0x7E) {
                ui->wifi_pass[ui->wifi_pass_len++] = c;
                ui->wifi_pass[ui->wifi_pass_len] = '\0';
            }
            break;
        }
        case KB_ACT_BACKSPACE:
            if (ui->wifi_pass_len > 0) {
                ui->wifi_pass_len--;
                ui->wifi_pass[ui->wifi_pass_len] = '\0';
            }
            break;
        case KB_ACT_NEWLINE:
            wifi_sta_save_and_connect(ui->wifi_pick, ui->wifi_pass);
            ui->wifi_zone = 0;
            ui->wifi_pass_len = 0;
            ui->wifi_pass[0] = '\0';
            ESP_LOGI(TAG, "wifi connect to %s", ui->wifi_pick);
            break;
        case KB_ACT_ESC:
            ui->wifi_zone = 0;
            ui->wifi_pass_len = 0;
            ui->wifi_pass[0] = '\0';
            ESP_LOGI(TAG, "wifi password cancelled");
            break;
        default:
            break;
        }
        return;
    }

    int items = wifi_list_items(ui);
    if (ui->wifi_focus >= items) ui->wifi_focus = items - 1;
    if (ui->wifi_focus < 0)      ui->wifi_focus = 0;
    int saved = wifi_sta_configured() ? 1 : 0;

    switch (ev->action) {
    case KB_ACT_UP:
        ui->wifi_focus = (ui->wifi_focus + items - 1) % items;
        break;
    case KB_ACT_DOWN:
    case KB_ACT_TAB:
        ui->wifi_focus = (ui->wifi_focus + 1) % items;
        break;
    case KB_ACT_NEWLINE:
        if (ui->wifi_focus == saved) {
            /* 扫描按钮：阻塞扫描周边 AP，点完结果落在下面。 */
            ui->wifi_listed = 1;
            ui->wifi_scan_n = wifi_sta_scan(ui->wifi_scan, WIFI_SCAN_MAX);
            ESP_LOGI(TAG, "wifi scan -> %d network(s)", ui->wifi_scan_n);
        } else if (ui->wifi_focus < saved) {
            wifi_sta_reconnect();
        } else {
            const wifi_scan_item_t *it = &ui->wifi_scan[ui->wifi_focus - saved - 1];
            strncpy(ui->wifi_pick, it->ssid, sizeof(ui->wifi_pick) - 1);
            ui->wifi_pick[sizeof(ui->wifi_pick) - 1] = '\0';
            if (it->authmode == WIFI_AUTH_OPEN) {
                wifi_sta_save_and_connect(ui->wifi_pick, "");
            } else {
                ui->wifi_pass_len = 0;
                ui->wifi_pass[0] = '\0';
                ui->wifi_zone = 1;   // 进密码输入态
            }
        }
        break;
    case KB_ACT_BACKSPACE:
        if (saved && ui->wifi_focus == 0) {
            wifi_sta_forget();
            feedback_notify(FB_DEL);
            ui->wifi_scan_n = 0;
            ui->wifi_listed = 0;
            ESP_LOGI(TAG, "wifi forgot saved credential");
        } else {
            ui->page = UI_PAGE_CONN;
            ui->conn_focus = 0;
        }
        break;
    case KB_ACT_ESC:
        ui->page = UI_PAGE_CONN;
        ui->conn_focus = 0;
        ESP_LOGI(TAG, "wifi -> conn");
        break;
    default:
        break;
    }
}

/* WiFi 热点导出页：仅 Esc/Backspace 返回导出页；AP 常驻不关。 */
static void wifi_export_handle(ui_t *ui, const kb_event_t *ev)
{
    switch (ev->action) {
    case KB_ACT_BACKSPACE:
    case KB_ACT_ESC:
        ui->page = UI_PAGE_EXPORT;
        ESP_LOGI(TAG, "wifi export -> back to export");
        break;
    default:
        break;
    }
}

/* ── #426 词典页：键入即查 / ↑↓ 选条 / 回车看词条 / Tab 换向 / ESC 返回 ────
   英中按英文词头前缀查；中英按无声调拼音前缀查（daxiongmao → 大熊猫）。
   词条页 ↑↓ 翻整屏，回车或 ESC 回列表。 */
/* 键入即查 + 自动判向：先按当前方向查，查空了就翻另一方向——
   打英文通常英中命中，打拼音通常中英命中，两边都试一次就不用记 Tab。
   Tab 仍可手动锁方向。 */
static void dict_research(ui_t *ui)
{
    ui->dict_sel = 0;
    if (!ui->dict_query[0]) {
        pdict_hist_fill();          /* D357：空查询 → 列最近查过的词 */
        return;
    }
    if (pdict_search(ui->dict_dir, ui->dict_query) > 0) return;
    int other = ui->dict_dir ^ 1;
    if (pdict_search(other, ui->dict_query) > 0) {
        ui->dict_dir = other;
        ESP_LOGI(TAG, "dict dir auto -> %s", other == DICT_DIR_EN ? "en" : "cn");
    }
}

static void dict_handle(ui_t *ui, const kb_event_t *ev)
{
    if (!pdict_available(DICT_DIR_EN) && !pdict_available(DICT_DIR_CN)) {
        ui->page = UI_PAGE_APPS;
        return;
    }

    if (ui->dict_mode == 1) {
        switch (ev->action) {
        case KB_ACT_UP:
            if (ui->dict_page > 0) ui->dict_page--;
            break;
        case KB_ACT_DOWN: {
            pdict_lock();
            const pdict_entry_t *e = pdict_entry();
            int pages = e ? render_dict_pages(e, ui->dict_dir) : 1;
            pdict_unlock();
            if (ui->dict_page + 1 < pages) ui->dict_page++;
            break;
        }
        case KB_ACT_NEWLINE:
        case KB_ACT_BACKSPACE:
        case KB_ACT_ESC:
            ui->dict_mode = 0;
            ui->dict_page = 0;
            ESP_LOGI(TAG, "dict entry -> list");
            break;
        default:
            break;
        }
        return;
    }

    switch (ev->action) {
    case KB_ACT_TYPE: {
        unsigned char c = (unsigned char)ev->ch;
        if (c >= 'A' && c <= 'Z') c = (unsigned char)(c - 'A' + 'a');
        bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '\'';
        if (!ok) break;
        size_t n = strlen(ui->dict_query);
        if (n + 1 < sizeof(ui->dict_query)) {
            ui->dict_query[n] = (char)c;
            ui->dict_query[n + 1] = '\0';
            dict_research(ui);
        }
        break;
    }
    case KB_ACT_BACKSPACE: {
        size_t n = strlen(ui->dict_query);
        if (n == 0) {
            ui->page = UI_PAGE_APPS;
            ESP_LOGI(TAG, "dict -> apps");
            break;
        }
        ui->dict_query[n - 1] = '\0';
        dict_research(ui);
        break;
    }
    case KB_ACT_UP:
        if (ui->dict_sel > 0) ui->dict_sel--;
        break;
    case KB_ACT_DOWN: {
        int n = pdict_hit_count();
        if (ui->dict_sel + 1 < n) ui->dict_sel++;
        break;
    }
    case KB_ACT_NEWLINE:
        if (pdict_hist_mode()) {          /* D357：历史项 → 填进查询再查 */
            char w[24];
            if (pdict_hit_key(ui->dict_sel, w, (int)sizeof(w)) && w[0]) {
                snprintf(ui->dict_query, sizeof(ui->dict_query), "%s", w);
                dict_research(ui);
            }
            break;
        }
        if (pdict_hit_count() > 0 && pdict_open(ui->dict_dir, ui->dict_sel)) {
            ui->dict_mode = 1;
            ui->dict_page = 0;
            pdict_lock();                    /* [D451] 读 s_entry 字段前先持锁 */
            ESP_LOGI(TAG, "dict open: %s", pdict_entry()->word);
            pdict_unlock();
        }
        break;
    case KB_ACT_TAB:
        ui->dict_dir ^= 1;
        ui->dict_sel = 0;
        ui->dict_page = 0;
        pdict_search(ui->dict_dir, ui->dict_query);
        ESP_LOGI(TAG, "dict dir -> %s", ui->dict_dir == DICT_DIR_EN ? "en" : "cn");
        break;
    case KB_ACT_ESC:
        ui->page = UI_PAGE_APPS;
        ESP_LOGI(TAG, "dict -> apps");
        break;
    default:
        break;
    }
}

void ui_handle(ui_t *ui, const kb_event_t *ev)
{
    /* #225 手动 GC 全刷：全局拦截，任何页面置请求标志，refresh 最优先消费。
     * 触发源：双 Shift 同按 / 外接两键同按（key_btn）。 */
    if (ev->action == KB_ACT_FORCE_BASE) {
        ui->force_base = true;
        return;
    }

    /* D230 全局收尾：空格松手一律停录，不管当前在哪一页。
       否则中途切页（录音中按 ESC 回家）会把麦克风留在 RECORDING，
       下屏恐龙按录音档 10 倍速跑、之后每次长按都回「语音忙」。 */
    if (ev->action == KB_ACT_VOICE_STOP) {
        voice_session_stop();
        if (ui->page != UI_PAGE_WRITE && ui->page != UI_PAGE_TODO) return;
    }

    /* D370：空格改成按下沿就上屏；按住够 600ms 判为语音时，键盘层会先发这条，
       把刚才那个空格退回去（此时手还按着，中间不可能有别的输入）。 */
    if (ev->action == KB_ACT_SPACE_UNDO) {
        /* [D574] 那个空格如果是被输入法当"选词"用掉的，就绝不能退：
           退格会吃掉刚上屏的字。窗口给 3 秒（长按阈值 700ms + 报告延迟余量）。 */
        const bool usedByIme = (s_ime_space_tick != 0) &&
            ((int32_t)(xTaskGetTickCount() - s_ime_space_tick) < (int32_t)pdMS_TO_TICKS(3000));
        if (usedByIme) {
            ESP_LOGI(TAG, "SPACE_UNDO ignored: that space was consumed by IME");
            return;
        }
        if (ui->page == UI_PAGE_WRITE && !ui->write_confirm_open) {
            kb_event_t bsp;
            memset(&bsp, 0, sizeof(bsp));
            bsp.action = KB_ACT_BACKSPACE;
            write_handle(ui, &bsp);
        }
        return;
    }

    /* D369：长按空格语音只在写作页/待办页生效，其它页原来按下去毫无反应，
       容易被当成"空格键坏了"。这里给一条下屏提示。 */
    if (ev->action == KB_ACT_VOICE_HOLD &&
        ui->page != UI_PAGE_WRITE && ui->page != UI_PAGE_TODO) {
        snprintf(ui->dict_notice, sizeof(ui->dict_notice), "%s", "语音只在写作页 长按空格");
        ui->dict_notice_tick = xTaskGetTickCount();
        return;
    }
    /* [D574] 选词用的那个空格还按着，不该被当成长按语音：词已经上屏，
       用户只是没松手。窗口跟 SPACE_UNDO 一致（3 秒）。 */
    if (ev->action == KB_ACT_VOICE_HOLD) {
        const bool usedByIme = (s_ime_space_tick != 0) &&
            ((int32_t)(xTaskGetTickCount() - s_ime_space_tick) < (int32_t)pdMS_TO_TICKS(3000));
        if (usedByIme) {
            ESP_LOGI(TAG, "VOICE_HOLD ignored: that space was consumed by IME");
            return;
        }
    }

    /* D531 封面页：进游戏先看整屏 792x272 封面，下屏提示「按空格继续」。
       这里只认空格/回车，其它键一律吞掉——否则玩家在封面状态下摸到方向键，
       会把王座第一张卡选掉、或者让快艇直接进计分板。 */
    if (ui->cover != COVER_NONE) {
        if (ev->action == KB_ACT_ESC) {
            /* 封面态也能退：直接回游戏二级页，别让玩家觉得卡在封面 */
            ui->cover = COVER_NONE;
            ui->page = UI_PAGE_GAMES;
            ui->force_base = true;
            return;
        }
        bool ok = (ev->action == KB_ACT_NEWLINE) ||
                  (ev->action == KB_ACT_TYPE && ev->ch == ' ');
        if (ok) {
            ui->cover = COVER_NONE;
            ui->force_base = true;   /* 封面是整帧位图，离场要一次 GC 全刷盖干净 */
        }
        return;
    }

    /* [D567] 长按 Backspace 的自动重复只在写作页生效：其他页面都把退格当"返回上一级"，
       连发会一口气退好几层。非写作页直接吞掉，不影响单击退格。 */
    if (ev->action == KB_ACT_BACKSPACE_REP && ui->page != UI_PAGE_WRITE) return;

    switch (ui->page) {
    case UI_PAGE_HOME:       home_handle(ui, ev);          break;
    case UI_PAGE_WRITE:      write_handle(ui, ev);          break;
    case UI_PAGE_WRITE_MENU: write_menu_handle(ui, ev);      break;
    case UI_PAGE_LIBRARY:    library_handle(ui, ev);        break;
    case UI_PAGE_EXPORT:     export_handle(ui, ev);         break;
    case UI_PAGE_QR:         qr_handle(ui, ev);             break;
    case UI_PAGE_WIFI_EXPORT: wifi_export_handle(ui, ev);    break;
    case UI_PAGE_VOICE_AP:   voice_ap_handle(ui, ev);       break;
    case UI_PAGE_SETTINGS:   settings_handle(ui, ev);       break;
    case UI_PAGE_CONN:       conn_handle(ui, ev);                          break;
    case UI_PAGE_INPUT:      input_handle(ui, ev);                         break;
    case UI_PAGE_INPUTADV:   inputadv_handle(ui, ev);                      break;
    case UI_PAGE_SCREEN:     screen_handle(ui, ev);                        break;
    case UI_PAGE_VOICEKEY:   voicekey_handle(ui, ev);                      break;
    case UI_PAGE_APPCFG:     appcfg_handle(ui, ev);                        break;
    case UI_PAGE_SYS:        sys_handle(ui, ev);                           break;
    case UI_PAGE_WIFI:       wifi_handle(ui, ev);                          break;
    case UI_PAGE_BT:         bt_handle(ui, ev);                            break;
    case UI_PAGE_USER_WORDS: user_words_handle(ui, ev);                    break;
    case UI_PAGE_SYSINFO:    sysinfo_handle(ui, ev);                       break;
    case UI_PAGE_DIAG:       diag_handle(ui, ev);                          break;
    case UI_PAGE_OTA:        ota_handle(ui, ev);                           break;
    case UI_PAGE_FONT:       font_handle(ui, ev);                           break;
    case UI_PAGE_EXPERIMENT: experiment_handle(ui, ev);                     break;
    case UI_PAGE_APPS:       apps_handle(ui, ev);                           break;
    case UI_PAGE_WEATHER:    weather_handle(ui, ev);                        break;
    case UI_PAGE_TAROT:      tarot_handle(ui, ev);                          break;
    case UI_PAGE_SHIFT:      shift_handle(ui, ev);                          break;
    case UI_PAGE_SSAVER:     ssaver_handle(ui, ev);                         break;
    case UI_PAGE_LOCKMODE:   lockmode_handle(ui, ev);                       break;
    case UI_PAGE_KEYS:       keys_handle(ui, ev);                           break;
    case UI_PAGE_TODO:       todo_handle(ui, ev);                           break;
    case UI_PAGE_DICT:       dict_handle(ui, ev);                           break;
    case UI_PAGE_USB:        usb_handle(ui, ev);                            break;
    case UI_PAGE_BOOK:       book_handle(ui, ev);                           break;
    case UI_PAGE_GAME:       game_handle(ui, ev);                           break;
    case UI_PAGE_INK:        ink_handle(ui, ev);                            break;
    case UI_PAGE_GAMES:      games_handle(ui, ev);                          break;
    case UI_PAGE_ADV:        adv_handle(ui, ev);                            break;
    case UI_PAGE_YZ:         yz_handle(ui, ev);                            break;
    case UI_PAGE_MS:         ms_handle(ui, ev);                            break;
    }
}
