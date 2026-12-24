#!/usr/bin/env python3
"""把 ndk-build 产物打成 SKRoot 模块包（ZIP；默认扩展名 .skp）。

模块包结构（与官方示例一致）：
    lib<模块名>.so      # 必须位于 ZIP 根目录
    webroot/...         # 可选：WebUI 静态资源（首页 index.html）
    <其它资源>           # 可选：随包释放到模块私有目录（0777）

用法：
    python3 pack.py --module skmod_demo --version 1.0.0 \
        --so ../skmod_demo/libs/arm64-v8a/libskmod_demo.so \
        --webroot ../skmod_demo/webroot \
        --resource ../skmod_demo/resources \
        -o dist
"""
import argparse
import os
import sys
import zipfile


def add_tree(zf, srcdir, arc_prefix=""):
    count = 0
    for root, _dirs, files in os.walk(srcdir):
        for name in files:
            full = os.path.join(root, name)
            rel = os.path.relpath(full, srcdir).replace(os.sep, "/")
            arc = (arc_prefix + "/" + rel) if arc_prefix else rel
            zf.write(full, arc)
            count += 1
    return count


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--module", required=True, help="LOCAL_MODULE 名称，如 skmod_demo")
    ap.add_argument("--version", default="1.0.0")
    ap.add_argument("--so", help="lib<module>.so 路径（默认 ../<module>/libs/arm64-v8a/）")
    ap.add_argument("--webroot", help="WebUI 静态资源目录（可选，ZIP 内 webroot/）")
    ap.add_argument("--payload", help="payload 目录（可选，ZIP 内 payload/，用于携带原模块资源树）")
    ap.add_argument("--resource", action="append", default=[], help="随包资源文件/目录，可多次")
    ap.add_argument("-o", "--out", default="dist")
    ap.add_argument("--ext", default="zip", help="安装用包扩展名（默认 zip；管理器选择文件时按 application/zip 过滤）")
    ap.add_argument("--also-skp", action="store_true", help="额外复制一份同内容 .skp 归档（安装仍建议用 .zip）")
    args = ap.parse_args()

    so_name = "lib%s.so" % args.module
    so_path = args.so or os.path.join("..", args.module, "libs", "arm64-v8a", so_name)
    if not os.path.isfile(so_path):
        sys.exit("找不到 .so: %s（先运行 ndk-build）" % so_path)

    os.makedirs(args.out, exist_ok=True)
    out_path = os.path.join(
        args.out, "%s-%s.%s" % (args.module, args.version, args.ext.lstrip("."))
    )

    n = 0
    with zipfile.ZipFile(out_path, "w", zipfile.ZIP_DEFLATED) as zf:
        zf.write(so_path, so_name)
        n += 1
        if args.webroot:
            if not os.path.isdir(args.webroot):
                sys.exit("webroot 目录不存在: %s" % args.webroot)
            n += add_tree(zf, args.webroot, "webroot")
        if args.payload:
            if not os.path.isdir(args.payload):
                sys.exit("payload 目录不存在: %s" % args.payload)
            n += add_tree(zf, args.payload, "payload")
        for res in args.resource:
            if os.path.isdir(res):
                n += add_tree(zf, res, "")
            elif os.path.isfile(res):
                zf.write(res, os.path.basename(res))
                n += 1
            else:
                sys.exit("资源不存在: %s" % res)

    size = os.path.getsize(out_path)
    print("打包完成: %s (%d 个文件, %.1f KB)" % (out_path, n, size / 1024.0))
    if args.also_skp:
        skp = os.path.splitext(out_path)[0] + ".skp"
        with open(out_path, "rb") as f:
            data = f.read()
        with open(skp, "wb") as f:
            f.write(data)
        print("归档副本: %s（内容相同，安装请仍选 .zip）" % skp)


if __name__ == "__main__":
    main()
