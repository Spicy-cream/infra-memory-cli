# Infra CLI 与内存管理总体设计及开发方案

**v0.1 · 独立验证版 · Linux / C++17**

先统一内存归属和统计，再逐步迁移分配入口。已有内存池继续管理注册段、块引用和回收。已有 CLI 继续负责会话、命令注册、执行与分页。本仓实现通用内存账本、池快照缓存和三个只读查询，默认构建不依赖业务仓库。

## 1. 基线与结论

核对范围按提交固定。下表中的源码路径相对于各自的上游版本，需要相应仓库的阅读权限。这里仅发布独立实现和接口分析。

| 基线 | 核对位置 | 结论 |
|---|---|---|
| dev_110 · 3ec6e3b9 | docs/new_arch 下的 mempool.md、UTE I/O 调度设计、UBP 南北向接口设计 | 池负责注册与回收。调度和 UBP 都需要公共统计和命令入口 |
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

进程宿主创建一个共享 Service，所有实例使用同一账本。独立创建多个 Service 会形成多个预算域。调用方必须保持 Service 存活直到所有指针归还。

1. Alloc 校验模块、正数长度、二次幂对齐及剩余额度。Calloc 先查乘法溢出。
2. 锁内预留 pending，再到锁外调用系统分配器。系统申请失败或归属表插入失败时撤销预留并释放已取得的块。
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

current = 所有模块的 live + external。pending 参与准入，不进入成功分配的峰值。外部接口没有拒绝返回值，已发生的分配需如实记录，即使超过上限。后续直接申请受限，直到额度恢复。外部释放超过该模块外部余额时拒绝并增加 bad_events。外部增量缺少资源标识，提供方负责事件唯一性。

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
| small、large、usedByUsage | 块分类与用途统计，二期按原单位展示 |

GetStats 依次采集多个计数，按观察值使用。释放 Pin、结束 DMA、注销和隔离解除仍由协议、池与设备侧判断。采样失败、命令取消和 CLI 注销均不得触发资源归还。

## 5. CLI 对接

PR #73 的 RegisterCommands 接收 Provider，生成 CommandGroup 并返回 Registration。bridge.hpp 只注册 memory.stats 一组。回调捕获共享 Service，通过 CliWriter 输出。模块列表使用固定数组快照，输出失败立即停止。

| 命令 | 用途 |
|---|---|
| infra memory show summary | 当前量、峰值、预留、上限、异常计数 |
| infra memory show modules | 逐模块查看直接占用、外部占用、峰值与失败次数 |
| infra memory show pool | 展示最近一次池样本，过期显示 STALE |

已有 ICliRegistry 使用点分名称、同步响应和可选 JSON。PR #73 使用分层视图、可取消写入和注册句柄。两套接口不能直接互换。首版走 PR 原生注册，不实现通用 Execute 转发。后续若需接入旧命令，先建立允许名单，逐条声明参数、输出上限、命令冲突和注销策略，再由命令所属方审核。不能把任意旧处理器直接挂到只读入口。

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

host_test.cpp 以真实 IAllocator 与 IMemoryStats 头文件编译，用实际 PR 服务端启动本地 Unix socket。host_test.py 启动同版 cli-client，查询三个命令、退出并检查资源归零。测试以真实 MemPoolStats 类型注入固定值，未链接设备实现，未执行真机 GetStats。

| 已执行场景 | 结果 |
|---|---|
| Linux / GCC 独立与可选宿主测试 | 3/3 通过 |
| Clang ASan + UBSan 独立测试 | 2/2 通过 |
| 8 线程各 5000 次申请尝试 | 预留与当前量之和满足 128 B 测试预算，最终归零 |
| 跨线程释放、错误归属、异常对齐、乘法溢出、外部余额不足 | 测试通过 |
| UDS 查询 | 256 B 直接申请 + 32 B 外部增量 = 288 B，重复发布 8192 B 池样本不改变总数 |

## 7. 开发分工与验收顺序

1. **CLI 独立修复**。在 CLI 开发分支复测最后一个 Runtime 析构并重建、控制消息预留、bind 后端点检查失败回滚。保留原 76 项回归。此仓没有改动 PR #73。
2. **内存核心评审**。确认单进程预算域、模块未知值策略、外部资源唯一计费方、上限配置来源。补分配故障注入、重复启动退出、模块限额和跨线程压力基线。
3. **接入一个真实提供方**。先由宿主提供一个只读 UTE 样本。覆盖未启动、池忙、反复采样、关闭重建、隔离和恢复。检查 CLI 退出不会调用池释放。
4. **验证资源不足时仍可诊断**。当前快照复制有界，但 PR 的输出和传输仍需要内存。为最小摘要设计有界预留，单测覆盖普通结果池耗尽、慢读与注销竞争。
5. **性能与工程准入**。账本当前使用互斥锁和逐地址索引，优先验证正确性。上线前对比原分配器、仅记账、开启 CLI 空闲、四路连续查询四组，记录 8/16 核 CPU、RSS、分配延迟、吞吐、P99/P999 和上下文切换。按实测决定是否分片。补 Bazel、TSan、UB 实机与长稳回归。

首版不替换系统 malloc，不自动接管存量内存池，不改变 UTE 热路径，不改其他模块的配置、线程或构建文件。实际合入前由对应负责人确认接入点。
