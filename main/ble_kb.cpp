/**
 * @file ble_kb.cpp
 * @brief BLE 键盘适配层：把 BleKbdHost（NimBLE HOGP 主机，vendor 在 components/blekbdhost）
 *        包装成工程原本使用的 ble_kb_* 接口，UI/render 无需改动。
 *
 * 与旧 Bluedroid + esp_hidh 实现的行为对应关系：
 *   - 扫描：组件的 PairingScan 改为"只扫不连"，扫描结果回调喂本文件的列表（增量合并）；
 *   - 连接：列表选中后调 connectTo()，组件负责 验证 0x1812 → 连接(latency=0) → SMP →
 *           读 Report Map → 写 0x2A4E → 订阅全部 0x2A4D，全部按商用键盘的 HOGP 规矩来；
 *   - 已保存：本文件维护 NVS 列表（名字/地址/固定标记），BT18 为随机器绑定、不可删除；
 *   - 按键：组件 pollEvent 出 KeyEvent，本文件压成 boot 报告喂给 hid_kb（与 USB 同一路）。
 */
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#include "esp_log.h"
#include "esp_err.h"
#include "esp_coexist.h"   /* [D423] 连接期间把射频优先给蓝牙 */
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"

#include "hid_kb.h"
#include "ble_kb.h"
#include "diag_log.h"
#include "BleKbdHost.h"

extern "C" {
#include "host/ble_store.h"
#include "feedback.h"   /* C 头文件：必须放进 extern "C"，否则链接期名字被 C++ 修饰 */
}

static const char *TAG = "ble_kb";

/* BT18 是与整机一起出货的那把键盘：识别到就自动连、列表里不可删除。 */
static const char *BT18_NAME = "BT18";
static const uint8_t BT18_BDA[6] = {0x0f, 0x0f, 0x0f, 0xf8, 0xdb, 0x20};

#define SAVED_NS   "blekb"
#define SAVED_KEY  "saved"
#define SAVED_VER  2

typedef struct {
    uint8_t  bda[6];
    uint8_t  addr_type;
    char     name[32];
    bool     fixed;      /* BT18：不可删除 */
} saved_t;

static saved_t        s_saved[BT_SAVED_MAX];
static int            s_saved_n = 0;
static ble_dev_t      s_dev[BLE_DEV_MAX];
static int            s_dev_n = 0;
static volatile uint32_t s_dev_gen = 0;
static volatile bool  s_user_scan = false;
static volatile bool  s_auto_hold = false;   /* 用户点了扫描：别自动连，等他自己挑 */
static QueueHandle_t  s_queue = NULL;
static BleKbdHost    *s_host = NULL;

/* [D448] 扫描回调（NimBLE host task）与主任务共享 s_dev / s_saved。只护"查表 + 拷贝"这一段
   微秒级临界区；NVS、ESP_LOG、connectTo 一律放锁外，避免把协议栈任务卡在锁上。 */
static portMUX_TYPE s_list_mux = portMUX_INITIALIZER_UNLOCKED;
/* 上一次发起连接的目标（已保存记录里的 BDA/类型）：只用来判断"是不是换了一把键盘"。
   不拿广播地址比——RPA 每轮都变，比了等于每次都判"换了"，白丢一次全部发现。 */
static uint8_t s_last_tgt[6] = {0};
static uint8_t s_last_tgt_type = 0;
static bool    s_last_tgt_valid = false;
static volatile bool  s_started = false;
/* D375：待机静默标志（上层 enter_standby/leave_standby 切换）。静默期不自动回连、不重开扫描。 */
static volatile bool  s_radio_off = false;
static TickType_t     s_scan_deadline = 0;
static int            s_fail_n = 0;
static TickType_t     s_fail_tick = 0;
/* D327：每把已保存键盘最后一次露面的时刻。用于"默认键盘(BT18)在附近时别被别的键盘抢走" */
static TickType_t     s_seen_tick[BT_SAVED_MAX];

/* boot 报告缓存（按下键集合），用于把 KeyEvent 还原成 hid_kb 认识的报告 */
static uint8_t s_keys[6];
static uint8_t s_mod = 0;

/* ── 小工具 ─────────────────────────────────────────────────────────────── */

static bool bda_eq(const uint8_t *a, const uint8_t *b) { return memcmp(a, b, 6) == 0; }

static void bda_to_str(const uint8_t *b, char *out, size_t n)
{
    snprintf(out, n, "%02x:%02x:%02x:%02x:%02x:%02x", b[0], b[1], b[2], b[3], b[4], b[5]);
}

static void str_to_bda(const char *s, uint8_t *out)
{
    unsigned v[6] = {0};
    if (sscanf(s, "%x:%x:%x:%x:%x:%x", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) == 6) {
        for (int i = 0; i < 6; i++) out[i] = (uint8_t)v[i];
    }
}

static bool is_bt18(const uint8_t *bda, const char *name)
{
    if (bda_eq(bda, BT18_BDA)) return true;
    return name && name[0] && strcmp(name, BT18_NAME) == 0;
}

static void saved_log(void)
{
    for (int i = 0; i < s_saved_n; i++) {
        char bs[18];
        bda_to_str(s_saved[i].bda, bs, sizeof(bs));
        ESP_LOGI(TAG, "saved[%d] name='%s' bda=%s type=%d fixed=%d",
                 i, s_saved[i].name, bs, s_saved[i].addr_type, (int)s_saved[i].fixed);
    }
}

/* NVS 落盘布局：magic + 条数 + 条目数组。
   D319 之前是「先写 4 字节条数、再从偏移 0 写条目」，后者把条数整个盖掉——
   读回来时条数其实是第一条 bda 的前 4 个字节（BT18 是 0f:0f:0f:xx → 0xF80F0F0F，负数），
   于是每次开机都判成 0 条：已保存列表永远丢、键盘换机后也不会自动回连。 */
#define SAVED_MAGIC 0x3153424Bu   /* "KBS1" */
typedef struct {
    uint32_t magic;
    int32_t  n;
} saved_hdr_t;

static void saved_load(void)
{
    nvs_handle_t h;
    if (nvs_open(SAVED_NS, NVS_READONLY, &h) != ESP_OK) return;
    static uint8_t buf[sizeof(saved_hdr_t) + sizeof(saved_t) * BT_SAVED_MAX];
    size_t len = sizeof(buf);
    if (nvs_get_blob(h, SAVED_KEY, buf, &len) == ESP_OK && len >= sizeof(saved_hdr_t)) {
        saved_hdr_t hdr;
        memcpy(&hdr, buf, sizeof(hdr));
        if (hdr.magic == SAVED_MAGIC) {
            int n = hdr.n;
            if (n < 0) n = 0;
            if (n > BT_SAVED_MAX) n = BT_SAVED_MAX;
            if (len >= sizeof(saved_hdr_t) + (size_t)(sizeof(saved_t) * n)) {
                memcpy(s_saved, buf + sizeof(saved_hdr_t), sizeof(saved_t) * n);
                s_saved_n = n;
            }
        } else {
            /* 老坏格式（条数被 bda 覆盖那种）无法恢复，按空表处理，重新配对即可 */
            ESP_LOGW(TAG, "saved blob legacy/bad (magic=%08x), start empty", (unsigned)hdr.magic);
        }
    }
    nvs_close(h);
    ESP_LOGI(TAG, "loaded %d saved keyboard(s)", s_saved_n);
    saved_log();
}

static void saved_save(void)
{
    nvs_handle_t h;
    if (nvs_open(SAVED_NS, NVS_READWRITE, &h) != ESP_OK) return;
    static uint8_t buf[sizeof(saved_hdr_t) + sizeof(saved_t) * BT_SAVED_MAX];
    memset(buf, 0, sizeof(buf));
    saved_hdr_t hdr = {SAVED_MAGIC, s_saved_n};
    memcpy(buf, &hdr, sizeof(hdr));
    memcpy(buf + sizeof(saved_hdr_t), s_saved, sizeof(saved_t) * s_saved_n);
    nvs_set_blob(h, SAVED_KEY, buf, sizeof(saved_hdr_t) + sizeof(saved_t) * s_saved_n);
    nvs_commit(h);
    nvs_close(h);
}

static int saved_find(const uint8_t *bda, const char *name)
{
    for (int i = 0; i < s_saved_n; i++) {
        if (bda_eq(s_saved[i].bda, bda)) return i;
    }
    if (name && name[0]) {
        for (int i = 0; i < s_saved_n; i++) {
            if (s_saved[i].name[0] && strcmp(s_saved[i].name, name) == 0) return i;
        }
    }
    return -1;
}

static int saved_add(const uint8_t *bda, uint8_t addr_type, const char *name)
{
    /* [D448] 只把"查表 + 改记录"放进临界区；NVS 落盘与日志都在锁外。 */
    char nm[sizeof(s_saved[0].name)];
    nm[0] = '\0';
    if (name && name[0]) snprintf(nm, sizeof(nm), "%s", name);
    bool bt18 = is_bt18(bda, name);
    int ret = -1;
    bool added = false;
    portENTER_CRITICAL(&s_list_mux);
    int idx = saved_find(bda, nm);
    if (idx >= 0) {
        memcpy(s_saved[idx].bda, bda, 6);
        s_saved[idx].addr_type = addr_type;
        if (nm[0]) memcpy(s_saved[idx].name, nm, sizeof(nm));
        if (bt18) s_saved[idx].fixed = true;
        ret = idx;
    } else if (s_saved_n < BT_SAVED_MAX) {
        saved_t *d = &s_saved[s_saved_n];
        memset(d, 0, sizeof(*d));
        memcpy(d->bda, bda, 6);
        d->addr_type = addr_type;
        if (nm[0]) memcpy(d->name, nm, sizeof(nm));
        d->fixed = bt18;
        s_saved_n++;
        ret = s_saved_n - 1;
        added = true;
    }
    portEXIT_CRITICAL(&s_list_mux);

    if (ret < 0) return -1;
    saved_save();
    if (added) ESP_LOGI(TAG, "saved: added '%s' (fixed=%d)", nm, (int)bt18);
    return ret;
}

/* ── 列表维护 ───────────────────────────────────────────────────────────── */

static void dev_upsert(const uint8_t *bda, uint8_t addr_type, const char *name, int8_t rssi)
{
    /* [D448] snprintf 留在锁外，临界区只做查表与字段拷贝（微秒级）。 */
    char nm[sizeof(s_dev[0].name)];
    nm[0] = '\0';
    if (name && name[0]) snprintf(nm, sizeof(nm), "%s", name);

    portENTER_CRITICAL(&s_list_mux);
    for (int i = 0; i < s_dev_n; i++) {
        if (bda_eq(s_dev[i].bda, bda)) {
            s_dev[i].rssi = rssi;
            if (nm[0]) memcpy(s_dev[i].name, nm, sizeof(nm));
            portEXIT_CRITICAL(&s_list_mux);
            return;
        }
    }
    if (s_dev_n >= BLE_DEV_MAX) { portEXIT_CRITICAL(&s_list_mux); return; }
    ble_dev_t *d = &s_dev[s_dev_n];
    memset(d, 0, sizeof(*d));
    memcpy(d->bda, bda, 6);
    d->addr_type = addr_type;
    d->rssi = rssi;
    d->appearance = 0;
    d->is_keyboard = true;
    if (nm[0]) memcpy(d->name, nm, sizeof(nm));
    s_dev_n++;
    s_dev_gen++;
    portEXIT_CRITICAL(&s_list_mux);
}

/* [D448] 拷一条已保存记录出来再用：扫描回调（NimBLE host task）里拿 s_saved[idx] 的指针
   再调 connectTo，中间若主任务删了一条记录、数组前移，指针就指向别的键盘了。
   只护这次拷贝，锁外再干活。 */
static bool saved_copy_at(int idx, saved_t *out)
{
    if (!out) return false;
    bool ok;
    portENTER_CRITICAL(&s_list_mux);
    ok = (idx >= 0 && idx < s_saved_n);
    if (ok) *out = s_saved[idx];
    portEXIT_CRITICAL(&s_list_mux);
    return ok;
}

static bool saved_fixed_at(int idx)
{
    bool v = false;
    portENTER_CRITICAL(&s_list_mux);
    if (idx >= 0 && idx < s_saved_n) v = s_saved[idx].fixed;
    portEXIT_CRITICAL(&s_list_mux);
    return v;
}

/* 除 except 之外有没有别的"固定键盘"（BT18）在 window_ticks 内露过面：有就让位，别抢链路。 */
static bool saved_default_near(int except, TickType_t now, TickType_t window_ticks)
{
    bool near = false;
    portENTER_CRITICAL(&s_list_mux);
    for (int i = 0; i < s_saved_n; i++) {
        if (i == except || !s_saved[i].fixed) continue;
        if (s_seen_tick[i] && (int32_t)(now - s_seen_tick[i]) < (int32_t)window_ticks) { near = true; break; }
    }
    portEXIT_CRITICAL(&s_list_mux);
    return near;
}

/* ── 连接 ───────────────────────────────────────────────────────────────── */

static void request_connect(const saved_t *sv)
{
    if (!s_host || !sv) return;
    char bs[18];
    bda_to_str(sv->bda, bs, sizeof(bs));
    /* [D448] 目标换成另一把已保存键盘：作废组件的 GATT 缓存（报告表 + 消费者 bitmap + 句柄）。
       同一把键盘重连不走这条，D446 的零读表快连保持不变。
       比对的是"已保存记录里的地址"，不是广播地址——RPA 每轮都变，比广播等于每次都判换了。 */
    bool peer_changed = !s_last_tgt_valid ||
                        s_last_tgt_type != sv->addr_type ||
                        memcmp(s_last_tgt, sv->bda, 6) != 0;
    if (peer_changed) {
        memcpy(s_last_tgt, sv->bda, 6);
        s_last_tgt_type = sv->addr_type;
        s_last_tgt_valid = true;
        s_host->invalidateGattCache();
        ESP_LOGI(TAG, "peer changed -> GATT cache invalidated");
    }
    ESP_LOGI(TAG, "connect -> '%s' (%s)", sv->name[0] ? sv->name : "(unnamed)", bs);
    diag_crumb("bk connect %s", sv->name[0] ? sv->name : bs);
    s_auto_hold = false;
    s_host->connectTo(bs, sv->addr_type, sv->name);
}

/* ── 组件回调 ───────────────────────────────────────────────────────────── */

/* 链路是否已经在用（连着或正在连）：组件只维护一条链路，这期间绝不能再对另一把键盘发连接，
   否则会把当前链路挤掉。 */
static bool kb_link_busy(void)
{
    if (!s_host) return false;
    BleKbdHost::State st = s_host->getState();
    return st == BleKbdHost::State::Connected || st == BleKbdHost::State::Connecting;
}

/* 组件自己的调试日志（链路/配对/GATT 细节）转进 esp_log，串口和 /diag 都能看到 */
static void dbg_log(const char *msg)
{
    if (msg && msg[0]) ESP_LOGI("bkhost", "%s", msg);
}

static void on_scan_result(const char *addr, uint8_t addr_type, const char *name,
                           int8_t rssi, bool hid_service)
{
    if (!addr) return;
    uint8_t bda[6] = {0};
    str_to_bda(addr, bda);
    bool known = (saved_find(bda, name) >= 0);
    int  kidx  = known ? saved_find(bda, name) : -1;
    if (kidx >= 0 && kidx < BT_SAVED_MAX) s_seen_tick[kidx] = xTaskGetTickCount();

    /* 已配对设备只要露面就踢一次连接（含定向广播：此时没有名字、也没有 HID UUID），
       用户正在手动挑设备时不抢。
       D319：链路已经连着（或正在连）时一律不抢——组件是"单链路"设计，
       对另一把键盘发起连接会把当前这把直接踢掉，表现就是"打字打一半突然断、两端都显示已连接"。 */
    if (known && !s_auto_hold && !kb_link_busy()) {
        TickType_t now = xTaskGetTickCount();
        /* 指数退避：连不上就越等越久（1.5/3/6/12s 封顶 12s），
           免得键盘"幽灵绑定"时每几秒硬连一次把空口和电量都耗掉。
           D329：封顶从 60s 收到 12s——只有键盘真在广播时才会走到这里，
           等 60s 才重试，用户感受就是"掉线后敲键盘半天没反应"。 */
        uint32_t wait_ms = 1500u << (s_fail_n > 3 ? 3 : (s_fail_n ? s_fail_n - 1 : 0));
        if (wait_ms > 12000u) wait_ms = 12000u;
        if ((int32_t)(now - s_fail_tick) > (int32_t)pdMS_TO_TICKS(wait_ms)) {
            int idx = saved_find(bda, name);
            if (idx >= 0) {
                /* [D463] 用户口径：BT18 是随整机绑定的默认键盘，只有它允许自动连。
                   其他已保存键盘（另一项目的 Model B1）即使先广播也不自动接，
                   必须由用户在蓝牙页手动选——否则就是"连着 B1、人在敲 BT18、按键全无反应"。
                   旧 D327 口径是"BT18 近 30s 没露面就让位"，双键盘场景下等于没有保护。 */
                if (!saved_fixed_at(idx)) {
                    static TickType_t last_skip = 0;
                    if ((int32_t)(now - last_skip) > (int32_t)pdMS_TO_TICKS(10000)) {
                        last_skip = now;
                        ESP_LOGI(TAG, "saved[%d] 非默认键盘，需手动选择，不自动连", idx);
                    }
                    return;
                }
                saved_t cpy;
                if (!saved_copy_at(idx, &cpy)) return;
                ESP_LOGI(TAG, "wake adv matched saved[%d], connecting", idx);
                diag_crumb("bk wake adv");
                request_connect(&cpy);
                return;
            }
        }
    }

    /* 列表只显示"像键盘"的：带 HID 服务、或名字匹配、或本身就是已配对设备 */
    if (!hid_service && !known) return;
    if (!hid_service && !(name && name[0] && strlen(name) > 1)) return;
    dev_upsert(bda, addr_type, name, rssi);
}

/* ── 按键：KeyEvent → boot 报告 → hid_kb ────────────────────────────────── */

/* ── D333：纯修饰键报告的旁路 ─────────────────────────────────────────────
   现场抓包（D332 + 串口）确认：这把键盘按 Shift 时发的是"只有修饰位变化、
   6 个键位全 0"的报告（20 00 / 22 00 / 02 00 / 00 00 …）。组件 handleNotify
   只按"键位变化"产生 keycode 事件，键位全空就什么都不会发，于是
   hid_kb_observe_report() 永远拿不到 mod=0x22，双 Shift、Ctrl+Shift、
   Shift 轻点这些"只看修饰位"的组合在这把键盘上根本不可能触发。
   这里用组件提供的原始报告回调补这一种报告：键位全空且修饰位变化时，
   把 mod 转成一条"无主键报告"交给观察层。为避免跨任务并发改动 hid_kb 的
   状态机，回调只置一个 pending，由 poll_task（本来就在跑观察逻辑）取走。 */
static volatile bool    s_modonly_pending = false;
static volatile uint8_t s_modonly_mod     = 0;
static volatile uint8_t s_modonly_last    = 0xFF;

static void on_raw_report(uint16_t handle, const uint8_t *data, size_t len)
{
    (void)handle;
    if (!data || len != 8) return;
    for (int i = 2; i < 8; i++) {
        if (data[i]) return;              /* 有主键：走正常 keycode 事件通路 */
    }
    uint8_t mod = data[0];
    if (mod == s_modonly_last) return;
    s_modonly_last    = mod;
    s_modonly_mod     = mod;
    s_modonly_pending = true;
}

static void key_set(uint8_t keycode)
{
    for (int i = 0; i < 6; i++) if (s_keys[i] == 0) { s_keys[i] = keycode; return; }
}

static void key_clear(uint8_t keycode)
{
    for (int i = 0; i < 6; i++) if (s_keys[i] == keycode) { s_keys[i] = 0; }
}

static void poll_task(void *arg)
{
    (void)arg;
    BleKbdHost::KeyEvent ev;
    uint8_t prev[6] = {0};
    BleKbdHost::State last_st = BleKbdHost::State::Idle;
    for (;;) {
        /* D333：把"纯修饰键报告"喂给观察层（双 Shift / Ctrl+Shift / Shift 轻点都靠它） */
        if (s_modonly_pending) {
            s_modonly_pending = false;
            uint8_t m = s_modonly_mod;
            uint8_t none[6] = {0};
            hid_kb_observe_report(s_queue, m, none, 6);
        }
        /* 状态边缘：连接成功清零失败计数，连接尝试落空则累加做退避 */
        BleKbdHost::State st;
        static bool seen_edge = false;
        if (s_host) {
            while (s_host->pollStateChange(st)) {
                diag_crumb("st %d", (int)st);
                if (st == BleKbdHost::State::Connected) {
                    s_fail_n = 0;
                    s_fail_tick = 0;
                    /* D333：新链路：清掉上一条链路残留的修饰键记录 */
                    s_modonly_last = 0xFF;
                    s_modonly_pending = false;
                    /* 组件也可能自己回连一把已绑定键盘：连上了就保证列表里有这条 */
                    const char *nm = s_host->getDeviceName();
                    BleKbdHost::PairedDevice pd;
                    for (int i = 0, n = s_host->getPairedCount(); i < n; i++) {
                        if (!s_host->getPairedDevice(i, pd)) continue;
                        if (nm && pd.name[0] && strcmp(pd.name, nm) != 0) continue;
                        uint8_t bda[6] = {0};
                        str_to_bda(pd.address, bda);
                        uint8_t at = s_host->isPeerBondedHere(pd.address, 0) ? 0 : 1;
                        if (saved_find(bda, nm) < 0) saved_add(bda, at, nm);
                        break;
                    }
                    ESP_LOGI(TAG, "connected: '%s' -> keys enabled", nm ? nm : "?");
                    diag_crumb("bk up %s", nm ? nm : "?");
                    /* D375：NimBLE 版一直没接这条反馈——用户看到的"已连接"其实是 WiFi 那条，
                       键盘明明先连上也像"没提示"。这里按状态边缘立刻提示，不等 WiFi。 */
                    feedback_notify(FB_CONN_BT);
                } else if (last_st == BleKbdHost::State::Connecting) {
                    s_fail_n++;
                    s_fail_tick = xTaskGetTickCount();
                    ESP_LOGW(TAG, "connect failed (err=%d), fail#%d", (int)s_host->getLastError(), s_fail_n);
                }
                last_st = st;
                seen_edge = true;
                /* [D423] 建链期间把射频优先让给蓝牙：CONNECT_IND、SMP 握手、CCCD 订阅
                   每个都要占一次连接事件，WiFi 若同时收发就会被挤掉，表现就是
                   "按了键盘要等一两秒才跟手"。连上后立刻交还 WiFi 优先，保 TLS 稳定。 */
                if (st == BleKbdHost::State::Connecting) {
                    esp_coex_preference_set(ESP_COEX_PREFER_BT);
                } else if (st == BleKbdHost::State::Connected) {
                    /* [D573] 原来这里交还 WiFi 优先（D423 为保 TLS 稳定），但代价是
                       键盘连着、WiFi 也常连时射频全给 WiFi，打字必丢键——实测手机不丢、
                       设备关调试模式就好转。改成连上就保持 BT 优先；
                       真需要 WiFi 吞吐时由 wifi_sta 的 apply_coex_for_net 临时切回 WIFI。 */
                    esp_coex_preference_set(ESP_COEX_PREFER_BT);
                }
            }

            /* 兜底：组件因超时/异常回到 Idle（无 bond 时它不会自己再扫），
               有已保存键盘就重新开后台扫描，等它露面再连。 */
            static TickType_t last_rearm = 0;
            TickType_t now = xTaskGetTickCount();
            if (last_st == BleKbdHost::State::Idle && seen_edge && !s_user_scan && s_saved_n > 0 &&
                !s_radio_off && !kb_link_busy() &&
                (int32_t)(now - last_rearm) > (int32_t)pdMS_TO_TICKS(5000)) {
                last_rearm = now;
                /* D413：这里原来是 startScanOnly(0)，又被翻成 enterPairingScan(86400000)
                   的 24h 主动扫描——开机 BLE 刚起来那一瞬 state 还是 Idle，这条兜底立刻就
                   把整机钉回 80/100 + SCAN_REQ，等于把 D410 的修法绕过去了。后果不只是耗电：
                   主动扫描窗口和已建立的连接抢同一个射频时隙，键盘方向键连按明显发卡。
                   有 bond 一律走被动回连。 */
                if (s_saved_n > 0) {
                    s_host->stopScanOnly();
                    ESP_LOGI(TAG, "re-arm passive reconnect scan (idle, bonded)");
                } else {
                    s_host->startScanOnly(0);
                    ESP_LOGI(TAG, "re-arm background scan (idle)");
                }
            }

            /* 键盘要求输入 6 位配对码时先记下来（多数商用键盘走 Just Works，不会用到） */
            uint32_t pc = 0;
            if (s_host->pollPasscode(pc)) {
                ESP_LOGW(TAG, "passcode %06lu required on keyboard", (unsigned long)pc);
                diag_crumb("bk pin %lu", (unsigned long)pc);
            }
        }
        bool any = false;
        if (s_host) {
            while (s_host->pollEvent(ev)) {
                any = true;
                /* [D569] 这里才是真正跑的 BLE 路径（ble_kb.c 是遗留，未参与编译）。
                   每个事件算一份"报告"：按下=1、抬起=0。缺字母时对照 /diag 的
                   kb: rep/key 两栏，就能分清是"事件压根没产生"（组件/链路丢）
                   还是"产生了但没入队"（dispatch 那一侧）。 */
                hid_kb_stat_report(1, !ev.pressed);
                if (ev.pressed) hid_kb_stat_seq(ev.keycode);   // [D570] 记下真收到的键码
                if (ev.isConsumer()) continue;      /* 多媒体键暂不接入 */
                if (ev.keycode < 0x04) continue;
                s_mod = ev.modifier;
                /* D332 诊断：Shift 键事件带出来的 modifier 到底是什么 */
                if (ev.keycode == 0xE1 || ev.keycode == 0xE5) {
                    ESP_LOGI(TAG, "ble shift ev k=0x%02X mod=0x%02X p=%d", ev.keycode, ev.modifier, ev.pressed ? 1 : 0);
                }
                if (ev.pressed) key_set(ev.keycode);
                else            key_clear(ev.keycode);

                /* [D584] 先告诉观察层"这份报告是什么事件"，空格就按事件判、
                   不再看 s_keys 里有没有残留的 0x2C。 */
                hid_kb_space_event_hint(ev.keycode == 0x2C /* HID Space */
                                        ? (ev.pressed ? 1 : 0) : 2);
                hid_kb_observe_report(s_queue, s_mod, s_keys, 6);
                if (ev.pressed) hid_kb_dispatch_key(s_queue, s_mod, ev.keycode);
            }
        }
        if (!any) {
            /* 与旧实现一致：把当前按下集合当作"报告"送一次观察，处理 Shift 轻点等时序 */
            if (memcmp(prev, s_keys, 6) != 0) {
                memcpy(prev, s_keys, 6);
                /* [D585] 这里没有具体事件，绝不能让它被当成"空格按下"：s_keys 里只要还留着
                   0x2C，这条路就会再补一个空格，跟上面主路径形成严格的 2 倍关系
                   （实测 down=26 而 emit=52）。 */
                hid_kb_space_event_hint(2);
                hid_kb_observe_report(s_queue, s_mod, s_keys, 6);
            }
            /* 注意：本工程 CONFIG_FREERTOS_HZ=100，pdMS_TO_TICKS(8) 取整后是 0，
               直接 vTaskDelay(0) 等于只让出同优先级、不让给 IDLE，任务会满速空转，
               把 IDLE0 饿到触发 task_wdt（待机时尤其明显、还白烧电）。这里兜到至少 1 tick。 */
            const TickType_t kIdlePoll = pdMS_TO_TICKS(8) ? pdMS_TO_TICKS(8) : 1;
            vTaskDelay(kIdlePoll);
        }
    }
}

/* ── 对外接口 ───────────────────────────────────────────────────────────── */

esp_err_t ble_kb_start(QueueHandle_t queue)
{
    if (s_started) return ESP_OK;
    s_queue = queue;

    saved_load();

    /* BT18 是随机绑定的那把键盘：列表里常驻、不可删除；开机就等它露面自动连。
       迁移到 NimBLE 后旧 bond 库不再可用，首次需要它广播一次重新配对。 */
    if (saved_find(BT18_BDA, BT18_NAME) < 0) saved_add(BT18_BDA, 0, BT18_NAME);
    else saved_log();

    s_host = new BleKbdHost();
    s_host->setPasscodePairing(true);      /* 有的键盘强制 6 位 PIN，组件会自动回落 */
    s_host->setScanResultCallback(on_scan_result);
    s_host->setDebugLogCallback(dbg_log);
    s_host->setRawReportCallback(on_raw_report);
    s_host->setKeyReleaseEvents(true);
    s_host->begin("Retrofolio", true);

    xTaskCreate(poll_task, "bk_keys", 3072, NULL, 4, NULL);
    s_started = true;

    /* D410：开局不再开"只扫不连"的 24h 主动扫描。原来这行是 startScanOnly(0)，
       组件把它当"后台常驻扫描"翻成 enterPairingScan(86400000)，于是整机全天候跑
       80/100 占空比 + SCAN_REQ 发射，是系统里最耗电的一档，还把 D409 的三档降耗
       完全绕开（state 一直停在 PairingScan，永远进不了 WaitingReconnect）。
       已有 bond 就改走被动回连：20s 100/90 → 40% 60/150 → 6% 60/1000，
       键盘按醒的广播按白名单地址照样接得住，最多晚约 1s。
       没有 bond（新机/解绑后）才用主动扫描，因为首次配对要从 SCAN_RSP 里读 HID UUID。 */
    if (s_host->hasSavedBond()) {
        s_host->stopScanOnly();
        ESP_LOGI(TAG, "boot: passive reconnect scan (bonded)");
    } else {
        s_host->startScanOnly(0);
        ESP_LOGI(TAG, "boot: active scan (no bond)");
    }
    ESP_LOGI(TAG, "started, saved=%d", s_saved_n);
    return ESP_OK;
}

void ble_kb_scan_start(void) { ble_kb_scan_request(); }

void ble_kb_scan_request(void)
{
    if (!s_host) return;
    if (s_radio_off) return;   /* D375：待机静默期不许开扫 */
    s_user_scan = true;
    s_auto_hold = true;
    s_dev_n = 0;
    s_dev_gen++;
    s_scan_deadline = xTaskGetTickCount() + pdMS_TO_TICKS(600000);  /* 页面内一直扫 */
    s_host->startScanOnly(600000);
    ESP_LOGI(TAG, "user scan start (continuous)");
}

void ble_kb_user_release(void)
{
    if (!s_host) return;
    s_user_scan = false;
    s_auto_hold = false;
    s_scan_deadline = 0;
    if (s_radio_off) return;   /* D375：静默期不回后台扫描 */
    /* D319：键link 还连着就别碰扫描——组件的 startScanOnly 会走 enterPairingScan，
       那里面第一件事就是把当前 client disconnect()，于是"从蓝牙页退回设置"就会把
       正在用的键盘踢下线（两端都还显示已连接，实际已经不通）。断开后组件自己会回
       WaitingReconnect 被动扫描重连，不需要这里再开扫描。 */
    if (kb_link_busy()) {
        ESP_LOGI(TAG, "user release: link busy, keep connection (no rescan)");
        return;
    }
    /* D413：有 bond 时别再回主动扫描——这条路径同样会被翻成 enterPairingScan 常驻 80/100，
       用户只是看一眼蓝牙页退出来，设备就整夜主动扫，既费电又跟连接抢射频。 */
    if (s_saved_n > 0) {
        s_host->stopScanOnly();       /* 被动回连，按白名单地址接键按醒广播 */
        ESP_LOGI(TAG, "user release: passive reconnect (bonded)");
    } else {
        s_host->startScanOnly(0);     /* 没绑过任何键盘：保持主动扫描等配对 */
        ESP_LOGI(TAG, "user release");
    }
}

bool ble_kb_user_scanning(void) { return s_user_scan; }
/* [D448] 对外：单链路正忙（连接中/已连接）。main 用它避免在 BLE 建链瞬间把 coexist 偏好抢走。 */
bool ble_kb_link_busy(void) { return kb_link_busy(); }
uint32_t ble_kb_dev_gen(void) { return s_dev_gen; }

int ble_kb_dev_count(void)
{
    int n;
    portENTER_CRITICAL(&s_list_mux);
    n = s_dev_n;
    portEXIT_CRITICAL(&s_list_mux);
    return n;
}

bool ble_kb_dev_copy(int idx, ble_dev_t *out)
{
    if (!out) return false;
    bool ok;
    portENTER_CRITICAL(&s_list_mux);
    ok = (idx >= 0 && idx < s_dev_n);
    if (ok) *out = s_dev[idx];
    portEXIT_CRITICAL(&s_list_mux);
    return ok;
}

esp_err_t ble_kb_connect(int idx)
{
    /* [D448] 取副本再入库/连接：不要拿 s_dev[idx] 的指针走后面几步 */
    ble_dev_t d;
    if (!ble_kb_dev_copy(idx, &d)) return ESP_ERR_INVALID_ARG;
    int si = saved_add(d.bda, d.addr_type, d.name);
    if (si < 0) return ESP_ERR_NO_MEM;
    s_auto_hold = false;
    s_user_scan = false;
    saved_t cpy;
    if (!saved_copy_at(si, &cpy)) return ESP_ERR_INVALID_ARG;
    request_connect(&cpy);
    return ESP_OK;
}

int ble_kb_saved_count(void)
{
    int n;
    portENTER_CRITICAL(&s_list_mux);
    n = s_saved_n;
    portEXIT_CRITICAL(&s_list_mux);
    return n;
}

bool ble_kb_saved_copy(int idx, ble_dev_t *out)
{
    if (!out) return false;
    portENTER_CRITICAL(&s_list_mux);
    bool ok = (idx >= 0 && idx < s_saved_n);
    if (ok) {
        memset(out, 0, sizeof(*out));
        memcpy(out->bda, s_saved[idx].bda, 6);
        out->addr_type = s_saved[idx].addr_type;
        out->is_keyboard = true;
        memcpy(out->name, s_saved[idx].name, sizeof(out->name));
        out->name[sizeof(out->name) - 1] = '\0';
    }
    portEXIT_CRITICAL(&s_list_mux);
    return ok;
}

esp_err_t ble_kb_connect_saved(int idx)
{
    /* [D448] 同上：用记录副本，别把数组指针带出去 */
    saved_t cpy;
    if (!saved_copy_at(idx, &cpy)) return ESP_ERR_INVALID_ARG;
    s_auto_hold = false;
    s_user_scan = false;
    request_connect(&cpy);
    return ESP_OK;
}

esp_err_t ble_kb_saved_remove(int idx)
{
    if (idx < 0 || idx >= s_saved_n) return ESP_ERR_INVALID_ARG;
    if (s_saved[idx].fixed) {
        ESP_LOGW(TAG, "refuse to remove fixed keyboard '%s'", s_saved[idx].name);
        return ESP_ERR_INVALID_STATE;   /* BT18 随机绑定，不许删 */
    }
    char nm[32];
    snprintf(nm, sizeof(nm), "%s", s_saved[idx].name);

    /* 删记录时连绑定一起删：留着旧 bond 会让键盘"以为已配对、实际谁也连不上" */
    ble_addr_t peer;
    memset(&peer, 0, sizeof(peer));
    memcpy(peer.val, s_saved[idx].bda, 6);
    peer.type = s_saved[idx].addr_type;
    int rc = ble_store_util_delete_peer(&peer);
    if (rc != 0 && s_saved[idx].addr_type != 0) {
        peer.type = 0;    /* 广播是 RPA、bond 里是公开地址的键盘，反手再试一次 */
        ble_store_util_delete_peer(&peer);
    }

    /* [D448] 数组前移必须和其它读点互斥：扫描回调正拿着 idx 取记录时，这里挪位置会让它读到别人 */
    portENTER_CRITICAL(&s_list_mux);
    for (int k = idx; k < s_saved_n - 1; k++) s_saved[k] = s_saved[k + 1];
    s_saved_n--;
    portEXIT_CRITICAL(&s_list_mux);
    saved_save();
    ESP_LOGI(TAG, "saved removed: '%s', %d left", nm, s_saved_n);
    return ESP_OK;
}

bool ble_kb_saved_is_connected(int idx)
{
    if (idx < 0 || idx >= s_saved_n || !s_host) return false;
    BleKbdHost::PairedDevice pd;
    int n = s_host->getPairedCount();
    for (int i = 0; i < n; i++) {
        if (!s_host->getPairedDevice(i, pd)) continue;
        uint8_t bda[6];
        str_to_bda(pd.address, bda);
        if (bda_eq(bda, s_saved[idx].bda)) return pd.connected;
    }
    return false;
}

ble_kb_state_t ble_kb_state(void)
{
    if (!s_host) return BLE_KB_IDLE;
    switch (s_host->getState()) {
    case BleKbdHost::State::Connected:   return BLE_KB_CONNECTED;
    case BleKbdHost::State::Connecting:  return BLE_KB_CONNECTING;
    case BleKbdHost::State::PairingScan: return s_user_scan ? BLE_KB_SCANNING : BLE_KB_IDLE;
    default:                             return BLE_KB_DONE;
    }
}

bool ble_kb_scan_busy(void) { return s_user_scan; }

const char *ble_kb_conn_name(void)
{
    if (!s_host || s_host->getState() != BleKbdHost::State::Connected) return "";
    return s_host->getDeviceName();
}

void ble_kb_radio_guard(bool on)
{
    if (!s_host) return;
    s_host->setRadioGuard(on);
}

void ble_kb_drop_link(void)
{
    if (!s_host) return;
    s_host->dropLink();
    diag_crumb("bk drop");
}

/* D375：待机静默开关。真机口径：锁屏待机时键盘自己也会睡，被动扫描扫不到还费电，
   所以 enter_standby 直接关掉；点亮屏幕后 leave_standby 再打开，立刻回高占空比回连。 */
void ble_kb_radio_off(bool off)
{
    s_radio_off = off;
    if (!s_host) return;
    s_host->setRadioOff(off);
    diag_crumb("bk rf %d", off ? 0 : 1);
}

/* [D570] 丢键计数快照。没起 host 时全 0（重启后本来也就是 0）。 */
extern "C" void ble_kb_stats(unsigned *rx, unsigned *down, unsigned *up, unsigned *qdrop)
{
    BleKbdHost::Stats st = {};
    if (s_host) s_host->getStats(st);
    if (rx)     *rx     = (unsigned)st.rxNotify;
    if (down)   *down   = (unsigned)st.emitDown;
    if (up)     *up     = (unsigned)st.emitUp;
    if (qdrop)  *qdrop  = (unsigned)st.qDrop;
}

/* [D571] 解析层吞键细分：rollover 份数、其中含的键数、去重跳过次数、长度分布。 */
extern "C" void ble_kb_stats2(unsigned *rollover, unsigned *rokeys, unsigned *dupdown,
                              unsigned *lenbad, unsigned *l2, unsigned *l7,
                              unsigned *l8, unsigned *l11)
{
    BleKbdHost::Stats st = {};
    if (s_host) s_host->getStats(st);
    if (rollover) *rollover = (unsigned)st.rollover;
    if (rokeys)   *rokeys   = (unsigned)st.roKeys;
    if (dupdown)  *dupdown  = (unsigned)st.dupDown;
    if (lenbad)   *lenbad   = (unsigned)st.lenBad;
    if (l2)       *l2       = (unsigned)st.len2;
    if (l7)       *l7       = (unsigned)st.len7;
    if (l8)       *l8       = (unsigned)st.len8;
    if (l11)      *l11      = (unsigned)st.len11;
}

/* [D571] 最近几次 rollover 原文，写进 hex 字符串（每份最多 8 字节，两份之间空格）。 */
extern "C" int ble_kb_rollover_raw(char *out, int cap)
{
    if (!out || cap < 8) return 0;
    uint8_t raw[4][8] = {};
    uint8_t lens[4] = {};
    uint8_t n = 0;
    if (s_host) s_host->getRolloverRaw(raw, lens, &n);
    int pos = 0;
    for (uint8_t i = 0; i < n; i++) {
        if (i && pos < cap - 1) out[pos++] = ' ';
        for (uint8_t j = 0; j < lens[i] && j < 8; j++) {
            if (pos > cap - 4) break;
            static const char hexd[] = "0123456789ABCDEF";
            out[pos++] = hexd[(raw[i][j] >> 4) & 0x0F];
            out[pos++] = hexd[raw[i][j] & 0x0F];
        }
    }
    if (pos < cap) out[pos] = '\0';
    else out[cap - 1] = '\0';
    return pos;
}

/* [D577] 实际连接间隔（ms）。缺字母跟"一个 tap 是否被压进同一个连接间隔"直接相关，
   所以日志里 Requested 15ms 不算数，要拿这个落地值确认。 */
extern "C" unsigned ble_kb_conn_itvl_ms(void)
{
    if (!s_host) return 0;
    return (unsigned)s_host->getConnItvlMs();
}
