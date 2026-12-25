/**
 * @file i18n.h
 * @brief 菜单文案国际化：中文 / English 两组字符串，按当前语言取值。
 *
 * 文案为 UTF-8 字符串；渲染层逐码位解码后走 ASCII / 中文字库混排绘制。
 * 语言状态先存内存（断电后回到默认），持久化并入 #24 文稿存储时再落盘。
 */
#pragma once

typedef enum {
    LANG_ZH = 0,
    LANG_EN = 1,
} lang_t;

/** 菜单文案键位。 */
typedef enum {
    I18N_HOME_WRITE = 0,
    I18N_HOME_LIBRARY,
    I18N_HOME_EXPORT,
    I18N_HOME_SETTINGS,
    I18N_SAVE,
    I18N_EXIT,
    I18N_LIB_TITLE,
    I18N_NO_ITEMS,
    I18N_DOC,
    I18N_EXPORT_TITLE,
    I18N_QR_LINE,
    I18N_TXT_LINE,
    I18N_SETTINGS_TITLE,
    I18N_SET_WIFI,
    I18N_SET_BT,
    I18N_SET_BOOT,
    I18N_SET_LANG,
    I18N_LANG_ZH_NAME,
    I18N_LANG_EN_NAME,
    I18N_ON,
    I18N_OFF,
    I18N_BOOT_WRITE,
    I18N_BOOT_HOME,
    I18N_SAVED,
    I18N_AVAILABLE,
    I18N_SCAN,
    I18N_NO_MATCH,
    I18N_NET_WIFI_TITLE,
    I18N_NET_BT_TITLE,
    I18N_NET_WIFI_PREFIX,
    I18N_NET_BT_PREFIX,
    I18N_BT_SCANNING,
    I18N_BT_CONNECTING,
    I18N_BT_CONNECTED,
    I18N_BT_NO_DEV,
    I18N_BT_KB_TAG,
    I18N_BT_OFFLINE,
    I18N_BT_NO_SAVED,
    I18N_BT_DEL_CONFIRM,
    I18N_MENU_OPEN,
    I18N_MENU_EXPORT,
    I18N_MENU_DELETE,
    I18N_LIB_DEL_CONFIRM,
    I18N_EXPORT_QR,
    I18N_EXPORT_WIFI,
    I18N_QR_TITLE,
    I18N_WIFI_EXPORT_TITLE,
    I18N_WIFI_HINT,
    I18N_MENU_NEW,
    I18N_WIFI_NOT_CONFIG,
    I18N_WIFI_FAILED,
    I18N_WIFI_PASSWORD,
    I18N_LIB_FILTER_HINT,
    I18N_LIB_MODE_LIST,
    I18N_LIB_MODE_CAL,
    I18N_SAVED_HINT,
    I18N_SET_USER_WORDS,
    I18N_SET_VOICE,
    I18N_SET_FUZZY,
    I18N_VOICE_REC,
    I18N_VOICE_RECOG,
    I18N_UW_TITLE,
    I18N_UW_EMPTY,
    I18N_SET_ABOUT,
    I18N_SET_OTA,
    I18N_OTA_TITLE,
    I18N_OTA_CURRENT,
    I18N_OTA_LATEST,
    I18N_OTA_CHECK,
    I18N_OTA_UPTODATE,
    I18N_OTA_HAS_UPDATE,
    I18N_OTA_FAIL,
    I18N_OTA_REBOOT,
    I18N_OTA_BACK,
    I18N_ABOUT_TITLE,
    I18N_ABOUT_NAME,
    I18N_ABOUT_VER,
    I18N_ABOUT_BUILD,
    I18N_ABOUT_CHIP,
    I18N_ABOUT_FLASH,
    I18N_ABOUT_PSRAM,
    I18N_ABOUT_MAC,
    I18N_ABOUT_IDF,
    I18N_ABOUT_REPO,
    I18N_ABOUT_SYSINFO,
    I18N_ABOUT_DIAG,
    I18N_DIAG_TITLE,
    I18N_DIAG_HISTORY,
    I18N_DIAG_LOGS,
    I18N_DIAG_HINT,
    I18N_DIAG_NONE,
    I18N_CONFIRM_TITLE,
    I18N_CONFIRM_DISCARD,
    I18N_CONFIRM_CANCEL,
    I18N_VOICE_TITLE,
    I18N_VOICE_API,
    I18N_VOICE_KEY_SET,
    I18N_VOICE_KEY_EMPTY,
    I18N_VOICE_AP_HINT,
    I18N_VOICE_CHAN,        /* D272 识别通道标签 */
    I18N_VOICE_XZ,          /* 通道值：小智 */
    I18N_VOICE_BAIDU,       /* 通道值：百度 */
    I18N_SET_FONT,
    I18N_FONT_TITLE,
    I18N_FONT_FAMILY,
    I18N_FONT_SIZE,
    I18N_FONT_FZX,
    I18N_FONT_HEI_HM,
    I18N_FONT_ZHSONG,
    I18N_FONT_CUHEISONG,
    I18N_FONT_LIUSONG,
    I18N_SET_EXPERIMENT,
    I18N_EXP_TITLE,
    I18N_EXP_REFRESH,
    I18N_EXP_POLARIZE,
    I18N_REFRESH_DEFAULT,
    I18N_REFRESH_FAST,
    I18N_FAST_WARN,
    I18N_WASH_RUNNING,
    I18N_WASH_DONE,
    I18N_EXP_ENABLE,
    I18N_WASH_HINT,     /* 下屏"建议平衡"提醒 */
    I18N_FAST_DEBT,     /* 实验页"快刷欠账"行标签 */
    I18N_WASH_LOW_BATT, /* 洗屏前电量不足 90% */
    /* ── 应用层（模块0：入口骨架）────────────────────────────────────────── */
    I18N_HOME_APPS,     /* 主页图标标签：应用 */
    I18N_SET_APPS,      /* 设置项：应用（显示/隐藏开关） */
    I18N_APPS_TITLE,    /* 应用页标题 */
    I18N_APP_DICT,      /* 应用条目：词典 */
    I18N_APP_TODO,      /* 应用条目：待办 */
    I18N_APP_TAROT,     /* 应用条目：塔罗 */
    I18N_APP_BOOK,      /* 应用条目：书架 */
    I18N_APP_SOON,      /* 应用未上线的占位提示 */

    /* ── 塔罗页 ───────────────────────────────────────────────────────── */
    I18N_TAROT_PAST,      /* 牌位：过去 */
    I18N_TAROT_NOW,       /* 牌位：现在 */
    I18N_TAROT_FUTURE,    /* 牌位：未来 */
    I18N_TAROT_UPRIGHT,   /* 正位 */
    I18N_TAROT_REVERSED,  /* 逆位 */
    I18N_TAROT_DRAW_HINT, /* 抽牌页底部提示 */
    I18N_TAROT_TO_READ,   /* 三张翻完后的提示：回车解牌 */
    I18N_TAROT_READ_HINT, /* 解牌页底部提示 */

    /* ── 设置二级：其他（实验功能 / 应用 / 排版偏移）───────────────────── */
    I18N_SET_MORE,        /* 设置项：其他 */
    I18N_MORE_TITLE,      /* [其他] 页标题 */
    I18N_SET_SHIFT,       /* 设置项：排版偏移 */
    I18N_SHIFT_TITLE,     /* [排版偏移] 页标题 */
    I18N_SHIFT_HINT,      /* 排版偏移页底部操作提示 */

    /* ── 塔罗 AI 解读页（#416）──────────────────────────────────────────── */
    I18N_TAROT_AI_TITLE,  /* 解读页标题 */
    I18N_TAROT_AI_WAIT,   /* 解牌中 */
    I18N_TAROT_AI_FAIL,   /* 解牌失败，回车重试 */
    I18N_TAROT_AI_NOKEY,  /* 还没填模型 key */
    I18N_TAROT_AI_HINT,   /* 解读页底部提示：回车翻页 ESC 返回 */

    /* ── 设置：WiFi 页里的密钥配置入口（#416）──────────────────────────── */
    I18N_SET_KEYS,        /* WiFi 页末项：密钥配置 */
    I18N_KEYS_TITLE,      /* [密钥配置] 页标题 */
    I18N_KEYS_LLM,        /* 大模型 */
    I18N_KEYS_WX,         /* 和风天气 */
    I18N_KEYS_ASR,        /* 语音识别 */
    I18N_KEYS_ON,         /* 已填 */
    I18N_KEYS_OFF,        /* 未填 */
    I18N_KEYS_HINT,       /* 底部提示：手机连热点后填 */

    /* ── 天气应用（#419）────────────────────────────────────────────────── */
    I18N_APP_WEATHER,     /* 应用条目：天气 */
    I18N_WX_TITLE,        /* [天气] 页标题 */
    I18N_WX_LOADING,      /* 正在获取天气 */
    I18N_WX_FAIL,         /* 获取失败，回车重试 */
    I18N_WX_HUMI,         /* 湿度 */
    I18N_WX_WIND,         /* 风 */
    I18N_WX_SUNRISE,      /* 日出 */
    I18N_WX_SUNSET,       /* 日落 */
    I18N_WX_HI,           /* 最高 */
    I18N_WX_LO,           /* 最低 */
    I18N_WX_UPDATED,      /* 更新 */
    I18N_WX_TODAY,        /* 今天 */
    I18N_WX_TOMORROW,     /* 明天 */
    I18N_WX_AFTER,        /* 后天 */
    I18N_WX_HINT,         /* 回车刷新  ESC返回 */
    I18N_WX_DEG,          /* 温度单位：中文用「度」，英文用 deg（字库无 U+00B0） */

    /* ── 下屏屏保（#421）────────────────────────────────────────────────── */
    I18N_SET_SSAVER,      /* 设置项：下屏屏保 */
    I18N_SSAVER_TITLE,    /* [下屏屏保] 页标题 */
    I18N_SSAVER_OFF,      /* 关闭（下屏回恐龙跑酷） */
    I18N_SSAVER_HINT,     /* 底部提示：上下选，下屏实时演示 */

    /* ── 待办（#425）──────────────────────────────────────────────────── */
    I18N_TODO_HINT,       /* 底部操作提示 */
    I18N_TODO_ASK_DONE,   /* 弹窗：是否完成 */
    I18N_TODO_ASK_DEL,    /* 弹窗：是否删除 */
    I18N_TODO_DONE,       /* 按钮：完成 */
    I18N_TODO_DEL,        /* 按钮：删除 */
    I18N_TODO_CANCEL,     /* 按钮：取消 */
    I18N_TODO_ALERT,      /* 到点提醒：有待办，请去待办查看 */
    I18N_TODO_LISTEN,     /* 录音中 */
    I18N_TODO_PARSING,    /* 解析中 */
    I18N_TODO_EMPTY,      /* 空列表提示 */
    I18N_TODO_LOCK,       /* 锁屏页标题 */
    I18N_TODO_PAGE,       /* 页码里的「页」 */
    I18N_TODO_ADD,        /* D275：顶部「录入待办」按钮 */

    /* ── 词典（#426）──────────────────────────────────────────────────── */
    I18N_DICT_EN2CN,      /* 方向：英中 */
    I18N_DICT_CN2EN,      /* 方向：中英 */
    I18N_DICT_PROMPT,     /* 查询框占位：输入单词 / 拼音 */
    I18N_DICT_NOHIT,      /* 无匹配 */
    I18N_DICT_LIST_HINT,  /* 列表页操作提示 */
    I18N_DICT_ENTRY_HINT, /* 词条页操作提示 */

    /* ── 待办翻页 / 屏保（D216）──────────────────────────────────────── */
    I18N_TODO_NEXT,       /* 待办第 4 条下方：下一页按钮 */
    I18N_FX_TITLE,        /* 屏保设置项标题 */
    I18N_SET_KEYSWAP,     /* 其他设置：反转实体按键 */
    I18N_TODO_PREV,       /* 待办左下角：上一页 */

    /* ── 屏保内容（D241）────────────────────────────────────────────────── */
    I18N_SET_LOCKMODE,    /* 其他设置：屏保内容 */
    I18N_LOCK_DEFAULT,    /* 屏保内容：默认（logo） */
    I18N_LOCK_WALLPAPER,  /* 锁屏内容：壁纸（SD 卡 /wallpapers） */
    I18N_WP_NONE,         /* 锁屏内容：壁纸行未扫到文件 */
    I18N_LOCK_ALL,        /* 屏保内容：信息综合（天气 + 待办） */
    I18N_LOCK_TODO_ONLY,  /* 屏保内容：只待办 */
    I18N_LOCK_WX_ONLY,    /* 屏保内容：只天气 */
    I18N_LOCKMODE_TITLE,  /* 屏保内容页标题 */

    /* ── USB 文件传输（D336）────────────────────────────────────────────── */
    I18N_SET_USB,         /* 设置根目录：USB 文件传输 */
    I18N_USB_TITLE,       /* USB 页标题 */
    I18N_USB_STARTING,    /* 正在把 TF 卡挂给电脑 */
    I18N_USB_READY,       /* 已连接：电脑上出现 U 盘 */
    I18N_USB_TIP,         /* 提示：先在电脑上安全弹出 */
    I18N_USB_CLOSE,       /* 屏上按钮：关闭 */
    I18N_USB_CLOSING,     /* 正在断开 */
    I18N_USB_FAILED,      /* 连接失败 */
    I18N_USB_NOCARD,      /* 未检测到 TF 卡 */
    I18N_USB_HOLD,        /* 电脑仍占用，需先安全弹出 */

    /* ── D338 设置分组（一级只放 6 组，条目下沉一级）───────────────────── */
    I18N_SET_CONN,        /* 组：连接 */
    I18N_SET_INPUT,       /* 组：输入 */
    I18N_SET_SCREEN,      /* 组：屏幕 */
    I18N_SET_VOICEKEY,    /* 组：语音与密钥 */
    I18N_SET_APPCFG,      /* 组：应用 */
    I18N_SET_SYS,         /* 组：系统 */
    I18N_SET_ENG,         /* 系统内：工程模式（连按三次进入） */
    I18N_SET_IDLE,        /* D361 系统内：待机时长 */
    I18N_IDLE_NEVER,      /* D361 待机时长值：永不 */
    I18N_MIN_UNIT,        /* D361 时长单位：分钟 */
    I18N_ENG_GATE,        /* 系统页提示：连按确认键 3 次进入 */
    I18N_ENG_WARN,        /* 工程模式页警示：仅出厂校准使用 */
    I18N_KEYS_ENTER_AP,   /* 密钥页提示：回车开热点，用浏览器填 */

    /* ── 书架（D343）──────────────────────────────────────────────────── */
    I18N_BOOK_EMPTY,      /* 空态：books 目录里没有 txt */
    I18N_BOOK_LIST_HINT,  /* 列表页：回车阅读 ESC返回 */
    I18N_BOOK_READ_HINT,  /* 阅读页：左右翻页 退格回列表 */
    I18N_BOOK_RECENT,     /* 书架标签：正在阅读 */
    I18N_BOOK_SHELF,      /* 书架标签：书架 */
    I18N_BOOK_TOC,        /* 阅读页目录菜单标题 */
    I18N_BOOK_NO_TOC,     /* 本书没有可用目录 */
    I18N_BOOK_NO_RECENT,  /* 还没有阅读记录 */
    I18N_BOOK_SEARCH,     /* 搜索态标题 */
    I18N_BOOK_BM,         /* D353 目录页：书签行前缀 */
    I18N_BOOK_BM_ON,      /* D353 已加书签 */
    I18N_BOOK_BM_OFF,     /* D353 已取消书签 */
    I18N_SORT_NAME,       /* D355 排序：名称 */
    I18N_SORT_SIZE,       /* D355 排序：大小 */
    I18N_SORT_RECENT,     /* D355 排序：最近 */
    I18N_TAROT_HIST,      /* D356 塔罗历史标题 */
    I18N_TAROT_NO_HIST,   /* D356 还没有历史记录 */
    I18N_DICT_RECENT,     /* D357 词典：最近查过 */
    I18N_DEL_AGAIN,       /* D363 书架：再按一次删除 */
    I18N_APP_GAME,        /* D383 应用条目：游戏 */
    I18N_APP_WIP,         /* D385 应用建设中提示 */

    /* ── D441 调试模式（工程模式页新增一行）───────────────────────────── */
    I18N_SET_DBG,         /* 设置项：调试模式 */

    /* ── D483 游戏二级页：王座 / 巨洞 ─────────────────────────────────── */
    I18N_GAME_THRONE,     /* 墨铁王朝（原应用页「王座」改名进二级页） */
    I18N_GAME_CAVE,       /* 巨洞冒险 */
    I18N_GAME_YAHTZEE,   /* 快艇骰子（D506 游戏二级页第三格） */
    I18N_GAME_MINESWEEPER, /* 扫雷（D508 游戏二级页第四格） */
    I18N_GAME_NONO,        /* 数织（D510 游戏二级页第五格） */

    /* ── D565 输入习惯（设置 → 输入 → 输入习惯）──────────────────────── */
    I18N_SET_INPUTADV,     /* 设置项：输入习惯（输入页第 6 行） */
    I18N_IW_SYMPICK,       /* 符号选重 */
    I18N_IW_PUNCT,         /* 标点先上屏 */
    I18N_IW_LETTERSEL,     /* D586 字母选字 */

    I18N_KEY_COUNT,
} i18n_key_t;

/** 设置当前语言（同步内部静态状态）。 */
void i18n_set(lang_t lang);

/** 当前语言。 */
lang_t i18n_get(void);

/** 取某键当前语言的文案（UTF-8）。 */
const char *i18n_str(i18n_key_t key);
