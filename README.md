# Infra CLI 与内存管理总体设计及开发方案

**v0.3.1 · CPU 联调版 · Linux / C++17**

先统一内存归属和统计，再逐步迁移分配入口。已有内存池继续管理注册段、块引用和回收。已有 CLI 继续负责会话、命令注册、执行与分页。本仓实现通用内存账本、池快照缓存和三个只读查询，默认构建不依赖业务仓库。

[预算边界、回归与三版性能对照](VALIDATION.md)

## v0.3 接入说明

基于 dev_110 的 3d7c465a 和 CLI PR #73 的 1f74400e。外部仓库只参与编译，原接口及实现保持不变。历史硬件记录对应 [v0.2 标签](https://github.com/Spicy-cream/infra-memory-cli/tree/v0.2)。

~~~cpp
using namespace metering;
std::array<Bytes, count> caps{};
caps[index(Id::kInfraCli)] = 1ULL << 20;
auto service = std::make_shared<Service>(64ULL << 20, caps);
auto owner = Id::kInfraCli;
service->report(owner, 3, 1, 1, 4096); // 来源 3，代际 1，首份存量
service->report(owner, 3, 1, 1, 4096); // Duplicate
service->report(owner, 3, 1, 2, 0);    // 归零，保留版本
~~~

### 两级预算

全局和各模块上限均以字节表示，0 表示该级不限额。构造时设置，默认沿用原构造方式。启用模块上限后，在该模块锁内检查已用量与在途预留，先用本模块归还的额度，差额用全局 CAS 预留，锁外分配。系统失败后两级同时退款。未配置的模块也走同一额度复用路径。modules 中 cap 为模块上限，pending_capped 仅统计启用模块上限后的在途字节，rejected 包含两级额度拒绝。summary 的 pending 仍含所有模块。外部存量可能令余额超限，后续直接申请将受限。

### 外部来源的唯一计费规则

- 每个模块提供 64 个固定来源槽，编号 0–63。每个来源发布一份完整存量，用非零代际和版本按字典序递增。新值只结算差额。新代际首次上报应包含此来源尚未释放的全部资源。若两代同时独立持有资源，使用不同来源槽。
- 同版本同值返回 Duplicate，同版本异值返回 Conflict，旧版本返回 Stale。归零后仍保留代际与版本，防止迟到消息复活已释放的资源。Invalid 和 Overflow 不改变已接受版本。modules 的 tracked 包含在 external 内，duplicate 和 stale 是累计事件数。
- 旧 RecordExternalAlloc / Free 继续接受成对增量，无法从字节数判断是否重放。旧接口只能冲减自己的余额。每项资源只能走一种接口，禁止对同一资源同时提交存量和增量。UTE 池样本继续只读展示。接入方须将可重试的上报切换至 report 才能获得幂等保证。

### CLI 最小诊断资源

每个 Service 在构造时内置一个独占的 512 B 摘要缓冲，和账本索引一样属于固定管理开销，部署时单独预留。summary 使用有界格式化，回调同步消费 string_view，不能保存视图。并发争用立即返回 QUERY_BUSY，异常退出自动归还。账本打满时依然可生成摘要。PR #73 的作业、结果页、连接及系统内存仍有各自限制，无法保证系统 OOM 或结果池耗尽后的远程交付。

## 1. 基线与结论

核对范围按提交固定。下表中的源码路径相对于各自的上游版本，需要相应仓库的阅读权限。这里仅发布独立实现和接口分析。

| 基线 | 核对位置 | 结论 |
|---|---|---|
| dev_110 · 3d7c465a | docs/new_arch 下的 mempool.md、UTE I/O 调度设计、UBP 南北向接口设计 | 池负责注册与回收。调度和 UBP 都需要公共统计和命令入口 |
| 同一版本 | src/infra、src/ubp/include/infra 下的 i_infra_runtime.h、infra_allocator.h、infra_types.h、infra_cli.h | 当前公共契约放在 UBP 目录。沿用 ModuleId、IAllocator、IMemoryStats。移动头文件需要单独协调 |
| V1 · 2ce376fe | src/ubsocket/csrc/common 下的 ubsocket_memory_budget.*、ubsocket_obj_statistics.h 及 core/ubsocket_bigdata.cpp | 连接额度、对象计数和通用内存记账分层处理 |
| PR #73 · 1f74400e | src/infra/cli 的 commands/cli_commands.*、registry/command.h、server/cli_server.cpp | 复用命令组、只读回调、限额输出与注销排空。该提交作为独立依赖验证 |
| UTE | src/ute/mempool/mempool.h、mempool.cpp、pool/segment_registry.cpp | GetStats 已有可用字段，按实际头文件映射，避免对设备多次注册重复计算 |

dev_110 的 docs/new_arch 目录此次未找到单独的 Infra 内存管理总纲。CLI 同时参考 Issue、框架分析、框架设计 1.3 和首版检视记录。Issue 给出验收目标，分析稿记录选型，检视记录用于补测。涉及 Python 客户端、旧单文件实现和旧测试数量的历史描述已由 PR 的 C++ 实现更新。

## 2. 职责与依赖

~~~mermaid
flowchart LR
  C[cli-client] --> R[PR 73 Runtime]
  R --> Q[只读内存命令]
  Q --> L[按模块统计快照]
  Q --> S[池快照缓存]
  A[通用申请方] --> M[通用分配与额度预留]
  M --> L
  E[外部资源所有者] -->|成对的增减事件| L
  P[UTE 内存池] -->|由宿主采样 GetStats| S
~~~

| 所属模块 | 保留的决定权 | 本项目提供 |
|---|---|---|
| Infra 内存 | 通用分配、归属、进程准入、失败与峰值统计 | 独立账本和现有接口实现 |
| Infra CLI | 连接、目录、鉴权、调度、取消、分页、注销 | 注册三个查询，不创建第二套服务端 |
| 配置管理 | 配置来源、校验、热更新 | 当前仅在创建服务时传入字节上限，0 表示无限制 |
| Adapter、TX/RX、流控 | 连接预算、短写、等待与唤醒、远端访问结束判定 | 读取已有统计，不参与协议状态转换 |
| UTE 内存池 | Allocate、Deallocate、Pin、UnPin、等待者、注册段、隔离、退出 | 仅读 GetStats 或接收已采集值 |
| UBP、调度 | 设备操作、任务执行、模块诊断 | 沿用其模块编号。原有命令仍由原负责人维护 |

只新增本仓文件。上游的 src/infra/BUILD.bazel 使用递归 glob，直接复制测试程序可能把 main 编进业务库。未来合入时建立独立构建目标，测试与示例放在测试目录，业务入口接入另提变更。

## 3. V1 复用清单

| V1 路径与函数 | 保留的语义 | 本版处理 |
|---|---|---|
| common/ubsocket_memory_budget.cpp · TryChargeTx、UnchargeTx | 区分超大请求与暂时不足，先登记等待再复查，释放后提示可写 | 复用差值防溢出和配对结算。可写通知继续由连接层发出 |
| CheckRxAdmission、ChargeRx、UnchargeRx | 按载荷预检，按真实分配量记账，实际量可能超过预检值 | 区分事前准入、事后计数与观察快照 |
| ReleaseRxCharge、DiscardRxChain | 逐块归还，按已记账标志避免重复扣减 | 通用块以地址记录归属，无需 UMQ 或修改 Block 布局 |
| core/ubsocket_bigdata.cpp · FreeReadSlot、DeliverToRxQueue 等 | 异步操作跨越原线程和调用栈 | 申请和释放可跨线程，释放按申请时的 owner 结算 |
| common/ubsocket_obj_statistics.h · ObjectStatistics | 按类别计数 | 对象数量与实际字节分别统计，不用对象数推断注册内存 |

V1 的发送等待、RX 链表标志及底层释放函数依赖连接和 UMQ。这里复用处理规则，未移植这些业务实现。PR #73 的 4 MiB 结果缓存仍由原组件控制，不能拿它推算整个进程 RSS。

## 4. 通用内存与统计契约

### 4.1 通用申请与释放

v0.3.1 每模块最多保留 64 KiB 空闲额度。释放仍调用 free，空闲额度不占用实际内存，不进入 current、pending 或峰值。全局 charged 等于 current、pending 与各模块空闲额度之和。模块限额只检查本模块的实际用量与在途申请。

全局余额不足时先释放当前模块锁，按模块编号升序加锁，收回所有空闲额度并重试一次。外部增量可能跨过全局上限时走同一流程，重新校验源版本再入账。超限期间释放直接退回全局。全局压力持续时，跨模块加锁会增加延迟。

进程宿主创建一个共享 Service，所有实例使用同一账本。独立创建多个 Service 会形成多个预算域。调用方必须保持 Service 存活直到所有指针归还。

1. Alloc 校验模块、正数长度、二次幂对齐及剩余额度。Calloc 先查乘法溢出。
2. 先在模块锁内预留额度，系统申请失败时撤销预留。块头和对齐载荷一次分配，按模块加锁挂入固定桶。
3. 成功后把 pending 转为 live，同时更新模块和全局峰值。峰值按同一时刻的总量计算。
4. Free 用原始地址查归属。传错模块时增加 bad_events 并按原归属结算。未知地址被拒绝。空指针无操作。裸地址无法区分地址复用后的旧指针，调用方仍须保证一次释放。
5. QueryModule、QueryAll 返回快照。ResetPeaks 将峰值重置为当前值，仅供宿主调用，CLI 不提供写操作。

本版按请求字节统计，排除分配器元数据、地址索引、栈、内核缓冲和未接入的分配。上限只约束由本账本准入的申请。它不是进程 RSS 的硬上限。

### 4.2 三种来源只能选一条计费路径

| 来源 | 接入规则 | 是否增加 current |
|---|---|---|
| 直接申请 | Alloc / Calloc 与 Free | 是 |
| 已由其他分配器取得的独立资源 | RecordExternalAlloc 和 RecordExternalFree 成对上报增量 | 是 |
| 已计费池内的块、注册范围、周期采样 | PoolCache 覆盖上次样本 | 否 |

current = 所有模块的 live + external。pending 参与准入，不进入成功分配的峰值。外部接口没有拒绝返回值，已发生的分配需如实记录，即使超过上限。后续直接申请受限，直到额度恢复。外部释放超过该模块外部余额时拒绝并增加 bad_events。旧增量接口缺少资源标识，提供方负责事件唯一性。可重复发布的存量数据采用下述 report 接口。

重点检查 src/ute/sched/ute_sched_bridges.h 的 InfraSchedBridge::ReportMemory。它向增量接口传入 TotalBytes()。如果宿主周期调用并传入全量，累计量将持续放大。接入前确认调用次数。一周期一次的采样应覆盖前值，或由独占的适配器按代际计算差额并在退出时结清。本仓未改调度代码。

### 4.3 UTE 内存池

宿主在已有安全采样点调用 Service::refresh，或将已有 MemPoolStats 传入 sample。查询线程只复制固定大小的最近值。采集失败立即失效，超过 5 秒返回 STALE。5 秒是原型参数。宿主需要在换代之前停止旧采集并调用 pool.invalidate()，当前接口按单池、单采样者设计。

| 字段 | 解释 |
|---|---|
| reservedVaBytes | 虚拟地址预留，不计入物理用量，本版不展示 |
| chargedBytes | 池侧计费量，含待注册和隔离部分 |
| registeredBytes | 注册字节，不能叠加到 chargedBytes |
| peakBytes | 在用块容量峰值，不含线程缓存 |
| pinCount、quarantinedSegments | 引用及隔离段数量，不能直接当作字节 |
| small、large、usedByUsage | 已展示两类在用块数，按用途分组留待后续 |

GetStats 依次采集多个计数，按观察值使用。释放 Pin、结束 DMA、注销和隔离解除仍由协议、池与设备侧判断。采样失败、命令取消和 CLI 注销均不得触发资源归还。

## 5. CLI 对接

PR #73 的 RegisterCommands 接收 Provider，生成 CommandGroup 并返回 Registration。bridge.hpp 只注册 memory.stats 一组。回调捕获共享 Service，通过 CliWriter 输出。单模块查询只锁对应模块，全局快照按编号依次锁住全部模块并复制固定数组，释放锁后再格式化。模块列表使用固定数组快照，输出失败立即停止。

| 命令 | 用途 |
|---|---|
| infra memory show summary | 当前量、峰值、预留、上限、异常计数 |
| infra memory show modules | 逐模块查看直接占用、外部占用、峰值与失败次数 |
| infra memory show pool | 展示最近一次池样本，过期显示 STALE |

已有 ICliRegistry 使用点分名称、同步响应和可选 JSON。PR #73 使用分层视图、可取消写入和注册句柄。两套接口不能直接互换。当前走 PR 原生注册，不实现通用 Execute 转发。后续若需接入旧命令，先建立允许名单，逐条声明参数、输出上限、命令冲突和注销策略，再由命令所属方审核。不能把任意旧处理器直接挂到只读入口。

生命周期顺序为创建共享服务、启动 CLI、注册命令、开始采样。停止时先停采样，再 UnregisterCommands 并确认排空，最后释放上下文。若注销失败，保留注册句柄与服务，核对 Runtime 停止结果后重试。CLI 的停止与内存池 UnInit 独立。

## 6. 构建和验证

### 6.1 独立构建

~~~sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/memory_cli summary
./build/memory_cli modules
~~~

memory_cli 是本地确定性示例，每次运行创建 256 B 样本。查看其他进程的状态需使用下面的宿主集成。

### 6.2 可选宿主验证

准备两份可读源码目录，HOST_ROOT 指向 dev_110 根目录，CLI_ROOT 指向带 PR #73 的根目录。使用绝对路径。无需改动任何上游文件。

~~~sh
cmake -S . -B host-build -DHOST_ROOT=/path/to/dev_110 -DCLI_ROOT=/path/to/cli-source
cmake --build host-build -j
ctest --test-dir host-build -V
~~~

host_test.cpp 以真实 IAllocator 与 IMemoryStats 头文件编译，用实际 PR 服务端启动本地 Unix socket。host_test.py 启动同版 cli-client，查询三个命令、退出并检查资源归零。测试直接链接上游 ute_mempool_core，调用真实 Init、Allocate、GetStats、Deallocate、UnInit。cpu_registration.cpp 只为测试提供设备注册边界，不加入生产构建。

| 已执行场景 | 结果 |
|---|---|
| Linux / GCC Release 含宿主 | 6/6 通过，各项重复 20 轮 |
| Clang ASan + UBSan 含宿主 | 6/6 通过 |
| Clang TSan 独立测试 | 5/5 通过 |
| 并发和异常 | 8 线程各 2 万次混合记账，同时读取快照与重置峰值。另测系统申请失败、跨线程归还、预算争抢、注册失败后重启 |
| UDS 查询 | 4064 B 直接申请 + 32 B 版本化存量 = 4096 B。账本打满后可读三条命令，池统计 16 MiB |

## 7. 合入前分工

1. **CLI 负责人**在 CLI 分支独立处理 Runtime 重建、控制帧接收额度、绑定失败清理。本仓不变更 PR #73。
2. **内存管理负责人**确认所有实例共享同一账本，梳理存量外部增量来源，评估单模块热点和固定桶容量。内存紧张时摘要输出仍受 CLI 结果池限制。
3. **池和宿主负责人**决定采样点和生命周期，使用真实设备验证隔离、恢复和重建。由宿主保活上下文，停采后再注销命令。
4. **集成验证**补 Bazel 目标并在 8/16 核 Pod 复测 CPU、RSS、P99/P999、业务吞吐与长稳。微基准只衡量账本本身。

本仓没有替换系统分配器、接管已有内存池或改动上游构建文件。可选宿主测试仅在本项目构建目录中编译依赖。

## 高水位压测

完整 Git 克隆中运行下列命令。需要 Linux、Python 3.8+ 和支持 C++17 的 g++。CPU 集合按实际允许范围选择，输出目录必须尚未创建。

```bash
taskset -c 0-15 python3 pressure.py --out run16 --rounds 5 --iterations 20000
cat run16/summary.csv
```

离线机器可先在完整克隆中执行以下命令，传输压缩包后解压并进入 pressure-src，运行上述命令。脚本校验三版头文件的 SHA-256，不依赖上游仓库、硬件或网络。GitHub 的单版本源码 ZIP 缺少历史提交，请使用完整克隆或离线包。

```bash
python3 pressure.py --export pressure-src
tar czf pressure-src.tar.gz pressure-src
```

每次输出 environment.txt、raw.csv、summary.csv。详见 [高水位验证](VALIDATION.md)。
