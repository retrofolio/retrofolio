/**
 * @file ui.h
 * @brief 上层页面状态机：主页 / 写作 / 文库 / 导出 / 设置。
 *
 * 导航约定（骨架阶段，ASCII 占位）：
 *  - Tab：在当前页面内循环移动焦点；
 *  - 回车：正文区换行；按钮/菜单项上为确认；
 *  - Backspace：正文区删字；非正文为返回上一级；
 *  - 子页面 Backspace 回主页。
 *
 * 首版数据全部内存占位；持久化、WiFi、中文等底层接入后再填真实逻辑。
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "editor.h"
#include "ime.h"
#include "hid_kb.h"
#include "wifi_sta.h"
#include "app_tarot.h"
#include "app_todo.h"
#include "app_game.h"
#include "app_ink.h"
#include "app_adv.h"

/** WiFi 配网页：最多列出的扫描结果数。 */
#define WIFI_SCAN_MAX 12

/** 语音会话回填目标：写作页正文 / 待办槽位（#425）。 */
#define VOICE_TARGET_EDITOR 0
#define VOICE_TARGET_TODO   1
/** 待办确认弹窗当前项。 */
#define TODO_CONFIRM_NONE 0
#define TODO_CONFIRM_DONE 1
#define TODO_CONFIRM_DEL  2

/** #413 极化平衡洗屏默认轮数：30 轮 = 60 次黑↔白往返，约 1 分钟以内。 */
#define WASH_ROUNDS_DEFAULT 30

typedef enum {
    UI_PAGE_HOME = 0,
    UI_PAGE_WRITE,
    UI_PAGE_WRITE_MENU,  // 写前菜单：新建 / 打开
    UI_PAGE_LIBRARY,
    UI_PAGE_EXPORT,
    UI_PAGE_SETTINGS,
    UI_PAGE_WIFI,      // WiFi 二级页：已保存 + 可用扫描（骨架）
    UI_PAGE_BT,        // 蓝牙二级页：已保存 + 可用扫描（骨架）
    UI_PAGE_QR,        // 二维码导出展示页：一页三码
    UI_PAGE_WIFI_EXPORT, // WiFi 热点导出页：显示热点名/地址/操作提示
    UI_PAGE_USER_WORDS, // 个人自造词库列表：逐条删除
    UI_PAGE_VOICE_AP,   // 密钥填写提示页（起 AP，浏览器填 Key）
    UI_PAGE_SYSINFO,    // 系统信息：固件版本/芯片/Flash/PSRAM/MAC/IDF 只读展示
    UI_PAGE_DIAG,       // 诊断：重启记录 + 运行日志（系统组下一级）
    UI_PAGE_OTA,        // 在线升级：当前/最新版本 + 检查更新
    UI_PAGE_FONT,       // 字体字号二级页：切换写作页字体族与字号档
    UI_PAGE_EXPERIMENT, // D338 工程模式：刷新策略 / 极化平衡 / 排版偏移 / 反转实体按键
    UI_PAGE_APPS,       // 应用首页：词典 / 待办 / 塔罗 / 书架（设置里开启后才出现在主页）
    UI_PAGE_TAROT,      // 塔罗占卜：三张牌（过去/现在/未来），抽牌 → 解牌
    UI_PAGE_WEATHER,    // #419 天气：实时 + 三日预报（天气应用首页第一位）
    UI_PAGE_SHIFT,      // 排版偏移：整屏左右平移，适配前后两批外壳
    UI_PAGE_SSAVER,     // #421 下屏屏保：21 个灰度动效，翻列表时下屏实时演示
    UI_PAGE_LOCKMODE,   // D241 屏保内容：默认logo / 信息综合 / 只待办 / 只天气
    UI_PAGE_KEYS,       // #416 密钥配置：大模型 1~3 / 和风天气 / 语音识别的填写状态
    UI_PAGE_TODO,       // #425 待办：4 条一页、数字选条、长按空格语音录入
    UI_PAGE_DICT,       // #426 词典：英中 / 中英，键入即查、回车看词条
    UI_PAGE_USB,        // D336 USB 文件传输：TF 卡挂给电脑当 U 盘 + 屏上关闭入口

    /* D338 设置一级分组（一级只留 6 组，条目下沉一级，一屏放下） */
    UI_PAGE_CONN,       // 连接：WiFi / 蓝牙 / USB 文件传输
    UI_PAGE_INPUT,      // 输入：语言 / 模糊音 / 个人词库 / 字体
    UI_PAGE_SCREEN,     // 屏幕：锁屏内容 / 下屏屏保
    UI_PAGE_VOICEKEY,   // 语音与密钥：语音开关 / 密钥配置
    UI_PAGE_APPCFG,     // 应用：显示"应用"入口 + 各应用状态（只读）
    UI_PAGE_SYS,        // 系统：启动页 / 系统信息 / 在线升级 / 日志诊断 / 工程模式
    UI_PAGE_BOOK,       // 书架（D343）：书目列表 → 正文分页阅读
    UI_PAGE_GAME,       // D383 对话：天枢站，上屏消息 + 下屏仪表板
    UI_PAGE_INK,        // 墨铁王朝：Reigns 式四维卡牌，上屏卡面 + 下屏仪表盘
    UI_PAGE_GAMES,      // D483 游戏二级页：王座 / 巨洞（应用页「游戏」进来）
    UI_PAGE_ADV,        // D483 巨洞冒险：上屏房间正文 + 命令行，下屏出口/状态
    UI_PAGE_YZ,         // D506 快艇骰子：上屏 13 项计分表，下屏 5 颗骰子
    UI_PAGE_MS,         // D508 扫雷：上屏 28x9 雷区，下屏 5x3 放大镜 + 计时
    UI_PAGE_INPUTADV,   // [D565] 输入 → 输入习惯：符号选重 / 标点先上屏（默认全关）
} ui_page_t;

/** 写作页焦点位置（已取消底部按钮，正文区为唯一输入位） */

typedef struct {
    ui_page_t     page;
    int           home_focus;   // 主页选中项 0..3
    editor_t      ed;           // 写作编辑器（骨架阶段单文档内存）
    ime_t         ime;          // 拼音输入法状态
    int  cur_doc;               // 当前编辑文稿在 doc_store 的索引；-1=未保存新稿
    int  write_menu_focus;      // 写前菜单：0=新建 1=打开

    int  lib_focus;             // 文库列表选中项（筛选结果内）
    int  lib_zone;              // 文库焦点区间：0=列表 1=日历
    int  lib_day;               // 文库筛选日；0=全部
    int  cal_day;               // 日历选中日 1..31（今日占位=1）
    int  cal_year;              // 日历选中年（翻月后保持，未对时占位 2026）
    int  cal_month;             // 日历选中月 1..12（翻月后保持，未对时占位 11）
    bool lib_menu_open;         // 条目小菜单是否弹出
    int  lib_menu_focus;        // 菜单项：0=打开 1=删除
    int  menu_doc;              // 小菜单作用条目索引
    int  lib_confirm;           // 文库删除确认：-1 无；>=0 待删除索引
    int  exp_focus;             // 导出列表选中文稿
    int  exp_doc;               // 导出预选文稿索引
    bool exp_menu_open;         // 导出方式弹窗是否弹出
    int  exp_menu_focus;        // 弹窗项：0=二维码 1=WiFi
    int  qr_page;               // QR 展示页当前页（0 起），每页 3 码
    int  set_focus;            // 设置页选中项 0..3
    bool set_wifi;             // WiFi 开关桩
    bool set_bt;               // 蓝牙开关桩
    int  set_boot;             // 启动页：0=主页 1=写作
    int  voice_on;             // 语音输入开关：0=关 1=开（#252）
    int  set_fuzzy;            // 词组拼音模糊音开关：0=关 1=开（默认，#330b）
    int  iw_sympick;           // [D565] 符号选重：0=关（默认）1=有候选时 ; ' 选第 2/3
    int  iw_punct;             // [D565] 标点先上屏：0=关（默认）1=打标点先提交候选
    int  iw_lettersel;         // [D586] 字母选字：0=关（默认）1=候选态轻点 Shift 后 q..o 选 1..9
    int  lsel_armed;           // [D586] 字母选字待选态：置位后下一个字母被解释成数字选字
    bool usb_warn;             // D336 USB 页：关闭被拒（电脑仍占用介质）时置位，提示先安全弹出
    bool usb_start_req;        // D336b USB 页：请求主循环同步发起"挂给电脑"（阻塞动作不进 ui_handle）
    bool usb_close_req;        // D336b USB 页：请求主循环同步断开并退回设置页
    int  conn_focus;           // D338 连接组焦点
    int  input_focus;          // D338 输入组焦点
    int  screen_focus;         // D338 屏幕组焦点
    int  vk_focus;             // D338 语音与密钥组焦点
    int  appcfg_focus;         // D338 应用组焦点
    int  sys_focus;            // D338 系统组焦点
    int  idle_min;             // D361 无操作进待机时间（分钟，0 = 永不）
    int  eng_press;            // D338 工程模式闸：在"工程模式"行上连按确认键的次数
    int  xz_on;                // D272 语音识别通道：1=小智 0=百度
    bool voice_busy;           // 语音会话进行中（录音/识别），期间忽略写作输入
    bool voice_recording;      // 子状态：正在录音（区别于识别中）
    char voice_text[128];      // 识别结果文本或错误提示（UTF-8）
    int  voice_rc;             // 最近一次 asr 结果码：0=成功，负=错误；-1=无会话
    uint32_t voice_fail_tick;  // 失败提示置位 tick：下屏短暂停留后自动消失（#262 扩展）
    int  lang;                 // 界面语言：LANG_ZH / LANG_EN
    uint8_t font_family;       // 写作页字体族（0 方正 / 1 宋 / 2 黑 / 3 中宋）
    uint8_t font_size;         // 写作页字号档（0=20 1=24 2=28）
    int  font_focus;           // 字体字号页焦点：0=字体族 1=字号
    int  diag_offset;          // 诊断页日志滚动偏移（最早条目下标）
    int  ota_focus;           // 在线升级页焦点：0=检查更新 1=立即重启
    int  ota_state;           // 0=未检查 1=已是最新 2=有更新 3=检查失败
    char ota_latest[20];      // 最新版本字符串
    char ota_notice[40];      // 检查结果下屏 OLED 临时提示文案（UTF-8）
    uint32_t ota_notice_tick; // 提示置位 tick，超时自动消失
    int  wifi_focus;           // WiFi 浏览态列表焦点：已保存 → 扫描按钮 → 扫描结果
    int  wifi_zone;            // 0=浏览列表 1=密码输入
    int  wifi_listed;          // 本页是否已主动点过扫描（未点则结果区不显示）
    int  wifi_scan_n;          // 扫描结果条数
    wifi_scan_item_t wifi_scan[WIFI_SCAN_MAX];
    char wifi_pick[33];        // 待连 SSID
    char wifi_pass[65];        // 密码缓冲
    int  wifi_pass_len;
    int  bt_focus;             // 蓝牙二级页扁平焦点：已保存项 → 扫描按钮 → 可用项
    int  bt_listed;            // 本页是否已主动点过扫描（未点则可用区不显示）
    int  bt_confirm;           // 蓝牙删除确认：-1 无；>=0 为待删除已保存索引
    int  uw_focus;             // 个人词库列表焦点（自造词序号）
    int  uw_confirm;           // 个人词库删除确认：-1 无；>=0 待删除自造词序号
    int  inputadv_focus;       // [D565] 输入习惯页焦点：0=符号选重 1=标点先上屏
    bool saved_hint;           // 退出保存后首帧提示“文档已保存”，超时/下次按键后清除
    uint32_t saved_hint_tick;  // 提示置位时的 FreeRTOS tick，用于定时自动消失
    bool saved_hint_fresh;     // 本轮刚由退出保存置位：触发保存的那一下按键不清提示，留给后续按键/超时清除
    char     dict_notice[40];  // SD 词库不可用/损坏回退板上库时的下屏提示文案（UTF-8）
    uint32_t dict_notice_tick; // 提示置位 tick，超时自动消失
    bool     doc_full;         // 写作缓冲已满：停止增行不丢字，下屏提示先保存（#368）
    bool force_base;           // #225 手动 GC 全刷请求（refresh 消费后清）；双 Shift / 外接两键同按置位

    bool        write_confirm_open;   // #178 退出保存确认窗是否弹出
    int         write_confirm_focus;  // 确认窗焦点：0=保存 1=不保存 2=取消
    undo_snap_t *baseline;            // 打开时基线快照（PSRAM）；NULL=无基线
    bool        baseline_valid;       // 基线是否有效（无基线时视为空稿）
    uint32_t    autosave_fp;          // #408 空闲自动存盘：上次落盘内容的指纹，未变则跳过
bool        autosave_new;         // #408 本次编辑中自动存盘"新建"了稿（退出选不保存时连稿一起删）

    /* ── #413 实验功能：刷新策略 + 极化平衡 ─────────────────────────────── */
    int  lab_focus;        // 实验功能页焦点：0=刷新策略 1=极化平衡（仅快刷档） 再往后=排版偏移/反转实体按键
    int  rm_confirm;       // 切到快刷的风险确认：-1 无；0=取消 1=确认
    int  refresh_fast;     // 写作路是否走快刷（0=默认 OTP 局刷，1=快刷 109）
    int  wash_request;     // >0 = 请求极化平衡洗屏轮数，由主循环消费后清零
    bool wash_running;     // 洗屏进行中：主循环屏蔽按键/自动存盘/GC

    /* ── 应用层（模块0：入口骨架）──────────────────────────────────────── */
    int  apps_on;          // 应用入口是否显示（NVS "apps"）：0=关（默认）1=开
    int  apps_focus;       // 应用首页焦点：相对可见列表的下标（见 ui_app_visible）

    /* ── 书架（D343 / D348）────────────────────────────────────────────── */
    int  book_mode;        // 0=书目列表(含正在阅读/书架两标签) 1=正文阅读 2=目录 3=跳页输入
    char book_goto_buf[8]; // D371：跳页态下输入的数字串（"12"），空串=还没输入
    int  book_focus;       // 列表焦点（列表 = 标签当前来源内的下标）
    int  book_tab;         // 0=正在阅读 1=书架
    int  book_find;        // 1=下屏拼音检索态（上屏显示命中书目）
    char book_q[24];       // 检索串（小写字母/数字）
    int  book_hit[64];     // 检索命中书目下标
    int  book_hit_n;       // 命中条数
    int  book_toc_focus;   // 目录菜单焦点（章节下标）
    int  book_del_arm;     // D355：Delete 待确认的书目下标+1（0=未武装）

    /* ── 应用层（模块1：塔罗）──────────────────────────────────────────── */
    tarot_state_t tarot;   // 三张牌阵状态（进入塔罗页时重洗，不持久化）
    int  tarot_hint;       // 下屏慢闪提示：0=无 1=翻牌 2=←→ 3=解牌 4=解读中 5=重试
    int  tarot_fresh;      // 1=下次进塔罗重抽（回桌面后置位；应用页来回不重置）
    int  tarot_hist_open;  // D356：1=历史列表态
    int  tarot_hist_sel;   // D356：历史列表焦点
    int  tarot_save_sel;   // D393：保存到文库确认页的焦点 0=保存 1=不保存
    int  tarot_saved;      // D393：1=这一轮已存过文库（再进确认页默认停在"不保存"）

    /* ── 工程模式 + 排版偏移（#416 / D338 收进 系统→工程模式）─────────────── */
    int  xshift;           // 当前水平偏移 px（正=右移，NVS "xshift"，范围 ±XSHIFT_LIMIT）
    int  swap_keys;        // 反转实体按键：0=关（左确认/右下一项）1=两键动作对调（NVS "kswap"）
    int  dbg_mode;         // [D441] 调试模式：1=WiFi 常连 + 不自动待机（NVS "dbg"）

    /* ── 锁屏内容（D241）─────────────────────────────────────────────────── */
    int  lockmode;         // 0=默认logo 1=综合 2=只待办 3=只天气 4=壁纸（NVS "lkmode"）
    int  lock_focus;       // 锁屏内容页焦点：0=默认 1=壁纸 2=综合 3=只待办 4=只天气
    int  wp_index;         // 锁屏壁纸序号（/sdcard/wallpapers 升序，NVS "wpidx"）
    int  wp_count;         // 目录里扫到的壁纸张数（进页面时刷新）

    /* ── 下屏屏保（#421）───────────────────────────────────────────────── */
    int  ssaver_focus;     // 选中的场景号 0..OLED_FX_COUNT-1，0=关闭（NVS "ssidx"）
    int  ssaver_top;       // 列表滚动首行（列表可见 6 行，靠它翻窗）

    /* ── 待办（#425）───────────────────────────────────────────────────── */
    int  todo_focus;         // D275：0 = 顶部「录入待办」按钮；1..N = 第 (focus-1) 条
    int  todo_scroll;        // D275：可见窗口首条下标（列表滚动）
    int  todo_page;          // 旧分页字段，D275 起不再用于显示，仅为兼容保留
    int  todo_confirm;       // 0=无弹窗 1=是否完成 2=是否删除
    int  todo_confirm_focus; // 弹窗焦点：0=确认（完成/删除） 1=取消
    int  voice_target;       // 语音回填目标：VOICE_TARGET_EDITOR / VOICE_TARGET_TODO
    int  todo_voice_slot;    // 录音开始时选中的槽位：识别回来按它落条（录音中按键不改）
    char todo_notice[40];    // 下屏提示/提醒文案（UTF-8）
    uint32_t todo_notice_tick;

    /* ── 词典（#426）───────────────────────────────────────────────────── */
    int  dict_dir;           // 方向：0=英中 1=中英（中英按无声调拼音查）
    int  dict_mode;          // 0=列表（键入即查） 1=词条页
    char dict_query[24];     // 查询串（小写 ASCII）
    int  dict_sel;           // 列表选中项
    int  dict_page;          // 词条页页码（0 起）

    /* ── 对话游戏（D383）──────────────────────────────────────────────── */
    game_state_t game;       // 天枢站：节点/生命/信任/等待/日志
    bool game_dirty;         // 等待到点需重绘（主循环消费）
    /* ── 墨铁王朝 ── */
    ink_state_t  ink;        // 四维/王/幕/拍/因果/图鉴
    bool ink_dirty;          // 有变化需重绘（下屏仪表盘同步用）

    /* ── D483 游戏二级页 + 巨洞冒险 ──────────────────────────────────── */
    int  games_focus;        // 二级页焦点：0=王座 1=巨洞 2=快艇骰子 3=扫雷 4=数织
    /* D483：巨洞状态约 1.5KB 且只在游戏页用，放 PSRAM（首次进页才分配），
       ui_t 本身是 static 内部 RAM 大块，别让它跟着涨。NULL = 还没进去过。 */
    adv_state_t *adv;
    bool adv_ready;          // 已 init/读档过（PSRAM 不清零，不能拿 magic 当判据）
    bool adv_intro;          // 正显示开场说明（任意键/回车切到房间）
    int  adv_menu;           // 0=关 1=菜单 2=帮助与得分
    int  adv_menu_focus;     // 菜单光标 0..ADV_MENU_ITEMS-1
    int  adv_slot;           // 0=关 1=存档页 2=读取存档页
    int  adv_slot_focus;     // 存档页光标（存档：0..3 对应 1..4 号位；读取：0..4，0=自动）
    uint8_t adv_slot_has;    // bit0=自动存档存在，bit1..4=手动存档位是否存在
    bool yz_ready;           // D506 最高分档已读（首次进页才读，避开开机 SD 未挂）
    bool ms_ready;           // D508 扫雷模块已初始化（纯内存，无 IO）
    uint8_t cover;           // D531 封面页：见 COVER_* 宏，0=无；非 0 时该游戏只画封面等空格
} ui_t;

/** 占位文稿条目数（骨架阶段，真实列表待持久化）。 */
#define UI_DOC_COUNT 5

/** 骨架占位：第 i 条文稿的保存日（1..UI_DOC_COUNT）；真实时间戳待持久化。 */
#define UI_DOC_DAY(i) ((i) + 1)

/* D531 游戏封面页：进入游戏先整屏画 792x272 封面，下屏提示「按空格继续」，
   按空格/回车才进真正的游戏页。取值与 game_cover_id_t 无关，是独立的 ui 状态。 */
#define COVER_NONE 0
#define COVER_THRONE 1
#define COVER_CAVE 2
#define COVER_YZ 3
#define COVER_MS 4

/* #423 快刷欠债提示门槛（单位：屏）。下屏"建议平衡"弹窗与实验页常驻标记共用这个数，
   放在 ui.h 是为了让 render.c（只 include ui.h）也能读到，避免两处各写一个 3000 走偏。 */
#define FAST_DEBT_HINT_SCREENS 3000u

/* ── 应用页条目（D339）──────────────────────────────────────────────────
   位掩码位序固定：bit0 天气 / bit1 词典 / bit2 待办 / bit3 塔罗 / bit4 书架 /
   bit5 对话（D383）。 */
#define APP_SLOT_COUNT 6
/* D450：掩码有效位 = 低 APP_SLOT_COUNT 位。以前 ui_app_visible() 写死 0x1F，
   只开 bit5（对话）时会被当成"全关"退回默认全集，和设置页开关对不上。 */
#define APP_MASK_ALL   ((1u << APP_SLOT_COUNT) - 1u)

/** 按当前显示掩码列出应用页可见条目（填真实下标 0..APP_SLOT_COUNT-1），返回个数。
    掩码全 0（异常）时退回全部可见，保证页面不空。 */
int ui_app_visible(int *out);

/* #416 排版偏移上限（px）。屏宽 792px ≈ 260mm，即 ~3.0 px/mm，±8px ≈ ±2.6mm，
   足够覆盖前后两批外壳"偏 0.7~0.9mm"的差值，又不至于把画面推出可视区太多。 */
#define XSHIFT_LIMIT 8

/* D338 设置根页一屏 6 组，不再翻页（SET_PAGE_SIZE 同步改为 6）。 */
#define SET_ITEM_COUNT 6

/* 下屏屏保列表一屏可见行数（272 高：标题 1 行 + 5 行 + 底部提示条）。 */
#define SSAVER_VISIBLE 5

/** 初始化状态机：停在主页，焦点首项。 */
void ui_init(ui_t *ui);

/** 处理一个按键事件；内部按当前页面/焦点解释。 */
void ui_handle(ui_t *ui, const kb_event_t *ev);
/* [D578] 空格三段计数（收/提交/被挡/其他分支），给 /diag 用。 */
void ui_ime_space_stats(uint32_t *recv, uint32_t *commit, uint32_t *block, uint32_t *other,
                        uint32_t *dup);

/** D365 诊断：自上次 ui_prof_reset 以来 IME 计算（候选生成 + 上屏提交）累计微秒。 */
uint32_t ui_prof_ime_us(void);
void ui_prof_reset(void);

/** D223 下屏塔罗提示同步：解读正文异步到货后把「空格」切成「← →」。主循环调用。 */
void ui_tarot_hint_sync(ui_t *ui);

/** #408 空闲自动存盘：仅写作页、有内容且指纹相对上次落盘有变化才写，成功返回 true。 */
bool ui_write_autosave_idle(ui_t *ui);
bool ui_write_autosave_period(ui_t *ui);

/** #408 强制自动存盘（进待机前）：不看指纹，写作页有内容就落盘，成功返回 true。 */
bool ui_write_autosave_force(ui_t *ui);
