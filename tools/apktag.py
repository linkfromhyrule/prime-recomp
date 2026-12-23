"""The shader cache tag in an APK's library against CMake/PhrShaderSources.txt. Usage: python -I tools/apktag.py [APK]
The tag (a hash of the code that makes the shaders) decides whether an update keeps the compiled shaders (LinearDiskCache.h)."""
import hashlib, os, sys, zipfile
R = os.path.dirname(os.path.dirname(os.path.abspath(__file__))) + "/dolphin/"
apk = sys.argv[1] if len(sys.argv) > 1 else R + "Source/Android/app/build/outputs/apk/debug/app-debug.apk"
text = ""
for f in open(R + "CMake/PhrShaderSources.txt").read().split():
    text += f + " " + hashlib.sha1(open(R + f, "rb").read().replace(b"\r\n", b"\n")).hexdigest() + "\n"
tag = hashlib.sha1(text.encode()).hexdigest()
ok = tag.encode() in zipfile.ZipFile(apk).read("lib/arm64-v8a/libmain.so")
print("tag", tag, "is in the APK" if ok else "is NOT in the APK")
sys.exit(not ok)
