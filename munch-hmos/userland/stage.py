#!/usr/bin/env python3
"""把 init 依赖闭包 + 必要 etc 装进 stage/，并复原 donor 的 so 符号链接布局。"""
import os, shutil, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import collect

ROOT  = collect.ROOT
STAGE = '/home/user/harmony-munch/ohos-min/stage'

def cp(src, rel):
    dst = os.path.join(STAGE, rel)
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    if os.path.islink(dst) or os.path.exists(dst):
        os.remove(dst)
    shutil.copy2(src, dst)
    return dst

def main():
    if os.path.exists(STAGE):
        shutil.rmtree(STAGE)
    os.makedirs(STAGE)

    # 1. 依赖闭包（复用 collect 的解析逻辑）
    seen, queue = {}, ['bin/init', 'bin/ueventd', 'bin/watchdog_service']
    while queue:
        rel = queue.pop()
        src = collect.host('/' + rel) if '/' in rel else (collect.resolve(rel) or collect.host('/' + rel))
        if not os.path.exists(src):
            print('MISS', rel); continue
        rp = os.path.realpath(src)
        if rp in seen:
            continue
        seen[rp] = rel
        it = collect.interp(rp)
        if it:
            t = collect.resolve(os.path.basename(it))
            if t: queue.append(os.path.relpath(t, ROOT))
        for n in collect.needed(rp):
            queue.append(n)

    total = 0
    for rp, rel in seen.items():
        relpath = os.path.relpath(rp, ROOT)
        cp(rp, os.path.join('system', relpath))
        total += os.path.getsize(rp)
        # 复原 /system/lib64/<name> 这类符号链接
        for d in ('lib64', 'lib'):
            link = os.path.join(ROOT, d, os.path.basename(rp))
            if os.path.islink(link):
                tgt = os.readlink(link)
                dst = os.path.join(STAGE, 'system', d, os.path.basename(rp))
                os.makedirs(os.path.dirname(dst), exist_ok=True)
                if os.path.lexists(dst):
                    os.remove(dst)
                os.symlink(tgt, dst)
                break

    # 2. 必要 etc
    etc_files = ['init.cfg', 'init.usb.cfg', 'init.usb.configfs.cfg',
                 'ld-musl-aarch64.path', 'ld-musl-namespace-aarch64.ini',
                 'passwd', 'group', 'ueventd.config']
    for f in etc_files:
        p = os.path.join(ROOT, 'etc', f)
        if os.path.exists(p):
            cp(p, os.path.join('system/etc', f))
        else:
            print('etc 缺:', f)
    # init 的 290 个 service cfg（只有 1.4M，全带）
    n = 0
    src_dir = os.path.join(ROOT, 'etc/init')
    for f in os.listdir(src_dir):
        p = os.path.join(src_dir, f)
        if os.path.isfile(p):
            cp(p, os.path.join('system/etc/init', f)); n += 1

    # 2.5 系统参数（init/param service 依赖 /system/etc/param/*.para）
    psrc = os.path.join(ROOT, 'etc/param')
    pn = 0
    for f in os.listdir(psrc):
        p = os.path.join(psrc, f)
        if os.path.isfile(p):
            cp(p, os.path.join('system/etc/param', f)); pn += 1

    # 2.6 munch 自己的 vendor 侧配置（每次重建都自动生成，避免被清掉）
    os.makedirs(os.path.join(STAGE, 'vendor/etc'), exist_ok=True)
    open(os.path.join(STAGE, 'vendor/etc/fstab.munch'), 'w').write(
        '# munch 最小 fstab：只声明不落数据的挂载，故意不含 /data 的真实块设备\n')
    mcfg = '''{
    "jobs" : [{
        "name" : "munch-boot",
        "cmds" : [
            "write /dev/kmsg 1 munch: hello from ohos init"
        ]
    }]
}
'''
    for f in ('init.munch.cfg', 'init.munch.usb.cfg'):
        open(os.path.join(STAGE, 'vendor/etc', f), 'w').write(mcfg)

    # 3. 空目录占位
    for d in ('vendor/etc', 'sys_prod', 'chip_prod', 'data', 'proc', 'sys', 'dev', 'storage', 'mnt',
              'system/sbin', 'system/usr', 'system/usr/lib'):
        os.makedirs(os.path.join(STAGE, d), exist_ok=True)

    sz = sum(os.path.getsize(os.path.join(dp, f))
             for dp, _, fs in os.walk(STAGE) for f in fs if os.path.isfile(os.path.join(dp, f)))
    print(f'闭包 {len(seen)} 个 ELF {total/1048576:.1f} MiB；etc/init {n} 个 cfg；etc/param {pn} 个 para；stage 合计 {sz/1048576:.1f} MiB')

if __name__ == '__main__':
    main()
