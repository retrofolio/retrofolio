set IDF_TOOLS_PATH=D:\Espressif
set IDF_PYTHON_ENV_PATH=D:\Espressif\python_env\idf5.4_py3.11_env
call D:\Espressif\frameworks\esp-idf-v5.4.4\export.bat
cd /d F:\esp32\typewriter-s3
idf.py -p COM32 flash > flash_log_d387.txt 2>&1
echo FLASH_EXIT=%ERRORLEVEL%

