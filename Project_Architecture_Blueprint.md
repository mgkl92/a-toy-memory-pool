# Project Architecture Blueprint — a-toy-memory-pool

> **文档元信息**
>
> - **生成时间**：2026-12-19
> - **代码基线**：`ce3d36f`（`feat(mempool): add runtime adaptive size-class reconfiguration`）
> - **生成配置**：`PROJECT_TYPE=Auto-detect`（→ C++11 / Linux / CMake）；`ARCHITECTURE_PATTERN=Auto-detect`（→ 分层缓存链 + 门面 + 组装根 + 不可变快照配置平面）；`DIAGRAM_TYPE=Component/Flow`（Markdown + Mermaid）；`DETAIL_LEVEL=Comprehensive`；`INCLUDES_CODE_EXAMPLES=true`；`INCLUDES_IMPLEMENTATION_PATTERNS=true`；`INCLUDES_DECISION_RECORDS=true`；`FOCUS_ON_EXTENSIBILITY=true`
> - **用途**：作为架构一致性基线、ADR 索引、扩展指南，以及第 18 节「重构路线图」的依据。
> - **代码规模**：`include/` + `src/` 共 3,242 行；`tests/` 1,629 行；`tools/` 1,055 行；`bench/` 328 行。测试共 40 个用例、7 个测试套件。

---

## 目录

1. [架构检测与分析](#1-架构检测与分析)
2. [架构总览](#2-架构总览)
3. [架构可视化](#3-架构可视化)
4. [核心架构组件](#4-核心架构组件)
5. [架构分层与依赖](#5-架构分层与依赖)
6. [数据架构](#6-数据架构)
7. [横切关注点实现](#7-横切关注点实现)
8. [组件间通信模式](#8-组件间通信模式service-communication-的进程内映射)
9. [技术栈特定模式（C++11 / Linux / CMake）](#9-技术栈特定模式c11--linux--cmake)
10. [实现模式](#10-实现模式)
11. [测试架构](#11-测试架构)
12. [部署架构](#12-部署架构)
13. [扩展与演进模式](#13-扩展与演进模式)
14. [架构模式示例（代码）](#14-架构模式示例代码)
15. [架构决策记录（ADR）](#15-架构决策记录adr)
16. [架构治理](#16-架构治理)
17. [新功能开发蓝图](#17-新功能开发蓝图)
18. [重构规划建议（Refactoring Roadmap）](#18-重构规划建议refactoring-roadmap)
19. [附录：术语、文件索引与维护约定](#19-附录术语文件索引与维护约定)

---

## 1. 架构检测与分析

### 1.1 技术栈检测

| 维度 | 检测结果 | 证据 |
|---|---|---|
| 语言 | C++11（强制，`CMAKE_CXX_STANDARD_REQUIRED`） | `CMakeLists.txt:5-6` |
| 构建系统 | CMake ≥ 3.10，静态库 `mgkl_mempool` | `CMakeLists.txt:1,22-33` |
| 平台 | Linux/POSIX（`mmap`/`munmap`、4 KiB 页假设、`sched_yield`、`__builtin_ctz`、GCC/Clang） | `src/detail/page_cache.cc:3,211-220`、`src/base/metadata_slab.cc:8`、`src/config/runtime_class_config.h:145` |
| 运行时依赖 | 仅 `Threads::Threads`（libpthread；此外依赖 libc/libstdc++） | `CMakeLists.txt:35-36` |
| 测试框架 | GoogleTest v1.12.0（C++11 可用的最后大版本），FetchContent | `CMakeLists.txt:59-68` |
| 基准工具 | 自研 harness + mimalloc v2.1.7 / jemalloc 5.3.0（可选拉取）+ bash 脚本 | `CMakeLists.txt:107-156`、`bench/` |
| 工具 | `pool_tune`（独立、零链接）、`workload_demo`、`runtime_adapt_demo` | `tools/` |
| 文档 | README（架构+性能史）、Doxygen 生成物（**已过期且未跟踪**） | `README.md`、`docs/html/`（3.9 MiB，含旧名 `Pool`/`pool.h`） |
| 构建开关/宏 | 编译宏 `MGKL_MEMPOOL_STATS`、`MGKL_MEMPOOL_QUARANTINE`；CMake 源码替换变量 `MGKL_MEMPOOL_TABLE_SRC`（非预处理宏） | `CMakeLists.txt:10-20,37-39` |

### 1.2 架构模式检测

代码实际呈现的是若干模式的**组合**，而不是教科书式单一模式：

1. **分层缓存链（Layered cache chain）**：`ThreadCache → CentralCache → PageCache → PageMap` 四层逐级回退，照搬 tcmalloc 的分配链路。
2. **门面（Facade）**：`include/mgkl_mempool/memory_pool.h` 中 `MemoryPool` 的 6 个静态方法，是唯一公共契约。
3. **组装根（Composition Root）**：`src/memory_pool.cc` 的匿名命名空间内 `AllocatorState` 按依赖顺序持有全部层，并绑定 TLS 槽位。
4. **按可见性分层的目录结构（Visibility Tiers）**：`README.md:257-263` 明确说明 `include/`（公共）/ `src/` 根（内部组装）/ `detail/`（分配链细节，无稳定性承诺）/ `base/`（共享稳定原语）/ `config/`（编译期+运行期策略接缝）。**这不是传统业务分层，而是可见性与稳定性的分层**。
5. **策略注入（Policy Injection）**：编译期通过 `ActiveLadder()` 链接期符号替换尺寸类表（`MGKL_MEMPOOL_TABLE_SRC`）；运行期通过不可变快照 + hazard pointer 更新尺寸类配置。
6. **不可变快照 + 危险指针（Immutable Snapshot + Hazard Pointer）**：`ClassConfigSnapshot` 发布/回收平面，最多 32 个快照槽、128 个类槽。
7. **离线分析器（Offline Analyzer）**：`tools/pool_tune.cc` 刻意不链接、不包含任何 `src/` 头文件，只消费版本化文本转储 `mgkl-pool-stats 2`。

**没有采用的模式**：没有虚拟接口/插件系统（C++11、热路径零虚调用）；没有事件总线；没有多实例对象（最新提交移除了 `Pool` 类，改为进程级单例 + TLS）；没有外部框架 DI 容器（依赖通过构造函数引用手工注入）。

### 1.3 依赖与包含关系分析结论

- `detail/` 内部是**有意不拆分**的闭环：各层共享 `Span` 契约、锁序与统计引用（`README.md:257-259`）。
- `config/runtime_class_config.h/.cc` 已从“配置数据”演变为**带并发协议的子系统**（`runtime_class_config` 与 `adaptive_class_policy` 合计 946 行），并形成依赖环：`size_class_table.cc:2,36` 依赖 `runtime_class_config.h` 的 `InitRuntimeClassConfig()`，而 `runtime_class_config.h:9` 又包含 `size_class_table.h` 并调用 `SizeClasses()`（`runtime_class_config.cc:305`）。
- `base/stats.h:10` 包含 `config/size_class_table.h`，存在 **base → config 的反向依赖**（仅为复用 `kMaxClasses`/`kSmallCells` 常量）。
- `memory_pool_internal.h` 是对测试/工具开放的后门（`SnapshotAllocatorStats`），不属于公共契约。

---

## 2. 架构总览

### 2.1 总体方法

`MemoryPool` 是一个**进程级、线程缓存型、页级回退的通用内存分配器**：

```text
应用代码
   │ static API（无 size 的 Deallocate、Reallocate、Aligned、Release、Dump）
   ▼
MemoryPool facade (memory_pool.cc)
   │ 进程级 AllocatorState：PageMap → PageCache → CentralCache；TLS 槽位持有每线程 ThreadCache
   ▼
ThreadCache（每线程，无锁）
   │ 76 个默认尺寸类，侵入式 LIFO 空闲链表，批量化 FetchRange/ReturnRange，32 槽重复释放隔离
   ▼
CentralCache（每类一把自旋锁）
   │ 从页缓存取 Span 并切分为对象；Span 全空闲时归还 PageCache
   ▼
PageCache（17 个大小桶，每桶一把互斥锁）
   │ 空闲 Span 缓存（同桶相邻合并），超过 8 MiB 空闲上限时按大块优先 munmap
   ▼
PageMap（无锁读、写者持锁的三级 4096 叉基数表）   MetadataSlab（mmap 固定记录分配器）
   │ 页号 → Span* 反向索引                         │ Span / 基数节点 / 线程统计块 / hazard 槽
   ▼
OS：mmap(MAP_PRIVATE|MAP_ANONYMOUS) / munmap
```

### 2.2 引导原则（代码中可见的约束）

| 原则 | 体现 |
|---|---|
| **单一真相源** | `Span` 由 PageCache 拥有；`PageMap` 是 `ptr → Span*` 的唯一反向索引；`README.md:34-35` |
| **单向锁序** | Central 自旋锁 → PageCache 桶锁 → PageMap 锁 → MetadataSlab 锁，单向且经 TSan 验证（`central_cache.h:5`、`README.md:36-37`） |
| **Span 归还条件** | 仅当 `free_count == object_count` 才回页缓存（`central_cache.cc:194-199`） |
| **malloc 语义失败** | 耗尽返回 `nullptr`，不抛异常不终止（`memory_pool.h:18`、`README.md:52`） |
| **显式契约违规即 abort** | 外来指针（`memory_pool.cc:74-77`）、同线程窗口内重复释放（`thread_cache.h:67-69`） |
| **编译期裁剪热路径开销** | `MGKL_MEMPOOL_STATS=0` 时所有计数编译为空操作、无原子指令（`stats.h:88-201`、`README.md:68`） |
| **数据驱动调参、主张可证伪** | 统计转储 → 离线分析 → 生成尺寸类表 → 重新构建；负结果保留在 README（`README.md:77-133,225-236`） |
| **元数据不得递归走本分配器** | 元数据只走 `mmap`、`MetadataSlab`、`std::map`/`std::vector`（系统堆），从不调用 `MemoryPool::Allocate` |

### 2.3 架构边界与强制方式

| 边界 | 强制手段 |
|---|---|
| 公共 API 只有 `memory_pool.h` | 唯一对外头；测试/工具直接包含 `src/` 内部头属于“白盒内部工具”，不承诺稳定 |
| `detail/` 无稳定性承诺 | 命名与 README 声明（`README.md:243-244`） |
| `pool_tune` 与库解耦 | 独立目标 `tools/pool_tune.cc`，不 include `src/`（`CMakeLists.txt:45-47`） |
| 平台边界 | Linux/POSIX 专用调用集中在 `page_cache.cc`、`metadata_slab.cc` 与少数字节序/内建函数处 |
| 单进程单实例 | `static AllocatorState g_state` + `thread_local ThreadCacheSlot`（`memory_pool.cc:50,170`） |
| 实验特性边界（**弱**） | `runtime_class_config` 与 `adaptive_class_policy` 目前直接编译进主库，无独立编译开关；仅靠运行时“实验性”文档标注 |

### 2.4 混合/变体说明

- 运行期类配置平面是**为实验目的叠加在静态梯形表之上的第二套快照体系**，而非替代关系：`InitRuntimeClassConfig()` 从 `SizeClasses()` 拷贝初始表（`runtime_class_config.cc:296-329`），此后 `SizeClassTable` 仅作为兜底/对照保留在测试与 demo 中（`tools/runtime_adapt_demo.cc:174`）。
- 页缓存是“分片 free-list + 区间反查 map + 同桶邻居合并”的混合结构，放弃了跨桶合并以保持单锁不变式（`page_cache.h:20-28`）。

---

## 3. 架构可视化

### 3.1 C4 上下文 / 容器视图

```mermaid
flowchart TB
    subgraph App["宿主进程 (Linux, C++11)"]
        User["应用 / 基准 / 工具代码"]
        subgraph Lib["mgkl_mempool 静态库"]
            Facade["MemoryPool 公共门面<br/>memory_pool.h / memory_pool.cc"]
            Chain["分配链<br/>detail/* + base/*"]
            Config["类配置与策略<br/>config/*"]
            Stats["统计子系统<br/>base/stats.h"]
        end
        TLS["TLS: ThreadCacheSlot<br/>+ ConfigHazardSlot"]
        User -->|"Allocate / Deallocate / Reallocate / Aligned / Release / DumpStats"| Facade
        Facade --> TLS
        Facade --> Chain
        Facade --> Config
        Facade --> Stats
        Chain --> Config
        Chain --> Stats
    end
    subgraph Offline["离线环境"]
        Demo["workload_demo"]
        Tune["pool_tune (独立可执行)"]
        Gen["生成的 ladder .cc"]
        Demo -->|"DumpStats v2 文本"| Tune
        Tune -->|"--emit-table"| Gen
        Gen -->|"MGKL_MEMPOOL_TABLE_SRC 构建输入"| Lib
    end
    OS["OS: mmap/munmap 匿名页 + 系统堆 (std::map/std::vector)"]
    Chain -->|"SystemAlloc / MetadataSlab"| OS
    Bench["mempool_bench<br/>system / pool / mimalloc / jemalloc"] --> Facade
```

### 3.2 组件依赖图（基于真实 `#include`）

```mermaid
flowchart BT
    pub["include/mgkl_mempool/memory_pool.h"]
    mp["src/memory_pool.cc"]
    mpi["src/memory_pool_internal.h"]
    tc_h["detail/thread_cache.h"]
    tc_cc["detail/thread_cache.cc"]
    cc_h["detail/central_cache.h"]
    cc_cc["detail/central_cache.cc"]
    pc_h["detail/page_cache.h"]
    pc_cc["detail/page_cache.cc"]
    pm_h["detail/page_map.h"]
    pm_cc["detail/page_map.cc"]
    stats["base/stats.h"]
    span["base/span.h"]
    slab["base/metadata_slab.h/.cc"]
    common["base/common.h"]
    units["base/bytes_units.h"]
    sct_h["config/size_class_table.h/.cc"]
    ladder["config/size_class_ladder.h"]
    defladder["config/size_class_table_default.cc"]
    rcc_h["config/runtime_class_config.h"]
    rcc_cc["config/runtime_class_config.cc"]
    acp["config/adaptive_class_policy.h/.cc"]
    mp --> pub & mpi & stats & rcc_h & tc_h & cc_h & pc_h & pm_h
    mpi --> stats
    tc_h --> common & stats & rcc_h & cc_h
    tc_cc --> tc_h
    cc_h --> common & span & stats & sct_h
    cc_cc --> cc_h & pc_h & pm_h & rcc_h & span
    pc_h --> common & slab & span & stats & pm_h
    pc_cc --> pc_h
    pm_h --> common & slab & span
    pm_cc --> pm_h
    stats --> slab & sct_h
    common --> units
    sct_h --> common
    sct_h -. ".cc" .-> rcc_h
    sct_h -. ".cc" .-> ladder
    ladder --> sct_h
    defladder --> ladder & common
    rcc_h --> common & sct_h
    rcc_cc --> rcc_h & slab
    acp --> stats & rcc_h
```

> 注意两处关键事实：`stats.h → size_class_table.h` 造成 **base → config** 的向上依赖；`size_class_table.cc ↔ runtime_class_config.*` 构成配置层的**模块级双向依赖**（初始化引导 + 初始快照构建）。

### 3.3 分配热路径时序（ThreadCache 命中 → 逐级回退 → mmap）

```mermaid
sequenceDiagram
    participant App as 调用方
    participant MP as MemoryPool facade
    participant TC as ThreadCache
    participant CC as CentralCache
    participant PC as PageCache
    participant PM as PageMap
    participant SL as MetadataSlab
    participant OS as mmap
    App->>MP: Allocate(size)
    MP->>TC: ThisThreadCache().allocate(size)
    TC->>TC: ClassConfigRead pin; ClassOf(size)
    alt 小对象且 cls_[id].head != nullptr (快路径)
        TC->>TC: pop head; QuarantineDrop; OnAlloc/OnUncached
        TC-->>App: 指针
    else 小对象且本地链表为空
        TC->>CC: FetchRange(class_id, &count)
        CC->>CC: lock class atomic_flag
        alt 该类无可用 Span
            CC->>PC: AllocateSpan(pages)
            alt 桶内命中可用 Span
                PC->>PM: (若切分) SetRange(tail)
            else 桶全部未命中
                PC->>OS: mmap(npages * 4 KiB)
                PC->>SL: spans_.Acquire()
                PC->>PM: SetRange(span)
            end
            PC-->>CC: Span*
            CC->>CC: 切分对象成侵入式链表; LinkSpan; PinClassId
        end
        CC-->>TC: 对象批链表 + count
        TC->>TC: pop 1; 其余挂入 cls_ 链表
        TC-->>App: 指针
    else 大对象 (> kMaxBytes)
        TC->>CC: AllocateLarge(size)
        CC->>PC: AllocateSpan(pages)
        PC-->>CC: Span* (标记 kLargeClass, object_size=size)
        CC-->>App: span->base
    end
```

### 3.4 释放路径时序

```mermaid
sequenceDiagram
    participant App as 调用方
    participant MP as MemoryPool facade
    participant PM as PageMap
    participant TC as ThreadCache
    participant CC as CentralCache
    participant PC as PageCache
    App->>MP: Deallocate(p)
    MP->>PM: GetSpan(p)  (无锁 acquire 读)
    alt span == nullptr
        MP->>MP: fprintf + abort (外来指针)
    else size_class == kLargeClass
        MP->>TC: DeallocateLarge(p)
        TC->>TC: QuarantineClaim 检测重复释放
        TC->>CC: DeallocateLarge(p)
        CC->>PM: GetSpan(p)
        CC->>PC: DeallocateSpan(span) (尝试同桶合并; >8 MiB 触发 TrimTo→munmap)
    else 小对象
        MP->>TC: DeallocateSpan(p, size_class)
        TC->>TC: QuarantineClaim; push cls_[id]; ShouldReturnToCentralCache?
        opt size > ClassCeilingFast(id)
            TC->>CC: ReturnRange(head, tail, count, id)
            CC->>PM: 每个对象 GetSpan(node)
            CC->>CC: 归还对象到 span->free_list; free_count++
            opt free_count == object_count
                CC->>PC: DeallocateSpan(span); UnpinClassId
            end
        end
    end
```

### 3.5 Span 生命周期状态图

```mermaid
stateDiagram-v2
    [*] --> FreeInPageCache: AllocateSpan 新 mmap / 切分余量 / 合并后归还
    FreeInPageCache --> CentralListed: CreateSpanLocked 切分对象, free_list 非空, PinClassId
    FreeInPageCache --> LargeInUse: AllocateLarge 标记 kLargeClass
    CentralListed --> CentralListed: FetchRange/ReturnRange 后 free_list 仍非空
    CentralListed --> CentralExhausted: FetchRange 取空 free_list, UnlinkSpanLocked
    CentralListed --> FreeInPageCache: ReturnRange 使 free_count == object_count, Unlink, UnpinClassId, DeallocateSpan
    CentralExhausted --> CentralListed: ReturnRange 部分归还, was_empty 时 LinkSpanLocked
    CentralExhausted --> FreeInPageCache: ReturnRange 归还全部剩余对象, UnpinClassId, DeallocateSpan
    LargeInUse --> FreeInPageCache: DeallocateLarge, free_count = 1, DeallocateSpan
    FreeInPageCache --> [*]: TrimTo / ReleaseFreeMemory, ClearRange + munmap + slab Release
```

### 3.6 数据流：统计、调参与运行期自适应

```mermaid
flowchart LR
    subgraph Runtime["进程内"]
        TC["ThreadStats<br/>每类 10 个 relaxed 原子计数<br/>每线程 10 KiB"]
        PS["PoolStats::Snapshot<br/>retired_ 永久和 + live_ 遍历<br/>+ 全局低频率事件"]
        MO["MemoryPool::DumpStats<br/>mgkl-pool-stats 2 文本"]
        CONS["AdaptiveClassPolicy::Observe<br/>窗口差分 → 插入/删除动态类"]
        RCC["RuntimeClassConfig<br/>Upsert/Remove → 新快照发布"]
    end
    subgraph Out["进程外"]
        TUNE["pool_tune<br/>独立解析 + 建议 + --emit-table"]
        SRC["生成的 ladder 源文件"]
    end
    TC -->|"Accumulate"| PS
    PS --> MO
    PS --> CONS
    CONS -->|"AddClassWithDerivedPolicy / RemoveClassById"| RCC
    MO --> TUNE
    TUNE --> SRC
    SRC -->|"CMake: MGKL_MEMPOOL_TABLE_SRC"| Runtime
```

---

## 4. 核心架构组件

### 4.1 公共门面 `MemoryPool`

- **位置**：`include/mgkl_mempool/memory_pool.h`（84 行）；实现 `src/memory_pool.cc:185-261`。
- **职责**：6 个静态方法：`Allocate`、`Deallocate`（无 size）、`Reallocate`、`AllocateAligned`、`ReleaseFreeMemory`、`DumpStats`。保证最小 8 字节对齐、大对象页对齐、OOM 返回 `nullptr`、0 字节分配最小对象、契约违例 abort。
- **边界**：不含任何内部类型（仅 `<cstddef>`）；不暴露 `Span`/`StatsSnapshot`/配置类型。`DumpStats` 是库唯一面向调参管线的“侧门”。
- **交互**：全部转发到 `g_state`；`DumpStats` 额外读取 `ClassConfigRead` 快照以写出每类元数据。
- **演进**：新增能力的唯一正确入口是修改该头 + 契约测试；`AllocateAligned`/`Reallocate` 就是后期按此方式加入的（`ce3d36f`）。

### 4.2 进程级组装根 `AllocatorState` + TLS 槽位 `ThreadCacheSlot`

- **位置**：`src/memory_pool.cc:26-182`（匿名命名空间内部结构，不可实例化）。
- **职责**：
  - `AllocatorState`：按依赖顺序内嵌 `PageMap`、`PoolStats`、`PageCache(page_map, stats)`、`CentralCache(pages, stats)`；承载 `Allocate/Deallocate/Reallocate/AllocateAligned/ReleaseFreeSpans/SnapshotStats`。
  - `ThreadCacheSlot`：`alignas(ThreadCache)` 原始存储 + 懒构造（placement new）+ 线程退出显式析构；构造时故意创建一次 `ClassConfigRead` 以调整 TLS 析构顺序（`memory_pool.cc:31-34`）。
  - 启动钩子：`RuntimeHookBootstrap` 注册 `ResetClassStatsHook`（`memory_pool.cc:172-182`）。
- **交互**：`Deallocate` 先查 `PageMap`（无锁）判定大小类或大对象，再把 class id 传入 `ThreadCache::DeallocateSpan`；`Reallocate` 直接读 `span->object_size` 作为旧容量；`AllocateAligned` 走 `central.AllocateLarge(total)` 过分配后内部对齐，并回写 `span->object_size = size`（`memory_pool.cc:138-150`）。
- **演进点**：该结构目前不能多实例化，导致测试只能操作全局状态；将其提取为可实例化的 `Allocator` 类是重构重点（见 §18 R2）。

### 4.3 `ThreadCache`（每线程对象缓存）

- **位置**：`src/detail/thread_cache.h`（174 行，含内联快路径）、`thread_cache.cc`（124 行）。
- **职责**：每尺寸类 LIFO 侵入式空闲链表；小批量从 CentralCache 取对象，超过 `ClassCeilingFast(id)` 时按策略归还（保留 `max(count/4, 1)`，其余返回）；线程退出时全量 flush；同线程重复释放隔离（32 槽哈希表）。
- **内部结构**：
  - `FreeClass { void* head; size_t size; }` 数组 `cls_[128]`（头尾同缓存行，`thread_cache.h:153-161`）。
  - 构造时向 `PoolStats::RegisterThread()` 注册 `ThreadStats* local_`。
  - 快路径 `allocate(size)` 内联在头文件：`ClassConfigRead` → `ClassOf(size)` → 链表 pop → 统计；慢路径 `AllocateSlow`/`FetchFromCentralCache` 在 `.cc`。
  - 隔离表：`std::array<void*, 32> quarantine_`，哈希 `(ptr >> 3) * 64-bit 常量 >> 59 & 31`，冲突只失去检测能力不产生误报（`thread_cache.h:117-140`）。
- **交互**：持有 `CentralCache&`、`PoolStats&`、`ThreadStats*`；由 `ThreadCacheSlot` 拥有。调用 Central 时仅通过 `FetchRange`/`ReturnRange`/`AllocateLarge`/`DeallocateLarge`。
- **演进**：`Deallocate(void*, size_t)`（`thread_cache.h:82-90`）只有测试直接调用，门面路径使用 `DeallocateSpan`；free 路径的 ceiling 策略经稳定描述符数组读取，batch 仍在 `FetchRange` 中经快照读取，两者都可被运行期配置替换。

### 4.4 `CentralCache`（每类 Span 切分与批量中转）

- **位置**：`src/detail/central_cache.h`（54 行）、`central_cache.cc`（214 行）。
- **职责**：每个 class id 维护一把 `std::atomic_flag` 自旋锁和活动 Span 单链表 `spans_[id]`；`FetchRange` 从首个活动 Span 批量摘取对象，没有活动 Span 时 `CreateSpanLocked` 向 PageCache 申请 Span、按类大小切分对象链、挂链并 `PinClassId`；`ReturnRange` 逐个对象反查 `PageMap` 归还到所属 Span，Span 全空闲时解除挂链并回 PageCache + `UnpinClassId`；`AllocateLarge` 直接申请整 Span 并标记 `kLargeClass`。
- **交互**：构造时从 `PageCache` 取 `page_map()` 引用；`FetchRange` 与 `CreateSpanLocked` 各构造一次 `ClassConfigRead` 读取 `SizeOf/Batch/Pages`（`FetchRange:79-80`、`CreateSpanLocked:21-23`，慢路径上会嵌套 pin 两个槽）；`ReturnRange` 入口构造临时 `CurrentClassConfig()` 仅检查 `ValidId(size_class)`。
- **演进**：类锁为自旋 + `yield`；可替换为更公平锁或按类分片；Span 链表操作目前是手工指针手术（重构候选 R10）。

### 4.5 `PageCache`（分片空闲 Span 缓存 + 系统页回收）

- **位置**：`src/detail/page_cache.h`（83 行）、`page_cache.cc`（221 行）。
- **职责**：17 个桶按 Span 页数 8 页粒度分桶（`BucketIndex(npages)` 取 `log2(npages >> 3)`，上限 16）；每桶独立 `mutex`、`std::map<size_t, Span*> free_spans`（页数→链表头）与 `std::map<void*, Span*> free_by_base`（同桶相邻合并用）。
  - `AllocateSpan(npages)`：从起始桶向上逐桶查找 `lower_bound(npages)`，最多同时持一把桶锁；切分余量 Span（从 `spans_` slab 取记录并 `PageMap::SetRange`），失败则回退不切分；全桶未命中时**在锁外** `mmap` 新内存，再建记录与映射。
  - `DeallocateSpan(span)`：仅当右侧邻居 Span 合并后仍落在同桶时才合并（`BucketIndex(span->pages + next_span->pages) == b`），合并时 `ClearRange(next)`→扩展→`SetRange(span)`→释放 next 记录；挂入空闲链后若 `free_bytes_ > 8 MiB` 触发 `TrimTo`。
  - `TrimTo(keep_bytes)`：从最大桶向小桶、每桶从最大 Span 开始 `UnlinkFree → ClearRange → munmap → OnMunmap → slab Release`。
- **数据**：`std::atomic<size_t> free_bytes_`；`MetadataSlab spans_{sizeof(Span)}`（页缓存拥有全部 Span 记录）。
- **演进**：同桶合并限制的设计背景见 `page_cache.h:20-28`；同尺寸大对象竞争与线程本地 Span stash 见 `README.md:277-279`；按大小类 O(1) 桶是重构建议（R12）。这些属于 P2 性能优化而非纯结构重构。

### 4.6 `PageMap`（页号 → Span* 三级基数索引）

- **位置**：`src/detail/page_map.h`（72 行）、`page_map.cc`（117 行）。
- **内部结构**：4096 叉；`root_[4096]`（32 KiB，内嵌）→ `Node`（`kids[4096]`，来自 `nodes_` slab）→ `Leaf`（`slots[4096]`，来自 `leaves_` slab）；覆盖 36 位页号（48 位用户地址）。
- **读路径**：`GetSpan(block)` 三级 `memory_order_acquire` 原子读，无锁，无分配（`page_map.h:33-47`）。
- **写路径**：`SetRange`/`ClearRange` 持 `mutex_`；`SetRange` 先做完整 preflight 建好所需叶节点，任一失败立即返回 `false` 且不发布任何槽位（保证 OOM 原子性，`page_map.cc:47-90`）；发布用 `release` 存储。内部节点永不释放（已知限制，`README.md:280-281`）。
- **演进**：节点尺寸（每叶 32 KiB）与 48-bit 地址假设可参数化；回收空叶节点可作为可选能力。

### 4.7 `MetadataSlab`（固定记录分配器）

- **位置**：`src/base/metadata_slab.h`（65 行）、`metadata_slab.cc`（66 行）。
- **职责**：所有元数据（`Span`、PageMap 节点/叶、`ThreadStats` 块、hazard 槽）统一使用 mmap 支撑的固定大小记录分配器；自锁（`std::mutex`），64 KiB 块 bump 分配，释放记录回单向 free list；块永不归还 OS。
- **交互**：锁序中处于最末（被 PageMap、PageCache、PoolStats、RuntimeClassConfig 在持有上层锁时调用）。是“元数据不递归走本分配器”原则的实现基础。
- **注意**：`PoolStats::threads_`、`PageCache::spans_`、`PageMap::nodes_/leaves_`、`HazardSlab()` 各自一个独立实例，因此 slab 之间不共享锁，但 `Span` 与 PageMap 节点仍可能经上层锁序串行。

### 4.8 `Span` 元数据实体

- **位置**：`src/base/span.h:14-27`。
- **字段**：`base`、`pages`、`object_size`、`object_count`、`free_count`、`free_list`、`size_class`、`next`、`prev`（双用链表指针，语义取决于所属容器：Central 类链表 / PageCache 桶空闲链表）。
- **不变量**：由 PageCache 拥有并通过 slab 复用；空闲时 `object_size/object_count` 可过期；PageMap 是唯一反向索引；`size_class == SizeClassTable::kLargeClass` 表示大对象 Span（`object_count=1`）。
- **演进**：`next/prev` 双语义与字段可变性使状态外理解困难，建议引入生命周期状态与 `SpanList` 封装（R10）。

### 4.9 尺寸类配置子系统

#### `SizeClassTable` / `SizeClassLadder` / `ActiveLadder`

- **位置**：`config/size_class_table.h`（92 行）、`size_class_table.cc`（42 行）、`size_class_ladder.h`（31 行）、`size_class_table_default.cc`（50 行）。
- **职责**：链接期静态表。`SizeClassLadder` 是纯数据结构（`sizes/batch/ceiling/pages`）；`ActiveLadder()` 仅有一个翻译单元定义（默认几何阶梯或 `MGKL_MEMPOOL_TABLE_SRC` 注入的生成文件）。`SizeClassTable` 构造时从 `ActiveLadder()` 拷贝并预计算 `index[129]`（≤1 KiB 的 8 字节网格查找，>1 KiB 二分）。默认阶梯从 8 B 到 256 KiB 共 **76 个类**，`size_class_table_default.cc:10-46`；表定义在命名空间静态对象 `g_sizeClassTable`（`size_class_table.cc:31`）。
- **约束**：`kMaxClasses=128`、`kNoClass=kLargeClass=128`（`size_class_table.h:21-25`）；默认策略公式：`span_pages = max(ceil(size/4K), 8)`（≤32 KiB 时）、`batch = min(TransferCount(size), slots)`、`ceiling = CacheCeiling(size)`（`base/common.h:46-81`）。
- **演进点**：这是“构建期策略接缝”的核心设计；但表构造与运行期快照存在重复（见 §5.3 债务 D2）。

#### `RuntimeClassConfig` / `ClassConfigSnapshot` / `ClassConfigRead` / `ConfigHazardSlot`

- **位置**：`config/runtime_class_config.h`（282 行）、`.cc`（479 行）。
- **职责**：
  - `ClassConfigSnapshot`：不可变配置快照（`generation`、`active[]` 按 size 排序的 `{class_id,size}`、每 id 的 `sizes/batch/ceiling/pages/dynamic` 描述符、`index[]` 小尺寸网格、`next_class_id` 高水位）。`ClassOf` 与静态表同构（网格 + 二分）。
  - `ClassConfigRead`：RAII hazard pin。按线程从 `ConfigHazardSlot`（每线程最多 8 个槽，`used_mask` 位图分配）取一个槽，`seq_cst` 发布当前快照地址并复检；析构清槽。重配置时新快照从 32 个静态快照槽中挑选“既非当前、也未被任何 hazard 槽引用”的槽复用，拷贝后 `generation+1` 并 `seq_cst` 发布。
  - `RuntimeClassConfig`：控制面 API（`AddClassWithDerivedPolicy`、`UpsertClass`、`RemoveClassById/Size`、`PinClassId/UnpinClassId`、`SetClassStatsResetHook`、查询统计）。`ConfigMutex` 串行化写者；类 id 槽在 live span 计数归零、无 pinned 快照引用、且不在当前 active 列表时才可回收复用，复用前通过回调重置该类统计。
  - `g_class_descriptors[128]`：稳定的描述符数组（保存 size/batch/ceiling/pages），当前热路径仅通过 `ClassCeilingFast` 读取 `ceiling`（`runtime_class_config.h:115-119`）；在 `UpsertLocked` 中直接写入（`runtime_class_config.cc:214-217`）。
  - 统计重置回调由 `memory_pool.cc:172-182` 在全局启动对象里注册，避免 `config` 直接依赖 `PoolStats`。
- **交互**：分配路径 `ThreadCache::allocate` 每次构造 `ClassConfigRead`（hazard pin）；释放路径 `DeallocateSpan`/`DeallocateLarge` 不 pin 快照，前者经 `ClassCeilingFast` 直接读稳定描述符数组（`Deallocate(void*, size_t)` 仅测试路径会构造 `ClassConfigRead`）；`CentralCache::FetchRange/CreateSpanLocked` 构造快照读取，`ReturnRange` 仅用临时 `ValidId` 校验；`DumpStats` 读取快照枚举 `KnownClassCount()`；`AdaptiveClassPolicy` 调用控制面 API。
- **限制（已知）**：32 快照槽、128 类槽（`runtime_class_config.cc:16`、`ClassConfigSnapshot::kMaxSlots`）；全部槽被 pin/活跃时优雅失败返回 `false`；每线程最多 8 个并发 pin，耗尽直接 `std::abort()`（`runtime_class_config.h:140-148`）。

#### `AdaptiveClassPolicy`

- **位置**：`config/adaptive_class_policy.h`（54 行）、`.cc`（131 行）。
- **职责**：窗口式控制器。输入相邻两个 `StatsSnapshot` 的差分；若某活动类分配样本 ≥ `min_samples(500)` 且内部浪费比 ≥ 5%（且平均请求落在前一活动类与本类之间），选 `waste × requested_bytes` 得分最高者，按平均请求向上 8 对齐插入新类；策略插入的动态类连续 `cold_windows(2)` 个窗口分配数 ≤ 8 则请求移除。
- **实际使用方**：只有 `tools/runtime_adapt_demo.cc` 与 `tests/test_runtime_config.cc`；主库虽编译了它的 `.cc`（`CMakeLists.txt:30`），但生产路径不调用它。

### 4.10 统计子系统

- **位置**：`src/base/stats.h`（368 行）。
- **结构**：
  - `StatsSnapshot`：纯数据 10 个 `uint64[128]` 数组 + 10 个池级标量（`sizeof` 为 10,320 B，约 10.1 KiB，常在栈上按值传递）。
  - `ThreadStats`：每类 10 个 `std::atomic<uint64_t>` 打包成 `PerClass`（80 B/类，`sizeof` 为 10,240 B，即 10 KiB/线程）；稳态仅属主线程写（relaxed add），`Snapshot` 与 `ResetClass` 在 `PoolStats::mutex_` 下读取/写入其他线程的计数器（原子操作保证无数据竞争）。`cached_peak` 是“线程内历史峰值”，聚合取 max 而非 sum。
  - `PoolStats`：`retired_` 永久和（线程退出时把其 `ThreadStats` 合并进来再释放回 slab）+ `live_` 指针列表 + `mutex_`；保留少量共享原子标量（large、span、mmap 事件）。`RegisterThread` 永不失败：slab 耗尽时退回共享 `fallback_`（有竞态，仅 OOM 时）。
- **控制**：`MGKL_MEMPOOL_STATS=0` 时所有 `On*`/`Accumulate` 内联为空。`ResetClass(id)` 在类槽回收时清零 retired + 所有 live 线程块中的该 id 计数。
- **演进**：快照语义是“近似瞬时”（relaxed 聚合），`test_runtime_config.cc:289-291` 明确接受这一点；`ThreadStats` 体积较大（计入每线程内存），是 R14 的优化候选。

### 4.11 工具与基准

| 组件 | 位置 | 职责 | 与库的关系 |
|---|---|---|---|
| `workload_demo` | `tools/workload_demo.cc`（243 行） | 通过公共 API 跑合成负载并 `DumpStats` | 仅链接公共库 |
| `pool_tune` | `tools/pool_tune.cc`（513 行） | 独立解析 dump v2，输出证据引用建议，`--emit-table` 生成 `ActiveLadder()` 源文件 | **完全不链接/不包含 src** |
| `runtime_adapt_demo` | `tools/runtime_adapt_demo.cc`（299 行） | static vs adaptive 分阶段 A/B；统计 waste、策略耗时、lookup ns | 使用 `memory_pool_internal.h` + config 内部头 |
| `mempool_bench` | `bench/bench.cc`（328 行） | 跨分配器 harness（system/pool/mimalloc/jemalloc），单进程单配置隔离 RSS | 公共 API + 可选后端 |
| `run_bench.sh` / `compare.sh` | `bench/` | 多轮中位数、绑核、retain 策略均衡器 | 进程外脚本 |

---

## 5. 架构分层与依赖

### 5.1 目录层级与期望依赖规则

| 层级 | 目录 | 稳定性承诺 | 允许依赖 | 实际依赖（检查结果） |
|---|---|---|---|---|
| L0 公共契约 | `include/mgkl_mempool/` | 稳定 | 仅标准库 | 仅 `<cstddef>` |
| L1 内部原语 | `src/base/` | 共享稳定原语 | 标准库 + L0；**不应依赖 config/detail** | **违反**：`stats.h:10 → config/size_class_table.h` |
| L2 策略配置 | `src/config/` | 编译期/运行期策略 | `base`、自身 | 内部双向：`size_class_table.cc → runtime_class_config.h`；`adaptive_class_policy` 实为工具策略 |
| L3 分配链细节 | `src/detail/` | 无稳定性承诺 | `base`、`config` | 合规（但热路径直接耦合全局运行期配置） |
| L4 组装与门面 | `src/memory_pool.cc`、`memory_pool_internal.h` | 内部 | 全部 | 合规（`memory_pool_internal.h` 是测试/工具后门） |
| 外部 | `tests/`、`tools/`、`bench/` | 不承诺 | 公共 API 或白盒内部头 | `test_thread_cache.cc` 使用 ODR 级桩 + `#define private public` |
| 独立工具 | `tools/pool_tune.cc` | 仅依赖 dump v2 文本格式 | 标准库 | 刻意的防腐层 |

### 5.2 锁序与并发边界

**分配链锁序（声明于 `central_cache.h:5`，README 声称经 TSan 验证）**：

```text
CentralCache class spinlock (atomic_flag)          // FetchRange / ReturnRange / CreateSpanLocked
  → PageCache bucket mutex (17 个之一)               // 同一时刻最多一把桶锁
      → PageMap mutex                                // SetRange / ClearRange
          → MetadataSlab mutex (spans_ / nodes_ / leaves_)  // 最末，从不回调
```

**控制面锁序（需在重构时显式文档化，当前未集中声明）**：

```text
RuntimeClassConfig::ConfigMutex
  → ClassConfigRead 构造（hazard TLS；线程首次使用时先取 HazardSlab mutex 再取 HazardMutex via RegisterHazardSlot，二者互不嵌套但此处均位于 ConfigMutex 之下）
  → HazardMutex（FindReusableSnapshotLocked / RemainingClassSlots / SnapshotCount）
  → PoolStats::mutex_（经 ResetReusedClassStats 钩子 → stats.ResetClass）
ConfigMutex 不进入分配链锁；PoolStats::mutex_ → MetadataSlab(threads_) 仅单向
```

**无锁路径**：`PageMap::GetSpan`（acquire 读）、`ThreadCache` 自身为空闲链表（单线程独占）、`ClassConfigRead` 快照读（hazard + 原子加载）、`free_bytes_`/统计计数（relaxed 原子）。

**未发现循环锁依赖**；但控制面锁序未在头文件中集中说明，是维护风险。

### 5.3 循环依赖与架构债务清单

| 编号 | 债务 | 证据 | 影响 |
|---|---|---|---|
| D1 | `base → config` 反向依赖 | `base/stats.h:10`（仅为 `kMaxClasses`、`kSmallCells` 常量） | 稳定原语层被策略层绑死；无法独立演化 stats |
| D2 | 三套并存的类配置真相 | `SizeClassTable`（`size_class_table.h:19-78`）、`ClassConfigSnapshot`（`runtime_class_config.h:19-93`）、`g_class_descriptors`（`runtime_class_config.cc:12,214-217`） | `ClassOf`/索引构建在 `SizeClassTable` 与 `ClassConfigSnapshot` 各一份；pages/slots/batch 派生在默认 ladder（`size_class_table_default.cc:33-42`）与运行期 Add（`runtime_class_config.cc:340-351`）各一份，二者共同调用 `common.h:46-81` 的 TransferCount/CacheCeiling |
| D3 | 跨翻译单元静态初始化顺序隐式契约 | `g_sizeClassTable`（`size_class_table.cc:31`）、`g_runtime_config_bootstrap`（`size_class_table.cc:33-40`）、`g_state`（`memory_pool.cc:170`）、`g_runtime_hook_bootstrap`（:176-182） | 当前靠惰性初始化（`ClassConfigRead` 构造中 `InitRuntimeClassConfig()`）与构造顺序巧合成立；在静态初始化阶段使用 `MemoryPool` 未定义 |
| D4 | 非原子的描述符热更新 | `g_class_descriptors` 写入（`runtime_class_config.cc:214-217`），无同步读（`runtime_class_config.h:117-119`） | 未显式原子化；正确性依赖“槽隔离前置条件（live span/快照 pin）+ 发布顺序”的隐式推理，脆弱且难以静态证明 |
| D5 | 实验配置平面进入生产热路径 / 核心库 | 分配路径每次构造 `ClassConfigRead`（lookup 约 +5 ns/alloc，`README.md:129-131`；free 路径不 pin）；`adaptive_class_policy.cc` 编进主库（`CMakeLists.txt:30`） | 生产形态 `STATS=0` 仍付 hazard pin 成本；实验代码与核心同目录同库 |
| D6 | `ThreadCache` 测试桩依赖 ODR 替换与私有访问 | `test_thread_cache.cc:11-13`（`#define private public`）、:43-108（测试 TU 自行定义 `CentralCache` 成员），`CMakeLists.txt:76-85` 重复列出源文件子集 | 任何 `CentralCache` 接口或 `ThreadCache` 布局变化都会破坏测试；无法用正常链接隔离 |
| D7 | 全局单例使测试互相污染 | `test_runtime_config.cc:172-196` 永久插入 50008 类；:318+ 填满 128 类槽；用例依赖 gtest 顺序 | 测试顺序敏感、难以并行；无法为单用例构造干净分配器 |
| D8 | 构建包含目录泄漏 | `CMakeLists.txt:8` 全局 `include_directories(include src)` | 消费者目标继承 `src/` 内部头路径；无 `install`/`export` |
| D9 | 文档/仓库卫生 | `README.md:3` 仍写 "~1,400-line"（现 `include+src` 3,242 行）；`docs/html/` 3.9 MiB 为旧命名（`Pool`/`pool.h`）生成物且未跟踪；无 `.gitignore` | 误导读者；仓库噪声 |
| D10 | 方法命名不一致 | `thread_cache.h` 的 `allocate/DeallocateSpan/DeallocateLarge` 为 lowerCamel，其余类多数 PascalCase（README 声称 Google 风格） | 风格漂移 |
| D11 | OOM 契约不完整 | `RegisterThreadHazardSlot` 在 slab 耗尽时 `std::abort()`（`runtime_class_config.cc:285-294`）；hazard 槽 8 个耗尽 `std::abort()`（`runtime_class_config.h:140-148`） | 与“耗尽返回 nullptr 不终止”的公共契约在首次线程配置读取路径上不一致 |
| D12 | 忽略合并后 `SetRange` 返回值（release） | `page_cache.cc:157-159` `(void)mapped; assert(mapped);` | 当前因叶子已存在而不会失败，但属于隐性前提，值得显式处理 |

---

## 6. 数据架构

### 6.1 领域模型与实体关系

```mermaid
erDiagram
    SPAN {
        void* base
        size_t pages
        size_t object_size
        size_t object_count
        size_t free_count
        void* free_list
        size_t size_class
        Span* next
        Span* prev
    }
    PAGE_MAP {
        Node* root[4096]
        mutex mutex_
        MetadataSlab nodes_
        MetadataSlab leaves_
    }
    PAGE_CACHE_BUCKET {
        mutex mutex
        map free_spans
        map free_by_base
    }
    CENTRAL_CLASS {
        atomic_flag lock
        Span* spans
    }
    THREAD_CACHE {
        FreeClass cls[128]
        void* quarantine[32]
        ThreadStats* local
    }
    CLASS_DESCRIPTOR {
        uint32_t size
        uint8_t batch
        uint16_t ceiling
        uint16_t pages
    }
    CONFIG_SNAPSHOT {
        uint32_t generation
        ActiveEntry active[128]
        descriptors[128]
        uint16_t next_class_id
    }
    THREAD_STATS {
        PerClass counters[128]
    }
    PAGE_MAP ||--o{ SPAN : "每一页槽位指向 Span"
    PAGE_CACHE_BUCKET ||--o{ SPAN : "cached free span 链表"
    CENTRAL_CLASS ||--o{ SPAN : "active span 链表(仅 free_list 非空)"
    SPAN ||--o{ OBJECT : "free_list 切分对象"
    THREAD_CACHE ||--o{ OBJECT : "每类缓存对象, 指针反查 Span"
    THREAD_CACHE }o--|| THREAD_STATS : "local_ 指针"
    CONFIG_SNAPSHOT ||--o{ CLASS_DESCRIPTOR : "per class id"
    SPAN }o--|| CLASS_DESCRIPTOR : "size_class id"
```

### 6.2 数据访问模式

| 数据 | 访问模式 | 并发模型 |
|---|---|---|
| `ptr → Span*` | `PageMap::GetSpan` 三级 acquire 读；`SetRange/ClearRange` 写者独占 | 无锁读 + 写互斥；release/acquire 发布 |
| Span 记录 | 页缓存 slab 批量分配/释放；`next/prev` 作为侵入式链节点 | 容器锁保护；`free_count` 等字段在 Central 自旋锁下变更 |
| 对象空闲链表 | 指针嵌入已释放对象本身（`*reinterpret_cast<void**>(p)`） | ThreadCache 单线程独占；Central 类锁保护其在 span 内的链 |
| 尺寸类描述符 | 快照内按值数组；`g_class_descriptors` 按 id 直接索引（free 路径 ceiling） | 快照不可变 + hazard pin；描述符数组见 D4 |
| 统计计数 | 每线程 `std::atomic` relaxed；快照时全局互斥汇总 | owner-write / snapshot-read；retired 合并 |
| 元数据记录 | `MetadataSlab` bump + free-list | 每 slab 自锁 |
| 转储格式 | `DumpStats` 文本 `mgkl-pool-stats 2`；`pool_tune` 线性解析 | 进程外文件 |

### 6.3 转换与映射

1. **size → class id**：`ClassConfigSnapshot::ClassOf`（运行期）：`size > 256 KiB → kNoClass`；`size ≤ 1024` 查 `index[(size+7)/8]`；否则在按 size 排序的 `active[]` 上二分。`SizeClassTable::ClassOf`（构建期/测试）同构。
2. **class id → 策略**：快照 `SizeOf/Batch/Ceiling/Pages/Slots`；热路径 free 侧用 `g_class_descriptors[id].ceiling`。
3. **Span 切分**：`CentralCache::CreateSpanLocked` 在 `span->base` 上以 `size` 步长反向构建单向对象链（`central_cache.cc:36-45`）。
4. **Span → 对象映射**：对象指针直接送 `PageMap::GetSpan`（按 4 KiB 页向下取整），不需要对象头或 size 参数。
5. **ladder → 表 → 快照**：`ActiveLadder()` → `SizeClassTable`（`g_sizeClassTable` 静态构造）→ `InitRuntimeClassConfig()` 拷贝到快照 0 并构建 index。
6. **统计 → 转储**：`ThreadStats`（每线程）+ `retired_` + 池级标量 → `StatsSnapshot` → 文本行（large/spans/pages/每个 known class 一行，含 `size/batch/ceiling/slots` 元数据和 10 个计数器）。
7. **统计差分 → 策略**：`AdaptiveClassPolicy::Observe` 对相邻快照按 class id 求差分。

### 6.4 缓存策略

| 缓存 | 容量/上限 | 淘汰/回收 |
|---|---|---|
| ThreadCache 每类对象链 | `ceiling`（`CacheCeiling(size) ≤ 32 × batch` 或 64 KiB/size） | 超过 ceiling 归还约 3/4 至 Central；线程退出全量 flush |
| ThreadCache 隔离表 | 32 个固定槽 | 哈希覆盖；分配时清除对应槽 |
| CentralCache 活动 Span | 每类单链表，Span 大小来自类描述符 `pages`（默认/派生策略对小类至少 8 页；显式 `UpsertClass` 可指定其他值） | 全空闲 Span 归还 PageCache |
| PageCache 空闲 Span | 17 桶；全局空闲字节软上限 8 MiB | `TrimTo` 大块优先 `munmap`；`ReleaseFreeMemory` 即 `TrimTo(0)` |
| PageMap 基数节点 | 无上限，永不回收 | 无（已知限制） |
| MetadataSlab 块 | 64 KiB/块，永不归还 OS | 记录级 free list 复用 |
| 配置快照槽 | 32 个 | hazard 引用归零后复用（保留当前快照） |
| 配置类槽 | 128 个 id | 非活跃 + live span=0 + 无快照引用时可复用，复用前重置统计 |
| Hazard 槽 | 每线程 8 个 | RAII 位图分配/释放 |

### 6.5 验证与约束

- **公共入口校验**：`AllocateAligned` 校验对齐为 2 的幂与加法溢出（`memory_pool.cc:121-136`）；`Deallocate(nullptr)` 空操作（:69-72）；`Reallocate(nullptr, n)` 等同 `Allocate(n)`。
- **运行期类配置校验**：`UpsertLocked` 要求 `0 < size ≤ kMaxBytes`、8 字节对齐、`pages/batch/ceiling > 0`、`pages*4KiB ≥ size`（`runtime_class_config.cc:177-181`）；不可移除最后一个活动类（:246-248）。
- **内部不变量**：对齐 debug 断言（`thread_cache.h:55`、`thread_cache.cc:18`）、`CentralCache::ReturnRange` 断言 `span->size_class == size_class`（:182）、大对象断言 `free_count == 0`（:157）、`UnpinClassId` 计数下溢断言（`runtime_class_config.cc:377-379`）。
- **契约违例**：外来指针与检测到的同线程重复释放 `fprintf + abort`。

---

## 7. 横切关注点实现

### 7.1 安全模型（Authentication & Authorization 的替代物：内存安全与完整性）

本项目无认证/授权概念；安全维度是**内存安全与分配器完整性**：

- **指针来源校验**：`Deallocate`/`Reallocate` 先 `PageMap::GetSpan`，未知指针立即 abort（`memory_pool.cc:74-77,93-96`）。
- **重复释放检测**：同线程 32 槽直接映射哈希窗口，`free/alloc/free` 安全（分配时 `QuarantineDrop`）；跨线程或窗口外不检测（README 明示）。大对象与对齐路径同样覆盖（`thread_cache.h:92-102`、`tests/test_memory_pool.cc:391-499`）。
- **对齐保证**：所有返回指针 8 字节对齐（断言 + 契约测试 `alignment_contract_holds_for_every_return`）；大对象页对齐；`AllocateAligned` 过分配后内部对齐，free 仍通过所在 Span 工作。
- **边界**：编译宏 `MGKL_MEMPOOL_QUARANTINE=0` 可裁掉检测；Sanitizer 矩阵（ASan+UBSan、TSan）是外部验证手段（README 声称，仓库内无 CI 配置）。

### 7.2 错误处理与韧性

- **失败语义**：分配/映射失败返回 `nullptr`；不使用异常（虽然未显式 `-fno-exceptions`）。
- **OOM 回滚模式**：
  - `PageMap::SetRange` 先完整 preflight 叶节点再发布，失败不留脏槽（`page_map.cc:50-69`）；
  - `PageCache::AllocateSpan` 切分尾 Span 时若记录/映射失败，保持整 Span 返回；新映射若建记录/映射失败则 `munmap` 回收（`page_cache.cc:79-134`）；
  - `CentralCache::FetchRange` 创建 Span 失败返回 `nullptr` 且释放自旋锁（:96-100）。
- **退化**：`PoolStats::RegisterThread` 在 slab 耗尽时退回共享 `fallback_`（有竞态但避免崩溃）；运行期配置在快照/类槽耗尽或全部 pinned 时返回 `false` 而非破坏当前快照；`AdaptiveClassPolicy` 调用失败则返回“NoPolicyChange”或保持状态。
- **与韧性的张力**：hazard 槽注册/耗尽 `abort`（D11），见 §5.3。
- **诊断**：无日志框架；仅 abort 时写 `stderr` 消息（`mgkl: double free...` / `not pool memory`）。

### 7.3 日志与可观测性

- **计数器分层**：每线程 `ThreadStats`（relaxed 原子，无争用缓存行）+ `PoolStats` 共享低频率标量（large、span acquire/release、mmap/munmap 字节）。
- **聚合**：`PoolStats::Snapshot` 在互斥锁内合并 `retired_`、所有 live 线程块、共享标量；`AllocatorState::SnapshotStats` 再附加 `pages.free_bytes()` 与 `metadata_blocks()`。
- **输出**：`MemoryPool::DumpStats(path)` 写版本化文本 v2：`mgkl-pool-stats 2` 头 + `large`/`spans`/`pages` 行 + 每个已知类一行（含类策略元数据与 10 个计数器）。
- **内部观测 API**：`SnapshotAllocatorStats`（`memory_pool_internal.h`）供工具/测试直接取快照，不写文件。
- **离线分析**：`pool_tune` 将 dump 转成每类指标表与带证据引用的建议；`runtime_adapt_demo` 额外报告 waste、policy ms、alloc Mops、RSS、静态 vs 运行期 lookup ns。
- **性能方法学**：README 记录了三个已踩坑（单尺寸偏差、跨分配器页回收策略未均衡、workload 生成器 bug），`bench/compare.sh` 的 `REGIME=retain` 与 `bench/bench.cc` 的 per-process 隔离是其落地。
- **缺口**：无运行时 tracing/日志级别/外部 metrics 导出；无 CI 自动化基准回归；无 dump 字段 schema 文档（schema 隐含在实现与解析器中）。

### 7.4 输入校验

- 公共 API 边界校验集中在门面（对齐合法性、溢出、null）。
- 内部边界使用 `assert`（Debug 生效）+ 约定前置条件（`@pre` 注释，如 `MetadataSlab::Release`）。
- 运行期配置语义校验集中在 `UpsertLocked`；策略层对统计样本设最小样本门限（500）与浪费阈值（5%），低样本不做行为建议（README 规则）。

### 7.5 配置管理

| 配置来源 | 项目 | 机制 |
|---|---|---|
| CMake 缓存变量 | `MGKL_MEMPOOL_QUARANTINE`、`MGKL_MEMPOOL_STATS`、`MGKL_MEMPOOL_TABLE_SRC`、`MGKL_MEMPOOL_BUILD_TESTS/TOOLS/BENCH`、`MGKL_MEMPOOL_BENCH_MIMALLOC/JEMALLOC` | `CMakeLists.txt:10-20,41-42,107-113`；前两者通过 `PUBLIC` compile definitions 传给消费者 |
| 编译期常量 | `kAlignment=8`、`kMaxBytes=256 KiB`、`kPageSize=4 KiB`、`kTransferBytes=64 KiB`、min/max batch 2..32、`kThreadCacheBytesPerClass=64 KiB`、`kMaxLengthFactor=32` | `base/common.h:20-81` |
| 链接期符号 | `ActiveLadder()` 唯一实现（默认/生成） | `size_class_ladder.h:27`、`CMakeLists.txt:16-20` |
| 源码内常量 | `MAX_FREE_BYTES=8 MiB`、`kBucketCount=17`、桶 8 页粒度、`kQuarantineSize=32`、`kMaxSnapshots=32`、hazard 槽 8、`kBlockBytes=64 KiB` | 分散在各 `.cc/.h`（R3 收敛目标） |
| 运行期配置 | `RuntimeClassConfig` 快照（插入/替换/移除尺寸类）；`AdaptivePolicyOptions`（`min_samples/min_waste_ratio/cold_max_allocs/cold_windows`） | `runtime_class_config.h`、`adaptive_class_policy.h:16-21` |
| 环境变量 | 仅基准脚本用于对比后端（`MIMALLOC_PURGE_DELAY`、`MALLOC_CONF`）；库本身不读环境变量 | `bench/compare.sh` |
| 密钥管理 | 不适用（无密钥） | — |
| Feature flag | 无显式运行时开关；`STATS`/`QUARANTINE` 为编译期开关；运行期配置是实验特性但无编译开关 | — |

---

## 8. 组件间通信模式（Service Communication 的进程内映射）

本项目是单进程静态库，不存在网络服务，但层间协议清晰：

### 8.1 组件边界与协议

| 边界 | 协议/调用形状 | 数据格式 |
|---|---|---|
| Facade → ThreadCache | 同步直接调用；热路径内联在头文件 | `size_t` / `void*` / class id |
| ThreadCache → CentralCache | 同步批量协议：`FetchRange(id, &count) → 对象链`；`ReturnRange(head, tail, count, id)`；大对象 `AllocateLarge/DeallocateLarge` | 侵入式单向链表（每个对象前 8 字节存 next） |
| CentralCache → PageCache | 同步 Span 交接：`AllocateSpan(npages) → Span*`；`DeallocateSpan(Span*)`；`ReleaseFreeSpans(keep_bytes)` | `Span` 记录所有权转移（PageCache 始终拥有记录） |
| PageCache → PageMap | 同步写者协议：`SetRange(span) → bool`、`ClearRange(span)`；读者 `GetSpan(ptr)` 无锁 | 页号粒度槽位 |
| PageCache/PageMap/PoolStats/Config → MetadataSlab | 同步记录分配：`Acquire() → void*`、`Release(void*)`、`block_count()` | 固定大小记录 |
| 热路径 → RuntimeClassConfig | 只读快照：`ClassConfigRead` RAII（hazard pin）→ `Snapshot()`；控制面 `Upsert/Remove/Add...` 同步互斥 | `ClassConfigSnapshot` 值拷贝发布 |
| 统计：线程 → 池 | 写：每线程原子累加；读：`PoolStats::Snapshot` 互斥聚合 | `StatsSnapshot` 值对象 |
| 库 → 调参工具 | 文件协议 `mgkl-pool-stats 2` | 行式键值文本 |
| 库 → 配置回收钩子 | 函数指针回调 `ClassStatsResetHook(size_t)` | 单向依赖倒置 |

### 8.2 同步 vs 异步

- 全部为**同步、阻塞/自旋调用**；唯一“异步”语义是线程退出时由 TLS 析构触发的 flush（`ThreadCache::~ThreadCache` → `CentralCache::ReturnRange`）。
- 无消息队列、无事件发布/订阅；`SetClassStatsResetHook` 是唯一的注册式回调。

### 8.3 API 版本与兼容

- 公共 C++ 头：无版本宏，靠源兼容约定；`memory_pool.h` 只增不改（最近加入 `Reallocate`/`AllocateAligned`/`DumpStats`）。
- 文本转储：显式版本行 `mgkl-pool-stats 2`；v2 语义为“写出所有已知类描述符，包括非活跃旧 id”（`memory_pool.cc:236`）。
- 内部 `detail/`/`config/`：无兼容承诺。

### 8.4 发现与韧性

- 无服务发现；依赖在 `AllocatorState` 构造时静态装配（`memory_pool.cc:59`）。
- 韧性模式：自旋锁 + `yield`；快照发布-复检重试循环（`ClassConfigRead` 构造中写入 hazard 槽后重读当前快照，若变化则重试，`runtime_class_config.h:152-168`）；OOM 优雅降级；配置操作失败不破坏旧快照；页缓存释放超过上限自动 trim。

---

## 9. 技术栈特定模式（C++11 / Linux / CMake）

### 9.1 C++11 模式

- **编译期裁减**：`#if MGKL_MEMPOOL_STATS` / `QUARANTINE` 包住所有计数与检测逻辑；宏默认值在头文件中兜底（`common.h:13-15`、`stats.h:12-14`）。
- **内联快路径 + 外置慢路径**：`ThreadCache::allocate` 全内联（链表头 pop + 统计），`AllocateSlow/FetchFromCentralCache/ReturnToCentralCache` 在 `.cc`（`thread_cache.h:19-22,36-63`）。`PageMap::GetSpan` 内联在头，写路径在 `.cc`。
- **无虚函数、无异常、无 RTTI 依赖**：跨层通过具体类引用 + 编译期内联；错误用返回值。
- **侵入式数据结构**：空闲对象链（对象首字存 `void*`）；`Span::next/prev` 兼任类链与桶链；无额外节点分配。
- **原子与内存序**：`std::atomic<uint64_t>` relaxed 计数；`std::atomic_flag` 自旋锁（acquire/release）；PageMap 槽位 release/acquire；快照指针 `seq_cst`（TSan 构建下 hazard 槽也用 `seq_cst`，`runtime_class_config.h:158-163`）。
- **RAII**：`ClassConfigRead`（pin 生命周期 + 可移动防拷贝）、`std::lock_guard`、`RuntimeHookBootstrap`/`RuntimeConfigBootstrap` 静态对象启动注册。
- **放置 new / 显式析构**：`ThreadCacheSlot` 用 `alignas` 存储 + placement new + 手动析构（`memory_pool.cc:26-48`）。
- **用户定义字面量**：`1_KiB`、`256_KiB` 等（`base/bytes_units.h`），C++11 起支持字面量运算符。
- **static 链接期地址**：`g_sizeClassTable` 命名空间静态对象替代函数局部静态，避免 magic-static guard 检查（`size_class_table.h:80-88`）。
- **C++11 约束的连锁效应**：GoogleTest 固定在 v1.12.0（注释 `CMakeLists.txt:59`）；无 `std::optional`/`string_view`/`std::atomic_ref`；若未来升至 C++17/20，可简化 hazard/expected 风格返回与 `std::atomic` 使用（见 §15 ADR-009 的未来选项）。

### 9.2 Linux / POSIX 模式

- 匿名私有映射 `mmap(nullptr, size, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANONYMOUS, -1, 0)` 是唯一的 OS 内存来源（`page_cache.cc:211-220`、`metadata_slab.cc:37-41`）。
- 页大小硬编码 4 KiB（`common.h:26`）；地址空间按 48-bit 用户地址 / 36-bit 页号设计（`page_map.h:17-24`）。
- `std::this_thread::yield()` 用于自旋等待（`central_cache.cc:88,171`）。
- `__builtin_ctz`（GCC/Clang 内建）分配 hazard 位（`runtime_class_config.h:145`）；`__SANITIZE_THREAD__` 条件编译（:158）。
- 测试用子进程隔离死亡/耗尽测试：重复释放用 GoogleTest `EXPECT_EXIT`，OOM 存活测试用手动 `fork` + `setrlimit(RLIMIT_AS)` + `waitpid`（`tests/test_memory_pool.cc:8-21,391-524`）。
- 线程本地存储：`thread_local ThreadCacheSlot g_thread_cache`（动态 TLS，因类型非平凡）与 `thread_local ConfigHazardSlot* g_config_hazard_ptr`、`thread_local HazardThreadCleanup g_hazard_cleanup`。

### 9.3 CMake 模式

- 单静态库目标汇集 10 个 `.cc`；`MEMPOOL_LADDER_SRC` 变量实现表源替换（`CMakeLists.txt:16-33`）。
- `PUBLIC` compile definitions 传播开关；`Threads::Threads` 公开链接。
- 测试：`FetchContent` googletest v1.12.0（`GIT_SHALLOW`），`gtest_discover_tests` 注册；五个测试可执行文件，其中 `thread_cache_tests` 手工列出源子集（`CMakeLists.txt:70-105`）。
- 基准：FetchContent mimalloc（关闭覆盖与安全模式）+ `ExternalProject` jemalloc tar 包（带 SHA256 校验）+ 条件宏 `MEMPOOL_WITH_MIMALLOC/JEMALLOC`（`CMakeLists.txt:109-156`）。
- 缺陷：全局 `include_directories(include src)`（D8）；无 install/export、无 Presets、无 CI 脚本、无格式化/静态检查目标。

---

## 10. 实现模式

### 10.1 接口设计模式

- **窄门面、零内部类型**：公共头只有 `MemoryPool` 与 6 个静态函数；内部类型不出现在签名中。
- **具体类引用注入代替抽象接口**：`CentralCache(PageCache&, PoolStats&)`、`PageCache(PageMap&, PoolStats&)`、`ThreadCache(CentralCache&, PoolStats&)`；C++11 阶段不引入虚接口，依赖在组装根手工装配。
- **策略通过“数据 + 快照”而非继承注入**：`ClassConfigSnapshot` 是纯值对象，`ClassConfigRead` 是访问代理；调参优化（插入/替换类）在数据层完成，不触碰分配链代码。
- **链接期策略符号**：`const SizeClassLadder& ActiveLadder()` 作为唯一链接期扩展点，避免运行期多态（`size_class_ladder.h:13-27`）。
- **回调倒置**：`RuntimeClassConfig` 不直接依赖 `PoolStats`，而是通过 `ClassStatsResetHook` 由组装根注册（`memory_pool.cc:172-182`）。
- **RAII 守卫**：`ClassConfigRead` 的移动构造允许工厂函数 `CurrentClassConfig()` 返回临时并延迟析构（`runtime_class_config.h:181-188,234-236`）。

### 10.2 服务/层实现模式

- **组装根按依赖顺序内嵌成员**：`AllocatorState` 成员声明顺序 `PageMap → PoolStats → PageCache → CentralCache`，构造函数转发引用（`memory_pool.cc:53-59`）。
- **生命周期分层**：
  - 进程级静态对象（`g_state`、表、快照数组）活到进程退出；
  - 线程级对象（`ThreadCache`、`ThreadStats`、hazard 槽）随线程构造/析构；线程退出先 flush，再注销统计；
  - 对象级（Span/空闲对象）由分配器管理。
- **慢路径拆分模板**：热函数内联于头，失败/低频路径外置；`assert` 在对齐/状态边界处保留。
- **自旋锁模式**：

```cpp
while (locks_[id].test_and_set(std::memory_order_acquire)) {
    std::this_thread::yield();
}
// ... critical section ...
locks_[id].clear(std::memory_order_release);
```

- **批量转移模式**：`FetchRange` 在中央 → 线程方向一次取 `batch` 个对象；线程空闲时保留约 1/4、归还 3/4（`thread_cache.cc:89`）；避免每对象加锁。
- **OOM-safe 发布模式**：先 preflight 全部元数据分配 → 再一次性发布（PageMap）；或先拷贝构造新值 → 发布指针（快照）。

### 10.3 数据/仓库访问模式

- **反向索引（Repository 类角色）**：`PageMap` 担任 `ptr → Span*` 查找；读无锁、写串行。
- **记录池（对象池）**：`MetadataSlab` 为 `Span`/radix 节点/统计块/hazard 槽提供统一记录分配；块内 bump、`FreeNode` 复用。
- **桶内有序映射 + 链表头**：`PageCache::Bucket` 的 `std::map<size_t, Span*>` 支持 `lower_bound(npages)` 找最小可用 Span；`std::map<void*, Span*>` 支持 O(log n) 找右邻合并；`Span::next/prev` 串起同页数 Span 链。
- **无事务、无并发容器**：所有共享映射由外部锁保护；`std::map` 操作不走本分配器（系统堆）。

### 10.4 API/控制层实现模式

- 静态方法薄转发；边界检查（对齐/溢出）在门面完成；返回 `nullptr` 统一失败。
- `Reallocate` 模式：`p==nullptr → Allocate`；`new_size==0 → Allocate(0)` 后释放旧指针；`new_size ≤ span->object_size → 原地返回`；否则分配新块 + `memcpy(min 旧容量)` + 释放旧块，失败保留旧块（`memory_pool.cc:88-119`）。
- `AllocateAligned` 模式：对齐 ≤8 直接 `Allocate`；否则 `central.AllocateLarge(size + alignment - 1)` 过分配，取内部对齐地址，回写 `span->object_size = size`，并 `ForgetQuarantine(result)` 清除该地址可能对应的隔离表记录（`memory_pool.cc:121-152`）。
- `DumpStats` 模式：快照值对象 + 顺序 `fprintf` 拼接 + 布尔累积错误；写失败返回 `false`（`memory_pool.cc:205-261`）。

### 10.5 领域模型模式

- **Span 作为可变元数据实体**：`free_count/free_list/size_class/object_size/object_count` 随生命周期变化；不提供封装方法，由各 Cache 直接操作（后续可封装为 `SpanList`/状态机）。
- **值对象**：`ClassDescriptor`、`ClassInfo`、`StatsSnapshot`、`AdaptivePolicyOptions/Decision`、`Phase`；`ClassConfigSnapshot` 是最大尺寸的值对象（`sizeof` 为 2,572 B，约 2.5 KiB，拷贝发布）。
- **规则执行**：编译期常量限制 + 运行期校验 + `assert` 不变量 + abort 契约违规；没有独立业务规则引擎。
- **生命周期与所有权**：`Span` 记录归属 `PageCache::spans_`；空闲对象归属其 Span；统计块归属 `PoolStats::threads_`；快照槽归属 config 静态数组；hazard 槽归属 `HazardSlab()`。

---

## 11. 测试架构

### 11.1 测试套件矩阵

| 测试文件 | 套件/用例数 | 测试边界 | 覆盖重点 | 链接方式 |
|---|---|---|---|---|
| `tests/test_page_cache.cc` | `PageCache` / 4 | 单元 | `MetadataSlab` 复用与块计数；Span 记录跨释放周期；`ReleaseFreeSpans` 回收；切分余量登记 | 链接完整库 |
| `tests/test_thread_cache.cc` | `ThreadCache` / 4 | 单元（白盒 + 桩） | 取对象失败计数保持 0；线程退出 flush 精确计数；drain 保留/归还数量；大对象类只囤少量 | 单独编译 `thread_cache.cc` 子集；测试 TU **自行定义** `CentralCache` 方法作为 fake；`#define private public` |
| `tests/test_central_cache.cc` | `CentralCache` / 7 | 集成（多层） | 部分归还后复用 Span；全空闲大/小 Span 回页缓存；线程退出归还对象；大对象走页堆且精确页数往返；`FetchRange` 返回 batch | 链接完整库，自行构造 `TestLayers` |
| `tests/test_memory_pool.cc` | `MemoryPool` / 15 | 系统/契约 | 跨尺寸往返与槽复用；跨线程释放；统计精确性与跨线程合并；`ReleaseFreeMemory` 页回收；quarantine 4 例（`EXPECT_EXIT`：重复释放 → SIGABRT、合法复用 → exit 0）；OOM 耗尽存活测试（手动 fork + `RLIMIT_AS`，TSan 跳过）；对齐契约；dump 可解析；Reallocate 保留内容与容量复用；AllocateAligned 对齐与正常释放 | 链接完整库；自带 dump 解析器 `ReadDumpFile` |
| `tests/test_runtime_config.cc` | `RuntimeClassConfig`/`AdaptiveClassPolicy`/`RuntimeClassConfigLimits` / 10 | 集成 + 并发 | 插入类与旧 Span/旧对象共存；策略更新保留缓存；按 id/size 移除；并发流量下重配置安全（2 线程 + N 次 Upsert）；dump 含插入类；自适应插入/冷删除；样本门限与浪费阈值；并发策略观察；快照/类槽复用；类槽耗尽优雅失败 | 链接完整库 + `memory_pool_internal.h` |

总计：5 个可执行文件、7 个 GoogleTest 套件、40 个用例（与 README 一致）。
验证矩阵（README 声称，仓库无自动化配置）：Debug、Release、ASan+UBSan、TSan；`-Wall -Wextra -Werror`。

### 11.2 测试替身与 Mock 方式

- **无 GMock**（`BUILD_GMOCK OFF`）。
- **静态桩（ODR 替换）**：`test_thread_cache.cc:43-108` 在 `namespace mgkl` 内直接给出 `CentralCache` 的构造函数与 4 个方法实现，用全局 `g_storage/g_refill_batch/g_fail_refill/g_return_count` 模拟批量取还；通过 `#define private public` 访问 `cls_` 链表与计数。优点：无需虚接口、零侵入生产代码；缺点：对布局和链接集合高度敏感（D6）。
- **手工夹具（Fixture）**：`TestLayers`（`test_central_cache.cc:14-21`）和文件级静态 `g_map/g_stats/g_pages`（`test_thread_cache.cc`）按层重建分配器子图。
- **死亡/耗尽测试**：4 个 quarantine 用例使用 GoogleTest `EXPECT_EXIT`（重复释放断言 `KilledBySignal(SIGABRT)`，合法复用断言 `ExitedWithCode(0)`，gtest 内部 fork 子进程）；`exhaustion_returns_nullptr_without_aborting` 使用手动 `fork()` + `RLIMIT_AS` + `waitpid` 并检查 `WIFEXITED`/`WEXITSTATUS`（`test_memory_pool.cc:501-522`），注释说明这样避免 Sanitizer 下 gtest 死亡测试自身 OOM；该用例在 TSan 下跳过。
- **合成数据**：`StatsSnapshot` 直接按字段构造（`test_runtime_config.cc:200-243`）；dump 文件逐行 `sscanf` 断言；临时文件名以 pid 隔离（`ConfigTestPath`）。
- **并发测试**：真实 `std::thread` worker + 主线程重配置轮询；依赖 TSan 运行检测数据竞争（`reconfiguration_is_safe_with_concurrent_traffic`、`reconfigures_under_concurrent_traffic`）。

### 11.3 测试数据与隔离

- 使用 **默认构建期梯形表** 作为基准（`SizeClasses()` 在测试中直接引用）。
- 测试共享进程级全局分配器与运行期配置：`test_runtime_config.cc` 会永久插入新类（50008），最后一个用例把活动类槽填满到 128 且断言 `RemainingClassSlots()==0`；因此同一测试二进制的用例顺序与副作用耦合（D7），不能单独乱序运行或并行。
- 死亡/耗尽测试必须运行在子进程（`EXPECT_EXIT` 或手动 `fork`）中以隔离 abort/内存上限；TSan 因保留地址空间与 `RLIMIT_AS` 冲突而跳过 OOM 用例（`test_memory_pool.cc:502-503`）。

### 11.4 工具集成与缺口

- `ctest` 通过 `gtest_discover_tests` 自动发现。
- 构建开关：`MGKL_MEMPOOL_BUILD_TESTS=ON`（默认）；`STATS=0` 下部分统计断言/测试需条件编译（如 `reconfigures_under_concurrent_traffic` 使用 `GTEST_SKIP()`）。
- **缺口**：无 CI 流水线配置（Sanitizer 矩阵/警告即错误依赖手工）；无基准回归阈值；无生成 ladder 的端到端自动化测试（README 提到人工验证过）；`pool_tune` 无单元测试；无黄金 dump 文件；无覆盖率目标；测试与 `SizeClasses()` 静态表耦合，切换到运行期配置为唯一真相后需同步改造。

---

## 12. 部署架构

### 12.1 产物与集成形态

- **产物**：静态库 `libmgkl_mempool.a`（`CMakeLists.txt:22-33`）；无动态库、无安装规则、无导出配置、无版本脚本。
- **集成方式**：宿主工程以 `add_subdirectory`/源码嵌入方式编译，包含 `include/`，链接 `Threads::Threads`；宏 `MGKL_MEMPOOL_QUARANTINE`、`MGKL_MEMPOOL_STATS` 通过 `PUBLIC` 定义传播给消费者（`CMakeLists.txt:37-39`）。
- **运行时形态**：单进程、单全局分配器实例；无后台线程、无环境变量读取、无配置文件；元数据全部驻留进程地址空间直到退出（slab/基数节点不归还 OS）。
- **平台适配**：仅 Linux；4 KiB 页假设；48-bit 虚拟地址假设。
- **调参/发布流水线（部署语境下的“环境”）**：

```text
tuning build (MGKL_MEMPOOL_STATS=1)
  → workload_demo / 真实应用调用 DumpStats → /tmp/run.txt
  → pool_tune /tmp/run.txt --emit-table /tmp/gen.cpp
  → cmake -S . -B build -DMGKL_MEMPOOL_STATS=0 -DMGKL_MEMPOOL_TABLE_SRC=/tmp/gen.cpp
  → production static library（热路径无原子计数）
```

- **基准环境**：每配置独立进程以隔离 RSS 峰值；脚本绑核 `taskset`、多轮取中位数、`REGIME=retain` 均衡各后端页归还策略；4 线程数据带 ±25% 机器噪声，README 只主张排序不主张末位精度。

### 12.2 云/容器/编排

不适用：纯本地静态库与 shell 基准脚本，无 Dockerfile、无 Kubernetes、无云服务集成、无 secret 管理。

---

## 13. 扩展与演进模式

### 13.1 特性新增模式

| 新增类型 | 放置位置 | 必须同步修改 | 依赖引入规则 |
|---|---|---|---|
| 新公共 API | `include/mgkl_mempool/memory_pool.h` + `memory_pool.cc` 门面 | 契约测试（`test_memory_pool.cc`）；README 契约表 | 内部实现细节不得泄漏到头文件 |
| 新分配层/数据结构 | `src/detail/`（无稳定性承诺） | 组装根 `AllocatorState`（`memory_pool.cc:53-59`）；锁序文档（`central_cache.h:5`）；TSan | 只依赖 `base/` + 必要的 `config/` 快照读取 |
| 新共享原语（span 辅助、字节工具等） | `src/base/` | 不要反向依赖 `config/`/`detail/`（当前 `stats.h` 是反例） | 标准库 + base |
| 新策略/尺寸类参数 | `config/`；构建期改 `SizeClassLadder`/生成文件；运行期走 `RuntimeClassConfig` | 若新增策略字段：`ClassDescriptor`、`ClassConfigSnapshot`、`g_class_descriptors`、dump 格式版本、`pool_tune` 解析、默认 ladder | 通过快照/描述符访问，不在 `detail/` 硬编码公式 |
| 新统计指标 | `StatsSnapshot` + `ThreadStats::PerClass` + `PoolStats` + `AllocatorState::SnapshotStats` + `DumpStats` 格式 | **dump 版本号升级**（当前 v2）+ `tools/pool_tune.cc` + `tests/test_memory_pool.cc` 解析器 + README 工作流 | `MGKL_MEMPOOL_STATS` 宏包裹；relaxed 原子；注意快照体积（当前 ~10 KiB） |
| 新离线分析规则 | `tools/pool_tune.cc`（保持独立） | 规则需引用其依据的计数（README 约定） | 只读 dump 文本，不 include `src/` |
| 新基准负载 | `bench/bench.cc`（app-shaped 分布）+ 必要时 `bench/compare.sh` | 保持每后端同一随机流；单进程隔离；retain 策略下可比 | 不得只加单尺寸负载作为唯一证据 |

### 13.2 修改模式与兼容策略

- **公共契约**：只增不改语义；`DumpStats` 输出格式通过版本行渐进（v1→v2 已发生）；内部 `detail/*` 可自由重构但要保持锁序与不变量。
- **向后兼容规则**：`MemoryPool::Deallocate(ptr)` 无 size 是硬约束——任何引入对象头（object header）的方案都会与无 size 释放、清洁侵入式空闲链、当前项目形态冲突，README 已将其列为刻意非目标（`README.md:272-274`）。
- **废弃模式**：暂无显式 `[[deprecated]]` 机制；旧配置类 id 描述符保留可读直到槽回收（“不立即回收旧 id”是兼容策略本身）。
- **迁移**：尺寸类表通过重建生成文件替换；运行期类替换是“新 id 接管新分配、旧 id 服务存量对象”的优雅迁移。

### 13.3 集成模式

- **构建期注入（Adapter）**：`ActiveLadder()` 即外部生成策略的适配器；`MGKL_MEMPOOL_TABLE_SRC` 是唯一替换点。
- **防腐层**：`pool_tune` 通过版本化文本格式与库解耦，是仓库中唯一成熟的反腐层范例。
- **统计回调节点**：`SetClassStatsResetHook` 展示“配置子系统 → 组装根 → 统计”的依赖倒置样式。
- **缺失的扩展接缝**（建议重构补齐）：
  1. 没有中央编译开关隔离运行期配置/自适应策略（实验平面无法裁掉）；
  2. 没有 `Allocator` 多实例接缝（测试与嵌入方只能用进程全局）；
  3. 没有 OS 抽象（`mmap`/页大小/Linux 内建函数散落在多处）；
  4. 没有可注入的统计消费者（dump 格式与文件 IO 硬编码在 `memory_pool.cc`）。

---

## 14. 架构模式示例（代码）

### 14.1 门面 + 进程级组装根 + TLS 懒构造

`src/memory_pool.cc:26-63`（节选）：

```cpp
struct ThreadCacheSlot {
    alignas(ThreadCache) unsigned char storage[sizeof(ThreadCache)];
    ThreadCache * cache;
    ThreadCacheSlot() : cache(nullptr) {
        // Construct the config hazard TLS before this slot so it is destroyed after it.
        ClassConfigRead guard;
        (void)guard;
    }
    ~ThreadCacheSlot() { if (cache != nullptr) cache->~ThreadCache(); }
    ThreadCache & Get(CentralCache & central, PoolStats & stats) {
        if (cache == nullptr) cache = new (storage) ThreadCache(central, stats);
        return *cache;
    }
};
thread_local ThreadCacheSlot g_thread_cache;

struct AllocatorState {
    PageMap page_map;
    PoolStats stats;
    PageCache pages;
    CentralCache central;
    AllocatorState() : pages(page_map, stats), central(pages, stats) {}
    // ... Allocate/Deallocate/Reallocate/AllocateAligned ...
};
AllocatorState g_state;
```

要点：依赖按声明顺序构造；TLS 对象手动管理生命周期；构造 `ThreadCacheSlot` 时先创建 hazard TLS，使其在 TLS 析构逆序中晚于 `ThreadCache` 销毁（`~ThreadCache` 的 flush 路径仍会读取配置，见 R8）。

### 14.2 内联快路径 / 外置慢路径与隔离检测

`src/detail/thread_cache.h:36-63,128-151`（节选）：

```cpp
void * allocate(size_t size) {
    if (size == 0) size = kAlignment;
    const ClassConfigRead config;
    const size_t size_class = config.ClassOf(size);
    if (size_class == SizeClassTable::kNoClass) {
        void * big = central_.AllocateLarge(size);
        QuarantineDrop(big);
        return big;
    }
    void * p = cls_[size_class].head;
    if (p != nullptr) {
        cls_[size_class].head = *reinterpret_cast<void **>(p);
        --cls_[size_class].size;
        QuarantineDrop(p);
        local_->OnAlloc(size_class, size);
        local_->OnUncached(size_class, 1);
        return p;
    }
    return AllocateSlow(size_class, size);
}

bool QuarantineClaim(void * p) {
    void * & slot = quarantine_[QuarantineBucket(p)];
    if (slot == p) return true;
    slot = p;
    return false;
}
```

### 14.3 批量转移协议（Central → Thread / Thread → Central）

`src/detail/central_cache.cc:103-129` 与 `src/detail/thread_cache.cc:82-123`（节选）：

```cpp
// CentralCache::FetchRange 内（持有 class 自旋锁）
void * head = span->free_list;
void * tail = head;
size_t taken = 1;
const size_t batch = config.Batch(size_class);
while (taken < batch) {
    void * next = *reinterpret_cast<void **>(tail);
    if (next == nullptr) break;
    tail = next;
    ++taken;
}
span->free_list = *reinterpret_cast<void **>(tail);
*reinterpret_cast<void **>(tail) = nullptr;
if (span->free_list == nullptr) UnlinkSpanLocked(size_class, span);
span->free_count -= taken;
```

```cpp
// ThreadCache::ReturnToCentralCache
size_t keep_num = std::max(batch_num / 4, size_t(1));
char * split_node = static_cast<char *>(start);
for (size_t i = 1; i < keep_num; ++i) {
    void * next = *reinterpret_cast<void **>(split_node);
    if (next == nullptr) return;
    split_node = static_cast<char *>(next);
}
void * next_node = *reinterpret_cast<void **>(split_node);
if (next_node == nullptr) return;
*reinterpret_cast<void **>(split_node) = nullptr;
cls_[size_class].size = keep_num;
// walk to tail then central_.ReturnRange(next_node, tail, count, size_class)
```

### 14.4 无锁反向索引与 OOM-safe 发布

`src/detail/page_map.h:33-47`：

```cpp
Span * GetSpan(void * block) const {
    const uintptr_t page = reinterpret_cast<uintptr_t>(block) / kPageSize;
    Node * node = root_[page >> (2 * kBits)].load(std::memory_order_acquire);
    if (node == nullptr) return nullptr;
    Leaf * leaf = node->kids[(page >> kBits) & (kSlots - 1)].load(std::memory_order_acquire);
    if (leaf == nullptr) return nullptr;
    return leaf->slots[page & (kSlots - 1)].load(std::memory_order_acquire);
}
```

`src/detail/page_map.cc:50-88`（节选，两遍扫描）：

```cpp
// Pass 1: preflight -> allocate every missing leaf; failure returns false with nothing published.
for (size_t i = 0; i < span->pages; ++i) {
    // ...
    leaf = LeafFor(page, true);
    if (leaf == nullptr) return false;
}
// Pass 2: publish slots with release stores.
for (size_t i = 0; i < span->pages; ++i) {
    // ...
    leaf->slots[page & (kSlots - 1)].store(span, std::memory_order_release);
}
```

### 14.5 不可变快照 + Hazard Pointer（配置读取）

`src/config/runtime_class_config.h:137-176,190-196,234-236`（节选）：

```cpp
class ClassConfigRead {
public:
    ClassConfigRead() : snapshot_(nullptr), slot_(nullptr), hazard_(nullptr), bit_(0) {
        ConfigHazardSlot & hazard = ConfigHazard();
        const uint32_t free_bits = ~hazard.used_mask;
        if (free_bits == 0) std::abort();
        const size_t index = static_cast<size_t>(__builtin_ctz(free_bits));
        bit_ = uint32_t(1) << index;
        hazard.used_mask |= bit_;
        hazard_ = &hazard;
        slot_ = &hazard.slots[index];
        const ClassConfigSnapshot * selected = nullptr;
        for (;;) {
            selected = g_current_class_config.load(std::memory_order_seq_cst);
            if (selected == nullptr) { InitRuntimeClassConfig(); continue; }
#if defined(__SANITIZE_THREAD__)
            slot_->store(selected, std::memory_order_seq_cst);
#else
            slot_->store(selected, std::memory_order_release);
            std::atomic_thread_fence(std::memory_order_seq_cst);
#endif
            if (g_current_class_config.load(std::memory_order_seq_cst) == selected) break;
        }
        snapshot_ = selected;
    }
    ~ClassConfigRead() {
        if (slot_ != nullptr) {
            slot_->store(nullptr, std::memory_order_release);
            hazard_->used_mask &= ~bit_;
        }
    }
    ClassConfigRead(const ClassConfigRead &) = delete;
    ClassConfigRead(ClassConfigRead && other) noexcept
        : snapshot_(other.snapshot_), slot_(other.slot_),
          hazard_(other.hazard_), bit_(other.bit_) {
        other.snapshot_ = nullptr;
        other.slot_ = nullptr;
        other.hazard_ = nullptr;
        other.bit_ = 0;
    }
    const ClassConfigSnapshot & Snapshot() const { return *snapshot_; }
    size_t ClassOf(size_t size) const { return snapshot_->ClassOf(size); }
};

inline ClassConfigRead CurrentClassConfig() { return ClassConfigRead(); }
```

发布端（`runtime_class_config.cc:143-153,173-240` 摘要）：`UpsertLocked` 拷贝当前快照到 `next`，找到可复用快照槽（非当前且无 hazard 引用），`*dst = source; dst->generation = source.generation + 1; g_current_class_config.store(dst, seq_cst);`；类槽回收条件由 `ReusableClassSlotLocked` 检查（非活跃 + `g_live_spans == 0` + 无 pinned 快照引用）。

### 14.6 分片页缓存与同桶合并

`src/detail/page_cache.cc:63-102,137-166`（节选）：

```cpp
Span * PageCache::AllocateSpan(size_t npages) {
    for (size_t b = BucketIndex(npages); b < kBucketCount; ++b) {
        Bucket & bucket = buckets_[b];
        std::lock_guard<std::mutex> lock(bucket.mutex);
        auto it = bucket.free_spans.lower_bound(npages);
        if (it == bucket.free_spans.end()) continue;
        Span * span = it->second;
        UnlinkFree(bucket, span);
        if (span->pages > npages) {
            Span * tail = static_cast<Span *>(spans_.Acquire());
            if (tail != nullptr) {
                tail->base = static_cast<char *>(span->base) + npages * kPageSize;
                tail->pages = span->pages - npages;
                // ... initialize tail ...
                if (page_map_.SetRange(tail)) {
                    span->pages = npages;
                    LinkFree(bucket, tail);
                } else {
                    spans_.Release(tail);
                }
            }
        }
        return span;
    }
    // Fresh mapping outside every bucket lock.
    void * memory = SystemAlloc(npages);
    // ... slab record + PageMap::SetRange ...
}
```

### 14.7 链接期策略注入（ActiveLadder）

`src/config/size_class_ladder.h` 与 `src/config/size_class_table_default.cc:9-49`（摘要）：

```cpp
struct SizeClassLadder {
    size_t count;
    uint32_t sizes[SizeClassTable::kMaxClasses];
    uint8_t batch[SizeClassTable::kMaxClasses];
    uint16_t ceiling[SizeClassTable::kMaxClasses];
    uint16_t pages[SizeClassTable::kMaxClasses];
};
const SizeClassLadder & ActiveLadder();  // exactly one TU defines it

const SizeClassLadder & ActiveLadder() {  // default ladder; replaced by MGKL_MEMPOOL_TABLE_SRC
    static const SizeClassLadder ladder = [] {
        SizeClassLadder l; l.count = 0;
        size_t size = kAlignment;
        while (size <= kMaxBytes && l.count < SizeClassTable::kMaxClasses) {
            l.sizes[l.count++] = static_cast<uint32_t>(size);
            size_t step = size >> 3; if (step < kAlignment) step = kAlignment;
            step = (step + kAlignment - 1) & ~(kAlignment - 1);
            size += step;
        }
        // ... pages/batch/ceiling derivation ...
        return l;
    }();
    return ladder;
}
```

### 14.8 窗口自适应策略（控制面闭环）

`src/config/adaptive_class_policy.cc:31-113`（摘要）：

```cpp
for (size_t i = 0; i < config.active_count; ++i) {
    const size_t id = config.active[i].class_id;
    const uint64_t d_allocs = current.allocs[id] - previous_.allocs[id];
    const uint64_t d_requested = current.requested_bytes[id] - previous_.requested_bytes[id];
    // dynamic + policy-inserted: count cold windows, propose removal
    // active class: check min_samples, average request, waste threshold, score
}
if (best_target != 0) {
    if (RuntimeClassConfig::AddClassWithDerivedPolicy(best_target)) {
        // record inserted_by_policy_[new_id] = 1; return kInsertClass decision
    }
} else if (remove_id < config.next_class_id) {
    if (RuntimeClassConfig::RemoveClassById(remove_id)) {
        // clear cold_windows_/inserted_by_policy_; return kRemoveClass decision
    }
}
```

---

## 15. 架构决策记录（ADR）

> 以下 ADR 由代码、提交历史与 README 的负结果记录反推整理。格式：背景 / 决策 / 后果 / 未来灵活性。

### ADR-001 进程级单例门面取代多实例 `Pool`

- **背景**：早期存在 `pool.h/pool.cc` 的 `Pool` 对象（多实例）；`ce3d36f` 移除，仅保留 `MemoryPool` 静态 API + `AllocatorState` 全局状态 + TLS 槽位。
- **决策**：单一进程级分配器；每线程通过 `thread_local ThreadCacheSlot` 绑定。
- **后果（+）**：减少 `Pool` 间重复静态配置与 TLS 槽位映射；公共 API 最简单；热路径可在 facade 内内联。**（−）**：测试和嵌入方无法实例化隔离分配器；运行期配置全局生效且测试相互污染（D7）；静态初始化阶段调用不安全（D3）。
- **未来**：保留静态门面，内部提取可实例化的 `Allocator`/`Runtime`，为测试与可选多实例铺路（R2）。

### ADR-002 照搬 tcmalloc 的四层缓存链

- **背景**：需要一个可实验、可测量的分配器骨架，同时具备真实程序的性能形状。
- **决策**：`ThreadCache（无锁）→ CentralCache（每类自旋锁、对象切分）→ PageCache（分片 Span 缓存）→ PageMap（反向索引）`。
- **后果（+）**：层次职责清晰、每层可独立测量与调参；批量转移显著减少锁频率；大对象走 page heap。**（−）**：层间共享 `Span`/`PageMap` 契约，`detail/` 无法真正独立修改；`PageMap` 与元数据层级带来额外间接成本。
- **未来**：可在保持协议（FetchRange/ReturnRange/AllocateSpan）不变的前提下替换任一层实现。

### ADR-003 无对象头、无 size 参数的 `Deallocate`

- **背景**：`Deallocate(ptr)` 无 size 需要知道对象归属与类大小；tcmalloc 同样用 page map 而非对象头；对象头方案（mimalloc 路线）会破坏侵入式空闲链与当前形态。
- **决策**：通过 `PageMap` 将任意页内指针反查至 `Span`，得到 `size_class`/`object_size`；空闲对象首字存 next。
- **后果（+）**：对象零额外字节；空闲链自然；跨线程释放可行；`Reallocate` 使用 `span->object_size` 作为容量。**（−）**：每次 `Deallocate` 必须做三次 acquire 读；指针必须落在已映射页内，外来指针无法安全忽略只能 abort；PageMap 内部节点常驻。
- **未来**：无对象头被明确列为非目标（`README.md:272-274`）。

### ADR-004 构建期可注入尺寸类梯形表（`ActiveLadder`）

- **背景**：调参应作为构建输入而非改代码；离线分析器需要与库完全解耦。
- **决策**：`SizeClassLadder` 纯数据 + 唯一链接符号 `ActiveLadder()`；CMake 变量 `MGKL_MEMPOOL_TABLE_SRC` 替换默认 TU；`SizeClassTable` 在启动时预计算查找网格。
- **后果（+）**：生成的策略文件可独立复查、差异对比（README 记录了一次 emission diff 捕获 policy-copy drift 的案例）；热路径表查询无守卫检查。**（−）**：静态表是编译期契约，无法热更新；默认公式与运行期派生策略重复（D2）。
- **未来**：由统一 `ClassPolicyView` 生成默认 ladder 与运行期快照，消除重复公式（R3/R7）。

### ADR-005 统计：编译期可裁剪 + 每线程计数 + 快照聚合

- **背景**：共享原子计数在同尺寸并发下严重争用（README 负结果：cache-line padding 无用，因为这是真共享）；生产形态不能承担计数开销。
- **决策**：`MGKL_MEMPOOL_STATS` 编译开关；`ThreadStats` 每线程每类 10 个 relaxed 原子打包在一条/两条缓存行；`PoolStats` 仅保留低频共享事件；线程退出时合并到 `retired_` 并释放块；快照在互斥下合并。
- **后果（+）**：`STATS=0` 时零热路径成本；`STATS=1` 多线程扩展性显著改善（README 历史：单线程 18.8→19.8 Mops/s，四线程 10→61.8 Mops/s）；支持离线分析与自适应策略。**（−）**：每线程固定 10 KiB 统计内存；快照是近似瞬时；`StatsSnapshot` 约 10.1 KiB 的值传递成本；快照体积与 `kMaxClasses` 耦合。
- **未来**：按需统计类子集/窗口化计数（R14）；编译开关隔离实验统计消费者。

### ADR-006 PageCache 分片为 17 个大小桶

- **背景**：单全局互斥锁在 4 线程大对象往返下成为瓶颈（512 KiB 往返约单线程 1/6）。
- **决策**：按 Span 页数 8 页粒度分 17 桶，每桶独立锁与两个 `std::map`；分配逐桶向上查找且从不持两把桶锁；合并只允许结果仍在同桶内；新 `mmap` 在锁外执行。
- **后果（+）**：不同大小类并发不再互相排队；大块优先 trim。**（−）**：同尺寸大对象仍落同一桶（README 已知限制）；跨桶相邻 Span 不合并，碎片化；每桶 `std::map` 走系统堆；`TrimTo` 可能并发重复裁剪（安全但做多余工作）。
- **未来**：同尺寸大对象线程本地 Span stash、桶结构重设计（R12，需基准验证）。

### ADR-007 32 槽直接映射哈希重复释放隔离表

- **背景**：线性扫描隔离环曾被实现，但 Mops/s 基线低；需要低成本同线程重复释放检测。
- **决策**：`kQuarantineSize=32`；哈希 `(ptr>>3)*golden >> 59 & 31`；`free` 时 claim（命中即 abort，否则写入）、`alloc` 时 drop（若命中清空）；冲突只降低检测率，不误报。
- **后果（+）**：O(1) 无分配；`free/alloc/free` 安全；覆盖大小类与大对象；可编译裁剪。**（−）**：跨线程重复释放不检测；窗口/冲突外的重复释放不检测；`AllocateAligned` 需要额外 `ForgetQuarantine` 修正内部指针哈希。
- **未来**：隔离策略可参数化；保持可编译裁剪。

### ADR-008 运行期不可变快照配置 + hazard pointer + 类槽复用（实验）

- **背景**：静态梯形表对阶段变化的工作负载存在内部碎片（README：static 11.52% vs adaptive 0.49% waste，单线程合成负载）。
- **决策**：`ClassConfigSnapshot` 值对象不可变；32 个静态快照槽循环复用；每线程 8 个 hazard 槽 pin 当前快照；类 id 高水位至 128，槽回收需 live span=0 且无快照引用；复用前回调重置统计；分配路径每次构造 `ClassConfigRead`（`Deallocate(void*, size_t)` 测试入口同样构造），释放路径经 `g_class_descriptors` 做 O(1) 稳定描述符读。
- **后果（+）**：已有 Span/缓存对象在重配置后继续正确工作；旧 id 描述符保持可读；资源有界且耗尽时优雅失败；自适应闭环可在运行中插入/删除类。**（−）**：分配 lookup 约 +5 ns（`ClassOf` 5.8→11 ns，README 实测）；`seq_cst` 与 hazard 复杂度；hazard 槽耗尽 abort（D11）；描述符数组热更新依赖隐式同步（D4）；全局状态使测试耦合（D7）；实验代码进入核心库（D5）。
- **未来**：评估改为每线程缓存当前快照 + 代际检查、或将运行期配置做成编译开关/独立模块；若升级 C++ 可简化内存序与 hazard 实现。

### ADR-009 C++11 + Google 风格 + 可见性分层目录

- **背景**：项目定位为教学/实验型 ~1.4k 行 C++11 重实现；多次提交专门规范化命名、include guard、目录布局（`18a37cb`、`eadfa11`、`19acec9`、`d37075a`、`52187c3`、`21586ef`、`2b67e89`）。
- **决策**：强制 C++11；Google C++ 命名（snake_case 文件、PascalCase 函数、trailing underscore 成员、k 常量、`MGKL_MEMPOOL_*` 宏前缀）；目录按可见性/稳定性而非业务层；`detail/` 内部共享契约。
- **后果（+）**：编译面广、ABI 简单、零虚调用、易嵌入老项目；`pool_tune` 保持独立。**（−）**：GoogleTest 锁旧版；缺少现代 C++ 表达力；`thread_cache` 方法命名与其余类不一致（D10）；总行数已远超 README 的 ~1,400 行描述（D9）。
- **未来**：升级标准是独立决策点（涉及 gtest、工具链与性能基线），不应与纯结构重构捆绑。

### ADR-010 离线独立分析器 `pool_tune`

- **背景**：调参工具若与库共享代码会形成隐式耦合，且分析可在未构建库的机器上运行。
- **决策**：dump v2 包含计数器与表元数据（size/batch/ceiling/slots）；`pool_tune` 只读文本、仅用标准库；`--emit-table` 输出完整 `ActiveLadder()` TU；建议必须引用产生它的计数，低样本（<100 allocations，README）不给行为建议。
- **后果（+）**：真正的防腐层；分析器可跨环境运行；生成表通过 diff 验证默认梯形等价值。**（−）**：格式解析器在 tool 与 test 中各写一份；每次加字段需同步升级版本/解析/测试；缺黄金文件与自动化。
- **未来**：保持独立的同时补 schema 文档、黄金 dump 与跨版本兼容测试（R14）。

### ADR-011 元数据统一走 `MetadataSlab` + mmap

- **背景**：Span/radix 节点/统计块/hazard 槽需要稳定地址且不能递归调用本分配器。提交 `8596c4a` 之前，`Span` 记录在持有 central spinlock 与 page mutex 时用 `new` 创建：元数据由正在竞争的分配器切分、不计入池统计，且 OOM 时可能在临界区抛异常。
- **决策**：固定记录分配器，64 KiB 块 bump + free list；自锁；块永不归还；节点/叶/记录各有独立实例。
- **后果（+）**：元数据分配与主分配器完全解耦；OOM 可检测；复用记录；部署无 fragment 回收负担（元数据量小）。**（−）**：块常驻；每个 slab 一把互斥锁；`PageMap` 内部节点永不回收（`README.md:280-281`）。
- **未来**：可选空闲页归还；按桶/树分片降低 metadata 锁竞争。

### ADR-012 基准方法学：app-shaped 负载 + retain 均衡 + 每配置独立进程

- **背景**：README 记录三个方法论陷阱：合成单尺寸高估自身/低估他人、页归还策略未均衡导致 mimalloc 假性 4 倍差距、workload 生成器权重/模数 bug 制造 50% 而非 0.5% 尾部。
- **决策**：`compare.sh` 默认五类 app-shaped 负载；`REGIME=retain` 环境变量均衡各后端页回收；每配置独立进程保证 RSS 峰值隔离；多轮中位数、绑核；单线程 2% 噪声内可信、4 线程仅看排序；负结果保留在 README。
- **后果（+）**：比较结论可信、可复现；发现并修正生成器 bug。**（−）**：无 CI 自动化；依赖手工运行与判断；4 线程噪声仍大。
- **未来**：CI 基准冒烟（低阈值）+ 结果留档；扩展更多 app-shaped 负载前先固定生成器自检。

### ADR-013 失败/中止契约（malloc 语义 + 显式违例中止）

- **背景**：分配器需要融入宿主而不抛异常/不终止；但静默接受坏指针会掩盖严重 bug。
- **决策**：OOM 返回 `nullptr`；`Deallocate(nullptr)` 空操作；外来指针、检测到的同线程重复释放 `fprintf + abort`；跨线程/窗口外重复释放不保证检测；`AllocateAligned` 非法对齐返回 `nullptr`。
- **后果（+）**：失败可预期、契约可测试（死亡测试）；调试期快速暴露 UB。**（−）**：hazard 槽注册 OOM 与耗尽仍 abort，与契约存在不一致（D11）；跨线程双释放是检测盲区；abort 仅写 stderr。
- **未来**：统一 OOM 路径（hazard 注册降级或 documented abort 例外）；保持公共契约不变。

---

## 16. 架构治理

### 16.1 现有的一致性维持手段

| 手段 | 现状 | 证据/说明 |
|---|---|---|
| 唯一公共头 | 有 | `include/mgkl_mempool/memory_pool.h`；内部头在 `src/` |
| 不变量与锁序文档 | 部分 | 锁序声明在 `central_cache.h:5`；`README.md:32-40` 列出关键不变量；控制面锁序未集中声明 |
| 编译期开关矩阵 | 有（手工） | `STATS`、`QUARANTINE`、`TABLE_SRC`；README 声称已跨 Debug/Release/ASan+UBSan/TSan 与 `-Wall -Wextra -Werror` 验证 |
| 测试契约 | 有 | 40 个用例 + fork 死亡测试 + TSan 并发用例；但测试存在 ODR 桩与共享全局状态（D6/D7） |
| 命名/格式约定 | 部分 | Google 风格为主，`thread_cache` 方法命名例外（D10）；无 `.clang-format` / `.clang-tidy` / 格式化 CI |
| 构建规则 | 弱 | 全局 `include_directories(include src)`（D8）；无包含层级检查；无 install/export |
| CI | **无** | 仓库无 `.github/`、无 CI 配置、无 CMakePresets；全部依赖手工命令 |
| 文档实践 | 混合 | `README.md` 详尽（架构+性能史+负结果）；`docs/html` 是已过期生成物且未跟踪（D9）；头文件 Doxygen 注释部分使用（`memory_pool.h`、`metadata_slab.h` 等） |
| 提交历史 | 良好 | 提交信息遵循 conventional commits，且显式记录重构、性能验证与修复（如 `faf9283`、`2890fdb`、`4c67350`） |

### 16.2 建议的自动化合规检查

| 检查 | 工具/做法 | 目的 |
|---|---|---|
| 包含层级 lint | 小型脚本解析 `#include "..."`，断言：`base/` 不包含 `config/`/`detail/`；`include/` 不包含 `src/`；`tools/pool_tune.cc` 不包含任何 `src/` 头 | 防止 D1/D8 复发 |
| 编译矩阵 | CI job：`STATS∈{0,1}` × `QUARANTINE∈{0,1}` × `TABLE_SRC∈{default,generated}`；`-Wall -Wextra -Werror` | 验证条件编译分支 |
| Sanitizer 矩阵 | Debug / Release / ASan+UBSan / TSan 四套 `ctest` | 回归内存与并发正确性 |
| 转储格式兼容 | 提交黄金 dump 文件，跑 `DumpStats` 对比结构；版本号字段必须匹配 | 防止无意的格式破坏 |
| 基准冒烟 | 运行 `bench/compare.sh` 精简轮次，记录表归档；不对 4T 设硬阈值，只对 1T 设显著回归告警 | 防止性能回退（注意噪声） |
| 公共头保护 | CI 对 `include/mgkl_mempool/memory_pool.h` 做 diff 提示，任何改动需同步契约测试与 README | 公共 API 意识 |
| 测试隔离 | 单用例乱序/重复运行（`--gtest_shuffle --gtest_repeat=2`）通过 | 暴露 D7 类全局状态耦合 |
| 静态检查 | `clang-tidy`（重点 `bugprone-*`、`performance-*`）+ `clang-format --dry-run` | 命名/风格/常见缺陷 |

### 16.3 架构审查清单（PR / 重构评审）

1. 新增 `#include` 是否跨越了声明的可见性层级？是否有 `base → config/detail`、`detail → tools` 等反向边？
2. 是否在分配器热路径中引入了动态分配、虚调用、额外原子 RMW 或新的全局锁？
3. 若新增锁，是否更新了分配链/控制面锁序声明并在 TSan 下验证？
4. 是否引入新的跨 TU 静态初始化或 TLS 析构顺序依赖？能否改为函数局部静态/显式初始化？
5. 元数据是否全部经 `MetadataSlab`/系统堆，绝不递归调用 `MemoryPool`？
6. 是否修改了 `StatsSnapshot`/dump 字段？版本行、`pool_tune`、测试解析器是否同步？
7. 是否修改了尺寸类策略公式？默认 ladder、运行期派生策略、`pool_tune` 生成逻辑是否一致？
8. 是否改动公共契约/对齐/OOM/abort 语义？是否补了对应契约或死亡测试？
9. 性能相关改动是否附上 A/B 数据（app-shaped + STATS=0/1 生产形态、单线程/四线程噪声说明）？
10. 是否更新了 README 的性能/限制章节与这份 Blueprint（尤其是债务/路线图状态）？

---

## 17. 新功能开发蓝图

### 17.1 开发工作流（按功能类型）

#### A. 新增公共 API（例如统计查询函数）

1. `include/mgkl_mempool/memory_pool.h`：添加声明 + 完整 Doxygen 契约（失败语义、对齐、线程安全、是否分配）。
2. `src/memory_pool.cc`（或拆分后的 facade 文件）：薄转发到 `AllocatorState`；校验放在边界。
3. 若需要新内部能力：在 `detail/` 或 `base/` 增加，不在头文件泄漏内部类型。
4. 测试：`tests/test_memory_pool.cc` 添加行为 + 边界 + 跨线程（如适用）+ OOM/死亡测试（如契约变化）。
5. 文档：更新 README“Public contract”表与 Blueprint §4/§14。
6. 验证：`ctest` 四配置 + `-Wall -Wextra -Werror`；若热路径相关，跑基准。

#### B. 修改尺寸类策略/参数（当前主要演进路径）

- **构建期**：修改 `size_class_table_default.cc`（或使用 `pool_tune --emit-table` 生成 TU）→ 重建 → 跑 `workload_demo`/`pool_tune` 对比；或直接 `-DMGKL_MEMPOOL_TABLE_SRC=<file>`。
- **运行期**：调用 `RuntimeClassConfig::UpsertClass/AddClassWithDerivedPolicy/RemoveClass...`；更新快照；由 `AdaptiveClassPolicy` 或外部控制器驱动。
- **必须同步**：若涉及新字段/公式，更新 `ClassDescriptor`、`ClassConfigSnapshot`、默认 ladder 构造、`RuntimeClassConfig` 派生策略、dump 格式版本、`pool_tune` 解析/生成、相关测试。
- **注意**：新公式应抽成单一共享函数（`common.h` 或新的 `config/class_policy.h`），避免 D2 继续扩散。

#### C. 新增分配层内部能力（如页缓存新结构）

1. 在 `detail/` 新增文件，遵守 `base`/`config` 依赖箭头与锁序。
2. 更新 `AllocatorState` 构造顺序与成员。
3. 在对应头文件顶部更新锁序注释；检查 `PageCache`/`PageMap`/`MetadataSlab` 的锁定边界。
4. 单元测试用 `TestLayers` 模式构造层子图；并发用例跑 TSan。
5. 若触及热路径：分别固定 `STATS=0` 生产形态与 `STATS=1` 调参形态做 A/B；app-shaped 优先，不信任单一 small64 数字。

#### D. 新增统计/观测指标

1. 在 `ThreadStats::PerClass` 或 `PoolStats` 增加字段/方法（`MGKL_MEMPOOL_STATS` 包裹）。
2. 扩展 `StatsSnapshot`（注意 10 KiB 体积增长）与 `Accumulate`/`Snapshot`/`ResetClass`。
3. `MemoryPool::DumpStats` 输出格式升级版本号（`mgkl-pool-stats 3`）并写出新字段。
4. 更新 `tools/pool_tune.cc` 解析、`tests/test_memory_pool.cc` 解析器、README 工作流、Blueprint。
5. 添加统计精确性/合并测试（包括线程退出后合并与 `ResetClass`）。

#### E. 新增离线分析规则（`pool_tune`）

- 只消费 dump 文本；规则需在输出中引用其依据的计数；补充低样本保护；
- 若需要新输入字段，先按 D 流程把字段加入 dump 并升版本；
- 用真实 `workload_demo` 输出回归；保持 tool 独立可编译（仅标准库）。

#### F. 实验特性（如自适应策略）

- 优先放在 `tools/` 或独立策略目录/目标，通过 `memory_pool_internal.h` 或正式内部 API 接入；
- 若必须进入 `src/config/`，加编译开关并在 README/Build knob 表登记；
- 评估热路径成本（hazard pin 等）并在测试中给出 ns 级回归基线；
- 明确资源上限与失败语义（不 abort 优先）。

### 17.2 实现模板

#### 模板：新增一个 `detail` 组件（头 + 源）

```cpp
// src/detail/foo_cache.h
/**
 * @file detail/foo_cache.h
 * @brief One-line responsibility.
 *
 * Lock order: <caller layer> -> FooCache mutex -> PageMap mutex -> MetadataSlab mutex.
 */
#ifndef MGKL_MEMPOOL_DETAIL_FOO_CACHE_H_
#define MGKL_MEMPOOL_DETAIL_FOO_CACHE_H_

#include "base/common.h"
#include "base/stats.h"
#include "config/runtime_class_config.h"

namespace mgkl {
    class FooCache {
    public:
        FooCache(PageMap & map, PoolStats & stats);
        // Operations return nullptr on exhaustion; never throw.
    private:
        PageMap & page_map_;
        PoolStats & stats_;
    };
}  // namespace mgkl
#endif  // MGKL_MEMPOOL_DETAIL_FOO_CACHE_H_
```

规则：`.cc` 放慢路径与锁/指针手术；头文件只放可内联快路径；成员引用注入；在 `AllocatorState` 中按依赖顺序声明。

#### 模板：新增统计字段（贯穿全链路）

```cpp
// 1. stats.h — PerClass / PoolStats
std::atomic<uint64_t> foo_events;
void OnFoo(size_t i) {
#if MGKL_MEMPOOL_STATS
    classes_[i].foo_events.fetch_add(1, std::memory_order_relaxed);
#else
    (void)i;
#endif
}
// 2. Snapshot() / Accumulate() / ResetClass() 同步合并、清零
// 3. memory_pool.cc DumpStats: 先升级首行 "mgkl-pool-stats 3"，再加字段
// 4. tools/pool_tune.cc + tests/test_memory_pool.cc 解析同步
```

#### 模板：新增公共 API 函数

```cpp
// include/mgkl_mempool/memory_pool.h
/**
 * @brief <contract sentence>.
 * Failure is malloc-like: exhaustion returns nullptr and never aborts or throws.
 * @param[in] ...
 * @return ... or nullptr on exhaustion.
 */
static <Ret> NewOperation(<Args...>);

// src/memory_pool.cc
<Ret> MemoryPool::NewOperation(<Args...>) {
    return g_state.NewOperation(<Args...>);
}
```

#### 模板：测试结构（无 ODR 桩的推荐写法）

```cpp
TEST(Component, behavior_name) {
    using namespace mgkl;
    // Prefer constructing a local object graph; for global-runtime tests,
    // document and isolate side effects (or use a fresh process).
    Component comp(/* deps */);
    // Assert behavior + boundary + failure path.
}
```

#### 模板：生成 ladder TU（由 `pool_tune --emit-table` 产出）

```cpp
#include "config/size_class_ladder.h"
namespace mgkl {
    const SizeClassLadder & ActiveLadder() {
        static const SizeClassLadder ladder = { /* count, sizes[], batch[], ceiling[], pages[] */ };
        return ladder;
    }
}
```

#### 模板：CMake 目标（改进后的推荐形态）

```cmake
add_library(mgkl_mempool STATIC ${SOURCES})
target_include_directories(mgkl_mempool
    PUBLIC  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_definitions(mgkl_mempool PUBLIC
    MGKL_MEMPOOL_QUARANTINE=${MGKL_MEMPOOL_QUARANTINE}
    MGKL_MEMPOOL_STATS=${MGKL_MEMPOOL_STATS})
# tests link an object library or mock target instead of re-listing sources
```

### 17.3 常见陷阱（必须避免）

| 陷阱 | 原因/后果 | 正确做法 |
|---|---|---|
| 元数据路径调用 `MemoryPool::Allocate` | 递归进入分配器 → 死锁/递归耗尽 | 只用 `mmap`/`MetadataSlab`/系统堆（现有 `PageCache` 的 `std::map`、`PoolStats` 的 `std::vector` 走系统堆，不构成递归）；新元数据优先 slab |
| 在持有上层锁时获取另一桶锁、或反转 PageMap/桶锁顺序 | 死锁 | 永远单桶锁；更新 `central_cache.h` 锁序声明并 TSan 验证 |
| 在 `PageCache` 持锁时执行 `munmap` 等系统调用或可能重入的操作 | 长时间持锁或死锁 | 把系统调用放锁外（参照 `TrimTo` 在释放桶锁后再 `munmap`）；只在锁内做元数据指针手术 |
| 直接从 `g_class_descriptors`/`SizeClasses()` 读取策略（free 路径除外且需证据） | 绕过快照/hazard，重配置后读到旧值或竞争 | 走 `ClassConfigRead`；新增字段优先放快照；若必须热数组，显式原子或代际隔离 |
| 忘记 `RuntimeClassConfig::PinClassId/UnpinClassId` 配对 | 类槽提前回收 → 旧 Span 的 `size_class` 指向新描述符 | Span 创建 pin、Span 回页缓存 unpin；新增持有类 id 的长期结构同理 |
| 在静态初始化阶段调用 `MemoryPool`/`ClassConfigRead` | 跨 TU 初始化顺序未定义（D3） | 仅程序启动后在运行期调用；若要支持，先做显式初始化重构 R8 |
| 修改 dump 字段但不升版本/不同步解析器 | `pool_tune` 与测试静默错读 | 版本行 + 解析器 + 黄金文件 + README |
| 以单一 small64 或未均衡页回收策略的基准下结论 | README 已记录的三次误判 | 用 app-shaped + retain regime + 独立进程 + 中位数 |
| 在测试中假定运行期配置已回到默认 | 全局单例副作用（D7） | 显式记录/恢复，或推动 R2 实例化重构 |
| 在 `ThreadCache` 中为每个对象加锁/加原子 | 破坏无锁快路径设计 | 保持线程私有、批量转移、仅在快路径末尾做 relaxed 统计 |
| 引入对象头/改变 `Deallocate` 签名 | 违反明确非目标与兼容契约 | 通过 PageMap 反向索引解决归属问题 |
| 在 `ClassConfigRead` 作用域内再嵌套 >8 层读取 | 触发 `abort`（hazard 槽耗尽） | 缩小 pin 作用域、避免重复 pin（如 `FetchRange` + `CreateSpanLocked` 可共享快照） |

---

## 18. 重构规划建议（Refactoring Roadmap）

> **目标**：在保持公共 API、OOM/abort 契约、锁序不变量与现有性能主张成立的前提下，降低架构债务（§5.3 D1–D12）、隔离实验特性、恢复可测试性，并为后续性能演进建立安全骨架。
> **原则**：小步提交、每步可独立验证；先机械重构后模型统一，最后才做性能实验；性能结论以 app-shaped retain 基线为准。

### 18.1 优先级矩阵

| 优先级 | 编号 | 重构项 | 证据/问题 | 预估风险 | 收益 |
|---|---|---|---|---|---|
| **P0** | R1 | **CMake 目标边界与构建卫生** | `CMakeLists.txt:8` 全局 include；:70-104 手工源子集；无 install/export；无 Presets/CI | 低 | 消费者不再看到 `src/`；测试目标去重；可 CI 化 |
| **P0** | R2 | **拆分 `memory_pool.cc`，抽取可实例化 `Allocator`** | `memory_pool.cc` 266 行混合 TLS/组装/操作/序列化/启动钩子；`AllocatorState` 匿名不可实例化；测试依赖全局（D7） | 低-中 | 门面变薄；测试可隔离实例；运行期配置重置/注入有落点 |
| **P0** | R3 | **收敛派生类策略与调参常量** | pages/slots/batch 派生在两处重复（`size_class_table_default.cc:33-42` vs `runtime_class_config.cc:340-351`，底层共用 `common.h:46-81`）；常量散落（D2 部分） | 低 | 单一策略函数；消除 drift；“调参旋钮”集中文档化 |
| **P0** | R4 | **修复 `base → config` 反向依赖并拆分 `stats.h`** | `stats.h:10` 仅为两个常量引入 `size_class_table.h`（D1）；stats.h 368 行混合 DTO/线程计数/池注册表 | 低 | 恢复层级规则；stats 可独立测试与复用 |
| **P0** | R5 | **隔离实验特性（编译开关 + 目标分离）** | 运行期配置与 `AdaptiveClassPolicy` 无条件进入核心库；分配 lookup 约 +5 ns（D5）；`memory_pool_internal.h` 后门 | 低-中 | 生产形态可裁掉实验平面；明确实验边界 |
| **P0** | R6 | **清理测试接缝** | `test_thread_cache.cc` ODR 桩 + `#define private public`（D6）；全局状态用例耦合（D7） | 中 | 测试不再因接口/布局变化碎裂；可乱序/并行 |
| **P1** | R7 | **统一类配置模型（单一真相源）** | 三套并存（`SizeClassTable`/`ClassConfigSnapshot`/`g_class_descriptors`），`ClassOf` 与索引构建两份（D2） | 中-高 | 消除重复与漂移；快照成为唯一运行期真值；简化 dump/策略 |
| **P1** | R8 | **显式初始化顺序与启动模型** | 四个跨 TU 静态 bootstrap/global；TLS 析构顺序技巧；静态初始化期不可用（D3） | 中 | 消除未定义行为窗口；可安全加载期使用或明确文档化限制 |
| **P1** | R9 | **并发/内存模型加固** | `g_class_descriptors` 未显式原子化、依赖隐式隔离推理（D4）；hazard 槽耗尽/注册 OOM abort（D11）；`FetchRange`+`CreateSpanLocked` 重复 pin；`page_cache.cc:157-159` 忽略失败（D12） | 中 | 更强的可证明正确性；TSan 下更干净；契约一致 |
| **P1** | R10 | **`Span` 生命周期与侵入式链表封装** | `Span::next/prev` 双语义；`central_cache.cc:52-76,186-198`、`page_cache.cc:21-61` 手写指针手术 | 中 | 减少状态相关 bug；可读性/可测性提升；不改变布局 |
| **P1** | R11 | **统一 OOM/失败语义** | hazard 注册与槽耗尽 abort 打破 malloc-like 契约（D11） | 中 | 明确文档化例外或提供降级路径 |
| **P2** | R12 | **`PageCache` 结构演进（基准门控）** | 同桶限制（`page_cache.h:20-28`）、`std::map` 每桶、同尺寸大对象单桶竞争（`README.md:277-279`） | 高（性能） | 吞吐/扩展性潜在提升；需 retain 基线证明 |
| **P2** | R13 | **降低运行期配置热路径成本** | 分配 lookup 约 +5 ns（`README.md:129-131`）；`FetchRange` 慢路径嵌套两次 pin | 中-高 | 缩小生产与调参形态差距；或允许编译期关闭 |
| **P2** | R14 | **观测/调参管线产品化** | dump 解析两份；无黄金文件/schema；`StatsSnapshot`/`ThreadStats` 体积大；无基准 CI | 低-中 | 防回归；更小的每线程内存；更可信性能治理 |
| **P2** | R15 | **文档与仓库卫生** | README 行数过期；`docs/html` 旧名 3.9 MiB 未跟踪；无 `.gitignore`；命名不一致（D9/D10） | 低 | 降低认知与协作噪声 |

### 18.2 分阶段执行建议

#### Phase 0 — 基线冻结（1 个小提交/标签）

- 在当前 `ce3d36f` 上运行并记录：四配置测试（Debug/Release/ASan+UBSan/TSan）、`-Wall -Wextra -Werror`、`compare.sh`（app-shaped retain，中位数）与 `small64` 生产形态（STATS=0/1）、`runtime_adapt_demo` 输出、一份黄金 dump v2。
- 添加 `.gitignore`（`build/`、`docs/html/` 等），决定 `docs/` 去留（建议移出版本生成物或重新生成）。
- 产出最小 CI 骨架（R1 一部分）：构建 + 测试 + 包含 lint。
- **验收**：基线数据归档；后续每阶段 diff 可对比。

#### Phase 1 — 机械重构（R1–R6，不改变行为）

1. **R1**：`target_include_directories(PUBLIC include PRIVATE src)`；抽取 `OBJECT`/内部目标供 `thread_cache_tests` 复用；可选 `install/export`；CMakePresets。
2. **R2**：把 `AllocatorState` 从匿名命名空间提为 `Allocator` 类（构造时可传入/持有 `RuntimeClassConfig` 引用或保持全局适配层）；`memory_pool.cc` 只做转发；`DumpStats` 移到 `stats_dump.{h,cc}`；`ThreadCacheSlot` 保留但参数化 `Allocator&` 以支持测试实例。
3. **R3**：在 `config/class_policy.h`（或 `base` 无关位置）加入 `DerivedClassPolicy(size)` 返回 `{pages,batch,ceiling}`；默认 ladder 与 `RuntimeClassConfig::AddClassWithDerivedPolicy` 共用；把 `MAX_FREE_BYTES`、桶粒度、`kQuarantineSize`、`kMaxSnapshots`、`kBlockBytes` 等收进 `config/tunables.h`（保持宏/常量值不变，避免性能变化）。
4. **R4**：将 `kMaxClasses/kSmallMax/kSmallCells` 移到 `base/limits.h` 或 `config/class_limits.h`，修正 `stats.h` 包含；把 `stats.h` 拆为 `stats_snapshot.h`（纯 DTO）、`thread_stats.h`、`pool_stats.h`（保留兼容包含头）。
5. **R5**：增加 `MGKL_MEMPOOL_RUNTIME_CONFIG`（默认 ON 以保持现有测试/行为；OFF 时编译掉 hazard/快照路径并用静态表直读）；把 `adaptive_class_policy.{h,cc}` 移出核心库到 `tools/policy/` 或独立目标（测试相应调整）；`memory_pool_internal.h` 改名/归位为 `src/internal/stats_snapshot.h` 并文档化。
6. **R6**：为 `ThreadCache` 设计窄接口（C++11 可用抽象基类仅在测试构建或模板化策略；避免虚调用进入生产热路径——可用 `template<class Central>` 或在测试中注入函数指针/委托）；至少消除 `#define private public`，改为暴露受控测试访问器或 friend test；为运行期配置测试增加隔离机制（R2 后每测试构造独立 `Allocator`/或进程级 `ResetForTesting` 仅测试编译）。

**验收**：公共头语义不变、40 用例全绿（含四沙箱）、性能基线无超噪声回退、包含 lint 通过。

#### Phase 2 — 模型统一与并发加固（R7–R11）

1. **先写 ADR**（更新 §15）：确定类配置唯一模型——建议方案：`ClassPolicyTable` 作为唯一不可变快照类型（吸收 `ClassConfigSnapshot` 与 `SizeClassTable` 的查找网格），由 `ActiveLadder()` 构造初始快照；删除或降级 `SizeClassTable` 为测试/静态查询辅助（不再进入生产热路径）。
2. **R7**：统一 `ClassOf`/索引构建/派生策略；`ClassCeilingFast` 改为从快照派生或为描述符字段加显式发布协议（见 R9）；dump 输出与 `pool_tune` 输入字段不破坏 v2。
3. **R8**：用函数局部静态 `Runtime& GetRuntime()` 或显式 `Initialize()` 取代跨 TU bootstrap；理清 `g_state`/`g_sizeClassTable`/`g_runtime_config_bootstrap`/`g_runtime_hook_bootstrap` 顺序；记录/消除 `ThreadCacheSlot` 的 guard hack（若 `ClassConfigRead` 不再依赖 TLS 析构顺序）。
4. **R9**：`g_class_descriptors` 改用原子字段或“快照内查询”，修正 release/acquire 链；hazard 槽耗尽/失败路径策略统一；消除 `FetchRange`/`CreateSpanLocked` 重复 pin；显式处理合并后 `SetRange` 失败；补充针对性并发测试（TSan）。
5. **R10**：引入 `SpanList` 封装（link/unlink/遍历/计数）与状态校验函数（如按 `size_class`/`free_list` 推导 `Free/Central/Large` 并在 debug 断言，不在 `Span` 中新增字段，保持布局不变）；unit-test 链表操作。
6. **R11**：明确并测试 OOM 行为：hazard 注册失败时降级（如无 hazard 只读静态快照）或文档化为 abort 例外并加测试/README。

**验收**：`runtime_adapt_demo` lookup 对比不劣化（目标消除 +5ns 或提供开关）；`reconfiguration_is_safe_with_concurrent_traffic` 等 TSan 通过；dump v2 兼容；性能基线保持。

#### Phase 3 — 性能导向演进（R12–R15，全部基准门控）

- 每项独立分支、独立 A/B：
  - R12：先在 `PageCache` 内部尝试 O(1) 大小类桶/更好合并策略/线程本地 Span stash；以 app-shaped 与 large 负载验证，若只有 single-size 提升则拒绝（README 方法学）。
  - R13：运行期配置热路径优化（每线程缓存快照 + generation 检查等），以 `runtime_adapt_demo` lookup ns 与 `bench` 生产形态验证。
  - R14：CI 基准冒烟、dump schema/黄金文件、`StatsSnapshot` 瘦身（按需要）。
  - R15：README 行数/限制同步、Doxygen 重新生成或移除、命名统一（`ThreadCache` 方法 PascalCase 或明确例外）。

### 18.3 验收标准（Definition of Done）

- **正确性**：40+ 用例在 Debug、Release、ASan+UBSan、TSan 全部通过；`-Wall -Wextra -Werror` 无警告；`--gtest_shuffle --gtest_repeat=2` 通过（R6 后）。
- **契约**：`include/mgkl_mempool/memory_pool.h` 公共签名与行为语义不变（除计划中的新增）；dump v2 保持可解析（或 v3 且 `pool_tune` 兼容旧版）。
- **架构**：包含层级 lint 无违规（`base` 不依赖 `config/detail`；`pool_tune` 独立）；新增锁已记录在锁序说明；无新增跨 TU 静态初始化依赖（R8 后）。
- **性能**：app-shaped retain 1T 中位数不出现超出 2% 单线程噪声的回退；4T 结论仅看排序；生产形态（STATS=0）与调参形态分别记录；R13 需给出 lookup ns 与 alloc Mops 前后对比。
- **可维护性**：每项重构对应一次 conventional commit；更新 Blueprint 与 README；新增 ADR 记录重大决策变化。

### 18.4 风险登记

| 风险 | 触发点 | 缓解 |
|---|---|---|
| 静态初始化顺序变化导致启动期崩溃 | R8 | 分步替换 bootstrap；添加静态初始化期/首次调用测试；保留惰性兜底 |
| 失去 hazard 保护引发 use-after-free | R5/R7/R9 | 先加 TSan 并发用例；保持快照槽复用检查；每次发布后跑压力测试 |
| 测试桩改造掩盖回归 | R6 | 先补充行为测试再替换接缝；对比 golden dump；保留死亡测试 |
| 性能回退被噪声掩盖 | R12/R13 | Phase 0 基线归档；单线程精确对比（2% 内）；4T 仅排序；多次中位数 |
| 运行期配置关闭后行为漂移 | R5 | 让两条配置路径共享同一组契约测试；CI 跑开关矩阵 |
| 重构范围膨胀 | 全部 | 严格按 Phase/PR 拆分；每阶段结束重跑完整验收清单 |

---

## 19. 附录：术语、文件索引与维护约定

### 19.1 术语表

| 术语 | 含义 |
|---|---|
| **Span** | 一段连续页范围的元数据（`base/pages` 与对象切分状态），由 `PageCache` 通过 `MetadataSlab` 拥有 |
| **size class / class id** | 尺寸类编号（0..127），默认 76 个活跃；`kNoClass = kLargeClass = 128` |
| **active class** | 当前快照 `active[]` 中按 size 排序的映射项 |
| **class slot** | 描述符数组中的一个 id 槽（高水位 `next_class_id`；可回收复用） |
| **Snapshot（配置）** | `ClassConfigSnapshot`，不可变，约 2.5 KiB（2,572 B），最多 32 个静态槽 |
| **Snapshot（统计）** | `StatsSnapshot`，10,320 B（约 10.1 KiB）的值对象 |
| **Hazard pointer** | 每线程 `ConfigHazardSlot` 槽位记录当前读取的快照地址，阻止其所在槽被复用 |
| **Quarantine** | 32 槽直接映射哈希表，用于同线程重复释放检测 |
| **Slab** | `MetadataSlab` 固定记录分配器，64 KiB mmap 块 + free list |
| **Ladder** | `SizeClassLadder` 原始策略表，由唯一 `ActiveLadder()` 提供 |
| **Central class list** | `spans_[id]` 单链表，只包含 `free_list` 非空的 Span（`FetchRange` 取空时 unlink） |
| **Retain regime** | 基准脚本中均衡各分配器页归还策略的模式（`REGIME=retain`） |
| **Tuning shape / production shape** | `MGKL_MEMPOOL_STATS=1` 的调参构建 / `=0` 的生产构建 |

### 19.2 文件索引（按层级）

```text
include/mgkl_mempool/memory_pool.h        公共契约（6 个静态方法）

src/memory_pool.cc                        门面 + AllocatorState + TLS 槽位 + DumpStats
src/memory_pool_internal.h                内部后门：SnapshotAllocatorStats

src/detail/thread_cache.{h,cc}            每线程对象缓存、隔离表、快路径内联
src/detail/central_cache.{h,cc}           每类自旋锁、Span 切分、批量转移、大对象
src/detail/page_cache.{h,cc}              17 桶空闲 Span 缓存、合并、TrimTo、SystemAlloc
src/detail/page_map.{h,cc}                4096 叉三级基数索引（无锁读/写锁）

src/base/common.h                         对齐/页/批量/ceiling 常量与公式
src/base/bytes_units.h                    B/KiB/MiB/GiB 字面量
src/base/span.h                           Span 元数据结构
src/base/stats.h                          StatsSnapshot / ThreadStats / PoolStats
src/base/metadata_slab.{h,cc}             固定记录 slab 分配器

src/config/size_class_table.{h,cc}        静态查找表（网格+二分）与 g_sizeClassTable
src/config/size_class_ladder.h            ActiveLadder 可注入数据结构
src/config/size_class_table_default.cc    默认几何阶梯（76 类）
src/config/runtime_class_config.{h,cc}    运行期快照配置、hazard、类槽复用控制面
src/config/adaptive_class_policy.{h,cc}   窗口自适应策略控制器（实验）

tests/                                    5 个测试 TU，7 套件 40 用例
tools/pool_tune.cc                        独立离线分析器（仅标准库）
tools/workload_demo.cc                    公共 API 负载生成 + DumpStats
tools/runtime_adapt_demo.cc               static/adaptive 分阶段 A/B 原型
bench/bench.cc + *.sh                     跨分配器基准 harness 与脚本
CMakeLists.txt                            静态库、开关、测试、基准、表替换
README.md                                 架构、公共契约、性能史、限制（部分需同步）
docs/html/                                Doxygen 旧生成物（过期、未跟踪）
```

### 19.3 常用命令

```sh
# 基础构建 + 测试
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
  -DMGKL_MEMPOOL_BUILD_TESTS=ON -DMGKL_MEMPOOL_BUILD_TOOLS=ON
cmake --build build -j && ctest --test-dir build

# 生产形态（无统计原子）
cmake -S . -B build-prod -DCMAKE_BUILD_TYPE=Release -DMGKL_MEMPOOL_STATS=0
cmake --build build-prod -j

# Sanitizer 矩阵（示例）
cmake -S . -B build-asan -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_CXX_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer"
cmake -S . -B build-tsan -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_CXX_FLAGS="-fsanitize=thread -fno-omit-frame-pointer"

# 调参流水线
./build/workload_demo spiky 4 50000 /tmp/run.txt
./build/pool_tune /tmp/run.txt --emit-table /tmp/gen.cpp
cmake -S . -B build-tuned -DCMAKE_BUILD_TYPE=Release \
  -DMGKL_MEMPOOL_STATS=0 -DMGKL_MEMPOOL_TABLE_SRC=/tmp/gen.cpp

# 运行期自适应原型
./build/runtime_adapt_demo adaptive 120000 1
./build/runtime_adapt_demo adaptive 120000 4

# 基准（需 -DMGKL_MEMPOOL_BUILD_BENCH=ON）
BENCH_BIN=./build/mempool_bench bench/compare.sh
BENCH_BIN=./build/mempool_bench bench/run_bench.sh
```

### 19.4 维护约定（保持 Blueprint 同步）

- **何时更新本文档**：公共 API/契约变化（§4.1、§10.4、§7）、新增/删除层或文件（§4、§5.1、§19.2）、锁序/并发模型变化（§5.2、§7.2）、类配置模型变化（§4.9、§6、§15 ADR-004/008）、新增/关闭架构开关（§7.5、§12.1）、测试/工具组织变化（§11、§4.11）、债务状态变化（§5.3）以及路线图进展（§18）。
- **更新方式**：将本文件与代码改动放在同一提交或紧邻提交；重大偏离先新增 ADR（§15）再改实现；债务编号 D1–D12 与路线图编号 R1–R15 保持稳定，完成项标注 ~~删除线~~ 或状态。
- **验证习惯**：每次收到性能相关结论时，先核对是否满足 README 三条方法学规则；每次重构后更新“基线冻结”数据。
- **本次生成说明**：基于提交 `ce3d36f` 的静态阅读与代码统计（未修改代码）；生成后建议在完成 Phase 0 基线测试后补充实测数字到 §18.2/§18.3。

---

*本 Blueprint 由 architecture-blueprint-generator 流程生成于 2026-12-19；结构按模板 1–17 节组织，并针对本项目重构需求追加第 18 节路线图与第 19 节附录。*
