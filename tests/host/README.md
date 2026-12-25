# 输入法 host 单元测试

不用板子、不用 NVS、不用屏幕，在 PC 上直接跑 `main/ime.c` 的纯逻辑断言。
改排序、改配额、改切分之后，一条命令判断有没有把别处改坏。

## 怎么跑

Windows 侧（PowerShell）：

```
powershell -File F:\esp32\typewriter-s3\tests\host\run.ps1
```

或直接进 WSL：

```
wsl -d diskOS-Disco -- bash -lc "cd /mnt/f/esp32/typewriter-s3/tests/host && bash run.sh"
```

想看 ime.c 自己的日志（`refresh_en pre=...` 之类）：`IME_LOG=1 bash run.sh`。

编译器是 WSL(Ubuntu 24.04) 里的 gcc 13.2（`apt-get install gcc` 一次即可）。
宿主 Windows 没装 MSVC/MinGW，所以借 WSL；WSL 能直接读 `/mnt/f`，源码不复制。

## 为什么能测到「真的那份代码」

`test_ime.c` 里 `#include "../main/ime.c"`，把固件那份源文件当单 TU 引入：

- 静态函数（`cand_before` / `collect_cn_source_q` / `collect_initial` / `sort_by_rank` …）直接可见，
  测的是真函数，不是复制出来的替身；
- 外部依赖全部走桩（`stub_*.c` + `shim/esp_log.h`），所以不需要 ESP-IDF、不需要板子；
- 字库 `font_cjk16x24.h`、多音字表 `poly_pinyin.h` 用的是**真数据**（7811 字 / 400 音节），
  所以排序、截断、音节切分的结果与板上一致。

## 文件构成

| 文件 | 作用 |
| --- | --- |
| `test_ime.c` | 用例主体（10 组、60 条断言 + 审计信息） |
| `stub_dict.c` | 词库桩：`host_feed_cn/en` 注入词条，中文/英文均按真契约二分 |
| `stub_hist.c` | 学习表桩：可控 hcnt、自造词、字链；不衰减（衰减在板上模块内） |
| `stub_adopt.c` | 四项候选优化的开关桩：可强制 `recent` / `weak` |
| `stub_settings.c` | 模糊音开关等设置项 |
| `shim/esp_log.h` | `ESP_LOGI/W/E` → printf（默认静音） |
| `run.sh` / `run.ps1` | 编译 + 运行 |

## 覆盖范围

1. `cand_before` 全序：hcnt > recent > bg > weak > 词>字 > rank，以及完全相等时互不优先
2. 静态词收集：同词面去重、前缀段失配即止、词组配额 `IME_WORD_MAX`
3. 跨源配额：Flash 前缀词会不会挤掉 SD 精确词（现状会，见下）
4. 同音字：块内 rank 单调、`IME_CAND_CHAR_SHOW` 截断、高频字是否在列
5. 声母单字母截断审计（F1）：拿「全表按字频前 32」当真值，逐声母比对
6. 模糊音：开关开/关两种情形下 `zongguo` 是否命中 `zhongguo`
7. 拆字会话：`rest` 推进、中间字不入链、退格撤回音节拼回、收尾两字入链
8. 英文预测：精确词优先、学习上提、全大写/首字母大写后缀跟随、纯前缀回显
9. 自造词：全拼/前缀命中、hcnt 高者在前
10. 翻页与高亮回卷

## 两个已知缺陷（XCHECK，随时可查进度）

- **F1 声母单字母截断**（`#401`）：`collect_initial` 的 `hcp[128]` 是按**码位顺序**先塞满再排序，
  高频字只要码位靠后就被丢掉。实测 18 个声母合计漏 **273 个**「前 32 高频字」：

  ```
  s 漏 20：是说时所市死省手…      z 漏 17：这着最走至长正自…
  y 漏 19：有要月由用已约应…      j 漏 19：见较进间经据近既…
  l 漏 22：来里老路连类拉脸…      n 只列出 1 字（"n" 本身是合法音节，走了同音字链路）
  ```

  报告形式是 `KNOWN-BUG`：不影响退出码，但每次跑都会打印，修好后会变成 `KNOWN-FIXED`
  并提示把 `XCHECK` 改成 `CHECK`。

- **跨源配额**（`#402`）：D 版 Flash 与 SD 共用 `IME_WORD_MAX=16` 席，且按「Flash 精确→Flash 前缀→SD 精确→SD 前缀」
  顺序收词。Flash 前缀词一多，SD 的精确词直接进不了候选（测试第 3 组复现）。
  49 版 S 拆成 `collect_cn_exact` / `collect_cn_pre` 后此问题消失，D 版同步时把该断言翻成 `< 0` → `>= 0` 即算通过。

## 加用例的方式

```c
reset_all(&im);                     /* 清词库/学习/字链/候选 */
host_feed_cn(0, "zhongwen", 5, cp, 2);   /* 往 Flash 层加一条词 */
host_feed_sort(0);                       /* 重排成升序（板上是离线生成时就排好） */
set_py(&im, "zhongwen");                 /* 直接置拼音并重建候选 */
CHECK(find_word_slot(&im, 0x4E2D) >= 0, "…");
```

要测整键流程就用 `ime_feed_letter()` 逐键喂；要测选择/撤回用 `ime_pick()` / `ime_backspace_ex()`。