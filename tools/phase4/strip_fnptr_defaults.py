"""Default arguments in function-pointer members (the SDK's ILTServer/ILTClient tables) are a VC6 extension
that clang rejects. Removes them, in place, from the headers of a copy of the SDK."""
import os, re, sys
n = 0
for d, _, fs in os.walk(sys.argv[1]):
    for f in fs:
        if not f.lower().endswith(('.h', '.hpp')):
            continue
        p = os.path.join(d, f)
        s = open(p, encoding='latin-1').read()
        def fix(line):
            m = re.search(r'\(\s*\*\s*\w+\s*\)\s*\(', line)
            return line if not m else line[:m.end()] + re.sub(r'\s*=\s*[^,)]+', '', line[m.end():])
        t = '\n'.join(fix(l) for l in s.split('\n'))
        if t != s:
            open(p, 'w', encoding='latin-1').write(t)
            n += 1
print('headers patched:', n)
