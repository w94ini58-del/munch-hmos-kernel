#!/usr/bin/env python3
"""独立核查 boot.img：不信任打包脚本的自检，直接从字节层面解析。"""
import sys, struct, gzip, io, re

def parse(path):
    d = open(path, 'rb').read()
    print(f'文件大小        : {len(d)} 字节 ({(len(d)/1048576):.0f} MiB)')
    assert d[:8] == b'ANDROID!', 'boot magic 错误'
    kernel_size, ramdisk_size, osver, hdr_size, hdr_ver = struct.unpack_from('<IIIII', d, 8)
    cmdline = d[44:44+1536].split(b'\x00')[0].decode('utf-8', 'replace')
    print(f'头版本          : {hdr_ver} / header_size={hdr_size}')
    print(f'kernel          : {kernel_size} 字节')
    print(f'ramdisk         : {ramdisk_size} 字节')
    print(f'cmdline         : {cmdline}')
    koff = 4096
    roff = (koff + kernel_size + 4095) // 4096 * 4096
    kernel = d[koff:koff+kernel_size]
    ramdisk = d[roff:roff+ramdisk_size]
    print(f'ramdisk 起始    : 0x{roff:x}（声明 {hdr_size} 头，实际按页对齐）')
    assert len(kernel) == kernel_size and len(ramdisk) == ramdisk_size, '长度不符'

    m = re.search(rb'Linux version ([\d.]+[^\x00]{0,40})', kernel)
    print(f'内核版本串      : {m.group(1)[:40] if m else "未找到"}')

    raw = gzip.decompress(ramdisk)
    print(f'ramdisk 解压后  : {len(raw)} 字节')
    # 极简 cpio(newc) 遍历
    off, files = 0, {}
    while off + 110 <= len(raw):
        if raw[off:off+6] not in (b'070701', b'070702'):
            break
        f = lambda i: int(raw[off+6+8*i: off+6+8*(i+1)], 16)
        namesize, filesize = f(11), f(6)
        name = raw[off+110: off+110+namesize-1].decode()
        data_off = off + 110 + namesize
        data_off = (data_off + 3) // 4 * 4
        files[name] = raw[data_off:data_off+filesize]
        off = (data_off + filesize + 3) // 4 * 4
        if name == 'TRAILER!!!':
            break
    for n, v in files.items():
        if n in ('TRAILER!!!', '.'):
            continue
        print(f'  ramdisk: {n:<16} {len(v):>9} 字节')

    init = files.get('./init') or files.get('init')
    if init:
        assert init[:4] == b'\x7fELF', 'init 不是 ELF'
        e_machine = struct.unpack_from('<H', init, 18)[0]
        print(f'init            : ELF64 machine={e_machine} (183=aarch64) type={struct.unpack_from("<H", init, 16)[0]} (2=EXEC/3=DYN)')
        assert e_machine == 183, 'init 架构不对'
    img = files.get('./ohos.erofs') or files.get('ohos.erofs')
    if img:
        magic = struct.unpack_from('<I', img, 1024)[0]
        bac = struct.unpack_from('<I', img, 1024+36)[0]
        print(f'ohos.erofs      : {len(img)} 字节, superblock magic=0x{magic:x}, blocks={bac} ({bac*4096/1048576:.1f} MiB)')
        assert magic == 0xe0f5e1e2, 'erofs magic 错误'
        assert len(img) >= bac*4096, 'erofs 截断'
    for k in ('ohos.boot.hardware=munch', 'ohos.boot.slot=_a'):
        print(f'cmdline 含 {k}: {k in cmdline}')
    print('核查通过：boot.img 结构 / init / erofs 三者自洽')

if __name__ == '__main__':
    parse(sys.argv[1] if len(sys.argv) > 1 else '/home/user/harmony-munch/out_image/boot-v23.img')
