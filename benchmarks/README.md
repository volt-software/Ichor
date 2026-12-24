# Preliminary benchmark results
These benchmarks are mainly used to identify bottlenecks, not to showcase the performance of the framework. Proper throughput and latency benchmarks are TBD.

Setup: AMD 7950X, 6000MHz@CL38 RAM, ubuntu 26.04, gcc 15.2 & clang 23.
Listed numbers are for the multi-threaded runs where contention is likely.

These numbers are from before the queues handled events by deadline and have to be measured again.

| Compile Options        |     coroutines      |                 events |                  start |          start & stop |
|------------------------|:-------------------:|-----------------------:|-----------------------:|----------------------:|
| std alloc              | 348,087 µs<br/>5MB  | 621,682 µs<br/>2474MB |   927,359 µs<br/>268MB | 1,147,240 µs<br/> 5MB |
| mimalloc               | 411,083 µs<br/>8MB  | 394,442 µs<br/>2557MB | 1,226,529 µs<br/>290MB | 1,367,045 µs<br/>10MB |
| mimalloc, no hardening | 294,862 µs<br/>6MB  | 216,452 µs<br/>1886MB | 1,070,673 µs<br/>264MB | 1,019,091 µs<br/> 6MB |
| libcpp mimalloc        | 325,125 µs<br/>6MB  | 388,141 µs<br/>2537MB | 1,290,922 µs<br/>282MB | 1,195,929 µs<br/>10MB |

The cost of recording where coroutines suspend (`DependencyManager::setCoroutineStackTracesEnabled(true)`, off by default), multi-threaded.
`generator await` co_awaits a generator that has to wait in every iteration (`ichor_coroutine_benchmark -g`), which records a stack trace when enabled (`-t`).
libc++ has no `std::stacktrace`, so nothing is recorded there.

| Compile Options        | coroutines | generator await | generator await<br/>with stack traces |
|------------------------|-----------:|----------------:|--------------------------------------:|
| std alloc              | 348,087 µs |      685,515 µs |                          7,047,315 µs |
| mimalloc               | 411,083 µs |      771,700 µs |                          7,171,168 µs |
| mimalloc, no hardening | 294,862 µs |      562,658 µs |                          6,314,575 µs |
| libcpp mimalloc        | 325,125 µs |      633,975 µs |                       (643,594 µs) |

Raspberry Pi Model 4B, Debian 12 Bookworm, gcc 12.2. (very old results, not trustworthy anymore)
Listed numbers are for the multi-threaded runs where contention is likely. Note that the benchmarks use 8 threads and the Pi Model 4B only has 4 cores.

| Compile Options |      coroutines       |                   events |                    start |          start & stop | 
|-----------------|:---------------------:|-------------------------:|-------------------------:|----------------------:|
| musl mimalloc   | 13,033,707 µs<br/>5MB | 16,088,087 µs<br/>2230MB | 173,023,823 µs<br/>308MB | 37,307,513 µs<br/>7MB |
| glibc mimalloc  | 9,905,923 µs<br/>6MB  | 13,427,431 µs<br/>1737MB | 172,781,402 µs<br/>290MB | 28,564,714 µs<br/>6MB |

It used to be that disabling hardening would not bring any performance gains larger than run-to-run variance, but since enabling mimalloc's secure mode, that seems to have disappeared. Moreover, memory usage is now similar to std alloc.

Detailed data 7950X:
```text
../std_std/ichor_coroutine_benchmark single threaded ran for 284,766 µs with 4,993,024 peak memory usage 17,558,275 coroutines/s
../std_std/ichor_coroutine_benchmark multi threaded ran for 348,087 µs with 5,255,168 peak memory usage 114,913,800 coroutines/s
../std_std/ichor_coroutine_benchmark single threaded generator await ran for 583,589 µs with 5,005,312 peak memory usage 8,567,673 coroutines/s
../std_std/ichor_coroutine_benchmark multi threaded generator await ran for 685,515 µs with 5,267,456 peak memory usage 58,350,291 coroutines/s
../std_std/ichor_coroutine_benchmark single threaded generator await with stack traces ran for 6,790,938 µs with 4,882,432 peak memory usage 736,275 coroutines/s
../std_std/ichor_coroutine_benchmark multi threaded generator await with stack traces ran for 7,047,315 µs with 5,443,584 peak memory usage 5,675,920 coroutines/s
../std_std/ichor_event_benchmark single threaded ran for 206,756 µs with 284,848,128 peak memory usage 24,183,095 events/s
../std_std/ichor_event_benchmark multi threaded ran for 621,682 µs with 2,473,877,504 peak memory usage 64,341,576 events/s
../std_std/ichor_serializer_benchmark single threaded glaze ran for 182,865 µs with 4,952,064 peak memory usage 847 MB/s
../std_std/ichor_serializer_benchmark multi threaded glaze ran for 189,834 µs (median thread, fastest 187,989 µs, slowest 193,482 µs) with 5,218,304 peak memory usage 6,532 MB/s
../std_std/ichor_start_benchmark single threaded advanced injection ran for 579,730 µs with 26,447,872 peak memory usage
../std_std/ichor_start_benchmark multi threaded advanced injection ran for 880,453 µs with 197,525,504 peak memory usage
../std_std/ichor_start_benchmark single threaded constructor injection ran for 651,035 µs with 34,361,344 peak memory usage
../std_std/ichor_start_benchmark multi threaded constructor injection ran for 927,359 µs with 267,890,688 peak memory usage
../std_std/ichor_start_stop_benchmark single threaded ran for 1,070,228 µs with 4,923,392 peak memory usage 934,380 start & stop /s
../std_std/ichor_start_stop_benchmark multi threaded ran for 1,147,240 µs with 5,201,920 peak memory usage 6,973,257 start & stop /s
../std_mimalloc/ichor_coroutine_benchmark single threaded ran for 385,607 µs with 5,496,832 peak memory usage 12,966,569 coroutines/s
../std_mimalloc/ichor_coroutine_benchmark multi threaded ran for 411,083 µs with 7,593,984 peak memory usage 97,303,950 coroutines/s
../std_mimalloc/ichor_coroutine_benchmark single threaded generator await ran for 746,583 µs with 5,689,344 peak memory usage 6,697,179 coroutines/s
../std_mimalloc/ichor_coroutine_benchmark multi threaded generator await ran for 771,700 µs with 8,048,640 peak memory usage 51,833,614 coroutines/s
../std_mimalloc/ichor_coroutine_benchmark single threaded generator await with stack traces ran for 6,645,643 µs with 5,697,536 peak memory usage 752,372 coroutines/s
../std_mimalloc/ichor_coroutine_benchmark multi threaded generator await with stack traces ran for 7,171,168 µs with 8,581,120 peak memory usage 5,577,891 coroutines/s
../std_mimalloc/ichor_event_benchmark single threaded ran for 292,752 µs with 286,277,632 peak memory usage 17,079,302 events/s
../std_mimalloc/ichor_event_benchmark multi threaded ran for 394,442 µs with 2,556,907,520 peak memory usage 101,409,079 events/s
../std_mimalloc/ichor_serializer_benchmark single threaded glaze ran for 261,160 µs with 5,222,400 peak memory usage 593 MB/s
../std_mimalloc/ichor_serializer_benchmark multi threaded glaze ran for 267,806 µs (median thread, fastest 260,679 µs, slowest 269,382 µs) with 6,008,832 peak memory usage 4,630 MB/s
../std_mimalloc/ichor_start_benchmark single threaded advanced injection ran for 558,252 µs with 29,327,360 peak memory usage
../std_mimalloc/ichor_start_benchmark multi threaded advanced injection ran for 1,825,724 µs with 210,731,008 peak memory usage
../std_mimalloc/ichor_start_benchmark single threaded constructor injection ran for 643,680 µs with 37,470,208 peak memory usage
../std_mimalloc/ichor_start_benchmark multi threaded constructor injection ran for 1,226,529 µs with 290,115,584 peak memory usage
../std_mimalloc/ichor_start_stop_benchmark single threaded ran for 1,263,143 µs with 5,963,776 peak memory usage 791,676 start & stop /s
../std_mimalloc/ichor_start_stop_benchmark multi threaded ran for 1,367,045 µs with 10,420,224 peak memory usage 5,852,038 start & stop /s
../std_no_hardening/ichor_coroutine_benchmark single threaded ran for 267,086 µs with 4,890,624 peak memory usage 18,720,561 coroutines/s
../std_no_hardening/ichor_coroutine_benchmark multi threaded ran for 294,862 µs with 5,705,728 peak memory usage 135,656,680 coroutines/s
../std_no_hardening/ichor_coroutine_benchmark single threaded generator await ran for 552,407 µs with 5,181,440 peak memory usage 9,051,297 coroutines/s
../std_no_hardening/ichor_coroutine_benchmark multi threaded generator await ran for 562,658 µs with 5,443,584 peak memory usage 71,091,142 coroutines/s
../std_no_hardening/ichor_coroutine_benchmark single threaded generator await with stack traces ran for 5,843,991 µs with 5,197,824 peak memory usage 855,579 coroutines/s
../std_no_hardening/ichor_coroutine_benchmark multi threaded generator await with stack traces ran for 6,314,575 µs with 5,722,112 peak memory usage 6,334,551 coroutines/s
../std_no_hardening/ichor_event_benchmark single threaded ran for 150,679 µs with 239,132,672 peak memory usage 33,183,124 events/s
../std_no_hardening/ichor_event_benchmark multi threaded ran for 216,452 µs with 1,886,081,024 peak memory usage 184,798,477 events/s
../std_no_hardening/ichor_serializer_benchmark single threaded glaze ran for 199,091 µs with 4,911,104 peak memory usage 778 MB/s
../std_no_hardening/ichor_serializer_benchmark multi threaded glaze ran for 173,384 µs (median thread, fastest 170,598 µs, slowest 186,087 µs) with 5,492,736 peak memory usage 7,151 MB/s
../std_no_hardening/ichor_start_benchmark single threaded advanced injection ran for 503,233 µs with 25,243,648 peak memory usage
../std_no_hardening/ichor_start_benchmark multi threaded advanced injection ran for 1,477,348 µs with 188,248,064 peak memory usage
../std_no_hardening/ichor_start_benchmark single threaded constructor injection ran for 550,009 µs with 34,189,312 peak memory usage
../std_no_hardening/ichor_start_benchmark multi threaded constructor injection ran for 1,070,673 µs with 263,823,360 peak memory usage
../std_no_hardening/ichor_start_stop_benchmark single threaded ran for 965,098 µs with 4,890,624 peak memory usage 1,036,164 start & stop /s
../std_no_hardening/ichor_start_stop_benchmark multi threaded ran for 1,019,091 µs with 5,677,056 peak memory usage 7,850,133 start & stop /s
../clang_libcpp_mimalloc/ichor_coroutine_benchmark single threaded ran for 317,171 µs with 4,280,320 peak memory usage 15,764,366 coroutines/s
../clang_libcpp_mimalloc/ichor_coroutine_benchmark multi threaded ran for 325,125 µs with 6,377,472 peak memory usage 123,029,603 coroutines/s
../clang_libcpp_mimalloc/ichor_coroutine_benchmark single threaded generator await ran for 601,607 µs with 4,390,912 peak memory usage 8,311,073 coroutines/s
../clang_libcpp_mimalloc/ichor_coroutine_benchmark multi threaded generator await ran for 633,975 µs with 6,750,208 peak memory usage 63,093,970 coroutines/s
../clang_libcpp_mimalloc/ichor_coroutine_benchmark single threaded generator await with stack traces (no std::stacktrace support, none recorded) ran for 601,035 µs with 4,374,528 peak memory usage 8,318,983 coroutines/s
../clang_libcpp_mimalloc/ichor_coroutine_benchmark multi threaded generator await with stack traces (no std::stacktrace support, none recorded) ran for 643,594 µs with 6,209,536 peak memory usage 62,150,983 coroutines/s
../clang_libcpp_mimalloc/ichor_event_benchmark single threaded ran for 271,958 µs with 285,229,056 peak memory usage 18,385,191 events/s
../clang_libcpp_mimalloc/ichor_event_benchmark multi threaded ran for 388,141 µs with 2,537,082,880 peak memory usage 103,055,332 events/s
../clang_libcpp_mimalloc/ichor_serializer_benchmark single threaded glaze ran for 296,921 µs with 4,337,664 peak memory usage 522 MB/s
../clang_libcpp_mimalloc/ichor_serializer_benchmark multi threaded glaze ran for 302,062 µs (median thread, fastest 300,571 µs, slowest 311,070 µs) with 5,185,536 peak memory usage 4,105 MB/s
../clang_libcpp_mimalloc/ichor_start_benchmark single threaded advanced injection ran for 607,886 µs with 27,537,408 peak memory usage
../clang_libcpp_mimalloc/ichor_start_benchmark multi threaded advanced injection ran for 1,922,193 µs with 213,540,864 peak memory usage
../clang_libcpp_mimalloc/ichor_start_benchmark single threaded constructor injection ran for 688,483 µs with 36,151,296 peak memory usage
../clang_libcpp_mimalloc/ichor_start_benchmark multi threaded constructor injection ran for 1,290,922 µs with 282,411,008 peak memory usage
../clang_libcpp_mimalloc/ichor_start_stop_benchmark single threaded ran for 1,062,889 µs with 4,812,800 peak memory usage 940,832 start & stop /s
../clang_libcpp_mimalloc/ichor_start_stop_benchmark multi threaded ran for 1,195,929 µs with 10,317,824 peak memory usage 6,689,360 start & stop /s
```

Detailed data Raspberry Pi 4B w/ mimalloc:
```text 
/home/oipo/musl-bin/ichor_coroutine_benchmark single threaded ran for 6174549 µs with 2379776 peak memory usage 809775 coroutines/s
/home/oipo/musl-bin/ichor_coroutine_benchmark multi threaded ran for 13033707 µs with 4517888 peak memory usage 3068965 coroutines/s
/home/oipo/musl-bin/ichor_event_benchmark single threaded ran for 6975412 µs with 282796032 peak memory usage 716803 events/s
/home/oipo/musl-bin/ichor_event_benchmark multi threaded ran for 16088087 µs with 2230222848 peak memory usage 2486311 events/s
/home/oipo/musl-bin/ichor_serializer_benchmark single threaded glaze ran for 2262301 µs with 2379776 peak memory usage 68 MB/s
/home/oipo/musl-bin/ichor_serializer_benchmark multi threaded glaze ran for 4411332 µs with 3526656 peak memory usage 281 MB/s
/home/oipo/musl-bin/ichor_start_benchmark single threaded advanced injection ran for 29877611 µs with 31186944 peak memory usage
/home/oipo/musl-bin/ichor_start_benchmark multi threaded advanced injection ran for 203874601 µs with 261873664 peak memory usage
/home/oipo/musl-bin/ichor_start_benchmark single threaded constructor injection ran for 27568047 µs with 36519936 peak memory usage
/home/oipo/musl-bin/ichor_start_benchmark multi threaded constructor injection ran for 173023823 µs with 308469760 peak memory usage
/home/oipo/musl-bin/ichor_start_stop_benchmark single threaded ran for 16361657 µs with 2379776 peak memory usage 61118 start & stop /s
/home/oipo/musl-bin/ichor_start_stop_benchmark multi threaded ran for 37307513 µs with 7036928 peak memory usage 214434 start & stop /s
/home/oipo/glibc-bin/ichor_coroutine_benchmark single threaded ran for 4,725,725 µs with 2,527,232 peak memory usage 1,058,038 coroutines/s
/home/oipo/glibc-bin/ichor_coroutine_benchmark multi threaded ran for 9,905,923 µs with 5,570,560 peak memory usage 4,037,988 coroutines/s
/home/oipo/glibc-bin/ichor_event_benchmark single threaded ran for 6,399,888 µs with 212,250,624 peak memory usage 781,263 events/s
/home/oipo/glibc-bin/ichor_event_benchmark multi threaded ran for 13,427,431 µs with 1,737,461,760 peak memory usage 2,978,976 events/s
/home/oipo/glibc-bin/ichor_serializer_benchmark single threaded glaze ran for 1,396,208 µs with 2,527,232 peak memory usage 111 MB/s
/home/oipo/glibc-bin/ichor_serializer_benchmark multi threaded glaze ran for 2,679,808 µs with 5,783,552 peak memory usage 462 MB/s
/home/oipo/glibc-bin/ichor_start_benchmark single threaded advanced injection ran for 29,562,803 µs with 30,588,928 peak memory usage
/home/oipo/glibc-bin/ichor_start_benchmark multi threaded advanced injection ran for 196,521,142 µs with 243,556,352 peak memory usage
/home/oipo/glibc-bin/ichor_start_benchmark single threaded constructor injection ran for 25,292,936 µs with 35,725,312 peak memory usage
/home/oipo/glibc-bin/ichor_start_benchmark multi threaded constructor injection ran for 172,781,402 µs with 290,439,168 peak memory usage
/home/oipo/glibc-bin/ichor_start_stop_benchmark single threaded ran for 13,593,462 µs with 2,527,232 peak memory usage 73,564 start & stop /s
/home/oipo/glibc-bin/ichor_start_stop_benchmark multi threaded ran for 28,564,714 µs with 5,705,728 peak memory usage 280,065 start & stop /s
```

Realtime example on a vanilla linux:
```text
root# echo 950000 > /proc/sys/kernel/sched_rt_runtime_us #force kernel to fail our deadlines
root# ../bin/ichor_realtime_example 
duration of run 9,848 is 50,104 µs which exceeded maximum of 2,000 µs
duration of run 16,464 is 51,101 µs which exceeded maximum of 2,000 µs
duration min/max/avg: 142/51,101/147 µs
root# echo 999999 > /proc/sys/kernel/sched_rt_runtime_us
root# ../bin/ichor_realtime_example 
duration min/max/avg: 142/327/142 µs
root# echo -1 > /proc/sys/kernel/sched_rt_runtime_us
root# ../bin/ichor_realtime_example 
duration min/max/avg: 142/328/142 µs
```

## HTTP benchmark

Some HTTP benchmarks with different frameworks

### Ichor + Boost.BEAST
```bash
$ mkdir build && cd build && cmake -GNinja -DCMAKE_BUILD_TYPE=Release -DICHOR_ARCH_OPTIMIZATION=X86_64_AVX2 -DICHOR_USE_BOOST_BEAST=ON -DICHOR_USE_SANITIZERS=OFF .. && ninja
$ ulimit -n 65535 && ../bin/ichor_pong_example -s &
$ wrk -c2 -t1 -d60s --latency -s ../benchmarks/wrk.lua http://localhost:8001/ping
Running 1m test @ http://localhost:8001/ping
  1 threads and 2 connections
  Thread Stats   Avg      Stdev     Max   +/- Stdev
    Latency    29.17us    4.49us   1.36ms   92.57%
    Req/Sec    67.51k     3.69k   80.86k    77.37%
  Latency Distribution
     50%   29.00us
     75%   30.00us
     90%   32.00us
     99%   39.00us
  4038387 requests in 1.00m, 427.49MB read
Requests/sec:  67194.72
Transfer/sec:      7.11MB
```
```bash
$ wrk -c400 -t2 -d60s --latency -s ../benchmarks/wrk.lua http://localhost:8001/ping
Running 1m test @ http://localhost:8001/ping
  2 threads and 400 connections
  Thread Stats   Avg      Stdev     Max   +/- Stdev
    Latency     4.59ms  256.25us   9.76ms   79.41%
    Req/Sec    43.74k     2.46k   58.80k    92.17%
  Latency Distribution
     50%    4.61ms
     75%    4.66ms
     90%    4.88ms
     99%    4.96ms
  5223768 requests in 1.00m, 552.98MB read
Requests/sec:  87048.80
Transfer/sec:      9.21MB
```
```bash
$ wrk -c20000 -t4 -d60s --latency -s ../benchmarks/wrk.lua http://localhost:8001/ping
Running 1m test @ http://localhost:8001/ping
  4 threads and 20000 connections
  Thread Stats   Avg      Stdev     Max   +/- Stdev
    Latency   270.41ms   21.43ms 879.87ms   95.93%
    Req/Sec    18.38k     2.01k   24.18k    72.12%
  Latency Distribution
     50%  272.47ms
     75%  274.42ms
     90%  276.31ms
     99%  281.80ms
  4382499 requests in 1.00m, 463.92MB read
Requests/sec:  72971.55
Transfer/sec:      7.72MB
```
```bash
top -H -d2
    PID       PR  NI    VIRT    RES    SHR S  %CPU  %MEM     TIME+ COMMAND 
  67529       20   0 2653500 307896   5356 R  99,9   0,5   0:04.35 HttpCon #3                                                                                                                                                                                                                                                                                          
  67528       20   0 2653500 307896   5356 S  33,3   0,5   0:01.43 DepMan #0                                                                                                                                                                                                                                                                                           
  67534       20   0  573972  99932   3940 S  22,9   0,2   0:01.04 wrk                                                                                                                                                                                                                                                                                                 
  67533       20   0  573972  99932   3940 S  20,9   0,2   0:00.95 wrk                                                                                                                                                                                                                                                                                                 
  67535       20   0  573972  99932   3940 R  20,4   0,2   0:00.92 wrk                                                                                                                                                                                                                                                                                                 
  67536       20   0  573972  99932   3940 S  20,4   0,2   0:00.93 wrk  
```
```bash
$ cat wrk.lua
wrk.method = "POST"

-- post json data
wrk.body = '{"sequence": 2}'
wrk.headers['Content-Type'] = "application/json"
```

### Pure Boost.BEAST (http_server_fast)

See [beast_benchmark](beast_benchmark)

```bash
$ wrk -c2 -t1 -d10s --latency -s ../benchmarks/wrk.lua http://localhost:6000/ping
Running 10s test @ http://localhost:6000/ping
  1 threads and 2 connections
  Thread Stats   Avg      Stdev     Max   +/- Stdev
    Latency    20.80us   13.58us 413.00us   97.16%
    Req/Sec    41.63k     6.48k   54.91k    73.27%
  Latency Distribution
     50%   17.00us
     75%   30.00us
     90%   33.00us
     99%   50.00us
  418099 requests in 10.10s, 39.87MB read
  Socket errors: connect 0, read 418099, write 0, timeout 0
Requests/sec:  41397.00
Transfer/sec:      3.95MB
```
```bash
$ wrk -c400 -t2 -d10s --latency -s ../benchmarks/wrk.lua http://localhost:6000/ping
Running 10s test @ http://localhost:6000/ping
  2 threads and 400 connections
  Thread Stats   Avg      Stdev     Max   +/- Stdev
    Latency     5.33ms  563.26us  10.10ms   77.69%
    Req/Sec    37.23k     2.68k   41.64k    74.50%
  Latency Distribution
     50%    5.20ms
     75%    5.39ms
     90%    6.05ms
     99%    6.45ms
  740671 requests in 10.01s, 70.64MB read
  Socket errors: connect 0, read 740671, write 0, timeout 0
Requests/sec:  73975.13
Transfer/sec:      7.05MB
```
```bash
$ wrk -c20000 -t4 -d10s --latency -s ../benchmarks/wrk.lua http://localhost:6000/ping
Running 10s test @ http://localhost:6000/ping
  4 threads and 20000 connections
  Thread Stats   Avg      Stdev     Max   +/- Stdev
    Latency    95.10ms  141.27ms   1.73s    90.00%
    Req/Sec    15.01k     8.27k   28.45k    62.82%
  Latency Distribution
     50%   51.59ms
     75%   52.46ms
     90%  255.04ms
     99%  709.07ms
  374703 requests in 10.04s, 35.73MB read
  Socket errors: connect 0, read 374703, write 0, timeout 223
Requests/sec:  37311.37
Transfer/sec:      3.56MB
```

### ExpressJS
```bash
$ cat express.js 
var express = require('express');
var app = express();

app.use(express.json())

app.post('/ping', function(req, res){
  res.json(req.body)
});

app.listen(3000);
console.log('Listening on port 3000');
```
```bash
$ wrk -c 2 -t1 -d 10s --latency -s ./wrk.lua http://localhost:3000/ping
Running 10s test @ http://localhost:3000/ping
  1 threads and 2 connections
  Thread Stats   Avg      Stdev     Max   +/- Stdev
    Latency   155.23us  183.51us   7.54ms   95.86%
    Req/Sec    15.18k     1.65k   16.62k    94.06%
  Latency Distribution
     50%  121.00us
     75%  132.00us
     90%  174.00us
     99%    1.04ms
  152519 requests in 10.10s, 36.07MB read
Requests/sec:  15101.66
Transfer/sec:      3.57MB
```
```bash
$ wrk -c20000 -t4 -d10s --latency -s ../benchmarks/wrk.lua http://localhost:3000/ping
Running 10s test @ http://localhost:3000/ping
  4 threads and 20000 connections
  Thread Stats   Avg      Stdev     Max   +/- Stdev
    Latency   462.34ms  168.32ms   1.38s    60.19%
    Req/Sec     3.34k     1.02k    7.21k    75.76%
  Latency Distribution
     50%  491.98ms
     75%  524.07ms
     90%  668.50ms
     99%    1.07s 
  131805 requests in 10.05s, 31.17MB read
  Socket errors: connect 0, read 0, write 0, timeout 3652
Requests/sec:  13118.38
Transfer/sec:      3.10MB
```

### Drogon

```bash
$ cmake -DCMAKE_BUILD_TYPE=Release -DUSE_COROUTINE=ON .. #building drogon
$ cat drogon.cpp
#include <drogon/drogon.h>

using namespace drogon;
int main()
{
    app()
        .setLogPath("./")
        .setLogLevel(trantor::Logger::kWarn)
        .addListener("0.0.0.0", 7770)
        .setThreadNum(1);

    app().registerHandler("/ping",
        [](const HttpRequestPtr& req, std::function<void (const HttpResponsePtr &)> &&callback) {
            auto reqjson = req->getJsonObject();
            Json::Value json;
            json["sequence"]=(*reqjson)["sequence"].asInt64();
            auto resp=HttpResponse::newHttpJsonResponse(json);
            callback(resp);
        },
        {Post});

    app().run();
}
```
```bash
$ wrk -c2 -t1 -d10s --latency -s ../benchmarks/wrk.lua http://localhost:7770/ping
Running 10s test @ http://localhost:7770/ping
  1 threads and 2 connections
  Thread Stats   Avg      Stdev     Max   +/- Stdev
    Latency    15.48us   14.26us   1.28ms   99.32%
    Req/Sec   133.01k    17.28k  194.91k    91.09%
  Latency Distribution
     50%   15.00us
     75%   15.00us
     90%   16.00us
     99%   24.00us
  1336011 requests in 10.10s, 202.58MB read
Requests/sec: 132285.77
Transfer/sec:     20.06MB
```
```bash
$ wrk -c400 -t2 -d10s --latency -s ../benchmarks/wrk.lua http://localhost:7770/ping
Running 10s test @ http://localhost:7770/ping
  2 threads and 400 connections
  Thread Stats   Avg      Stdev     Max   +/- Stdev
    Latency     3.00ms  140.69us   6.12ms   92.01%
    Req/Sec    66.88k     1.88k   68.83k    98.00%
  Latency Distribution
     50%    2.99ms
     75%    3.01ms
     90%    3.08ms
     99%    3.33ms
  1330911 requests in 10.01s, 201.81MB read
Requests/sec: 132936.53
Transfer/sec:     20.16MB
```
```bash
$ wrk -c20000 -t4 -d10s --latency -s ../benchmarks/wrk.lua http://localhost:7770/ping
Running 10s test @ http://localhost:7770/ping
  4 threads and 20000 connections
  Thread Stats   Avg      Stdev     Max   +/- Stdev
    Latency    64.98ms   11.16ms   1.98s    99.19%
    Req/Sec    30.07k     8.92k   66.73k    76.26%
  Latency Distribution
     50%   65.11ms
     75%   65.71ms
     90%   66.18ms
     99%   68.04ms
  1185278 requests in 10.07s, 179.73MB read
  Socket errors: connect 0, read 2094, write 0, timeout 120
Requests/sec: 117676.17
Transfer/sec:     17.84MB
```

# Golang fasthtpp
```bash
$ cat main.go
package main

import (
	"flag"
	"log"

	"github.com/goccy/go-json"
	"github.com/valyala/fasthttp"
)

var (
	addr     = flag.String("addr", ":9000", "TCP address to listen to")
)

type Sequence struct {
	Sequence uint64
}

func main() {
	flag.Parse()

	h := requestHandler

	if err := fasthttp.ListenAndServe(*addr, h); err != nil {
		log.Fatalf("Error in ListenAndServe: %v", err)
	}
}

func requestHandler(ctx *fasthttp.RequestCtx) {
	ctx.SetContentType("application/json; charset=utf8")
	var seq Sequence
	json.Unmarshal(ctx.Request.Body(), &seq)
	data, _ := json.Marshal(seq)
	ctx.SetBody(data)
}
```
```bash
$ GOMAXPROCS=1 ./fasthttp_bench &
$ wrk -c2 -t1 -d10s --latency -s ../benchmarks/wrk.lua http://localhost:9000/ping
Running 10s test @ http://localhost:9000/ping
  1 threads and 2 connections
  Thread Stats   Avg      Stdev     Max   +/- Stdev
    Latency    12.43us   11.95us   1.04ms   99.32%
    Req/Sec   166.51k     6.24k  172.03k    95.05%
  Latency Distribution
     50%   12.00us
     75%   12.00us
     90%   13.00us
     99%   18.00us
  1673959 requests in 10.10s, 245.85MB read
Requests/sec: 165747.41
Transfer/sec:     24.34MB
```
```bash
$ wrk -c400 -t2 -d10s --latency -s ../benchmarks/wrk.lua http://localhost:9000/ping
Running 10s test @ http://localhost:9000/ping
  2 threads and 400 connections
  Thread Stats   Avg      Stdev     Max   +/- Stdev
    Latency     2.36ms  582.61us  17.77ms   75.14%
    Req/Sec    85.68k     5.74k  106.14k    88.00%
  Latency Distribution
     50%    2.32ms
     75%    2.71ms
     90%    2.98ms
     99%    3.46ms
  1704231 requests in 10.02s, 250.29MB read
Requests/sec: 170028.45
Transfer/sec:     24.97MB
```
```bash
$ wrk -c20000 -t4 -d10s --latency -s ../benchmarks/wrk.lua http://localhost:9000/ping
Running 10s test @ http://localhost:9000/ping
  4 threads and 20000 connections
  Thread Stats   Avg      Stdev     Max   +/- Stdev
    Latency   159.97ms   48.79ms 499.17ms   94.48%
    Req/Sec    31.58k     6.40k   38.00k    90.66%
  Latency Distribution
     50%  150.91ms
     75%  151.65ms
     90%  152.37ms
     99%  467.35ms
  1243939 requests in 10.05s, 182.69MB read
Requests/sec: 123741.19
Transfer/sec:     18.17MB
```
# Conclusions?

These benchmarks currently lead to the following characteristics for Ichor:
* creating services with dependencies overhead is likely O(N²).
* Starting services, stopping services overhead is likely O(N)
* event handling overhead is amortized O(1)
* Creating more threads is not 100% linearizable in all cases (pure event creation/handling seems to be, otherwise not really)
* Latency spikes while scheduling in user-space is in the order of 100's of microseconds, lower if a proper [realtime tuning guide](https://rigtorp.se/low-latency-guide/) is used (except if the queue goes empty and is forced to sleep)

Help with improving memory usage and the O(N²) behaviour would be appreciated.

Also, Golang's fasthttp + go-json is really fast. Together with Ichor + Boost.BEAST, they are the only two tested solutions here that can handle 20,000 connections without errors. 
Although Ichor "cheats" in the sense that there is an extra thread doing the user logic separate from the networking thread, where other implementations had to do everything with 1 thread.   

# Possible improvements

* Linux-only: Implement I/O uring event loop for decreased syscalls
