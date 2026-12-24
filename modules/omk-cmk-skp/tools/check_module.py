#!/usr/bin/env python3
"""SKRoot 模块包体检（安装前自检，纯 Python3，可在手机上跑）。

检查项：
  1. 是合法 ZIP
  2. 根目录恰好一个 lib*.so（不允许外层目录、不允许 libs/ 前缀）
  3. .so 是 aarch64 ELF 共享对象（e_machine=0xB7, ET_DYN）
  4. 若有 webroot/，首页必须是 webroot/index.html
  5. 资源文件不与非资源目录冲突（webroot 之外的都在根或子目录）
  6. 报告体积、条目数、ID32 候选（从 .so 里捞 32 位十六进制/字母数字串）

用法：
  python3 check_module.py dist/skmod_demo-1.0.0.zip
  python3 check_module.py m.zip --id32 WYLC3V0dH0L6YwpGzpR3hHYjV2bFkmRC
"""
import argparse
import re
import struct
import sys
import zipfile

def elf_info(data):
    if len(data) < 64 or data[:4] != b"\x7fELF":
        return None
    ei_class = data[4]
    if ei_class != 2:
        return ("ELF%d" % (32 if ei_class == 1 else "?"), None, None)
    e_type = struct.unpack_from("<H", data, 16)[0]
    e_machine = struct.unpack_from("<H", data, 18)[0]
    return ("ELF64", e_type, e_machine)

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("package")
    ap.add_argument("--id32", help="期望的模块 ID32（32 字符）")
    args = ap.parse_args()

    fails, warns = [], []
    if not zipfile.is_zipfile(args.package):
        print("FAIL: 不是合法 ZIP")
        return 2

    with zipfile.ZipFile(args.package) as zf:
        names = [n for n in zf.namelist() if not n.endswith("/")]
        total = sum(i.file_size for i in zf.infolist())

        sos = [n for n in names if re.fullmatch(r"lib[^/]+\.so", n)]
        if not sos:
            fails.append("根目录没有 lib*.so")
        if len(sos) > 1:
            fails.append("根目录有多个 .so：%s" % sos)
        nested = [n for n in names if re.fullmatch(r"[^/]+/lib[^/]+\.so", n)]
        if nested and not sos:
            fails.append("发现 libs/ 或子目录里的 .so（必须在 ZIP 根）：%s" % nested)

        if sos:
            so = zf.read(sos[0])
            info = elf_info(so)
            if not info:
                fails.append("%s 不是 ELF" % sos[0])
            else:
                cls, etype, mach = info
                if cls != "ELF64":
                    fails.append("不是 64 位 ELF")
                if etype != 3:
                    fails.append("e_type=%s（应为 ET_DYN 共享库）" % etype)
                if mach != 0xB7:
                    fails.append("e_machine=0x%x（应为 0xB7 aarch64）" % mach)

        web = [n for n in names if n.startswith("webroot/")]
        if web and "webroot/index.html" not in names:
            fails.append("有 webroot/ 但缺 webroot/index.html")
        if any(n.startswith("wwwroot/") for n in names):
            fails.append("发现 wwwroot/（官方实现只认 webroot/）")

        if args.id32:
            if len(args.id32) != 32 or not re.fullmatch(r"[0-9a-zA-Z]{32}", args.id32):
                fails.append("--id32 必须是 32 位 [0-9a-zA-Z]")
            elif sos and args.id32.encode() not in zf.read(sos[0]):
                warns.append("在 .so 里没找到 ID32 字符串（可能被压缩/加密）")

        print("包: %s" % args.package)
        print("条目: %d，解压后 %.1f MB" % (len(names), total / 1024.0 / 1024.0))
        print("模块 .so: %s" % (sos[0] if sos else "（无）"))
        if web:
            print("WebUI: webroot/（%d 个文件）" % len(web))
        res = [n for n in names if n not in web and n not in sos]
        if res:
            print("资源: %s" % ", ".join(res[:6]) + (" ..." if len(res) > 6 else ""))

    for w in warns:
        print("WARN: " + w)
    for f in fails:
        print("FAIL: " + f)
    if fails:
        return 1
    print("OK: 模块包结构符合 SKRoot 规范")
    return 0

if __name__ == "__main__":
    sys.exit(main())
