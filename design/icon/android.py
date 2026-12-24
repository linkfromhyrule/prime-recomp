# The app icon (icon.svg, 2B-5) -> the Android app's files: python design/icon/android.py
#   drawable/ic_app_background.xml, ic_app_foreground.xml, ic_app_silhouette.xml (themed icon), ic_app_notification.xml, and
#   drawable-*/banner_tv.png (Android TV; drawn by Edge or Chrome, PHR_BROWSER).
import os, re, subprocess, tempfile
import xml.etree.ElementTree as ET
HERE = os.path.dirname(os.path.abspath(__file__)); RES = os.path.join(HERE, '../../dolphin/Source/Android/app/src/main/res')
svg = ET.parse(os.path.join(HERE, 'icon.svg')).getroot(); NS = '{http://www.w3.org/2000/svg}'
grads = {g.get('id'): g for g in svg.iter(NS + 'linearGradient')}
NOTE = '<!-- Made by design/icon/android.py from design/icon/icon.svg -->\n'
def rrect(x, y, w, h, r):
    return (f'M{x+r:g},{y:g}h{w-2*r:g}a{r:g},{r:g} 0 0 1 {r:g},{r:g}v{h-2*r:g}a{r:g},{r:g} 0 0 1 {-r:g},{r:g}h{2*r-w:g}'
            f'a{r:g},{r:g} 0 0 1 {-r:g},{-r:g}v{2*r-h:g}a{r:g},{r:g} 0 0 1 {r:g},{-r:g}z')
def data(e):
    if e.tag == NS + 'path': return e.get('d')
    f = lambda a: float(e.get(a, 0))
    return rrect(f('x'), f('y'), f('width'), f('height'), f('rx'))
def path(e, pad):
    a = [f'android:pathData="{data(e)}"']; fill = e.get('fill'); inner = ''
    if e.get('stroke'):
        a += [f'android:strokeColor="{e.get("stroke")}"', f'android:strokeWidth="{e.get("stroke-width")}"', f'android:strokeLineJoin="{e.get("stroke-linejoin", "miter")}"']
    if e.get('fill-opacity'): a.append(f'android:fillAlpha="{float(e.get("fill-opacity")):g}"')
    if fill.startswith('url'):
        g = grads[fill[5:-1]]; stops = [s.get('stop-color') for s in g]; assert len(stops) == 2
        inner = (f'\n{pad}    <aapt:attr name="android:fillColor">\n{pad}        <gradient android:type="linear" android:startX="0" android:startY="{g.get("y1")}" '
                 f'android:endX="0" android:endY="{g.get("y2")}" android:startColor="{stops[0]}" android:endColor="{stops[1]}"/>\n{pad}    </aapt:attr>\n{pad}')
    elif fill != 'none': a.append(f'android:fillColor="{fill}"')
    return f'{pad}<path ' + f'\n{pad}    '.join(a) + (f'>{inner}</path>\n' if inner else '/>\n')
def walk(e, pad):
    if e.tag != NS + 'g': return path(e, pad)
    t = e.get('transform'); a = ''
    if m := re.search(r'translate\((\S+) (\S+)\)', t): a += f' android:translateX="{float(m[1]):g}" android:translateY="{float(m[2]):g}"'
    if m := re.search(r'scale\((\S+)\)', t): a += f' android:scaleX="{float(m[1]):g}" android:scaleY="{float(m[1]):g}"'
    assert a; return f'{pad}<group{a}>\n' + ''.join(walk(c, pad + '    ') for c in e) + f'{pad}</group>\n'
def vector(name, body, size=108, view=108, shift=54):
    open(os.path.join(RES, 'drawable', name), 'w', newline='\n').write('<?xml version="1.0" encoding="utf-8"?>\n' + NOTE +
        '<vector xmlns:android="http://schemas.android.com/apk/res/android"\n    xmlns:aapt="http://schemas.android.com/aapt"\n'
        f'    android:width="{size}dp"\n    android:height="{size}dp"\n    android:viewportWidth="{view}"\n    android:viewportHeight="{view}">\n'
        f'    <group android:translateX="{shift}" android:translateY="{shift}">\n{body}    </group>\n</vector>\n')
shapes = [e for e in svg if e.tag != NS + 'defs']; assert len(shapes) == 2
vector('ic_app_background.xml', walk(shapes[0], ' ' * 8))
vector('ic_app_foreground.xml', walk(shapes[1], ' ' * 8))
# One colour: the body with both screens cut out; the visor and the arrow stand in them
p = list(shapes[1].iter()); paths = [e for e in p if e.tag in (NS + 'path', NS + 'rect')]
body, scr1, visor, _, scr2 = paths[:5]
one = ('<group android:scaleX="0.95" android:scaleY="0.95">\n            <path android:fillColor="#FFFFFF" android:fillType="evenOdd" android:pathData="' + data(body) + data(scr1) + data(scr2) + '"/>\n'
       '            <path android:fillColor="#FFFFFF" android:pathData="' + data(visor) + '"/>\n'
       '            <path android:fillColor="#FFFFFF" android:pathData="M0,5.6L-7.4,23.6L0,20.2L7.4,23.6Z"/>\n        </group>\n')
vector('ic_app_silhouette.xml', ' ' * 8 + one)
vector('ic_app_notification.xml', ' ' * 8 + one, size=24, view=62, shift=31)
# Android TV banner, 320 x 180 dp
edge = os.environ.get('PHR_BROWSER', r'C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe')
src = open(os.path.join(HERE, 'icon.svg')).read().replace('viewBox="-54 -54 108 108"', 'viewBox="-32 -32 64 64"').replace('fill="url(#n1)"', 'fill="none"')
font = 'file:///' + os.path.abspath(os.path.join(HERE, '../fonts/Oxanium.ttf')).replace('\\', '/')
with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as t:
    page = os.path.join(t, 'b.html')
    open(page, 'w').write(f'<!DOCTYPE html><meta charset=utf-8><style>@font-face{{font-family:Ox;src:url({font});font-weight:200 800}}body{{margin:0;width:320px;height:180px;overflow:hidden;display:flex;align-items:center;justify-content:center;gap:12px;'
        'background:linear-gradient(#22323B,#080D10);color:#fff;font:600 35px/1.05 Ox}svg{width:122px;height:122px}</style>' + src + '<div>Prime<br>Recomp</div>')
    for d, k in (('xhdpi', 1), ('xxxhdpi', 2)):
        out = os.path.abspath(os.path.join(RES, f'drawable-{d}/banner_tv.png'))
        subprocess.run([edge, '--headless=new', '--disable-gpu', '--user-data-dir=' + os.path.join(t, 'u'), '--allow-file-access-from-files', '--window-size=320,180', f'--force-device-scale-factor={k}', '--screenshot=' + out, 'file:///' + page.replace('\\', '/')], check=True, capture_output=True, timeout=50)
