/**
 * @file ime.h
 * @brief 首版拼音输入法：单字反查，不含词组联想。
 *
 * 输入分两种模式：
 *  - 英文模式（en）：字母/数字/标点直接上屏；
 *  - 拼音模式（cn）：字母累积进拼音缓冲，底部候选条列出同音字，
 *    数字 1..9 / 空格选字上屏，左右移动候选高亮，上下翻页，
 *    Esc 取消，回车把拼音串作为英文字母原样上屏。
 *
 * 候选数据来自中文字库：cjk16_pyid[i] 指向 cjk16_py[] 音节，
 * 按当前拼音串匹配同音节字，截断到候选上限。
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "ime_history.h"

#define IME_PY_LEN    16    // 拼音缓冲最大字符数
#define IME_PAGE      8     // 每页显示候选条数（OLED 两排各 4）
#define IME_CAND_MAX  144   // 最多收集候选条数（词+字，支持多页）
#define IME_WORD_MAX  16    // 其中词组候选总上限（前缀词 + 自造词；其余名额留给单字）
#define IME_WORD_EXACT_MAX 12 // 精确匹配词跨源共享席位数（Flash/SD 合计，前缀词用剩余席位）
#define IME_CHAR_MAX  128   // 单字候选缓冲容量（同音字/声母聚合内部数组上限）
#define IME_CAND_CHAR_SHOW 32 // 单字候选实际列出上限：前 4 页常用字；生僻字不再翻页列出

/* 候选梯队：全局排序的首要键，数字小的优先。
   同一梯队内再按 hcnt > recent > bg > weak > 词>字 > rank 排。
   分梯队的意义：精确词不会被 rank 很靠前的前缀词挤到后面；前缀词与兜底单字永远垫底。 */
#define IME_TIER_CHAR     0   // 完整音节的同音字 / 单字母声母高频字（打全拼以选字为主）
#define IME_TIER_EXACT    1   // 与输入串精确相等的静态词（Flash + SD 共享席位）
#define IME_TIER_PRE2     2   // 两音节已齐的前缀词（niha→你好、henha→很好），压在模糊音之前
#define IME_TIER_FUZZY    3   // 模糊音变体精确命中的词（zongguo → 中国）
#define IME_TIER_USER     4   // 个人自造词
#define IME_TIER_PREFIX   5   // 半截拼音的前缀词 + 逐音节兜底单字（垫底）
#define IME_TIER_JP       6   // 首字母简拼命中的词（sy → 所以/实验），永远排在最后

/* 首字母简拼：输入串全小写字母、长度 2..8 时，按「各音节首字母连写」精确匹配词条。
   同码词多（sy 有 110 个），按静态 rank 取前 IME_JP_MAX 条，独立于词组总席位配额。 */
#define IME_JP_MAX    16
#define IME_JP_MIN_LEN 2
#define IME_JP_MAX_LEN 8

/* #425 与单屏 S 版的档位映射（S 版 V2.2.51-S 仍是三档裸数字，已搁置不再改）。
   合并时按此对照，不要只看数字：
     S 0 ----→ 拆成 D 的三档：单字 CHAR(0) / 精确词 EXACT(1) / 自造词 USER(3)
     S 1 ----→ D PREFIX(4)  前缀联想
     S 2 ----→ D PREFIX(4)  逐音节兜底单字（S 里它单独一档，D 里与前缀词同档、靠
                            "词>字"的第二键排在前缀词之后）
   S 把"字/词/自造词"压在同一个 0 里只靠插入顺序排，D 用 tier 显式分层，这是排序
   行为上的真实差异，不是改个名字就能对齐。若哪天要合并，需在 S 侧重新验证首屏候选。 */

/* 静态词来源：板上 Flash 高频层 / SD 扩容层（is_word && !is_user 时有效）。 */
#define SRC_FLASH 0
#define SRC_SD    1

/** 单条候选：词组或单字；is_en=true 时为英文补全候选（ASCII 串存 en）。 */
typedef struct {
    bool     is_word;       // true=词组，false=单字
    bool     is_user;       // true=个人自造词（候选自带 ucp 序列，不在静态词表）
    bool     is_en;         // true=英文补全候选（en 存完整小写词，非 CJK 码位）
    uint8_t  tier;          // 候选梯队（IME_TIER_*），全局排序首要键
    uint32_t cp;            // 单字码位（is_word=false）
    uint16_t word_id;       // 静态词表索引（is_word=true 且 !is_user）
    uint8_t  src;           // 静态词来源：SRC_FLASH / SRC_SD
    uint16_t rank;          // 排序键：词=词频 rank，字=字频 rank，小=常用
    uint8_t  hcnt;          // 本地学习命中次数（0=未学过）；>0 在同梯队内上提
    uint8_t  bg;            // bigram 搭配档：0 强 / 1 弱 / 2 无；同 hcnt 内按档上提
    uint8_t  recent;        // ③ 最近提交短时上提标记（1=刚上屏过，同 hcnt 内压过 bg）
    uint8_t  weak;          // ②④ 弱上提标记：候选稳定命中 / 上下文字对命中，同 bg 内上提
    uint16_t pyid;          // 单字音节下标（is_word=false），供收词取音节
    uint16_t ucp[HIST_WORD_MAX]; // 自造词码位序列（is_user 时有效）
    uint8_t  ulen;          // 自造词字数
    uint8_t  used;          // [D588] 该词消耗的拼音码数（0=整串/单字）；选中后剩余码留在会话继续输入
    char     en[16];        // 英文候选完整词（is_en 时有效，小写）
} ime_cand_t;

typedef struct {
    bool     active;        // 是否处于拼音会话（缓冲非空、候选待选）
    bool     cn_mode;       // 默认输入模式：true=拼音中文，false=英文
    uint16_t prev_cp;       // 上文末字码位（链尾），bigram 打分用；0=无上文
    char     py[IME_PY_LEN];// 当前拼音串（小写无声调）
    char     en_raw[IME_PY_LEN]; // 英文前缀原始大小写（commit 后缀大小写跟随用；py 存小写匹配词表）
    char     rest[IME_PY_LEN];// 逐音节选字：当前单字上屏后保留的剩余音节串（空=整串一次选完）
    /* 拆字会话本次已选字临时序列：中间字先挂这里，不立即收录；整段选完再一次性入链成词。
       退格可撤回末尾字回到对应音节重选。 */
    uint16_t sel_cp[HIST_WORD_MAX];
    char     sel_syl[HIST_WORD_MAX][HIST_PY_MAX];
    uint8_t  sel_n;
    ime_cand_t cand[IME_CAND_MAX];
    int      cand_n;        // 候选总数
    int      page;          // 当前页号 0..
    int      sel;           // 页内高亮下标 0..IME_PAGE-1
    bool     assoc;         // 联想态：上屏单字后由 bigram 后继填充候选，零输入提示
    bool     temp_en;       // #127-I4 临时英文武装态：轻点 Shift 后置位，下一键英文上屏后自动清除
    bool     en_sess;       // 英文预测补全会话态：字母已直出正文，候选为前缀匹配英文词
    bool     en_plain;      // 英文自敲纯前缀回显态：词表无前缀匹配候选，仅在下屏回显已敲前缀，不列候选
} ime_t;

/** 初始化输入法状态：默认英文模式，无会话。 */
void ime_init(ime_t *im);

/** 切换中/英默认输入模式；进行中的拼音会话一并取消。 */
void ime_toggle_mode(ime_t *im);

/** 当前是否拼音中文模式（供状态栏显示）。 */
bool ime_is_cn(const ime_t *im);

/** 当前是否零输入联想态（候选为上文后继字，非拼音检索结果）。 */
bool ime_in_assoc(const ime_t *im);

/** 当前标点是否按全角上屏：跟随语言（中文全角、英文/临时英文半角）。 */
bool ime_is_fullwidth(const ime_t *im);

/* ── #127-I4 临时英文武装态 ───────────────────────────────────────────────── */

/** 当前是否临时英文武装态。 */
bool ime_is_temp_en(const ime_t *im);

/** 置位/清除临时英文武装态；武装态下一键英文上屏后由上层清除。 */
void ime_set_temp_en(ime_t *im, bool on);

/** 向拼音缓冲追加一个字母（内部转小写）；缓冲满或非字母忽略。进入会话。 */
void ime_feed_letter(ime_t *im, char ch);

/** 退格删拼音末字母；缓冲清空后返回 true 表示会话应结束。 */
bool ime_backspace(ime_t *im);

/** 退格扩展：*undo_char 置 true 表示撤回了一个已上屏的拆字（调用方需 editor_backspace 删字）；
 *  返回 true 表示会话应结束。 */
bool ime_backspace_ex(ime_t *im, bool *undo_char);

/** 取消当前拼音会话，不上屏任何字。 */
void ime_cancel(ime_t *im);

/** 候选总数。 */
int ime_cand_count(const ime_t *im);

/** 当前页可显示候选数。 */
int ime_page_count(const ime_t *im);

/** 翻页；dir=+1 下一页，-1 上一页。 */
void ime_page(ime_t *im, int dir);

/** 页内高亮移动；dir=+1 右，-1 左。 */
void ime_move_sel(ime_t *im, int dir);

/** 候选 slot 是否词组。 */
bool ime_cand_is_word(const ime_t *im, int slot);

/** 单字候选码位（仅 is_word=false 时有效）；越界返回 0。 */
uint32_t ime_cand_at(const ime_t *im, int slot);

/** 词组候选字数（仅 is_word=true）。 */
int ime_cand_word_len(const ime_t *im, int slot);

/** 词组候选第 i 字码位（仅 is_word=true）；越界返回 0。 */
uint32_t ime_cand_word_cp(const ime_t *im, int slot, int i);

/** 选中全局候选 slot 上屏，结束会话；返回上屏字数（0=越界/无候选）。
 *  词组由调用方按返回字数逐字写入编辑器。 */
int ime_pick(ime_t *im, int slot);

/** 本词攒批中已选、还没收尾的字数（多音节逐字选的中途态，0=无）。 */
int ime_pending_count(const ime_t *im);

/** 当前页起始的全局下标。 */
int ime_page_start(const ime_t *im);

/** 拼音串原样（回车兜底当英文字母上屏用）。 */
const char *ime_raw(const ime_t *im);

/* ── 英文预测补全（范式①：字母直出正文，候选给前缀匹配常用词，选中只补后缀） ── */

/** 当前是否处于英文补全会话。 */
bool ime_en_active(const ime_t *im);

/** 当前是否处于英文自敲纯前缀回显态（无候选，仅回显前缀）。 */
bool ime_en_plain(const ime_t *im);

/** 英文态喂入一个字母：前缀累积并刷新英文候选；无匹配候选则退出会话。 */
void ime_en_feed(ime_t *im, char ch);

/** 退格回退英文前缀；前缀清空返回 true 表示会话应结束。 */
bool ime_en_backspace(ime_t *im);

/** 取第 slot 条英文候选完整词串；越界返回 NULL。 */
const char *ime_en_word(const ime_t *im, int slot);

/** 选中英文候选：把相对前缀的后缀写入 out（前缀已在正文），返回后缀长度；随后取消会话。 */
int ime_en_commit(ime_t *im, int slot, char *out, int cap);

/* D348：汉字主读音首字母（小写）。查内置 24x24 字库的 cjk16_pyid；无拼音/非汉字返回 0。
   书架拼音检索用（app_book.c 的 initials_of）。 */
char py_initial_cp(uint32_t cp);

/* D355：汉字主读音的完整无声调音节（小写，如 "guo"）。写进 out，返回长度；
   非汉字/无拼音/缓冲区不足返回 0。书架全拼检索用。 */
int py_syl_cp(uint32_t cp, char *out, int cap);
