# 在每个新的 PowerShell 窗口里先执行本脚本激活 ESP-IDF 环境：
#   . F:\esp32\typewriter-s3\env.ps1
# 注意：本机 `python` 被沙箱别名指向 3.13，会盖过 PATH；export.ps1 内部调 `python`
# 探测版本会误拼出 py3.13_env（不存在）。故这里显式用 py3.11 venv 的 python.exe 跑
# activate.py 生成导出脚本，再 dot-source，绕开别名。
$env:IDF_PATH = "D:\Espressif\frameworks\esp-idf-v5.4.4"
$env:IDF_TOOLS_PATH = "D:\Espressif"
$py = "D:\Espressif\python_env\idf5.4_py3.11_env\Scripts\python.exe"
$env:PATH = "D:\Espressif\python_env\idf5.4_py3.11_env\Scripts;D:\Espressif\tools\idf-python\3.11.2;$env:PATH"
$env:PYTHONPATH = $null
$env:PYTHONHOME = $null
$exp = (& $py "$env:IDF_PATH\tools\activate.py" --export | Select-Object -Last 1)
. $exp
