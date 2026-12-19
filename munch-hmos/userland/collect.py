#!/usr/bin/env python3
"""从 donor system 分区里算出 /system/bin/init 的依赖闭包（ELF NEEDED 递归）。"""
import os, subprocess, sys, shutil

ROOT = '/home/user/harmony-munch/donor/root/system/system'   # donor system 实际内容
OUT  = '/home/user/harmony-munch/ohos-min/stage'             # 裁剪后的 /system 树
SEARCH = ['lib64', 'lib', 'lib64/chipset-sdk-sp', 'lib/chipset-sdk-sp',
          'lib64/chipset-pub-sdk', 'lib64/platformsdk', 'lib64/ndk', 'lib64/chipset-pub-sdk-pgo',
          'bin', 'sbin', 'eng_system/lib64']

def host(p):
    """把镜像内绝对路径映射到 donor 解包目录"""
    if p.startswith('/system/'):
        p = p[len('/system/'):]
    p = p.lstrip('/')
    return os.path.join(ROOT, p)

def needed(path):
    try:
        out = subprocess.run(['readelf', '-d', path], capture_output=True, text=True,
                             timeout=30).stdout
    except Exception:
        return []
    libs = []
    for line in out.splitlines():
        if '(NEEDED)' in line:
            libs.append(line.split('[')[-1].rstrip(']').strip())
    return libs

def interp(path):
    try:
        out = subprocess.run(['readelf', '-l', path], capture_output=True, text=True,
                             timeout=30).stdout
    except Exception:
        return None
    for line in out.splitlines():
        if 'Requesting program interpreter' in line:
            return line.split(':')[-1].strip().rstrip(']')
    return None

def resolve(name):
    for d in SEARCH:
        c = os.path.join(ROOT, d, name)
        if os.path.exists(c):
            return os.path.realpath(c)
    return None

def main():
    seen, queue, missing = {}, ['bin/init'], []
    addrs = [os.path.join(ROOT, 'bin/init')]
    while queue:
        rel = queue.pop()
        src = host('/' + rel) if '/' in rel else (resolve(rel) or host('/' + rel))
        if not os.path.exists(src):
            missing.append(rel); continue
        rp = os.path.realpath(src)
        if rp in seen:
            continue
        seen[rp] = rel
        it = interp(rp)
        if it:
            tgt = resolve(os.path.basename(it))
            if tgt: queue.append(os.path.relpath(tgt, ROOT))
            else: missing.append(it)
        for n in needed(rp):
            queue.append(n)

    total = 0
    print(f'{"文件":<52} {"字节":>10}  来源')
    for rp, rel in sorted(seen.items(), key=lambda kv: os.path.getsize(kv[0]), reverse=True):
        sz = os.path.getsize(rp)
        total += sz
        print(f'{os.path.relpath(rp, ROOT):<52} {sz:>10}  {rel}')
    print(f'\n合计 {len(seen)} 个文件 / {total/1048576:.1f} MiB')
    if missing:
        print('未解析到:', sorted(set(missing)))

if __name__ == '__main__':
    main()
