#!/usr/bin/env python3
"""Pack the HMA-OSS UID SKP module zip.

Usage: python3 pack.py <package_dir> <out_zip> <main_so>
"""
import os, sys, zipfile, time

def main():
    pkg, out, main_so = sys.argv[1], sys.argv[2], sys.argv[3]
    names = []
    for root, dirs, files in os.walk(pkg):
        dirs.sort()
        for f in sorted(files):
            full = os.path.join(root, f)
            rel = os.path.relpath(full, pkg).replace(os.sep, "/")
            names.append((full, rel))
    names.sort(key=lambda x: x[1])
    ts = time.localtime()
    dt = (ts.tm_year, ts.tm_mon, ts.tm_mday, ts.tm_hour, ts.tm_min, ts.tm_sec)
    with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED) as z:
        for full, rel in names:
            zi = zipfile.ZipInfo(rel, dt)
            zi.external_attr = (0o100644 & 0xFFFF) << 16
            zi.compress_type = zipfile.ZIP_DEFLATED
            with open(full, "rb") as f:
                z.writestr(zi, f.read())
        zi = zipfile.ZipInfo("libhma_uid_skp.so", dt)
        zi.external_attr = (0o100755 & 0xFFFF) << 16
        zi.compress_type = zipfile.ZIP_DEFLATED
        with open(main_so, "rb") as f:
            z.writestr(zi, f.read())
    print("packed", out, os.path.getsize(out), "entries", len(names) + 1)

if __name__ == "__main__":
    main()
