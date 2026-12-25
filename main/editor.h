/**
 * @file editor.h
 * @brief 打字机文本缓冲与光标状态（扁平码位串 + 段落 + 动态排版，#373）。
 *
 * 存储模型（根治“切字号不重排 / 中间插入不回流”）：
 *  - 正文是一整串 UTF-32 码位 `buf[0..len)`；段落分隔用显式码位 CP_NL(0x0A)。
 *  - 光标 / 选区用整篇字符下标（caret / anchor），不再用二维 row/col 存储。
 *  - 折行不在存储层固化：显示时按当前字号行宽动态折成显示行；插入 / 删除后
 *    后续文字自动回流。
 *  - 标题即扁平串首段（第一个 CP_NL 之前），落盘时摘出；字数统计按全文计、含首段。
 *
 * 输入侧（USB/BLE HID 或拼音输入法）解析出码位后调用本模块 API。
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>

/* 缓冲容量上限（编译期常量，数组维度用）。 */
#define ED_LOG_LINES  372  /* 兼容保留：段落 / 显示行参考上限 */
#define ED_MAX_CP     56   /* 兼容保留：旧行内字符上限参考 */
/* 正文扁平串码位上限（≈ 旧 372 行 × 56 字的总量级），缓冲放 PSRAM。 */
#define ED_BUF_CP     (ED_LOG_LINES * ED_MAX_CP)

/* 段落分隔码位（硬回车）；存于正文扁平串中。 */
#define CP_NL         0x0A

/* 剪贴板容量：扁平串，支持多段（NL 保留为 CP_NL）。 */
#define CLIP_CP       ED_BUF_CP

/* 撤销栈深度：每次可撤销修改前压一份整文快照；环形覆盖最旧。 */
#define UNDO_DEPTH    16

/** 编辑器文本 + 光标快照（扁平串；不含剪贴板 / 选区外的视口状态）。 */
typedef struct {
    int      len;
    int      caret;
    int      anchor;
    uint32_t buf[ED_BUF_CP];
} undo_snap_t;

typedef struct {
    uint32_t *buf;          // PSRAM 懒分配：扁平串，len 个有效码位
    int      len;
    int      caret;         // 光标下标 0..len
    bool     sel_active;     // 是否存在选区
    int      anchor;        // 选区另一端下标（归一化在 sel_range 内做）
    int      view_top;      // 可视窗口首显示行号（排版回算缓存）
    bool     view_free;     // D529：浏览态——视口被 PgUp/PgDn 拖离光标，光标可不在窗口内
    int      view_free_caret; // 进入浏览态时的光标下标（光标一动自动退出浏览态）

    /* 剪贴板（PSRAM 懒分配，扁平串） */
    uint32_t *clip;
    int      clip_len;

    /* 撤销栈（PSRAM 堆分配，环形：undo_w 为下一个写入位，不做整栈搬移） */
    undo_snap_t *undo;
    int          undo_n;    // 有效条目数 0..UNDO_DEPTH
    int          undo_w;    // 环形写指针
} editor_t;

/** 初始化缓冲为全空，光标回到 0。 */
void editor_init(editor_t *ed);

/** 清空全部文本（含标题），光标归位。 */
void editor_clear(editor_t *ed);

/** 输入一个码位；有选区先替换。折行由显示层负责，本函数不切分串。 */
void editor_type_cp(editor_t *ed, uint32_t cp);

/** 退格：删除光标前一码位；前一码位是 CP_NL 则删掉 NL 合并段落。有选区删选区。 */
void editor_backspace(editor_t *ed);

/** 前向删除（Delete）：删除光标后一码位；是 CP_NL 则删掉。有选区删选区。 */
void editor_delete_forward(editor_t *ed);

/**
 * [D565] 按词退格（Ctrl+Backspace）：一次删掉光标左侧一整"词"。
 * 口径：先吃掉尾部连续空格；再按字符类别整段删——连续汉字删到全角标点/空格/英文为止，
 * 连续可打印 ASCII（英文词/数字）删到空格或非 ASCII 为止，遇到标点与换行则只删一个。
 * 中文没有词边界，用标点当分界，否则会一次删掉整句。
 * 删不动或只够删一个码位时退回 editor_backspace（空对符号整对删、换行合并段落仍生效）。
 * 有选区删选区。
 */
void editor_backspace_word(editor_t *ed);

/** 回车换行：在光标处插入 CP_NL。 */
void editor_newline(editor_t *ed);

/** 文档是否已占满正文串上限（再增码位会丢字）；满后调用方应停止增字并提示保存。 */
bool editor_is_full(const editor_t *ed);

/**
 * 统计全文总字数（含首段标题）。
 * 口径：CJK 表意文字每字算 1；连续 ASCII 字母/数字串算一个英文词；
 * 空格、标点（含全角标点）不计；CP_NL 断开词。
 */
int editor_count_words(const editor_t *ed);

/** 兼容空实现：扁平串无“占用行”概念，保留接口供旧调用方编译。 */
void editor_sync_used(editor_t *ed);

/* ── 光标四向移动（移动后清除选区） ─────────────────────────────────────── */
void editor_move_left(editor_t *ed);
void editor_move_right(editor_t *ed);
void editor_move_up(editor_t *ed);
void editor_move_down(editor_t *ed);
/** 光标到当前显示行首 / 行尾（清除选区）。 */
void editor_move_home(editor_t *ed);
void editor_move_end(editor_t *ed);

/* ── 选区（下标区间；Alt+方向扩展；Ctrl+A 全选） ──────────────────────────── */
void editor_sel_left(editor_t *ed);
void editor_sel_right(editor_t *ed);
bool editor_has_sel(const editor_t *ed);
/** 取归一化选区下标区间 [i1, i2)；无选区返回 false。 */
bool editor_sel_range(const editor_t *ed, int *i1, int *i2);
/** Ctrl+A：选中整篇正文（首下标到末下标）；空文档不建选区。 */
void editor_select_all(editor_t *ed);
void editor_clear_sel(editor_t *ed);

/* ── 剪贴板 ─────────────────────────────────────────────────────────────── */
/** 复制当前选区到剪贴板；无选区不动作。 */
void editor_copy(editor_t *ed);
/** 剪切当前选区：先复制再删除；无选区不动作。 */
void editor_cut(editor_t *ed);
/** 粘贴剪贴板到光标处；有选区先删选区。 */
void editor_paste(editor_t *ed);
/** 删除当前选区；无选区不动作。返回是否删了内容。 */
bool editor_delete_selection(editor_t *ed);

/* ── 撤销栈（#177） ────────────────────────────────────────────────────── */
/** 修改前压入当前整文快照；栈满覆盖最旧一条。 */
void editor_undo_push(editor_t *ed);
/** 弹栈恢复上一份快照；栈空返回 false。恢复后清选区。 */
bool editor_undo_pop(editor_t *ed);
/** 清空撤销栈（新建/打开/保存后调用）。 */
void editor_undo_clear(editor_t *ed);

/* ── 整文快照（撤销栈单元 / 打开时基线复用） ────────────────────────────── */
/** 把当前编辑器正文 + 光标存入快照。 */
void editor_snap_save(const editor_t *ed, undo_snap_t *s);
/** 用快照恢复编辑器正文 + 光标；清选区。 */
void editor_snap_restore(editor_t *ed, const undo_snap_t *s);
/** 编辑器当前正文是否与快照一致（逐码位 / 长度比对；光标不参与）。 */
bool editor_snap_equal(const editor_t *ed, const undo_snap_t *s);

/* ── 排版（显示层折行，只读存储） ───────────────────────────────────────── */
/** 按当前字号行宽折行后的显示行总数。 */
int  editor_line_count(const editor_t *ed);
/** 光标当前落在第几显示行（0 起）。 */
int  editor_caret_line(const editor_t *ed);
/** 首段（标题段）结束下标：第一个 CP_NL 的位置；无 NL 则为 len。 */
int  editor_title_end(const editor_t *ed);
/**
 * 取第 line 个显示行的下标区间 [start, end)（end 不含）。越界回退到首/尾行。
 * 折行规则：遇 CP_NL 强制断行；段内按字宽累加，超出 line_w 在该字前断行。
 */
void editor_line_bounds(const editor_t *ed, int line, int *start, int *end);

/** 按当前字号 metrics 重算视口，保证光标行可见；切字号/字库后调用。 */
void editor_ensure_visible(editor_t *ed);

/**
 * 整页滚动视口回看（D529，不动光标）：dir < 0 上翻一页、dir > 0 下翻一页。
 * 步长 = 可视行数 - 1（留一行重叠便于衔接）；到顶/到底钳住。
 * 进入浏览态后视口不再跟随光标，任何编辑或光标移动都会重新跟随（见 clamp_view）。
 * 返回是否真的滚动了（已在顶/底返回 false，调用方可据此省一次刷屏）。
 */
bool editor_view_page(editor_t *ed, int dir);

/** 退出浏览态，让视口立刻回到光标所在行的可见位置。 */
void editor_view_follow(editor_t *ed);

/** 字符排版间距：运行时按写作页当前字号档取半角/全角字间距（经 font_provider）。 */
static inline int editor_cp_pitch(uint32_t cp)
{
    extern int font_provider_pitch_ascii(void);
    extern int font_provider_pitch_cjk(void);
    return cp < 0x80 ? font_provider_pitch_ascii() : font_provider_pitch_cjk();
}

/** 判断码位是否属于可打印 ASCII 范围。 */
static inline bool editor_is_printable_ascii(uint32_t cp)
{
    return cp >= 0x20 && cp <= 0x7E;
}
