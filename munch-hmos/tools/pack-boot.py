#!/usr/bin/env python3
"""把编好的内核塞进 munch 的 boot.img（AOSP v3 头部）

头部事实（实测 munch stock boot.img，不是推测）：
    magic 'ANDROID!' | kernel_size@8 | ramdisk_size@12 | os_version@16
    header_size@20 = 1580 | reserved[4]@24 | header_version@40 = 3
    cmdline@44 长 1536（stock 里全零，可自由写入）
布局：header 占 1 页(4096) → kernel 4K 对齐 → ramdisk 4K 对齐 → 余下填零到 128MB。

两个能力：
 1) 内核比原来大也能打——自动把 ramdisk 整体后移（分区 128MB，ramdisk 只有 18.6MB，空间充裕）
 2) `--cmdline` 写入头部 cmdline 字段。这是 `fastboot boot` 时唯一能带参数进内核的通道
    （vendor_boot 的 cmdline 只有刷进分区才生效，而我们不走刷分区）。

用法:
    python3 pack-boot.py <原 boot.img> <新 Image> <输出 boot.img> [--cmdline "..."]
    python3 pack-boot.py <原 boot.img> <原内核>  out.img    # 回环自检
"""
import hashlib
import struct
import sys

PAGE = 4096
CMD_OFF, CMD_LEN = 44, 1536


def main(src, image, dst, cmdline=None, ramdisk_file=None):
    d = bytearray(open(src, "rb").read())
    assert d[:8] == b"ANDROID!", "不是 boot.img"
    total = len(d)
    kernel_size, ramdisk_size = struct.unpack_from("<II", d, 8)
    ramdisk_size_orig = ramdisk_size          # 尾声偏移必须按原 ramdisk 算，否则会多搬 18MB
    hdr_ver = struct.unpack_from("<I", d, 40)[0]

    kernel_off = PAGE
    ramdisk_off = kernel_off + (kernel_size + PAGE - 1) // PAGE * PAGE
    ramdisk = bytes(d[ramdisk_off:ramdisk_off + ramdisk_size])
    if ramdisk_file:
        ramdisk = open(ramdisk_file, "rb").read()
        print("用自带 ramdisk 替换：%d -> %d 字节（%.1f MB）"
              % (ramdisk_size, len(ramdisk), len(ramdisk) / 1048576.0))
        ramdisk_size = len(ramdisk)
    # ramdisk 之后是 AVB 尾声：4K 对齐的 AVB0（vbmeta）+ 大量零填充 + 末尾 64 字节 AVBf 页脚。
    # 关键不变量：AVBf 必须落在文件/分区的最后 64 字节，否则 bootloader 认为页脚缺失。
    # 因此尾声必须钉在原偏移上，不能跟着新 ramdisk 往前挪。
    epi_orig = (ramdisk_off + ramdisk_size_orig + PAGE - 1) // PAGE * PAGE
    tail = bytes(d[epi_orig:])
    ks = open(image, "rb").read()

    print("头版本 v%d，原 kernel %d / ramdisk %d，ramdisk 起点 0x%x"
          % (hdr_ver, kernel_size, ramdisk_size, ramdisk_off))
    print("新 kernel %d 字节（%+.1f%%）" % (len(ks), (len(ks) - kernel_size) * 100.0 / kernel_size))

    new_ramdisk_off = kernel_off + (len(ks) + PAGE - 1) // PAGE * PAGE
    new_epi = (new_ramdisk_off + ramdisk_size + PAGE - 1) // PAGE * PAGE
    if new_epi <= epi_orig:
        new_tail_off = epi_orig          # 内核变小：尾声留在原偏移，中间补零，AVBf 仍在末尾
    else:
        new_tail_off = new_epi           # 内核长大到挤占尾声，只能后移（AVBf 会离开末尾，下面会告警）
    end = new_tail_off + len(tail)
    if end > total:
        sys.exit("超出镜像容量：需要 %d 字节 > %d" % (end, total))
    if new_tail_off + len(tail) != total:
        print("警告：AVB 页脚将不在文件末尾（尾声移到 0x%x，长度 %d，文件 %d）" % (new_tail_off, len(tail), total))
    if new_ramdisk_off != ramdisk_off:
        print("ramdisk 后移 %d 字节 -> 0x%x" % (new_ramdisk_off - ramdisk_off, new_ramdisk_off))

    out = bytearray(total)                       # 全零重建，头单独拷贝
    out[:PAGE] = d[:PAGE]
    struct.pack_into("<I", out, 8, len(ks))
    struct.pack_into("<I", out, 12, ramdisk_size)
    if cmdline is not None:
        raw = cmdline.encode()
        if len(raw) >= CMD_LEN:
            sys.exit("cmdline 超长 %d >= %d" % (len(raw), CMD_LEN))
        out[CMD_OFF:CMD_OFF + CMD_LEN] = raw + b"\x00" * (CMD_LEN - len(raw))
        print("写入 cmdline（%d 字节）: %s" % (len(raw), cmdline[:110]))
    out[kernel_off:kernel_off + len(ks)] = ks
    out[new_ramdisk_off:new_ramdisk_off + ramdisk_size] = ramdisk
    out[new_tail_off:new_tail_off + len(tail)] = tail
    open(dst, "wb").write(out)

    # 自检
    back = open(dst, "rb").read()
    n, rn = struct.unpack_from("<II", back, 8)
    assert n == len(ks) and rn == ramdisk_size
    assert back[PAGE:PAGE + n] == ks, "内核段回读不一致"
    ro = PAGE + (n + PAGE - 1) // PAGE * PAGE
    assert back[ro:ro + rn] == ramdisk, "ramdisk 回读不一致"
    assert back[new_tail_off:new_tail_off + len(tail)] == tail, "尾部数据回读不一致"
    avb_ok = back[-64:-60] == b"AVBf"
    assert avb_ok or new_tail_off + len(tail) != total, "AVB 页脚错位"
    idx = back[PAGE:PAGE + 0x40].find(b"ARM\x64")
    print("自检通过：内核 %d / ramdisk %d / ARM64 magic 在 +%d(0x%x) / AVBf 在末尾=%s / 文件 %d 字节"
          % (n, rn, idx, idx, avb_ok, len(back)))
    print("sha256:", hashlib.sha256(back).hexdigest()[:32])


if __name__ == "__main__":
    if len(sys.argv) < 4:
        sys.exit(__doc__)
    cl = None
    rd = None
    argv = sys.argv[1:]
    if "--cmdline" in argv:
        i = argv.index("--cmdline")
        cl = argv[i + 1]
        argv = argv[:i] + argv[i + 2:]
    if "--ramdisk" in argv:
        i = argv.index("--ramdisk")
        rd = argv[i + 1]
        argv = argv[:i] + argv[i + 2:]
    main(argv[0], argv[1], argv[2], cl, rd)
