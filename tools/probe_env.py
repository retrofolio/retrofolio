# -*- coding: utf-8 -*-
import sys, io, importlib
sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding="utf-8")
print("python", sys.version)
for m in ("pypinyin", "jieba", "msgpack"):
    try:
        importlib.import_module(m)
        print(m, "OK")
    except Exception as e:
        print(m, "MISSING", type(e).__name__, e)
# wordfreq 数据
import os
wf = os.path.expandvars(r"%LOCALAPPDATA%\Doubao\User Data\Default\.doubao\agent_mode\workspace\.sessions\38453799406352898\agents\m_0cwekUd9Z3c\tmp\wf\wordfreq\data")
for f in ("large_zh.msgpack.gz", "small_zh.msgpack.gz"):
    p = os.path.join(wf, f)
    print(f, os.path.exists(p), os.path.getsize(p) if os.path.exists(p) else 0)
