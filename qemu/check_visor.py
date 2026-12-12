#!/usr/bin/env python3
"""判外层 Visor 写在 ESP 上的日志 \\EFI\\visor\\boot.log（qemu/run-boot-tests.sh 的 visor-* 场景）。

  check_visor.py BOOT.LOG 开机次数 [K+正则 | K-正则]...

boot.log 里每次开机以 "=================== visor boot ===================" 那一行开头（Visor 保留最近 3 次开机）；
"开机次数"是期望的段数。K+正则：第 K 次开机（从 1 数）的日志里有一行匹配；K-正则：没有一行匹配。比对前去掉每行开头的
时间戳 "[   0.05] "。逐条打印断言；有一条不过就退出码 1。
"""
import re
import sys

SEP = "=================== visor boot ==================="
STAMP = re.compile(r"^\[\s*[0-9.]+\] ")


def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    text = open(sys.argv[1], "rb").read().decode("utf-8", "replace").replace("\r", "")
    boots = []
    for line in text.split("\n"):
        line = STAMP.sub("", line)
        if line.strip() == SEP:
            boots.append([])
        elif boots:
            boots[-1].append(line)
    fails = 0

    def ok(cond, what):
        nonlocal fails
        print("  %s %s" % ("✓" if cond else "✗", what))
        if not cond:
            fails += 1

    want = int(sys.argv[2])
    ok(len(boots) == want, "Visor 的日志里有 %d 次开机（期望 %d）" % (len(boots), want))
    for spec in sys.argv[3:]:
        m = re.match(r"^(\d+)([+-])(.*)$", spec, re.S)
        if not m:
            sys.exit("看不懂 %r（应为 K+正则 或 K-正则）" % spec)
        k, sign, pat = int(m.group(1)), m.group(2), m.group(3)
        lines = boots[k - 1] if 0 < k <= len(boots) else []
        hit = any(re.search(pat, x) for x in lines)
        ok(hit if sign == "+" else not hit and 0 < k <= len(boots),
           "第 %d 次开机%s /%s/" % (k, "有" if sign == "+" else "没有", pat))
    print("  ⇒ %s" % ("PASS" if not fails else "FAIL（%d 条）" % fails))
    sys.exit(1 if fails else 0)


if __name__ == "__main__":
    main()
