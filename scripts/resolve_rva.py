#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""把崩溃地址（RVA）反解成符号名 —— 配合 CMakeLists 给 player-app 加的 /MAP。

map 文件由链接器产出（build/Release/player-app.map），与 exe 同一次链接生成，
所以 RVA 必须用**同一次构建**的 map 来反解，别拿旧 map 对新 exe。

用法：
    python scripts/resolve_rva.py 0x3624 0x4a2e
    python scripts/resolve_rva.py 0x11adc="崩溃 #10"      # 可选 =标签
    python scripts/resolve_rva.py --map build-rwdi/RelWithDebInfo/player-app.map 0x3624

崩溃日志里拿到的是 "0xC0000005 ... player-app.exe+0x3624" 这种形式（模块基址已减掉），
直接把 +0x 后面的数字喂进来即可。
"""
import argparse
import os
import re
import sys

SEG_RE = re.compile(r'\s*0001:([0-9a-f]+)\s+(\S+)\s+(00000001[0-9a-f]+)\s+')
BASE_RE = re.compile(r'Preferred load address is ([0-9a-fA-F]+)')
DEFAULT_BASE = 0x140000000  # x64 默认首选基址（map 头部没写时的兜底）


def parse_rva(tok):
    """接受 '0x3624'、'3624'（按十六进制理解，与崩溃日志一致）、'0x3624=标签'。"""
    label = ''
    if '=' in tok:
        tok, label = tok.split('=', 1)
    tok = tok.strip()
    try:
        rva = int(tok, 16) if tok.lower().startswith('0x') else int(tok, 16)
    except ValueError:
        raise SystemExit("无法解析 RVA：%r（应为十六进制，如 0x3624）" % tok)
    return rva, label


def load_map(path):
    if not os.path.exists(path):
        raise SystemExit(
            "找不到 map 文件：%s\n"
            "  → 先构建 player-app（cmake --build build --config Release --target player-app），\n"
            "    /MAP 已在 CMakeLists 里开启，构建后会与 exe 同时刷新。" % path)
    text = open(path, 'r', encoding='utf-8', errors='replace').read()

    m = BASE_RE.search(text)
    base = int(m.group(1), 16) if m else DEFAULT_BASE

    syms = []
    for line in text.splitlines():
        g = SEG_RE.match(line)
        if g:
            off = int(g.group(1), 16)          # 节内偏移
            name = g.group(2)
            va = int(g.group(3), 16)           # 链接地址
            obj = line.strip().rsplit(' ', 1)[-1]
            syms.append((off, va, name, obj))
    if not syms:
        raise SystemExit("map 里没解析出 .text 段符号：%s（文件是否被截断？）" % path)
    syms.sort()

    # rva = text_rva + 节内偏移；text_rva 由首个符号反推
    text_rva = (syms[0][1] - base) - syms[0][0]
    return syms, text_rva, base


def resolve(syms, text_rva, rva):
    off_target = rva - text_rva
    prev = nxt = None
    for off, va, name, obj in syms:
        if off <= off_target:
            prev = (off, va, name, obj)
        else:
            nxt = (off, va, name, obj)
            break
    if prev is None:
        return None
    off, va, name, obj = prev
    span = (nxt[0] - off) if nxt else -1
    return name, obj, off_target - off, span


def main():
    ap = argparse.ArgumentParser(
        description="用 player-app.map 把崩溃 RVA 反解成符号",
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog="例：python scripts/resolve_rva.py 0x3624 0x4a2e 0x11adc")
    ap.add_argument('rvas', nargs='*', metavar='RVA[=标签]',
                    help="待反解的 RVA（十六进制，可带 =标签）；留空则只打印 map 概况")
    ap.add_argument('--map', default=os.path.join('build', 'Release', 'player-app.map'),
                    help="map 文件路径（默认 build/Release/player-app.map）")
    args = ap.parse_args()

    syms, text_rva, base = load_map(args.map)
    print("map          : %s" % args.map)
    print("首选基址      : 0x%x" % base)
    print(".text 段 RVA  : 0x%x" % text_rva)
    print("符号数        : %d" % len(syms))
    if not args.rvas:
        print("\n未指定 RVA —— 把崩溃日志里的 player-app.exe+0x… 数字作为参数传入。")
        return 0

    print("")
    bad = 0
    for tok in args.rvas:
        rva, label = parse_rva(tok)
        tag = ("%s " % label) if label else ""
        r = resolve(syms, text_rva, rva)
        if r:
            name, obj, delta, span = r
            print("%srva=0x%x -> %s" % (tag, rva, name))
            print("     [%s] +0x%x (span 0x%x)" % (obj, delta, span))
            if span > 0 and delta > span:
                print("     ⚠ 落在符号之外（span 已越界），该 RVA 可能不属于本次构建")
        else:
            print("%srva=0x%x -> NOT FOUND（早于 .text 首个符号）" % (tag, rva))
            bad += 1
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
