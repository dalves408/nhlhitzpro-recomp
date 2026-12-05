"""Embed the SMAA reference shader (native/third_party/smaa/SMAA.hlsl, iryoku/smaa, MIT) as a C string:
native/third_party/smaa/smaa_shader.h. Comments are dropped so the string stays well under MSVC's
64 KB literal limit; the licence notice is kept at the top of the generated header.
Run: python scripts/smaa2h.py  (from the repo root)"""
import re

src = open('native/third_party/smaa/SMAA.hlsl', 'rb').read().decode('latin-1').replace('\r\n', '\n')
notice = re.match(r'\s*/\*\*.*?\*/', src, re.S).group(0).strip()
body = re.sub(r'/\*.*?\*/', '', src, flags=re.S)
body = re.sub(r'//[^\n]*', '', body)
lines = [l.rstrip() for l in body.split('\n')]
lines = [l for l in lines if l.strip()]
out = ['/* Generated from SMAA.hlsl (https://github.com/iryoku/smaa) by scripts/smaa2h.py: do not edit.',
       ' * SMAA.hlsl licence notice: */', notice,
       'static const char k_smaa_src[] =']
for line in lines:
    out.append('    "' + line.replace('\\', '\\\\').replace('"', '\\"') + '\\n"')
out[-1] += ';'
open('native/third_party/smaa/smaa_shader.h', 'wb').write(('\r\n'.join(out) + '\r\n').encode('utf-8'))
print('%d lines, %d bytes of shader' % (len(lines), sum(len(l) + 1 for l in lines)))
