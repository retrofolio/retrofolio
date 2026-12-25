$out = 'F:\esp32\typewriter-s3\tools\fonts_out\d448_home.pbm'
curl.exe -s -m 10 -o $out http://<device-ip>/fb
(Get-Item $out).Length
$py = 'D:\Espressif\python_env\idf5.4_py3.11_env\Scripts\python.exe'
& $py -c "from PIL import Image; im=Image.open(r'F:\esp32\typewriter-s3\tools\fonts_out\d448_home.pbm'); im=im.convert('L'); im=im.resize((im.width*2, im.height*2), Image.NEAREST); im.save(r'F:\esp32\typewriter-s3\tools\fonts_out\d448_home.png'); print(im.size)"