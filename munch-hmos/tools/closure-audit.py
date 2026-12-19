#!/usr/bin/env python3
# 全量 ELF 依赖闭包审计：给一个可执行文件，递归解析 DT_NEEDED，
# 在 stage2 树里找库（lib64 根 + 子目录 + lib），并核对每个库的 UND 符号
# 是否被「闭包内某库」或 musl 导出。只读，不改任何文件。
import sys, os, subprocess, glob, json

ROOT = '/home/user/harmony-munch/ohos-min/stage2'
LD   = ROOT + '/system/lib/ld-musl-aarch64.so.1'

def search_dirs():
    """搜索路径以镜像里真实的 musl 配置为准。

    之前这里硬编码了一个目录列表，漏掉了 platformsdk 等多条路径，
    导致「明明能加载的库被报成缺失」。现在直接读
    /system/etc/ld-musl-aarch64.path —— 这才是 loader 实际用的顺序。
    """
    dirs, cfg = [], ROOT + '/system/etc/ld-musl-aarch64.path'
    if os.path.exists(cfg):
        with open(cfg) as f:
            for d in f.read().strip().split(':'):
                d = d.strip()
                real = ROOT + d
                if d and os.path.isdir(real) and real not in dirs:
                    dirs.append(real)
    for d in ('/system/lib64', '/system/lib', '/system/lib64/platformsdk'):
        real = ROOT + d
        if os.path.isdir(real) and real not in dirs:
            dirs.append(real)
    return dirs

SEARCH = search_dirs()

def dyn(p, want):
    try:
        out = subprocess.run(['readelf','-dW',p],capture_output=True,text=True).stdout
    except Exception:
        return []
    r=[]
    for l in out.splitlines():
        if want in l:
            r.append(l.split('[')[1].rstrip(']').strip() if '[' in l else l.split()[-1])
    return r

def syms(p):
    out = subprocess.run(['readelf','-sW','--dyn-syms',p],capture_output=True,text=True).stdout
    und, exp = [], set()
    for l in out.splitlines():
        q = l.split()
        if len(q) < 8: continue
        nm = q[7].split('@')[0]
        if q[6] == 'UND':
            # WEAK UND 是可选符号（musl 与 OHOS 库普遍如此），不算缺口
            if q[4] != 'WEAK':
                und.append(nm)
        elif q[4] in ('GLOBAL','WEAK'):
            exp.add(nm)
    return und, exp

def find(soname):
    for d in SEARCH:
        p = os.path.join(d, soname)
        if os.path.exists(p): return os.path.realpath(p)
    return None

def main(argv):
    targets = argv[1:] or [ROOT+'/system/bin/'+x for x in ('samgr','hilogd')]
    musl_exp = syms(LD)[1]
    total_missing_lib, total_missing_sym = {}, {}
    for t in targets:
        print('='*70); print('TARGET', t)
        seen, need, missing = set(), [], []
        queue=[os.path.realpath(t)]
        while queue:
            cur = queue.pop()
            if cur in seen: continue
            seen.add(cur)
            for n in dyn(cur,'NEEDED'):
                if n == 'libc.so':  # musl 由 ld-musl 提供
                    continue
                p = find(n)
                if p is None:
                    missing.append((os.path.basename(cur), n))
                else:
                    need.append((os.path.basename(cur), n, p))
                    queue.append(p)
        libs = sorted(seen)
        print('  解析到 %d 个 ELF（含目标）' % len(libs))
        if missing:
            print('  ❌ 找不到的库:')
            for a,b in missing: print('     %-28s NEEDED %s' % (a,b))
            total_missing_lib[t]=missing
        # 符号闭包
        exports=set(musl_exp)
        for p in libs:
            exports |= syms(p)[1]
        gaps={}
        for p in libs:
            for s in syms(p)[0]:
                if s not in exports:
                    gaps.setdefault(os.path.basename(p), set()).add(s)
        if gaps:
            print('  ❌ 未解析符号:')
            for k,v in gaps.items():
                print('     %-32s %d 个: %s' % (k, len(v), ' '.join(sorted(v)[:12])))
            total_missing_sym[t]=gaps
        if not missing and not gaps:
            print('  ✅ 依赖与符号全部闭合')
    print('='*70)
    ok = not total_missing_lib and not total_missing_sym
    print('总判定:', '✅ ALL CLOSED' if ok else '❌ 有缺口，见上')
    return 0 if ok else 1

sys.exit(main(sys.argv))
