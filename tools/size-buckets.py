# What an exe's bytes are, from its link map (tools\size-map.ps1 makes one):
#
#     python tools/size-buckets.py <winzee_shell.map> [--depth 2] [--top 60] [--grep text] [--section 1]
#
# A symbol's size is the distance to the next symbol of its section, so what was
# inlined is counted in the function it went into, and folded functions count
# once (under the first name the map gives). Names are undecorated by Windows'
# dbghelp. --depth: how many "a::b" parts make a bucket. --grep: only names
# with this text (then the list is of symbols, not buckets). --csv <file>:
# every symbol, one a line (section, size, object, name).
import argparse
import collections
import ctypes
import re
import sys

dbghelp = ctypes.WinDLL('dbghelp')
dbghelp.UnDecorateSymbolName.argtypes = [ctypes.c_char_p, ctypes.c_char_p, ctypes.c_uint, ctypes.c_uint]
_buf = ctypes.create_string_buffer(8192)


def plain(name):
    if not name.startswith('?'):
        return name
    n = dbghelp.UnDecorateSymbolName(name.encode('ascii', 'replace'), _buf, len(_buf), 0x1000)
    return _buf.value.decode('ascii', 'replace') if n else name


def parts(name):
    """The name cut at the '::' that are outside <> and ()."""
    out, depth, cur, i = [], 0, '', 0
    while i < len(name):
        c = name[i]
        if c in '<(':
            depth += 1
        elif c in '>)' and depth:
            depth -= 1
        if depth == 0 and name.startswith('::', i):
            out.append(cur)
            cur = ''
            i += 2
            continue
        cur += c
        i += 1
    out.append(cur)
    return out


C_FAMILIES = [
    (r'^(mz_|tdefl_|tinfl_|miniz)', 'c: miniz'),
    (r'^(ZSTD_|HUF_|FSE_|XXH|ZSTDv|BIT_|ERR_|MEM_)', 'c: zstd'),
    (r'^(WebP|VP8|Vp8|VP8L|Alpha|ALPH|Dither|Upsample|YuvTo|Yuv|Rescaler|Import|Emit|Transform|Predict|HuffmanTables|ReadSymbol|Decode|TrueMotion|DC|VE|HE|TM|Simple|Loop|Hev|DoFilter|Filter|Unfilter|Extract|Apply|ParseFrame|Parse|Store|Finish|Init|Allocate|Process|Rescale|Export|Custom|Copy|Clear|GetCoeffs|Check|Read|Put|Get|Is|Build|Expand|Color|Map|Add|Pack|Mult|Idec|Remap|Reset|Reconstruct|Setup|Precompute|Skip|Set|Start|Save|Restore|Sync|Append|Do|New|Next|Vertical|Horizontal|Gradient)[A-Za-z0-9_]*$', 'c: webp (by name, a guess)'),
    (r'^(stbi_|stbi__|stbtt_|stb_)', 'c: stb'),
    (r'^(FT_|ft_|TT_|tt_|af_|cff_|ps_|sfnt_|pfr_|t1_|cid_|T1_|CFF_|PS_|BDF_|pcf_|gray_|FTC_)', 'c: freetype'),
    (r'^(hb_|_hb_)', 'c: harfbuzz'),
    (r'^(sqlite3|sqlite_)', 'c: sqlite'),
    (r'^(png_|jpeg_|jinit_|j[a-z]+_|inflate|deflate|adler32|crc32|zlib|opus_|silk_|celt_)', 'c: codecs'),
    (r'^(mem(cpy|set|move|cmp|chr)|str|wcs|_?_?(scrt|acrt|vcrt|std|security|GS|C_specific|CxxFrame|Init|report|raise|dyn_tls|tls|chkstk|guard|isa|local_std|RTC|RTDynamic|current|get_|intern|purecall|Dest|Unwind|Build|Catch|Frame|Internal|Is|Get|Call|Find|Tran|Adjust|ExceptionPtr|uncaught|type_info|telemetry|crt|onexit|atexit|initialize|uninitialize|setusermatherr|except|filter|native|p_))', 'crt'),
]


def bucket(name, obj, depth):
    if obj and 'lto.obj' not in obj and not obj.endswith('.cpp.obj') and not obj.endswith('.c.obj'):
        lib = obj.split(':')[0]
        return 'lib: ' + lib
    p = parts(name)
    # "public: void __cdecl a::b::c(int)" is not what dbghelp gives with NAME_ONLY,
    # but a leading "`" (a thunk, a dynamic initializer) is: keep those apart.
    if name.startswith('`') or name.startswith('??'):
        m = re.search(r"for '?([A-Za-z_][\w]*)::", name)
        return (m.group(1) + ':: (special)') if m else 'special'
    if len(p) == 1:
        for rx, label in C_FAMILIES:
            if re.match(rx, name):
                return label
        return 'c / free functions'
    return '::'.join(p[:depth]) if len(p) > depth else '::'.join(p[:-1])


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('map')
    ap.add_argument('--depth', type=int, default=1)
    ap.add_argument('--top', type=int, default=60)
    ap.add_argument('--grep')
    ap.add_argument('--under', help='only names that start with this (after undecorating)')
    ap.add_argument('--section', type=int, default=1)
    ap.add_argument('--symbols', action='store_true', help='list symbols, not buckets')
    ap.add_argument('--csv')
    a = ap.parse_args()

    sect_len = collections.Counter()
    syms = {}   # (sec, off) -> (name, obj): the first name wins
    rx_sec = re.compile(r'^ ([0-9a-f]{4}):([0-9a-f]{8}) ([0-9a-f]{8})H ')
    rx_sym = re.compile(r'^ ([0-9a-f]{4}):([0-9a-f]{8})\s+(\S+)\s+([0-9a-f]{16})\s+(.*)$')
    with open(a.map, encoding='utf-8', errors='replace') as f:
        for line in f:
            m = rx_sec.match(line)
            if m:
                sec, off, ln = int(m.group(1), 16), int(m.group(2), 16), int(m.group(3), 16)
                sect_len[sec] = max(sect_len[sec], off + ln)
                continue
            m = rx_sym.match(line)
            if m:
                sec, off = int(m.group(1), 16), int(m.group(2), 16)
                if sec == 0:
                    continue
                syms.setdefault((sec, off), (m.group(3), m.group(5).strip()))

    by_sec = collections.defaultdict(list)
    for (sec, off), v in syms.items():
        by_sec[sec].append((off, v))
    rows = []   # (sec, size, obj, plain name)
    for sec, lst in by_sec.items():
        lst.sort()
        for i, (off, (name, obj)) in enumerate(lst):
            end = lst[i + 1][0] if i + 1 < len(lst) else max(sect_len[sec], off)
            rows.append((sec, end - off, obj, plain(name)))

    if a.csv:
        with open(a.csv, 'w', encoding='utf-8') as f:
            for sec, size, obj, name in rows:
                f.write('%d\t%d\t%s\t%s\n' % (sec, size, obj, name))

    print('sections (bytes the map names):')
    for sec in sorted(sect_len):
        print('  %04d  %10s' % (sec, format(sect_len[sec], ',')))

    rows = [r for r in rows if r[0] == a.section]
    if a.under:
        rows = [r for r in rows if r[3].startswith(a.under)]
    if a.grep:
        rows = [r for r in rows if a.grep in r[3]]
    total = sum(r[1] for r in rows)
    print('\nsection %d, %s bytes in %d symbols%s' % (
        a.section, format(total, ','), len(rows),
        (' matching' if (a.grep or a.under) else '')))
    if a.symbols:
        rows.sort(key=lambda r: -r[1])
        for sec, size, obj, name in rows[:a.top]:
            print('  %9s  %s' % (format(size, ','), name[:170]))
        return
    b = collections.Counter()
    n = collections.Counter()
    for sec, size, obj, name in rows:
        k = bucket(name, obj, a.depth)
        b[k] += size
        n[k] += 1
    for k, v in b.most_common(a.top):
        print('  %9s  %5.1f%%  %5d  %s' % (format(v, ','), 100.0 * v / max(total, 1), n[k], k[:150]))


if __name__ == '__main__':
    sys.exit(main())
