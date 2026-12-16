# Collapse `perf script` output into "frame;frame;frame count" lines
# (root first), the input format of flamegraph.pl / inferno-flamegraph /
# speedscope. Equivalent in spirit to FlameGraph's stackcollapse-perf.pl.
#   perf script -i perf.data | awk -f stackcollapse-perf.awk > folded.txt

function flush_sample(   i, s) {
    if (n > 0) {
        s = frames[n]
        for (i = n - 1; i >= 1; i--) s = s ";" frames[i]
        counts[s]++
    }
    n = 0
}

# A sample header is a non-indented line; stack frames are indented.
/^[^ \t]/ { flush_sample(); next }

/^[ \t]+[0-9a-f]+ / {
    line = $0
    sub(/^[ \t]+[0-9a-f]+ /, "", line)     # drop address
    sub(/ \([^)]*\)$/, "", line)            # drop " (dso)"
    sub(/\+0x[0-9a-f]+$/, "", line)         # drop "+0xoffset"
    if (line == "[unknown]" || line == "") line = "[unknown]"
    gsub(/;/, ":", line)
    frames[++n] = line
    next
}

/^$/ { flush_sample() }

END {
    flush_sample()
    for (s in counts) print s, counts[s]
}
