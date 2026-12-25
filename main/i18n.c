#include "i18n.h"

static lang_t s_lang = LANG_ZH;

/* 顺序与 i18n_key_t 一一对应；中文文案为 UTF-8。 */
static const char *const s_table[2][I18N_KEY_COUNT] = {
    /* ── 中文 ── */
    {
        "写作",          /* HOME_WRITE    */
        "文库",          /* HOME_LIBRARY  */
        "导出",          /* HOME_EXPORT   */
        "设置",          /* HOME_SETTINGS */
        "保存",          /* SAVE          */
        "退出",          /* EXIT          */
        "[文库]",        /* LIB_TITLE     */
        "无文稿",        /* NO_ITEMS      */
        "文稿",          /* DOC           */
        "[导出]",        /* EXPORT_TITLE  */
        "二维码:文本/WiFi", /* QR_LINE   */
        "TXT(SD):不可用",   /* TXT_LINE  */
        "[设置]",        /* SETTINGS_TITLE */
        "WiFi",          /* SET_WIFI      */
        "蓝牙",          /* SET_BT        */
        "启动页",        /* SET_BOOT      */
        "语言",          /* SET_LANG      */
        "中文",          /* LANG_ZH_NAME  */
        "English",       /* LANG_EN_NAME  */
        "开",            /* ON            */
        "关",            /* OFF           */
        "写作",          /* BOOT_WRITE    */
        "主页",          /* BOOT_HOME     */
        "已保存",        /* SAVED         */
        "可用",          /* AVAILABLE     */
        "扫描",          /* SCAN          */
        "无匹配",        /* NO_MATCH      */
        "WiFi",          /* NET_WIFI_TITLE */
        "蓝牙",          /* NET_BT_TITLE  */
        "Net",           /* NET_WIFI_PREFIX */
        "Dev",           /* NET_BT_PREFIX */
        "扫描中…",       /* BT_SCANNING   */
        "连接中…",       /* BT_CONNECTING */
        "已连接",        /* BT_CONNECTED  */
        "未发现设备",    /* BT_NO_DEV     */
        "键",            /* BT_KB_TAG     */
        "未连接",        /* BT_OFFLINE    */
        "无已保存设备",  /* BT_NO_SAVED   */
        "删除?回车确认", /* BT_DEL_CONFIRM */
        "打开",          /* MENU_OPEN      */
        "导出",          /* MENU_EXPORT    */
        "删除",          /* MENU_DELETE    */
        "删除?回车确认", /* LIB_DEL_CONFIRM */
        "二维码",        /* EXPORT_QR      */
        "WiFi",          /* EXPORT_WIFI    */
        "扫码导出",      /* QR_TITLE       */
        "WiFi 导出",     /* WIFI_EXPORT_TITLE */
        "左码连热点·右码打开", /* WIFI_HINT */
        "新建",          /* MENU_NEW       */
        "未配置",        /* WIFI_NOT_CONFIG */
        "连接失败",      /* WIFI_FAILED    */
        "密码",          /* WIFI_PASSWORD  */
        "退格:全部",     /* LIB_FILTER_HINT */
        "列表",          /* LIB_MODE_LIST   */
        "日历",          /* LIB_MODE_CAL    */
        "文档已保存",    /* SAVED_HINT      */
        "个人词库",      /* SET_USER_WORDS  */
        "语音输入",      /* SET_VOICE       */
        "拼音模糊音",    /* SET_FUZZY       */
        "录音中…",       /* VOICE_REC       */
        "识别中…",       /* VOICE_RECOG     */
        "[个人词库]",    /* UW_TITLE        */
        "无自造词",      /* UW_EMPTY        */
        "关于",          /* SET_ABOUT       */
        "在线升级",      /* SET_OTA         */
        "[在线升级]",    /* OTA_TITLE       */
        "当前版本",      /* OTA_CURRENT     */
        "最新版本",      /* OTA_LATEST      */
        "检查更新",      /* OTA_CHECK       */
        "已是最新版本",  /* OTA_UPTODATE    */
        "有更新，下次重启生效", /* OTA_HAS_UPDATE */
        "检查失败，请连接热点后重试", /* OTA_FAIL */
        "立即重启",      /* OTA_REBOOT     */
        "返回",          /* OTA_BACK       */
        "[关于]",        /* ABOUT_TITLE     */
        "设备名",        /* ABOUT_NAME      */
        "版本",          /* ABOUT_VER       */
        "编译",          /* ABOUT_BUILD     */
        "芯片",          /* ABOUT_CHIP      */
        "Flash",         /* ABOUT_FLASH     */
        "内存",          /* ABOUT_PSRAM     */
        "MAC",           /* ABOUT_MAC       */
        "系统",          /* ABOUT_IDF       */
        "来源",          /* ABOUT_REPO      */
        "系统信息",      /* ABOUT_SYSINFO   */
        "日志诊断",      /* ABOUT_DIAG      */
        "[诊断]",        /* DIAG_TITLE      */
        "重启记录",      /* DIAG_HISTORY    */
        "运行日志",      /* DIAG_LOGS       */
        "连热点浏览器访问 /diag 导出", /* DIAG_HINT */
        "无记录",        /* DIAG_NONE       */
        "保存修改？",    /* CONFIRM_TITLE   */
        "不保存",        /* CONFIRM_DISCARD */
        "取消",          /* CONFIRM_CANCEL  */
        "语音输入",      /* VOICE_TITLE     */
        "API 凭证",      /* VOICE_API       */
        "已填写",        /* VOICE_KEY_SET   */
        "未填写",        /* VOICE_KEY_EMPTY */
        "左码连热点·右码设置", /* VOICE_AP_HINT */
        "识别通道",      /* VOICE_CHAN     */
        "小智",          /* VOICE_XZ       */
        "百度",          /* VOICE_BAIDU    */
        "字体字号",      /* SET_FONT       */
        "[字体字号]",    /* FONT_TITLE     */
        "字体",          /* FONT_FAMILY    */
        "字号",          /* FONT_SIZE      */
        "思源",          /* FONT_FZX       */
        "鸿蒙黑",        /* FONT_HEI_HM    */
        "粗柳坊新",      /* FONT_ZHSONG    */
        "缝合像素",      /* FONT_CUHEISONG */
        "柳宋",          /* FONT_LIUSONG   */
        "实验功能",      /* SET_EXPERIMENT */
        "实验功能",      /* EXP_TITLE      */
        "刷新策略",      /* EXP_REFRESH    */
        "极化平衡",      /* EXP_POLARIZE   */
        "默认",          /* REFRESH_DEFAULT*/
        "快刷 109",      /* REFRESH_FAST   */
        "长期使用会有残影，建议定期做极化平衡",
        "极化平衡中 Esc停",
        "极化平衡完成",
        "开启",          /* EXP_ENABLE     */
        "建议平衡",      /* WASH_HINT      */
        "快刷欠债",      /* FAST_DEBT      */
        "电量不足90% 不能平衡",   /* WASH_LOW_BATT  */
        "应用",          /* HOME_APPS      */
        "应用开关",      /* SET_APPS       */
        "[应用]",        /* APPS_TITLE     */
        "词典",          /* APP_DICT       */
        "待办",          /* APP_TODO       */
        "塔罗",          /* APP_TAROT      */
        "书架",          /* APP_BOOK       */
        "待开放",        /* APP_SOON       */
        "过去",          /* TAROT_PAST     */
        "现在",          /* TAROT_NOW      */
        "未来",          /* TAROT_FUTURE   */
        "正位",          /* TAROT_UPRIGHT  */
        "逆位",          /* TAROT_REVERSED */
        "回车翻牌",      /* TAROT_DRAW_HINT */
        "空格进入解读",  /* TAROT_TO_READ   */
        "空格看解读  ESC返回", /* TAROT_READ_HINT */
        "其他",          /* SET_MORE       */
        "[其他]",        /* MORE_TITLE     */
        "排版偏移",      /* SET_SHIFT      */
        "[排版偏移]",    /* SHIFT_TITLE    */
        "← → 调整  回车归零", /* SHIFT_HINT */
        "解读",          /* TAROT_AI_TITLE */
        "解牌中…",       /* TAROT_AI_WAIT  */
        "解牌失败  回车重试", /* TAROT_AI_FAIL */
        "还没填模型 key", /* TAROT_AI_NOKEY */
        "空格翻页  方向键回看  ESC返回", /* TAROT_AI_HINT */
        "密钥配置",      /* SET_KEYS      */
        "[密钥配置]",    /* KEYS_TITLE    */
        "大模型",        /* KEYS_LLM      */
        "和风天气",      /* KEYS_WX       */
        "语音识别",      /* KEYS_ASR      */
        "已填",          /* KEYS_ON       */
        "未填",          /* KEYS_OFF      */
        "手机连设备热点后开 192.168.4.1/setup", /* KEYS_HINT */
        "天气",          /* APP_WEATHER    */
        "[天气]",        /* WX_TITLE       */
        "正在获取天气…", /* WX_LOADING     */
        "获取失败  回车重试", /* WX_FAIL   */
        "湿度",          /* WX_HUMI        */
        "风",            /* WX_WIND        */
        "日出",          /* WX_SUNRISE     */
        "日落",          /* WX_SUNSET      */
        "最高",          /* WX_HI          */
        "最低",          /* WX_LO          */
        "更新",          /* WX_UPDATED     */
        "今天",          /* WX_TODAY       */
        "明天",          /* WX_TOMORROW    */
        "后天",          /* WX_AFTER       */
        "回车刷新  ESC返回", /* WX_HINT    */
        "度",            /* WX_DEG         */
        "下屏屏保",      /* SET_SSAVER     */
        "[下屏屏保]",    /* SSAVER_TITLE   */
        "关闭",          /* SSAVER_OFF     */
        "上下选择 下屏实时演示", /* SSAVER_HINT */
        "1-4 选条  空格确认  长按空格语音", /* TODO_HINT */
        "是否完成？",     /* TODO_ASK_DONE */
        "是否删除？",     /* TODO_ASK_DEL */
        "完成",          /* TODO_DONE */
        "删除",          /* TODO_DEL */
        "取消",          /* TODO_CANCEL */
        "有待办，请去待办查看", /* TODO_ALERT */
        "正在听…",        /* TODO_LISTEN */
        "正在安排…",      /* TODO_PARSING */
        "暂无待办，长按空格说一件", /* TODO_EMPTY */
        "待办",          /* TODO_LOCK */
        "页",            /* TODO_PAGE */
        "录入待办",      /* TODO_ADD */
        "英中",          /* DICT_EN2CN */
        "中英",          /* DICT_CN2EN */
        "输入单词或拼音", /* DICT_PROMPT */
        "无匹配词条",    /* DICT_NOHIT */
        "上/下 选  回车  看词条", /* DICT_LIST_HINT */
        "上/下 翻页",             /* DICT_ENTRY_HINT */
        "下一页",        /* TODO_NEXT */
        "下屏屏保",      /* FX_TITLE */
        "反转实体按键",  /* SET_KEYSWAP */
        "上一页",        /* TODO_PREV */
        "锁屏内容",      /* SET_LOCKMODE */
        "默认（logo）",  /* LOCK_DEFAULT */
        "壁纸",          /* LOCK_WALLPAPER */
        "无壁纸",        /* WP_NONE */
        "信息综合",      /* LOCK_ALL */
        "只待办",        /* LOCK_TODO_ONLY */
        "只天气",        /* LOCK_WX_ONLY */
        "[锁屏内容]",    /* LOCKMODE_TITLE */

        /* ── USB 文件传输（D336）── */
        "USB文件传输",   /* SET_USB */
        "[USB 文件传输]", /* USB_TITLE */
        "正在连接电脑…", /* USB_STARTING */
        "已连接：电脑上出现 U 盘", /* USB_READY */
        "先 在 电 脑 上 安 全 弹 出", /* USB_TIP */
        "关闭",          /* USB_CLOSE */
        "正在断开…",     /* USB_CLOSING */
        "连接失败",      /* USB_FAILED */
        "未检测到 TF 卡", /* USB_NOCARD */
        "电脑仍占用，请先安全弹出", /* USB_HOLD */

        /* ── D338 设置分组 ── */
        "连接",          /* SET_CONN */
        "输入",          /* SET_INPUT */
        "屏幕",          /* SET_SCREEN */
        "密钥",          /* SET_VOICEKEY */
        "应用",          /* SET_APPCFG */
        "系统",          /* SET_SYS */
        "工程模式",      /* SET_ENG */
        "待机",          /* SET_IDLE */
        "永不",          /* IDLE_NEVER */
        "分钟",          /* MIN_UNIT */
        "回车连按 3 次进入", /* ENG_GATE */
        "仅出厂校准使用，误改可能显示异常", /* ENG_WARN */
        "扫码连热点，扫右码填写", /* KEYS_ENTER_AP */
        "把 txt 放进 SD 卡的 books 目录", /* BOOK_EMPTY */
        "回车阅读　ESC 返回",   /* BOOK_LIST_HINT */
        "左右翻页　退格回列表", /* BOOK_READ_HINT */
        "正在阅读",      /* BOOK_RECENT */
        "全部书籍",      /* BOOK_SHELF（D368：原「书架」） */
        "目录",          /* BOOK_TOC */
        "本书没有目录",  /* BOOK_NO_TOC */
        "还没有阅读记录", /* BOOK_NO_RECENT */
        "拼音检索",      /* BOOK_SEARCH */
        "书签",          /* BOOK_BM */
        "已加书签",      /* BOOK_BM_ON */
        "已取消书签",    /* BOOK_BM_OFF */
        "名称",          /* SORT_NAME */
        "大小",          /* SORT_SIZE */
        "最近",          /* SORT_RECENT */
        "记录",          /* TAROT_HIST */
        "还没有记录",    /* TAROT_NO_HIST */
        "最近查过",      /* DICT_RECENT */
        "再按一次删除",  /* DEL_AGAIN */
        "游戏",          /* APP_GAME */
        "建设中",        /* APP_WIP */
        "调试模式",      /* SET_DBG */
        "王座",          /* GAME_THRONE */
        "巨洞",          /* GAME_CAVE */
    "快艇",          /* GAME_YAHTZEE */
    "扫雷",          /* GAME_MINESWEEPER */
    "数织",          /* GAME_NONO */
    "输入习惯",      /* SET_INPUTADV */
    "符号选重",      /* IW_SYMPICK */
    "标点先上屏",    /* IW_PUNCT */
    "字母选字",      /* IW_LETTERSEL */
    },
    /* ── English ── */
    {
        "Write",         /* HOME_WRITE    */
        "Library",       /* HOME_LIBRARY  */
        "Export",       /* HOME_EXPORT   */
        "Settings",      /* HOME_SETTINGS */
        "Save",          /* SAVE          */
        "Exit",          /* EXIT          */
        "[Library]",     /* LIB_TITLE     */
        "(no items)",    /* NO_ITEMS      */
        "Doc",           /* DOC           */
        "[Export]",      /* EXPORT_TITLE  */
        "QR: Text / WiFi",  /* QR_LINE   */
        "TXT (SD): n/a",    /* TXT_LINE  */
        "[Settings]",    /* SETTINGS_TITLE */
        "WiFi",          /* SET_WIFI      */
        "Bluetooth",     /* SET_BT        */
        "Boot",          /* SET_BOOT      */
        "Language",      /* SET_LANG      */
        "Chinese",       /* LANG_ZH_NAME  */
        "English",       /* LANG_EN_NAME  */
        "ON",            /* ON            */
        "OFF",           /* OFF           */
        "Write",         /* BOOT_WRITE    */
        "Home",          /* BOOT_HOME     */
        "Saved",         /* SAVED         */
        "Available",     /* AVAILABLE     */
        "Scan",          /* SCAN          */
        "(no match)",    /* NO_MATCH      */
        "WiFi",          /* NET_WIFI_TITLE */
        "Bluetooth",     /* NET_BT_TITLE  */
        "Net",           /* NET_WIFI_PREFIX */
        "Dev",           /* NET_BT_PREFIX */
        "Scanning…",     /* BT_SCANNING   */
        "Connecting…",  /* BT_CONNECTING */
        "Connected",     /* BT_CONNECTED  */
        "No device",     /* BT_NO_DEV     */
        "KB",            /* BT_KB_TAG     */
        "Not connected", /* BT_OFFLINE    */
        "No saved device", /* BT_NO_SAVED */
        "Delete? Enter", /* BT_DEL_CONFIRM */
        "Open",          /* MENU_OPEN      */
        "Export",        /* MENU_EXPORT    */
        "Delete",        /* MENU_DELETE    */
        "Delete? Enter", /* LIB_DEL_CONFIRM */
        "QR Code",       /* EXPORT_QR      */
        "WiFi",          /* EXPORT_WIFI    */
        "Scan to export", /* QR_TITLE     */
        "WiFi Export",   /* WIFI_EXPORT_TITLE */
        "Left: join Wi-Fi  Right: open", /* WIFI_HINT */
        "New",           /* MENU_NEW       */
        "Not set up",    /* WIFI_NOT_CONFIG */
        "Connect failed",/* WIFI_FAILED    */
        "Password",      /* WIFI_PASSWORD  */
        "Back: All",     /* LIB_FILTER_HINT */
        "List",          /* LIB_MODE_LIST   */
        "Cal",           /* LIB_MODE_CAL    */
        "Saved",         /* SAVED_HINT      */
        "My Words",      /* SET_USER_WORDS  */
        "Voice",         /* SET_VOICE       */
        "Pinyin fuzzy",  /* SET_FUZZY       */
        "Recording…",    /* VOICE_REC       */
        "Recognizing…",  /* VOICE_RECOG     */
        "[My Words]",    /* UW_TITLE        */
        "(no user words)", /* UW_EMPTY      */
        "About",         /* SET_ABOUT       */
        "Update",        /* SET_OTA         */
        "[Update]",      /* OTA_TITLE       */
        "Current",       /* OTA_CURRENT     */
        "Latest",        /* OTA_LATEST      */
        "Check update",  /* OTA_CHECK       */
        "Already up to date", /* OTA_UPTODATE */
        "Update ready, applies after reboot", /* OTA_HAS_UPDATE */
        "Check failed, reconnect hotspot", /* OTA_FAIL */
        "Reboot now",    /* OTA_REBOOT     */
        "Back",          /* OTA_BACK       */
        "[About]",       /* ABOUT_TITLE     */
        "Device",        /* ABOUT_NAME      */
        "Version",       /* ABOUT_VER       */
        "Built",         /* ABOUT_BUILD     */
        "Chip",          /* ABOUT_CHIP      */
        "Flash",         /* ABOUT_FLASH     */
        "PSRAM",         /* ABOUT_PSRAM     */
        "MAC",           /* ABOUT_MAC       */
        "IDF",           /* ABOUT_IDF       */
        "Source",        /* ABOUT_REPO      */
        "System info",   /* ABOUT_SYSINFO   */
        "Logs",          /* ABOUT_DIAG      */
        "[Diagnostics]", /* DIAG_TITLE      */
        "Restarts",      /* DIAG_HISTORY    */
        "Logs",          /* DIAG_LOGS       */
        "Open /diag via hotspot to export", /* DIAG_HINT */
        "(no records)",  /* DIAG_NONE       */
        "Save changes?", /* CONFIRM_TITLE  */
        "Discard",       /* CONFIRM_DISCARD */
        "Cancel",        /* CONFIRM_CANCEL  */
        "Voice",         /* VOICE_TITLE     */
        "API Key",       /* VOICE_API       */
        "Set",           /* VOICE_KEY_SET   */
        "Not set",       /* VOICE_KEY_EMPTY */
        "Left: join Wi-Fi  Right: setup", /* VOICE_AP_HINT */
        "Channel",       /* VOICE_CHAN     */
        "Xiaozhi",       /* VOICE_XZ       */
        "Baidu",         /* VOICE_BAIDU    */
        "Font & Size",   /* SET_FONT       */
        "[Font & Size]", /* FONT_TITLE     */
        "Font",          /* FONT_FAMILY    */
        "Size",          /* FONT_SIZE      */
        "Source Han",    /* FONT_FZX       */
        "HarmonyOS",     /* FONT_HEI_HM    */
        "CLFN 24x",      /* FONT_ZHSONG    */
        "Fusion 12x",    /* FONT_CUHEISONG */
        "Lyusung",       /* FONT_LIUSONG   */
        "Lab",           /* SET_EXPERIMENT */
        "Lab",           /* EXP_TITLE      */
        "Refresh",       /* EXP_REFRESH    */
        "Polarity",      /* EXP_POLARIZE   */
        "Default",       /* REFRESH_DEFAULT*/
        "Fast 109",      /* REFRESH_FAST   */
        "Long use may leave ghosting; balance now and then",
        "Balancing Esc=stop",
        "Balance done",
        "Enable",        /* EXP_ENABLE     */
        "Balance?",      /* WASH_HINT      */
        "Fast debt",     /* FAST_DEBT      */
        "Need 90% battery",  /* WASH_LOW_BATT  */
        "Apps",          /* HOME_APPS      */
        "App switch",    /* SET_APPS       */
        "[Apps]",        /* APPS_TITLE     */
        "Dict",          /* APP_DICT       */
        "Todo",          /* APP_TODO       */
        "Tarot",         /* APP_TAROT      */
        "Books",         /* APP_BOOK       */
        "Coming soon",   /* APP_SOON       */
        "Past",          /* TAROT_PAST     */
        "Now",           /* TAROT_NOW      */
        "Future",        /* TAROT_FUTURE   */
        "Upright",       /* TAROT_UPRIGHT  */
        "Reversed",      /* TAROT_REVERSED */
        "Enter to reveal",          /* TAROT_DRAW_HINT */
        "Space to read",            /* TAROT_TO_READ   */
        "Space for reading  ESC back", /* TAROT_READ_HINT */
        "More",          /* SET_MORE       */
        "[More]",        /* MORE_TITLE     */
        "Layout Offset", /* SET_SHIFT      */
        "[Layout Offset]", /* SHIFT_TITLE  */
        "<- -> adjust   Enter reset", /* SHIFT_HINT */
        "Reading",       /* TAROT_AI_TITLE */
        "Reading...",    /* TAROT_AI_WAIT  */
        "Failed  Enter retry", /* TAROT_AI_FAIL */
        "No model key",  /* TAROT_AI_NOKEY */
        "Space next  Up/Down scroll  ESC back", /* TAROT_AI_HINT */
        "API Keys",      /* SET_KEYS      */
        "[API Keys]",    /* KEYS_TITLE    */
        "LLM",           /* KEYS_LLM      */
        "QWeather",      /* KEYS_WX       */
        "Speech ASR",    /* KEYS_ASR      */
        "set",           /* KEYS_ON       */
        "empty",         /* KEYS_OFF      */
        "Phone join AP, open 192.168.4.1/setup", /* KEYS_HINT */
        "Weather",       /* APP_WEATHER    */
        "[Weather]",     /* WX_TITLE       */
        "Fetching...",   /* WX_LOADING     */
        "Failed  Enter retry", /* WX_FAIL   */
        "Humidity",      /* WX_HUMI        */
        "Wind",          /* WX_WIND        */
        "Sunrise",       /* WX_SUNRISE     */
        "Sunset",        /* WX_SUNSET      */
        "High",          /* WX_HI          */
        "Low",           /* WX_LO          */
        "Updated",       /* WX_UPDATED     */
        "Today",         /* WX_TODAY       */
        "Tomorrow",      /* WX_TOMORROW    */
        "In 2 days",     /* WX_AFTER       */
        "Enter refresh  ESC back", /* WX_HINT */
        " deg",          /* WX_DEG         */
        "Lower screen saver", /* SET_SSAVER */
        "[Lower Screen]",     /* SSAVER_TITLE */
        "Off",                /* SSAVER_OFF */
        "Up/Down pick, live on lower screen", /* SSAVER_HINT */
        "1-4 pick  Space OK  hold Space to talk", /* TODO_HINT */
        "Mark as done?",   /* TODO_ASK_DONE */
        "Delete this one?",/* TODO_ASK_DEL */
        "Done",           /* TODO_DONE */
        "Delete",         /* TODO_DEL */
        "Cancel",         /* TODO_CANCEL */
        "To-do due, open To-do", /* TODO_ALERT */
        "Listening...",   /* TODO_LISTEN */
        "Scheduling...",  /* TODO_PARSING */
        "No to-dos. Hold Space to add one", /* TODO_EMPTY */
        "To-do",          /* TODO_LOCK */
        "Page",           /* TODO_PAGE */
        "New to-do",      /* TODO_ADD */
        "EN-ZH",          /* DICT_EN2CN */
        "ZH-EN",          /* DICT_CN2EN */
        "Type a word or pinyin", /* DICT_PROMPT */
        "No entry",       /* DICT_NOHIT */
        "Up/Dn pick  Enter  view", /* DICT_LIST_HINT */
        "Up/Dn page",                  /* DICT_ENTRY_HINT */
        "Next",           /* TODO_NEXT */
        "OLED Screen Saver", /* FX_TITLE */
        "Swap Buttons",   /* SET_KEYSWAP */
        "Prev",           /* TODO_PREV */
        "Lock content",  /* SET_LOCKMODE */
        "Logo",           /* LOCK_DEFAULT */
        "Wallpaper",      /* LOCK_WALLPAPER */
        "none",           /* WP_NONE */
        "Weather+To-do",  /* LOCK_ALL */
        "To-do only",     /* LOCK_TODO_ONLY */
        "Weather only",   /* LOCK_WX_ONLY */
        "[Lock content]", /* LOCKMODE_TITLE */

        /* ── USB file transfer (D336) ── */
        "USB Transfer",   /* SET_USB */
        "[USB Transfer]", /* USB_TITLE */
        "Connecting to PC…", /* USB_STARTING */
        "Connected: drive on PC", /* USB_READY */
        "Eject safely on PC first", /* USB_TIP */
        "Close",          /* USB_CLOSE */
        "Disconnecting…", /* USB_CLOSING */
        "Connect failed", /* USB_FAILED */
        "No TF card",     /* USB_NOCARD */
        "In use on PC, eject first", /* USB_HOLD */

        /* ── D338 setting groups ── */
        "Links",          /* SET_CONN */
        "Input",          /* SET_INPUT */
        "Display",        /* SET_SCREEN */
        "Keys",          /* SET_VOICEKEY */
        "Apps",           /* SET_APPCFG */
        "System",         /* SET_SYS */
        "Engineering",    /* SET_ENG */
        "Sleep",          /* SET_IDLE */
        "Never",          /* IDLE_NEVER */
        "min",            /* MIN_UNIT */
        "Press Enter 3x", /* ENG_GATE */
        "Factory calibration only, may break display", /* ENG_WARN */
        "Join AP by QR, then scan right", /* KEYS_ENTER_AP */
        "Put .txt into SD /books", /* BOOK_EMPTY */
        "Enter: read  ESC: back",  /* BOOK_LIST_HINT */
        "Left/Right: page  Bksp: list", /* BOOK_READ_HINT */
        "Reading",       /* BOOK_RECENT */
        "All books",     /* BOOK_SHELF */
        "Contents",      /* BOOK_TOC */
        "No contents",   /* BOOK_NO_TOC */
        "No reading history", /* BOOK_NO_RECENT */
        "Search by pinyin", /* BOOK_SEARCH */
        "Marks",            /* BOOK_BM */
        "Bookmark added",   /* BOOK_BM_ON */
        "Bookmark removed", /* BOOK_BM_OFF */
        "Name",             /* SORT_NAME */
        "Size",             /* SORT_SIZE */
        "Recent",           /* SORT_RECENT */
        "History",          /* TAROT_HIST */
        "No records yet",   /* TAROT_NO_HIST */
        "Recent",           /* DICT_RECENT */
        "Press Delete again", /* DEL_AGAIN */
        "Games",            /* APP_GAME */
        "Under construction", /* APP_WIP */
        "Debug mode",        /* SET_DBG */
        "Throne",           /* GAME_THRONE */
        "Cavern",           /* GAME_CAVE */
    "Yahtzee",        /* GAME_YAHTZEE */
    "Mines",          /* GAME_MINESWEEPER */
    "Nonogram",       /* GAME_NONO */
    "Typing habits",  /* SET_INPUTADV */
    "Sym pick",       /* IW_SYMPICK */
    "Punct commit",   /* IW_PUNCT */
    "Letter pick",    /* IW_LETTERSEL */
    },
};

void i18n_set(lang_t lang)
{
    s_lang = (lang == LANG_EN) ? LANG_EN : LANG_ZH;
}

lang_t i18n_get(void)
{
    return s_lang;
}

const char *i18n_str(i18n_key_t key)
{
    if (key < 0 || key >= I18N_KEY_COUNT) return "";
    return s_table[s_lang][key];
}
