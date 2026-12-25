# 第三方组件与数据来源声明

本项目（Retrofolio / typewriter-s3）以 **GNU General Public License v3.0** 发布，全文见 `LICENSE`。

固件、字库、词库中包含或衍生自以下第三方作品。按各自许可要求逐项署名如下。

---

## 一、中文词库数据

### 1. 雾凇拼音 rime-ice — GPL-3.0-only

- 仓库：https://github.com/iDvel/rime-ice
- 采用快照：分支 `main`，commit `927e1cf1d3eeb9bf4be85e3f684dba4dd485b6f6`
- 采用文件：`cn_dicts/base.dict.yaml`、`cn_dicts/ext.dict.yaml`、`cn_dicts/8105.dict.yaml`、
  `cn_dicts/41448.dict.yaml`、`cn_dicts/others.dict.yaml`、`en_dicts/en.dict.yaml`
- 用途：作为中文候选池与拼音来源，生成固件词库。

**本项目对其所做的修改**（GPL-3.0 §5 要求的修改说明）：

1. 重新计算了全部词条的排序权重，不再使用 rime 的原始权重列。现行口径为多语料合分
   （wordfreq 词频 + SUBTLEX-CH 字幕收录 + jieba 收录 + 人工白名单），脚本见 `tools/rank_words.py`。
2. 从 65 万条候选池中筛选出 95000 条进入固件词库（板上 3000 + SD 卡 92000），
   按综合分排序，未入选词条不外发。
3. 按 `DROP_WORDS` 黑名单剔除了不雅、违法犯罪、武器、政治敏感、专名、游戏名等类目。
4. 仅保留 2–4 字纯中文词条，组成字须在字模库范围内。
5. 将词条重新编码为自定义二进制 bundle 格式（`tools/dict_out/dict.bin`），
   该格式为本项目自创，非 rime 原生格式。

上述修改后的词库同样以 GPL-3.0 授权。**重新生成方法见 `README.md` 的「生成词库与字库」一节**，
任何人可用相同脚本与上游快照复现出同一份数据。

rime-ice 自身聚合的上游数据源（随其 GPL-3.0 整体再许可）：
华宇野风系统词库、THUOCL（清华大学开放中文词库）、现代汉语常用词表、腾讯词向量（CC BY 3.0）。

### 2. SUBTLEX-CH — 学术引用

- 来源：Ghent University, Department of Experimental Psychology
  https://www.ugent.be/pp/experimentele-psychologie/en/research/documents/subtlexch
- 用途：**仅在生成期**用于判断某词条是否为真实口语词（字幕收录），以及未登录词的频次折算。
  原始频次数值**未编入固件**、未随固件分发。
- 引用：Cai, Q., & Brysbaert, M. (2010). SUBTLEX-CH: Chinese Word and Character Frequencies
  Based on Film Subtitles. *PLoS ONE*, 5(6), e10729. https://doi.org/10.1371/journal.pone.0010729

SUBTLEX 系列词表由 Marc Brysbaert 等人制作，可免费获取。

### 3. wordfreq — 代码 Apache-2.0 / 数据 CC BY-SA 4.0

- 仓库：https://github.com/rspeer/wordfreq ，本项目使用 3.1.1
- 用途：**仅在生成期**计算词频分值（zipf），作为排序主依据。未编入固件。
- 其数据文件以 CC BY-SA 4.0 再分发，聚合了 Google Books Ngrams、Wikipedia、ParaCrawl、
  Leeds Internet Corpus、OPUS OpenSubtitles 2018（署名 OpenSubtitles）、SUBTLEX 系列等来源。

### 4. jieba 中文分词 — MIT

- 仓库：https://github.com/fxsjy/jieba
- 用途：**仅在生成期**读取其 `dict.txt`（约 34.9 万条）作为词频佐证。

### 5. 万象拼音 rime-wanxiang — CC BY 4.0

- 仓库：https://github.com/amzxyz/rime-wanxiang ，作者 amzxyz
- 采用快照：分支 `wanxiang`，commit `9d644369e4f8757843be3e062630f27230582bfa`
- 用途：**仅作对照备查，未并入候选池**。为完整披露起见一并署名。
- 许可：https://creativecommons.org/licenses/by/4.0/

---

## 二、字体

固件内置点阵字库与 SD 卡字库 bundle 均由以下开源字体栅格化生成，不含任何商业字体。

| 字体 | 许可 | 用途 |
|---|---|---|
| 思源黑体 Source Han Sans Regular | SIL Open Font License 1.1 | 内置 24px 中文点阵（`main/font_cjk16x24.h`）；SD 字库缺字补位 |
| 柳宋（gb24st.bdf） | ISAS 授权 | SD 字库 `f0p24.bin` |
| 粗柳坊新 24x（CLFN c24xcn） | ISAS 授权 / CC BY-SA | SD 字库 `f3p24.bin` |
| 缝合像素 Fusion Pixel 12px（TakWolf） | SIL Open Font License 1.1 | SD 字库 `f4p24.bin` 与全部 ASCII 点阵 |

思源黑体版权归 Adobe / Google 所有，SIL OFL 1.1 全文见
https://scripts.sil.org/OFL 。缝合像素字体仓库：https://github.com/TakWolf/fusion-pixel-font 。

---

## 三、SDK 与运行期组件

| 组件 | 许可 |
|---|---|
| ESP-IDF v5.4.4（Espressif） | Apache License 2.0 |
| NimBLE 蓝牙协议栈（Apache Mynewt） | Apache License 2.0 |
| FatFS（ChaN） | FatFS 自定义许可（允许自由使用与再分发，须保留版权声明） |
| miniz / gz_inflate | MIT |

ESP32-S3 的 Wi-Fi 与蓝牙协议栈由 Espressif 以预编译二进制形式提供
（`libnet80211` / `libpp` / `libbt` 等），版权归 Espressif Systems 所有，
按 Espressif 的公开声明允许随固件自由再分发。这部分**不属于本项目的 GPL 授权范围**，
本项目对其仅作调用。

---

## 四、素材

`assets/` 与 `main/game_cover.c` 中的游戏封面、图标、塔罗牌面等图像素材为本项目自行绘制
或由 AI 生成，未使用第三方有版权素材。

其中塔罗牌背图（源文件 `tools/tarot_back_user2.png`，经 `tools/gen_tarot_assets.py`
转换为 `main/tarot_cards.c` 中的牌面点阵）由 Google Gemini 图像生成后裁切、二值化处理。
AI 生成图像不涉及第三方著作权，随本项目一并按 GPL-3.0 提供。

---

## 五、联系方式

发现署名遗漏或许可问题，请在仓库 Issues 提出，或邮件联系项目维护者。