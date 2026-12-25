#!/usr/bin/env bash
# 纯逻辑 host 回归（固件源码在 PC 上编译跑断言）：
#   test_ime.c    输入法：候选排序/梯队/配额/截断/模糊音/拆字/英文/自造词
#   test_editor.c 编辑器：成对标点/空对退格/选区包裹/跳过重复右符号
# 用法：bash run.sh            （全部用例）
#       IME_LOG=1 bash run.sh  （打开 ime.c 自己的 ESP_LOG 输出）
set -e
cd "$(dirname "$0")"

CC=${CC:-gcc}
mkdir -p .build

CFLAGS="-std=c11 -O1 -g -Wall -Wextra -Wno-unused-parameter -Wno-unused-function -Wno-sign-compare -I shim -I ../../main"

$CC $CFLAGS test_ime.c stub_dict.c stub_hist.c stub_adopt.c stub_settings.c \
    -o .build/ime_host_test
$CC $CFLAGS test_editor.c -o .build/editor_host_test

echo "--- ime ---"
./.build/ime_host_test
echo "--- editor ---"
./.build/editor_host_test