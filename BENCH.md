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

## HTTP/2 throughput work (4 December 2026)

Six builds of the default (checked-book) server, each one commit
further along this change, measured in one sitting. The tables above
are the 3 December runs of the code before this change and are left
as recorded.

- `base`: `main` before this change.
- `+zero`: the per-stream and per-response field arrays are no longer
  zeroed.
- `+memo`: decoded field strings go into one buffer, and repeated
  request and response header blocks are memoized.
- `+index`: streams are found by id through an index, and per-slot
  buffers are kept.
- `+date`: the `date` response header is indexed in the HPACK table.
- `+tls`: TLS records are read ahead, and the HTTP/2 read loop stops
  when nothing is buffered.

Method: the same machine, `h2load` flags (`-c 64 -t 4 -D 10`), cipher,
group, certificate, and core pinning as in Method above, `-m 100`,
`-m 1`, and `--h1`. The six builds were interleaved (rotated order) in
one run, and each cell is the median of five 10-second trials. A trial
is discarded and rerun if processes outside the benchmark used more than
0.1 core during it (kernel threads are not counted, since they carry
the loopback traffic itself). Every trial had 0 failed, errored,
timeout, or non-2xx requests.

Median req/s (range of the five trials in brackets):

| build | `-m 100` | `-m 1` | `--h1` |
| --- | --- | --- | --- |
| `base` | 770,310 (712,530–791,560) | 120,200 (115,198–122,631) | 140,990 (135,136–150,777) |
| `+zero` | 795,100 (748,380–866,570) | 119,157 (113,386–125,005) | 144,611 (138,362–152,004) |
| `+memo` | 1,262,260 (1,212,750–1,342,930) | 129,385 (124,294–133,366) | 143,704 (139,448–152,350) |
| `+index` | 1,473,630 (1,458,440–1,636,380) | 129,242 (123,486–130,511) | 136,164 (134,936–146,655) |
| `+date` | 1,604,660 (1,430,300–1,690,580) | 134,734 (127,908–140,294) | 139,802 (130,303–149,309) |
| `+tls` | 1,594,030 (1,402,720–1,720,800) | 124,905 (120,702–134,415) | 144,404 (142,690–160,214) |

`+tls` is 2.07× `base` at `-m 100`. The `-m 1` and `--h1` cells move by
less than the trial-to-trial range (about ±8%), so those columns do not
separate adjacent builds. A second interleaved run of only `+date` and
`+tls` at `-m 1` gave 139,117 and 136,541 req/s (ranges 136,225–140,518
and 135,576–138,750), so the two are equal within noise there. The
tail latency at `-m 100` fell from 20.07 ms (`base`) to 4.36 ms (`+tls`)
at p99 and from 7.67 ms to 1.99 ms at p50.

User-space CPU per request (`perf stat` on the four server processes,
`cycles:u`, over 5 seconds of a 14-second run; one measurement per
cell):

| build | `-m 100` cycles | `-m 100` instructions | `-m 1` cycles | `-m 1` instructions |
| --- | --- | --- | --- | --- |
| `base` | 17,519 | 24,643 | 64,435 | 32,490 |
| `+zero` | 15,246 | 23,193 | 62,275 | 32,015 |
| `+memo` | 8,657 | 10,287 | 47,869 | 23,371 |
| `+index` | 5,417 | 5,970 | 49,816 | 24,751 |
| `+date` | 5,415 | 6,061 | 51,112 | 24,963 |
| `+tls` | 5,047 | 5,684 | 53,462 | 29,019 |

At `-m 1` the cost is dominated by the kernel and OpenSSL, and IPC is
about 0.5, so user-space cycles there mostly measure how long the core
waits on the socket. `+tls` cut the server's `read(2)` calls from 3.0 to
1.0 per request at `-m 1` (`write(2)` stays at 1.0).

Against the other servers (median req/s). The viltrum and nginx cells
are from a separate sitting on the same day with the same harness and
settings; the h2o cells are the re-measurement in Correction below:

| mode | `+tls` | viltrum | h2o 2.3.0-DEV | nginx 1.30.7 |
| --- | --- | --- | --- | --- |
| TLS h2 `-m 100` | 1,594,030 | 2,078,110 | 994,700 | 274,229 |
| TLS h2 `-m 1` | 124,905 | 142,909 | 129,083 | 131,491 |
| TLS HTTP/1.1 (`--h1`) | 144,404 | 165,235 | 129,878 | 143,817 |

Because those cells come from different sittings than the `+tls`
cells, these ratios carry that caveat. At `-m 100` the checked
server is now 0.77× viltrum and 1.60× h2o. viltrum uses about 2,000
user-space cycles per request at `-m 100`, against about 5,000 here.
What is left in the profile at `-m 100` is spread over the request
dispatch, per-stream bookkeeping, and buffer growth, and is mostly
cache misses (IPC about 1.1) rather than one hot function.

What the checked code still does per request: the HPACK decode and the
`h2sem` field and block checks run on every block that is not a repeat
of the previous one on the same table state. A repeat reuses the earlier
verdict only when the decoder table generation is unchanged (a table
insert, an eviction, or a `SETTINGS_HEADER_TABLE_SIZE` change bumps it),
and a block that fails is never stored. The tests in `c/test_h2_host.c`
check each of those cases.

## Pipelined HTTP/1.1 writes (4 December 2026)

Plain TCP, keep-alive `GET /`. The hello server answers every GET
with `200`, `Content-Type: text/plain`, and the body `hello\n`
(6 bytes). It has no `/pipeline` route. The body is that fixed
hello, not a separate pipeline endpoint. These numbers are only
this server before and after the write batching. They are not a
comparison with any other server.

The machine is a 4-core/8-thread x86-64 laptop running Linux.
The CPU governor was `schedutil` and was left as it was. The
server is pinned to logical CPUs 0–3 and the load generator to
4–7. Those two sets are hyperthread siblings of the same four
cores, so the load generator and the server share the CPU.
Build is the repo default `OPT=-O2`. `ulimit -n` was 8192.
Both binaries are `c/muro-hello` with 4 workers (`reuseport`)
and epoll. The before binary is `origin/main` at `dac94e7`,
built in a second worktree. The after binary is this branch at
`81e0488`. The load generator is `bench/loadgen` from this
branch for both, because the earlier load generator has no
`--pipeline`. One `--duration 2` warmup is discarded. Each cell
is the median of three `--duration 5` runs. Within a cell the
after server and the before server alternate. Errors were 0 on
every warmup and every measured run.

```
taskset -c 0-3 ./c/muro-hello --bind 127.0.0.1 --port 18180 --max-connections 1024 --idle-ms 60000 --workers 4 --wait epoll
taskset -c 4-7 ./bench/loadgen --host 127.0.0.1 --port 18180 --concurrency N --duration 5 --mode keepalive --pipeline D
```

`N` is 512 or 64. `D` is 16 or 1. `--pipeline 1` is the old
single-request keep-alive path. For `D` greater than 1, latency
is the time from just before the burst write until all `D`
responses have been read, recorded once per response. p50 and
p99 below are from the median run and use that definition.

Median req/s (the three runs in brackets):

| connections | depth | before `dac94e7` | after `81e0488` | after / before |
| --- | --- | --- | --- | --- |
| 512 | 16 | 261,602 (247,169–265,231) | 707,561 (651,565–923,309) | 2.70× |
| 64 | 16 | 259,261 (209,112–281,759) | 721,785 (620,804–773,443) | 2.78× |
| 512 | 1 | 205,137 (176,544–207,472) | 198,194 (194,785–209,655) | 0.97× |
| 64 | 1 | 217,450 (197,668–229,996) | 197,159 (193,286–220,576) | 0.91× |

p50 / p99 of the median run, microseconds:

| connections | depth | before p50 | before p99 | after p50 | after p99 |
| --- | --- | --- | --- | --- | --- |
| 512 | 16 | 30,756 | 35,555 | 10,282 | 41,107 |
| 64 | 16 | 4,221 | 8,844 | 1,411 | 3,877 |
| 512 | 1 | 2,076 | 10,128 | 1,965 | 7,862 |
| 64 | 1 | 285 | 638 | 320 | 761 |

Depth 16 is one `write(2)` per batch of responses that were
already in the receive buffer, up to 32 spans or 16384 bytes.
A single keep-alive response (`more` 0) is still written from
the step pointer. The depth-1 medians sit inside the
run-to-run spread on this laptop (the 512-connection before
cell alone runs from 176k to 207k). A second sitting of only
the depth-1 cells, same pins and durations, gave 200,803
against 210,304 at 512 connections (0.95×; runs 180,161 /
200,803 / 257,764 against 201,496 / 210,304 / 234,075) and
191,565 against 194,574 at 64 connections (0.98×; runs
187,567 / 191,565 / 200,132 against 186,499 / 194,574 /
196,516). That is the same noise band, not an extra copy on
the one-request path.

TLS was not measured. `bench/loadgen` speaks plain TCP, and
`h2load` was not on `PATH`.

`wrk` was not on `PATH`. A local build of upstream `wrk` at
`a211dd5` (not committed) was used as a cross-check with the
same pins, the same two binaries, a discarded 2-second warmup,
and three 5-second runs. The pipeline script concatenates 16
`wrk.format("GET", "/")` calls. `wrk` counts each parsed
response, and it records latency once per full burst. It
printed no socket errors and no non-2xx responses. `-t4`.

```
taskset -c 4-7 wrk -t4 -c N -d5s -s pipe16.lua http://127.0.0.1:18180/
taskset -c 4-7 wrk -t4 -c N -d5s http://127.0.0.1:18180/
```

| connections | depth | before | after | after / before |
| --- | --- | --- | --- | --- |
| 512 | 16 | 301,395 (249,983–331,915) | 788,215 (638,728–1,009,546) | 2.62× |
| 64 | 16 | 342,297 (312,900–380,834) | 793,045 (765,299–882,501) | 2.32× |
| 512 | 1 | 245,996 (245,828–248,233) | 231,986 (230,315–256,042) | 0.94× |
| 64 | 1 | 253,303 (249,929–272,386) | 253,738 (252,426–255,748) | 1.00× |

The depth-16 ratio is the same story as `bench/loadgen`. The
depth-1 cells stay inside the spread of the loadgen sittings.
