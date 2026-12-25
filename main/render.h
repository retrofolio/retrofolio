/**
 * @file render.h
 * @brief 把 editor 文本缓冲渲染到 1bpp 帧缓冲（含光标反色块）。
 */
#pragma once

#include <stdint.h>
#include "editor.h"
#include "ui.h"
#include "app_dict.h"

/** 清空帧缓冲为白底，并把 editor 文本、光标与拼音候选条画入 fb。 */
void render_editor(uint8_t *fb, const ui_t *ui);

/** 主页：文字图标横排居中（四枚，开启应用入口后五枚）；焦点项标签反色。 */
void render_home(uint8_t *fb, const ui_t *ui);

/** 应用首页：词典 / 待办 / 塔罗 / 书架 四枚图标横排居中。 */
void render_apps(uint8_t *fb, const ui_t *ui);

/** 塔罗页：抽牌阶段三张牌背横排逐张翻开；解牌阶段第 1 屏牌义、第 2 屏 AI 解读。 */
void render_tarot(uint8_t *fb, const ui_t *ui);

/** 天气页（#419）：主图标 + 实时 + 三日预报。 */
void render_weather(uint8_t *fb, const ui_t *ui);

/** D407：天气关怀两行（情境 / 建议），供下屏 OLED 显示；无数据时两行均为空串。 */
void render_weather_care(char *l1, int c1, char *l2, int c2);

/** 待办页（#425）：4 条一页、条间虚线、已完成划横线、确认弹窗。 */
void render_todo(uint8_t *fb, const ui_t *ui);

/** 待机锁屏：按屏保内容设置分派（logo 由 main 侧直接走 splash）。 */
void render_todo_lock(uint8_t *fb, int mode);   /* D241 mode：1=综合 2=只待办 3=只天气 */

/** 屏保内容名（0 默认 logo / 1 信息综合 / 2 只待办 / 3 只天气），设置页右侧值用。 */
const char *lockmode_name(int mode);

/** 锁屏内容页的行序 → 模式号映射（0默认 1综合 2待办 3天气 4壁纸）。 */
extern const int render_lock_row2mode[5];

/** 屏保内容选择页（D241）：4 项单选，右侧打勾表示当前生效项。 */
void render_lockmode(uint8_t *fb, const ui_t *ui);

/** 词典页（#426）：列表（查询框 + 前缀命中）与词条页（音标 + 折行释义 + 标签）。 */
void render_dict(uint8_t *fb, const ui_t *ui);

/** 书架（D343）：书目列表（左箭头选中 + 字节数）与正文分页（6 行 + 底部页码）。 */
void render_book(uint8_t *fb, const ui_t *ui);

/** D483 游戏二级页：王座 / 巨洞 两格图标 + 两字标签（←→ 选，回车进入）。 */
void render_games(uint8_t *fb, const ui_t *ui);
void render_yz(uint8_t *fb, const ui_t *ui);   /* D506 快艇骰子 */
void render_ms(uint8_t *fb, const ui_t *ui);   /* D508 扫雷 */

/** D483 巨洞冒险：标题房间名 + 右上分数/回合/灯油 + 六行正文 + 命令行回显。 */
void render_adv(uint8_t *fb, const ui_t *ui);

/** 墨铁王朝：上屏卡面（头像/说话人/正文/左右选项）、死亡页、王朝终结页、十二王图鉴。 */
void render_ink(uint8_t *fb, const ui_t *ui);

/** 对话（D383）：天枢站。顶栏 + 正文 4 行 + 底部三个选项；结局页给重开提示。 */
void render_game(uint8_t *fb, const ui_t *ui);

/** 当前词条按页能排几屏（ui 侧限制 ↑↓ 范围用）。 */
int render_dict_pages(const pdict_entry_t *e, int dir);

/** 塔罗 AI 解读当前分成几屏（ui 翻页用；没文本时返回 1）。 */
int render_tarot_ai_pages(void);

/** 密钥配置页：大模型 1~3 / 和风天气 / 语音识别的"已填/未填" + 手机填写地址。 */
void render_keys(uint8_t *fb, const ui_t *ui);

/** 写前菜单：新建 / 打开纵向两项居中；focus 0=新建 1=打开。 */
void render_write_menu(uint8_t *fb, int focus);

/** 占位页面：标题居中，下方一行提示。 */
void render_placeholder(uint8_t *fb, const char *title);

/** 文库页：左半占位文稿列表（按筛选日过滤），右半月历网格可选。 */
void render_library(uint8_t *fb, const ui_t *ui);

/** 导出页：真实文稿列表 + 传输方式（QR 可用，WiFi/TXT 置灰）。 */
void render_export(uint8_t *fb, const ui_t *ui);

/** 设置页：6 个分组入口（连接 / 输入 / 屏幕 / 语音与密钥 / 应用 / 系统），一屏放下。 */
void render_settings(uint8_t *fb, const ui_t *ui);

/** D338 六个分组二级页（行距固定 PY，条目少则下方留空）。 */
void render_conn(uint8_t *fb, const ui_t *ui);
void render_input(uint8_t *fb, const ui_t *ui);
void render_inputadv(uint8_t *fb, const ui_t *ui);   /* [D565] 输入习惯子页 */
void render_screen(uint8_t *fb, const ui_t *ui);
void render_voicekey(uint8_t *fb, const ui_t *ui);
void render_appcfg(uint8_t *fb, const ui_t *ui);
void render_sys(uint8_t *fb, const ui_t *ui);

/** WiFi 配网页：状态行 + 已保存/扫描列表 + Scan + 密码输入面板。 */
void render_wifi_page(uint8_t *fb, const ui_t *ui);

/** 蓝牙二级页：已保存列表 + 可用扫描列表 + Scan；confirm>=0 时显示删除确认条。 */
void render_bt_page(uint8_t *fb, int focus, int confirm, int listed);
/* 两页共用的几何：可用/扫描结果区能放几行（按键滚动与渲染同口径）。 */
int  bt_avail_rows(int saved);
int  wifi_scan_rows(int saved);

/** 个人自造词库页：列出自造词（词面/拼音/次数）；confirm>=0 时显示删除确认条。 */
void render_user_words(uint8_t *fb, const ui_t *ui);

/** 系统信息：固件版本号、编译时间、芯片/Flash/PSRAM/MAC/IDF 等只读信息。 */
void render_sysinfo(uint8_t *fb, const ui_t *ui);

/** 诊断页：重启记录 + 运行日志（关于页下一级）。 */
void render_diag(uint8_t *fb, const ui_t *ui);

/** 在线升级页：当前/最新版本 + 检查更新。 */
void render_ota(uint8_t *fb, const ui_t *ui);

/** 字体字号二级页：切换写作页字体族与字号档（仅作用写作页，菜单/OLED 不变）。 */
void render_font(uint8_t *fb, const ui_t *ui);

/** D338 工程模式页：标题 + 出厂校准警示 + 刷新策略/极化平衡/排版偏移/反转按键。 */
void render_experiment(uint8_t *fb, const ui_t *ui);

/** 排版偏移页：±8 刻度尺 + 游标，本页自身不参与平移。 */
void render_shift(uint8_t *fb, const ui_t *ui);

/** #421 下屏屏保列表：21 个灰度动效 + 关闭档，下屏同步演示。 */
void render_ssaver(uint8_t *fb, const ui_t *ui);

/** #416 整屏水平平移（px，正=右移），直接把 framebuffer 行内按位移。 */
void render_shift_x(uint8_t *fb, int dx);

/** 二维码导出展示页：一页三码点阵并排，底部片号提示。 */
void render_qr_page(uint8_t *fb, const ui_t *ui);

/** WiFi 热点导出页：热点名 / 本机地址 / 操作提示。 */
void render_wifi_export(uint8_t *fb, const ui_t *ui);

/** D336 USB 文件传输：状态行 + 安全弹出提示 + 屏上"关闭"按钮。 */
void render_usb(uint8_t *fb, const ui_t *ui);

/** 密钥填写提示页：热点名 / 填写地址 / 操作提示。 */
void render_voice_ap(uint8_t *fb, const ui_t *ui);

/** 退出保存后的底部“文档已保存”提示条；show 为 false 不画。 */
void render_saved_hint(uint8_t *fb, bool show);

/** #271 待机屏保：白底正中画小写 retrofolio，其余全空。 */
void render_splash(uint8_t *fb);
