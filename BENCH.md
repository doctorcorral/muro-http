# Benchmarks

TLS 1.3 comparison of muro-http against nginx 1.30.7 and
h2o 2.3.0-DEV, 3 December 2026. The headline is multiplexed
HTTP/2: the checked book server reaches 709,590 req/s at `-m 100`,
2.85× nginx. h2o was re-measured afterwards (see Correction below)
and reaches 994,700 req/s on the same test, so `book-tls` is 0.71×
h2o at that load. Handwritten C stays within 3% of the
book path across the matrix. The book step was the opt-in
`c/muro-hello-book-tls` when these runs were recorded. It is now
the default step, so that server is `c/muro-hello-tls`, and the
handwritten-C server is `c/muro-hello-ref-tls`. The tables keep the
names from the run (`book-tls`, `hello-tls`).

The older loopback HTTP/1.1 (no TLS) comparison, measured
with `bench/loadgen` on 23 November 2026, stays in the
README and in:

- [bench/perf3-2026-11-23.md](bench/perf3-2026-11-23.md)
- [bench/perf2-2026-11-23.md](bench/perf2-2026-11-23.md)
- [bench/perf-2026-11-23.md](bench/perf-2026-11-23.md)
- [bench/compare-2026-11-23.md](bench/compare-2026-11-23.md)
- [bench/NOTES.md](bench/NOTES.md)

## Method

Linux x86_64, Intel Core i7-7820HQ, 4 cores / 8 hardware
threads, governor `powersave`. OpenSSL 3.6.4. The tool is
`h2load` (`nghttp2/1.71.0`) with `-c 64 -t 4 -D 10`. Each
cell is a discarded 3-second warmup and the median of three
10-second rotated interleaved trials, except the h2o cells,
which are a 4 December solo re-measurement with the median
of five 10-second trials (see Correction below). The server is pinned
to 4 cores, and `h2load` to 4 cores. muro-http uses 4
workers (`reuseport`). The body on every server is `hello\n`
(6 bytes). TLS 1.3 `TLS_AES_128_GCM_SHA256` and X25519 are
pinned across all four servers. Every run had 0 failed,
errored, timeout, or non-2xx requests.

p50 and p99 are from the median run. The "vs nginx" column
is the median req/s of that server divided by nginx's median
req/s in the same mode.

## Servers

- muro-http `book-tls` (checked books; `c/muro-hello-tls` now) and
  `hello-tls` (handwritten C; `c/muro-hello-ref-tls` now), both with 4 workers
  (`reuseport`) and an HTTP/2 concurrent stream limit of 100.
- nginx 1.30.7, `return 200 "hello\n"`,
  `http2_max_concurrent_streams 128`, `access_log off`.
- h2o 2.3.0-DEV, a static 6-byte file (`file.file`) with
  etag and compression off,
  `http2-max-concurrent-requests-per-connection: 128`,
  `access-log: /dev/null`. This h2o build has no `mruby`, so the
  response is served from a file rather than a handler.

Default response headers differ slightly:

- muro-http sends `content-type`, `content-length`, and `date`.
- nginx adds `server`.
- h2o sends `server`, `content-type`, `accept-ranges`, and
  `content-length`.

## Summary

Median req/s:

| mode | muro-http `book-tls` | muro-http `hello-tls` | nginx 1.30.7 | h2o 2.3.0-DEV | `book-tls` vs nginx |
| --- | --- | --- | --- | --- | --- |
| TLS h2 `-m 100` | 709,590 | 702,410 | 249,017 | 994,700 | 2.85× |
| TLS h2 `-m 32` | 641,856 | 633,610 | 239,662 | 795,062 | 2.68× |
| TLS h2 `-m 1` | 114,405 | 115,617 | 118,741 | 129,083 | 0.96× |
| TLS HTTP/1.1 (`--h1`) | 128,921 | 132,468 | 127,722 | 129,878 | 1.01× |

The h2o column is from the 4 December solo re-measurement
(median of five 10-second trials; see Correction). The other
columns are the original 3 December interleaved three-trial
medians.

## TLS h2 `-m 100`

| server | req/s | range | p50 | p99 | vs nginx |
| --- | --- | --- | --- | --- | --- |
| muro-http `book-tls` | 709,590 | 708,650–717,930 | 8.42 ms | 20.71 ms | 2.85× |
| muro-http `hello-tls` | 702,410 | 676,510–704,090 | 7.72 ms | 23.42 ms | 2.82× |
| nginx 1.30.7 | 249,017 | 235,392–257,563 | 23.04 ms | 59.54 ms | 1.00× |
| h2o 2.3.0-DEV (re-measured) | 994,700 | 897,030–1,001,720 | 6.23 ms | 8.14 ms | 3.99× |

## TLS h2 `-m 32`

| server | req/s | range | p50 | p99 | vs nginx |
| --- | --- | --- | --- | --- | --- |
| muro-http `book-tls` | 641,856 | 626,838–649,162 | 2.77 ms | 7.19 ms | 2.68× |
| muro-http `hello-tls` | 633,610 | 613,600–639,942 | 2.55 ms | 8.96 ms | 2.64× |
| nginx 1.30.7 | 239,662 | 222,290–242,173 | 7.73 ms | 19.75 ms | 1.00× |
| h2o 2.3.0-DEV (re-measured) | 795,062 | 786,864–826,717 | 2.16 ms | 6.71 ms | 3.32× |

## TLS h2 `-m 1`

| server | req/s | range | p50 | p99 | vs nginx |
| --- | --- | --- | --- | --- | --- |
| muro-http `book-tls` | 114,405 | 108,954–118,484 | 454 µs | 1.34 ms | 0.96× |
| muro-http `hello-tls` | 115,617 | 109,873–119,006 | 416 µs | 1.25 ms | 0.97× |
| nginx 1.30.7 | 118,741 | 116,456–119,384 | 325 µs | 1.00 ms | 1.00× |
| h2o 2.3.0-DEV (re-measured) | 129,083 | 127,773–130,902 | 246 µs | 683 µs | 1.09× |

h2o and nginx lead this single-stream case by a small margin
(`book-tls` is 0.96× nginx and 0.89× h2o). h2o is 1.09× nginx.

## TLS HTTP/1.1 (`--h1`)

| server | req/s | range | p50 | p99 | vs nginx |
| --- | --- | --- | --- | --- | --- |
| muro-http `book-tls` | 128,921 | 128,506–133,681 | 400 µs | 1.83 ms | 1.01× |
| muro-http `hello-tls` | 132,468 | 130,836–136,139 | 415 µs | 1.58 ms | 1.04× |
| nginx 1.30.7 | 127,722 | 124,264–136,097 | 413 µs | 1.56 ms | 1.00× |
| h2o 2.3.0-DEV (re-measured) | 129,878 | 123,932–133,866 | 475 µs | 757 µs | 1.02× |

`book-tls` is 1.01× nginx. `hello-tls` is 1.04×. h2o is 1.02×.

## Notes

The checked book path and handwritten C stayed within 3% of
each other across the whole matrix. The multiplexed HTTP/2
modes (`-m 32` and `-m 100`) are where muro-http pulls ahead
of nginx, and behind h2o (0.71× at `-m 100`, 0.81× at `-m 32`).
Single-stream HTTP/2 and TLS HTTP/1.1 are a much tighter band,
with nginx and h2o slightly ahead at `-m 1`. On TLS HTTP/1.1,
`hello-tls` leads; `book-tls` is slightly ahead of nginx and
slightly behind h2o.

h2o served a static file because that build has no `mruby`.
The 6-byte body is the same on every server; the default
response headers are not.

## Correction (4 December 2026)

The h2o numbers first published here were measured with h2o's
access log enabled by mistake: the config line `access-log: ~`
makes h2o write every request to a file named `~` (it is not a
YAML null). The re-measurement set `access-log: /dev/null`
rather than omitting the directive, which is also what Servers
describes. They are roughly 3.8× higher at `-m 100`, 3.2× at
`-m 32`, and 1.4× for `-m 1` and TLS HTTP/1.1.

How the corrected rows were measured: same machine, same
`h2load` flags, cipher, group, cert, and core pinning as above,
but h2o on its own (not interleaved with the other servers) and
with the median of five 10-second trials instead of three, on
4 December 2026. The muro-http and nginx rows are the original
3 December measurements and were not repeated, so ratios between
those rows and h2o compare different sittings. A same-sitting
rerun of muro-http, nginx, and h2o would be the cleaner
comparison. nginx's config had `access_log off` and is
unaffected.
