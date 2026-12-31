# v0.2 内存管理与 CLI 联调记录

基线为 dev_110 的 77db4979、CLI PR #73 的 1f74400e、账本 v0.1 的 8c3e01f。宿主源码只作为外部构建依赖。本次比对的 UTE 内存池和公共 Infra 契约目录与上一基线 3ec6e3b9 一致。

## 1. 申请、释放与快照

- **额度**。charged 是已承诺字节，涵盖直接占用、外部增量和正在申请的预留。申请用差值检查与 CAS，系统分配期间不持有模块锁。失败撤销预留，成功后在模块锁内更新当前值和峰值。
- **归属**。每模块 4096 个固定桶，64 位平台每模块桶头约 32 KiB。块头与载荷共用一次 malloc。保留按地址查找能力，删去每块单独分配的 unordered_map 节点。正常释放只查所属模块对应的桶，未知指针不解引用。错报归属时逐模块查同编号桶，按实际归属扣减，并记一次 bad_events。
- **锁顺序**。常规写入只持有一个模块锁。查询单个模块也只锁该模块。全量快照及重置峰值按模块编号递增取锁，复制完再格式化。外部回调、设备采样和系统释放均在模块锁外执行。全局峰值按 live 原子更新顺序计算，不能用模块峰值相加替代。
- **成本**。固定桶随模块数增长，单个模块有大量存量块时链查找成本会上升。进程额度和全局当前量仍有共享原子操作。此版本没有解决旧指针在同地址重新分配后的身份识别，调用方必须按生命周期一次归还。

## 2. 哪些字节参与准入

| 来源 | 谁执行额度检查 | Infra 账本 | UTE 统计 |
|---|---|---|---|
| 通用 Alloc、Calloc | Ledger | 成功记 live，申请中记 pending | 无 |
| 外部独立分配的增减事件 | 原资源所有者 | 按增量记 external，可使 current 超出限额 | 无 |
| UTE 注册池 | MemPoolConfig::maxBytes 及池自身准入 | 只展示，不自动加到 external | chargedBytes 已覆盖池内待注册和隔离部分 |
| 复用池中块、Pin、多次采样 | 池和协议 | 不重复计费 | 分别展示在用块数与引用数 |

current = Σ(live + external)。pending = charged − current。limit 为零表示不设用户上限，仍执行整数溢出检查。直接申请需要满足 charged + request ≤ limit。外部事件是事后记账，额度不足时仍需记录，直到余额恢复才继续接受直接申请。外部事件的去重依赖提供方，禁止把周期全量值传入增量接口。

部署时单独划分通用预算和池预算，另留出代码、线程栈、块头、对齐开销、索引和未接入分配器的空间。若希望统一约束进程 RSS，需要额外的宿主策略。不要同时按池预算预扣、按段上报增量再把采样值相加。

## 3. 实测链路与故障注入

宿主测试链接 dev_110 的 ute_mempool_core 和 PR #73 的 CLI 服务端、客户端。生产 URMA 注册库不在此测试中。仅注册与注销的设备边界由 cpu_registration.cpp 提供。CLI 读取缓存，refresh 串行执行真实 GetStats，由宿主控制池的换代与停采。采样失败立即失效，超过 5 秒返回 STALE。

1. 初始化前采样失败。注入一次注册失败，确认启动失败时无有效样本，然后重试初始化成功。
2. 启动 16 MiB 池，申请 128 B 载荷。连续两次读取 GetStats，经 UDS 观察 charged 和 registered 均为 16777216 B，small_live 为 1，peak_capacity 为 4096 B。
3. 通用账本同时保持 256 B 直接占用和 32 B 独立外部占用。4096 B 限额下再申请 3808 B 成功，多 1 B 被拒绝。归还后 CLI 报 current=288、peak=4096、pending=0。
4. 注销命令、归还块、重新采样确认 small_live=0。UnInit 后刷新失败且旧缓存失效，通用账本归零。
5. 独立测试用链接器包装 malloc，在预留 4096 B 后暂停并模拟失败，同时检查竞争拒绝、外部上报、溢出和失败后的额度恢复。并发测试还覆盖 32768 个驻留地址跨线程释放、8 线程争抢 4 个名额、峰值重置与快照一致性。

宿主 Release 构建中，GCC 对外部 PR #73 的事件读取返回值发出 unused-result 警告。本仓仅对外部 infra_cli 目标将这一项降为警告，自有代码继续使用 -Wall -Wextra -Werror。

## 4. 性能对照

WSL Ubuntu，GCC 13，C++17，-O3 -DNDEBUG。每组预热一次，记录五轮，表内为各轮吞吐和抽样 P99 的中位数。未固定 CPU 亲和性。单位为每秒百万次申请释放对和纳秒。单线程吞吐下降约 2.4%，4/8 线程分模块收益更大。

| 线程 / 模块 | v0.1 M对/s | v0.2 M对/s | 比值 | v0.1 P99 ns | v0.2 P99 ns |
|---|---:|---:|---:|---:|---:|
| 1 / 1 | 22.71 | 22.17 | 0.98 | 97 | 72 |
| 4 / 1 | 6.53 | 7.91 | 1.21 | 17731 | 12836 |
| 4 / 4 | 6.45 | 9.36 | 1.45 | 18919 | 729 |
| 8 / 1 | 4.35 | 5.77 | 1.33 | 38898 | 26038 |
| 8 / 8 | 4.34 | 8.92 | 2.06 | 39159 | 1683 |

第一组每线程执行 50000 次 256 B 申请并立即释放，每 64 对采样一次。第二组先由单线程申请 40000 个 256 B 块，随机排列后交给 8 线程归还。吞吐计入申请与释放，扣除洗牌时间，每个线程每 16 次采样一次释放耗时。

| 跨线程归还 | v0.1 M对/s | v0.2 M对/s | 比值 | v0.1 释放 P99 ns | v0.2 释放 P99 ns |
|---|---:|---:|---:|---:|---:|
| 8 线程 / 1 模块 | 2.05 | 2.20 | 1.08 | 37145 | 30774 |
| 8 线程 / 8 模块 | 2.26 | 3.46 | 1.54 | 37232 | 23360 |

这些是本地微基准。没有测量硬件注册、DMA、RPC 延迟或生产吞吐。原始记录见 [results](results)。

## 5. 复现

在仓库根目录执行。完整宿主测试需要两份上游源码，可选路径见 [README](README.md)。

~~~sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --repeat until-fail:20 --output-on-failure

tmp=$(mktemp -d)
git show 8c3e01f:memory.hpp > "$tmp/memory.hpp"
for b in benchmark handoff_bench; do
  cp "$b.cpp" "$tmp/"
  g++ -std=c++17 -O3 -DNDEBUG -pthread "$tmp/$b.cpp" -o "$tmp/base"
  "$tmp/base" > "$tmp/old.csv"
  "./build/$b" > "$tmp/new.csv"
  python3 compare.py "$tmp/old.csv" "$tmp/new.csv"
done
python3 compare.py results/v0.1.csv results/v0.2.csv
python3 compare.py results/handoff-v0.1.csv results/handoff-v0.2.csv
~~~

Clang ASan + UBSan 使用 -fsanitize=address,undefined -fno-omit-frame-pointer，运行时开启泄漏检测和 UBSan 错误即停。TSan 独立构建使用 -O1 -g -fsanitize=thread -fno-omit-frame-pointer -fno-pie 及链接选项 -no-pie。Release 含宿主 5 项各连续通过 20 次，ASan + UBSan 含宿主 5/5，TSan 独立 4/4。

## 6. v0.2 ARM 集群和真实 URMA 补测

代码基线 b760cc7。以下为现场测试人员提供的汇总，设备程序及原始日志未随仓库发布。与前述 WSL CPU 测试分开记录。

- 独立构建、20 轮 CTest、ASan/UBSan、TSan、CLI 示例和完整 UDS 联调均通过。关闭硬件后端的上游池单测 1/1，PR #73 测试 76/76。ARM 单线程基本持平，多模块并发收益明显，P99 降低约 30%–80%。未绑核、负载约 4，绝对吞吐约为 WSL 的一半，跨平台差异未做归因实验。
- 真实设备 eid_index=0，申请 token 后初始化 16 MiB 池，执行 Allocate、Pin、LookupLocalSeg、DataToBlock、释放及 UnInit，连续 10 轮通过。charged 和 registered 各 16777216 B，大小块各 1，pins=2，peak_capacity=69632 B。注销后缓存失效。
- 持有 Pin 时 UnInit 等待 200 ms 返回 MEM_ERR，仍可读 pins=1、注册量 16 MiB，释放后重试成功。注入注销失败后隔离段与 retireFailures 各 1，计费与注册量保持，重试后清零。覆盖 Pin 生命周期和注销失败，未证明全部在途 DMA 场景。
- 同 8 核共跑 CLI、host、stress、benchmark 时，BRPC 中位吞吐从 80204 降至 67236 QPS，时延从 49 升至 58 µs。约 −16% 和 +18% 反映竞争负载，尚未测量进程内接入成本。
- 4 万个合成对象每个 256 B 和 1 KiB 时，RSS 分别约 313.7 和 1081.7 B/对象。前者 current=10.24 MB，耗时 5 ms。4 万个池内 4 KiB 块对应注册量 176 MiB，RSS 约 180.5 MB，分配 10 ms、释放 4 ms。真实连接还有其他开销。
- 4096 B 额度耗尽时 summary、modules、pool 返回正常，current=4096、failed=1，释放后恢复。未覆盖系统全面 OOM。
- taskset 限制 8 核和 16 核各 300 秒，分别 2198、1626 轮，零失败。stress RSS 17.9 MB，host 19.1 MB。小时级长稳待测。

## 7. v0.3 本地回归与性能

上游 dev_110 为 3d7c465a，CLI PR #73 为 1f74400e。第 6 节现场记录仅适用于 v0.2。本轮为 WSL CPU 联调，未重跑 ARM、URMA 真机或进程内 BRPC。

- Release 6/6 各连续通过 20 轮，ASan + UBSan 含宿主 6/6，TSan 独立测试 5/5。
- 16 线程同时争抢模块的 64 B 额度，每次 16 B。另测全局限额、模块间隔离、预留期间 malloc 失败退款。16000 次并发存量上报最终为 1000 B，旧代、重复、冲突及溢出均不覆盖有效值。
- 真实 CLI 经 UDS 返回 current=4096、pending=0、diagnostic_bytes=512。模块 live=4064、external=32、tracked=32、duplicate=1、rejected=1。池为 16 MiB。摘要回调重入立即拒绝，抛异常后可继续输出。测试覆盖账本满额，未覆盖宿主 CLI 结果池耗尽或系统 OOM。

沿用第 4 节首组微基准，固定全局上限 1 MiB，模块限额列每模块设为 64 KiB。每格为百万对/秒和抽样 P99 纳秒，取五轮中位数。

| 线程 / 模块 | v0.2 同机重跑 | v0.3 默认 | v0.3 模块限额 |
|---|---:|---:|---:|
| 1 / 1 | 23.32 / 69 | 23.45 / 61 | 18.87 / 84 |
| 4 / 1 | 6.98 / 13386 | 7.23 / 13206 | 6.03 / 14845 |
| 4 / 4 | 9.18 / 817 | 9.16 / 1221 | 8.04 / 798 |
| 8 / 1 | 5.36 / 25759 | 5.89 / 24785 | 4.54 / 30470 |
| 8 / 8 | 8.66 / 1929 | 8.33 / 2900 | 7.44 / 1911 |

本轮启用模块限额多一次模块锁预留，吞吐较 v0.2 低约 12%–19%。默认路径在 4/4 和 8/8 的抽样 P99 上升约 50%。未绑核，不能将单轮对照直接外推至业务。部署前应在目标机复核热点模块。

~~~sh
g++ -std=c++17 -O3 -DNDEBUG -pthread -DBENCH_MODULE_LIMITS benchmark.cpp -o build/capped
./build/capped > build/capped.csv
python3 compare.py results/compare03-base.csv results/compare03-new.csv
python3 compare.py results/compare03-base.csv results/capped03.csv
~~~

## 8. v0.3.1 额度复用与三版对照

宿主联编使用 dev_110 3d7c465a、CLI PR #73 1f74400e，未修改上游。Release 6/6 连续 20 轮通过，ASan + UBSan 6/6、独立 TSan 5/5 通过。新增跨模块借满、局部额度不足补差、外部上报跨限、超限释放、恢复和峰值校验。宿主测试使用 CPU 注册替身与实际 UDS。此轮未在 ARM、URMA 或 BRPC 进程中测量。

WSL x86-64，统一使用本版 benchmark.cpp，分别配 v0.2 标签、fc38d92、当前 memory.hpp。g++ -O3 -DNDEBUG -std=c++17 -pthread，on 追加 -DBENCH_MODULE_LIMITS。taskset -c 0-15 限制 CPU 集合，线程可迁移。每版运行三次，调整版本顺序，每次预热一轮、记录五轮。全局 1 MiB，on 每模块 64 KiB。每线程 50000 次 256 B 申请释放，每 64 次采样一次。表中为 15 轮吞吐和各轮采样 P99 的中位数，单位为百万对/秒和 ns。v0.2 不支持模块限额。

|线程/模块|v0.2|v0.3 关|v0.3.1 关|v0.3 开|v0.3.1 开|
|---|---:|---:|---:|---:|---:|
|1/1|23.24 / 67|22.84 / 69|20.89 / 78|18.55 / 81|22.23 / 70|
|4/1|6.91 / 13727|7.41 / 13938|7.07 / 14193|5.64 / 15172|7.42 / 14008|
|4/4|10.39 / 757|10.93 / 740|19.64 / 409|7.30 / 1176|18.20 / 418|
|8/1|5.36 / 25785|5.69 / 27160|5.48 / 28553|4.52 / 31236|5.36 / 29355|
|8/8|8.70 / 2010|10.14 / 2745|18.10 / 923|6.87 / 2650|17.12 / 933|

预算开启时多模块吞吐为 v0.3 的 2.49 倍，P99 下降约 64%–65%。关闭预算且共用一个模块时，统一准入多一次模块锁，吞吐下降约 4%–9%。短周期重复释放有利于额度复用，结果不能外推到持续接近全局上限、长持有或 RPC 业务。原始数据在 results/perf4-*.csv，复核可运行以下命令。

```bash
python3 compare.py results/perf4-fc38d92-on.csv results/perf4-current-on.csv
python3 compare.py results/perf4-fc38d92-off.csv results/perf4-current-off.csv
python3 compare.py results/perf4-v0.2-off.csv results/perf4-current-on.csv
```
