/* 一次性探针（不进测试套件）：量化「合法音节堵住更长音节」的规模。
 *
 * 现象：shan 是合法音节，打 shan 只出山/闪/衫；上(shang)、善(shang?)、商(shang) 都在更长的
 * 音节 shang 下，必须补 g 才出现。
 *
 * 本探针回答两个问题：
 *   1. 有多少短音节被更长音节「挡住」了本该进前 8 的高频字？
 *   2. 典型例子里的 rank 差距有多大？
 *
 * 判据：某字在更长音节下、且它的 rank 好于当前音节第 8 名候选的 rank → 认为它「本该进前排」。
 */
#include <stdio.h>
#include <string.h>
#include <stdbool.h>
#include <stdint.h>

#include "../../main/font_cjk16x24.h"
#include "../../main/poly_pinyin.h"

static bool is_han(uint32_t cp)
{
    return (cp >= 0x4E00 && cp <= 0x9FFF) || (cp >= 0x3400 && cp <= 0x4DBF);
}

/* 音节 pid 的字按 rank 排序，取前 n 个的 rank 阈值（第 n 名的 rank）。 */
static uint16_t nth_rank(int pid, int n)
{
    uint16_t best[64];
    int bn = 0;
    for (int i = 0; i < CJK16_COUNT; i++) {
        if (!is_han(cjk16_cp[i]) || cjk16_pyid[i] != pid) continue;
        uint16_t r = cjk16_rank[i];
        if (bn < n) {
            int k = bn++;
            while (k > 0 && best[k - 1] > r) { best[k] = best[k - 1]; k--; }
            best[k] = r;
        } else if (r < best[n - 1]) {
            int k = n - 1;
            while (k > 0 && best[k - 1] > r) { best[k] = best[k - 1]; k--; }
            best[k] = r;
        }
    }
    return bn >= n ? best[n - 1] : 0xFFFF;
}

/* 更长音节里的字，rank 好于阈值的，取最好的那一个的码位与 rank。 */
static bool best_longer(int pid, uint16_t thresh, uint32_t *cp_out, uint16_t *rk_out, int *pid_out)
{
    size_t len = strlen(cjk16_py[pid]);
    bool found = false;
    uint16_t best = 0xFFFF;
    for (int j = 0; j < CJK16_PY_COUNT; j++) {
        if (j == pid) continue;
        if (strncmp(cjk16_py[j], cjk16_py[pid], len) != 0) continue;
        for (int i = 0; i < CJK16_COUNT; i++) {
            if (!is_han(cjk16_cp[i]) || cjk16_pyid[i] != j) continue;
            if (cjk16_rank[i] < thresh && cjk16_rank[i] < best) {
                best = cjk16_rank[i];
                *cp_out = cjk16_cp[i];
                *rk_out = cjk16_rank[i];
                *pid_out = j;
                found = true;
            }
        }
    }
    return found;
}

static void utf8(uint32_t cp, char *out)
{
    if (cp < 0x800) {
        out[0] = (char)(0xC0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3F));
        out[2] = 0;
    } else {
        out[0] = (char)(0xE0 | (cp >> 12));
        out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[2] = (char)(0x80 | (cp & 0x3F));
        out[3] = 0;
    }
}

int main(void)
{
    int hit_syl = 0, total_syl = 0;
    printf("短音节被更长音节挡住的高频字（阈值 = 本音节第 8 名 rank）\n");
    printf("%-8s %-6s %-6s %s\n", "音节", "第8名rk", "更好字", "字数(rank优于阈值)");

    for (int pid = 0; pid < CJK16_PY_COUNT; pid++) {
        size_t len = strlen(cjk16_py[pid]);
        if (len == 0 || len > 3) continue;         /* 只看短音节（1..3 字母） */
        bool has_longer = false;
        for (int j = 0; j < CJK16_PY_COUNT; j++) {
            if (j != pid && strlen(cjk16_py[j]) > len &&
                strncmp(cjk16_py[j], cjk16_py[pid], len) == 0) { has_longer = true; break; }
        }
        if (!has_longer) continue;
        total_syl++;

        uint16_t thresh = nth_rank(pid, 8);
        int cnt = 0;
        uint32_t bcp = 0; uint16_t brk = 0xFFFF; int bpid = -1;
        for (int j = 0; j < CJK16_PY_COUNT; j++) {
            if (j == pid) continue;
            if (strncmp(cjk16_py[j], cjk16_py[pid], len) != 0) continue;
            for (int i = 0; i < CJK16_COUNT; i++) {
                if (!is_han(cjk16_cp[i]) || cjk16_pyid[i] != j) continue;
                if (cjk16_rank[i] < thresh) {
                    cnt++;
                    if (cjk16_rank[i] < brk) { brk = cjk16_rank[i]; bcp = cjk16_cp[i]; bpid = j; }
                }
            }
        }
        if (cnt > 0) hit_syl++;
        if (cnt > 0 && (len <= 4)) {
            char u8[8] = {0};
            if (bcp) utf8(bcp, u8);
            printf("%-8s %-6u %-8s %d  (最好例: %s 属 %s rk=%u)\n",
                   cjk16_py[pid], thresh, bcp ? u8 : "-", cnt,
                   bcp ? u8 : "-", bpid >= 0 ? cjk16_py[bpid] : "-", brk);
        }
    }

    printf("\n合计：%d 个短音节有更长音节，其中 %d 个存在「本该进前 8 却被挡」的字\n",
           total_syl, hit_syl);
    return 0;
}