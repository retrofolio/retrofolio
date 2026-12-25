# 第三方词表来源与许可留档（#325）

本目录存放从上游开源输入法词库摘取的**纯文本词条**（生成期离线使用，固件运行期不携带上游原始文件）。
解析器：`../parse_thirdparty_dict.py`；标准化中间文本：`parsed/`。
固件板上库 / SD bundle 由 `../gen_words.py`、`../gen_en_words.py`、`../gen_dict_sd.py` 从合并后词表生成。

> 个人自用阶段：固件未对外分发，copyleft 义务暂不触发；**一旦外发固件或词库数据，必须先完成下文署名与许可清理。**

---

## 一、已采用源

### 1. 雾凇拼音 rime-ice — GPL-3.0-only

- 仓库：https://github.com/iDvel/rime-ice
- 快照分支：`main`，commit `927e1cf1d3eeb9bf4be85e3f684dba4dd485b6f6`（2026-11-11）
- 本地许可全文：`rime-ice/LICENSE`
- 采用文件：
  - 中文候选：`rime-ice/cn_dicts/base.dict.yaml`（基础词库）、`ext.dict.yaml`（扩展词库）
  - 英文候选：`rime-ice/en_dicts/en.dict.yaml`
  - 备查单字/生僻字表：`8105.dict.yaml`、`41448.dict.yaml`、`others.dict.yaml`
- 解析规模（base+ext）：总 882,637 条，纯中文 876,040；其中 2 字 139,337 / 3 字 232,983 / 4 字 323,700。
  英文库 `en.dict.yaml`：21,357 条（英文 21,318）。
- base 内嵌上游数据源（随 rime-ice 聚合分发，再许可义务随 GPL-3.0 整体）：
  华宇野风系统词库、THUOCL（THUNLP 清华开源词库）、现代汉语常用词表、腾讯词向量；
  参考《现代汉语词典》《通用规范汉字字典》《同义词词林》《新华成语大词典》。

**GPL-3.0 义务（外发前必办）**
- 词库数据及其衍生作品须以 GPL-3.0 开源，保留版权与许可声明；
- 固件关于页 / 词库署名页注明：上游名称「雾凇拼音 rime-ice」、仓库链接、快照 commit、许可 GPL-3.0；
- 提供对应词库数据与生成脚本的获取方式。

### 2. 万象拼音 rime-wanxiang (amzxyz) — CC BY 4.0

- 仓库：https://github.com/amzxyz/rime-wanxiang
- 快照分支：`wanxiang`，commit `9d644369e4f8757843be3e062630f27230582bfa`（2026-11-30）
- 本地许可全文：`wanxiang/LICENSE`
- 本轮仅取备查小文件：`wanxiang/dicts/zi.dict.yaml`（单字表 51,052 条，纯中文单字 25,233）、
  `mixed.dict.yaml`（混拼 1,748 条）。对 2..4 字词贡献有限，**未并入候选通道**。

**CC BY 4.0 义务（外发前必办）**
- 署名作者 amzxyz、仓库链接、许可链接（https://creativecommons.org/licenses/by/4.0/ ），注明是否改动；
- 非 copyleft，可闭源衍生，但署名不可省略。

---

## 二、未采用 / 待评估源

| 源 | 许可 | 状态与原因 |
| --- | --- | --- |
| rime-ice `cn_dicts/tencent.dict.yaml`（17.3MB） | 腾讯词向量 CC BY 3.0 衍生 | 本轮未下载；如采用需另署 Tencent AI Lab、CC BY 3.0 |
| 万象 `dicts/jichu.dict.yaml`（51MB 基础库） | CC BY 4.0 | 整仓 codeload 不完整，未取；后续按需单独获取 |
| 万象 `dicts/{diming,mingren,yiren}.dict.yaml` | CC BY 4.0 | 地名/名人/艺人专名库，按现有 POS/黑名单口径剔除，不取 |
| 万象 `dicts/en.dict.yaml`（1.57MB） | CC BY 4.0 | 超 API 单文件限制，待英文扩充时再取 |
| SCOWL 英文分级词表 | LGPL-2.1 / BSD / MIT / Apache 混合 | 待英文名词形容词扩充时评估，需逐文件核对许可 |
| Google 10000 English 词频 | 待核对 | 待英文词频排序时评估取源 |

---

## 三、摘取与过滤口径（并入生成管线前必须复用，不得放宽）

### 中文
- 仅收 **2..4 字纯中文**；组成字在字模库（GB2312 6763）内、常用字 rank ≤ 3000；
- 拼音音节合法、连写 ≤ 15 字符；`ü → v`（rime 内已作 nve/lve）；
- 复用 `gen_words.py` 的 `DROP_WORDS` 黑名单（不雅 / 违法犯罪 / 武器 / 政治敏感 / 专名 / 游戏名）；
  专名（地名 / 人名 / 机构 / 数词 / 语素）按 POS 口径剔除；
- 排序主口径仍走 wordfreq cB 升序 / 现有 jieba freq；**上游 rime 权重仅作辅助信号，不直接上位**；
- 多音字在 rime 中按读音分条多行；去重时保留首读音，存疑读音交 `PY_OVERRIDE` 人工订正；
- 第三方冷词 / 生僻词 / 五字以上词条一律不收。

### 英文
- 小写规范；剔除人名专名（Aaliyah/Aaron/Abby 类）；长度与常用度过滤；
- 现有 T0 核心高频 / T1 常用名词形容词档位口径不变，第三方词只补缺额。

### 安全红线（沿用 #309）
- 内置功能脱离 SD 独立运行；无 SD / 损坏自动降级板上库，候选照出、不空候选、不崩溃；
- 不静默丢词；不压分区 / IRAM 红线；扩容层入 SD bundle，板上只留高频层。

---

## 四、管线接入位置（设计，实际并入待过滤存量与水位评估后拍板）

- `gen_words.py`：新增第三方候选通道，读 `parsed/zh_rimeice.txt`（或直接解析上游 yaml），
  复用 `ok_word` / `to_pinyin` / `DROP_WORDS` / cB 排序，名额受 `--target` 与分区余量约束。
- `gen_en_words.py`：新增第三方英文候选通道，读英文中间文本，按 T0/T1 档位补缺。
- `gen_dict_sd.py`：扩容层候选来自同一合并后词表，bundle 二进制布局不变。

## 五、目录结构与生成期环境

```
thirdparty/
├── README.md                  # 本文件：来源 / 许可 / 义务 / 口径
├── rime-ice/
│   ├── LICENSE                # GPL-3.0 全文
│   ├── cn_dicts/              # base / ext / 8105 / 41448 / others
│   └── en_dicts/en.dict.yaml
├── wanxiang/
│   ├── LICENSE                # CC BY 4.0 全文
│   └── dicts/                 # zi / mixed（备查，未并入）
└── parsed/
    ├── zh_rimeice.txt         # 标准化中文中间文本（词条\t连写拼音\t权重\t来源）
    └── en_rimeice.txt         # 标准化英文中间文本
```

**生成期依赖（不进固件）**：`tools/.deps/` 内为 `pypinyin`、`jieba`（pip --target 安装）；
`wordfreq`/`msgpack` 走历史临时目录（缺失时回退 jieba 词频）。运行示例：

```
# 中文词表 dry-run（PYTHONPATH 指向 .deps）
set PYTHONPATH=tools\.deps
python tools\gen_words.py --target 10000
# 英文词表 dry-run（仅标准库）
python tools\gen_en_words.py
```

第三方原始 yaml 与中间文本均为**生成期离线数据**，不编译进固件、不随固件包分发；
外发前按第一节完成署名与许可清理。
