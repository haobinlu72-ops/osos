# 操作系统实验报告

## 实验基本信息

| 项目               | 内容                                           |
| ------------------ | ---------------------------------------------- |
| **实验名称** | Lab 5：用户程序                                |
| **小组成员** | 2412950-路浩斌、2411865-王泽浩、2413771-罗裕城 |
| **完成日期** | 2026-11-28                                     |

### 小组分工

| 成员           | 负责的练习/模块                                      |
| -------------- | ---------------------------------------------------- |
| 2412950-路浩斌 | 复制用户进程功能、写时复制（COW）Challenge           |
| 2411865-王泽浩 | 创建加载第一个用户进程功能、用户程序预加载 Challenge |
| 2413771-罗裕城 | 用户态系统调用功能、其余系统调用功能                 |

路浩斌整理进程复制与写时复制的实现、状态转换和 COW 测试。王泽浩整理首个用户进程的启动流程、ELF 装载和 QEMU 启动记录。罗裕城整理系统调用接口、进程控制和自动评分结果。三位成员共同校对实验报告。

---

## 一、实验目的

本实验的主要目的是：

1. 理解 RISC-V 用户程序如何通过 `ecall` 从 U 态进入 S 态，掌握系统调用参数传递、异常现场恢复和返回值写回。
2. 理解 ELF 装载和用户空间建立过程，使 uCore 能够从内核线程启动第一个用户进程。
3. 实现用户进程的复制、让出、终止与回收，理解 PCB、地址空间、内核栈和进程树的生命周期。
4. 实现写时复制，观察父子进程如何共享物理页，以及写入时怎样保持地址空间隔离。
5. 使用 QEMU 和课程评分脚本验证关键行为，练习用 Spec 描述接口、边界条件和资源回收要求。

---

## 二、实验环境

| 项目 | 本次实际环境 |
| --- | --- |
| 开发环境 | Windows、WSL 2（CTF-Ubuntu，Ubuntu 22.04.5 LTS） |
| 实验架构 | RISC-V 64 位（RV64），Sv39 分页 |
| 实验操作系统 | riscv64-uCore Lab 5 |
| 交叉编译工具链 | `riscv64-linux-gnu-gcc` 11.4.0 |
| 模拟器 | QEMU 4.1.1，`qemu-system-riscv64`，`virt` 机器 |
| 固件 | OpenSBI v0.4 |
| 构建工具 | GNU Make 4.3 |
| 调试工具 | 自动评分使用 `gdb-multiarch` |
| AI 辅助工具 | Codex |

| 成员           | AI 编程工具 | 底层模型 | 备注                    |
| -------------- | ----------- | -------- | ----------------------- |
| 2412950-路浩斌 | Codex       | GPT-6    | 进程复制与 COW          |
| 2411865-王泽浩 | Codex       | GPT-6    | 用户进程创建与 ELF 装载 |
| 2413771-罗裕城 | Codex       | GPT-6    | 系统调用与进程控制      |

---

## 三、实验整体逻辑分析

### 3.1 本章节的逻辑主线

Lab 1 建立了内核启动入口，Lab 2 提供物理页分配和页表基础，Lab 3 处理 Trap 现场，Lab 4 已能创建和切换内核线程。本实验在这些基础上建立用户程序的执行环境。内核为用户程序分配独立的虚拟地址空间和栈，通过 `sret` 将控制流交给用户入口。用户程序需要服务时执行 `ecall`，内核根据 TrapFrame 分派请求，完成处理后恢复原执行流。

整个实验围绕一个用户进程从启动到回收的过程展开。内核先启动用户程序，再支持它复制出子进程、主动让出 CPU 或终止运行。退出的进程保留退出状态，父进程负责等待和完成最后的回收。

### 3.2 功能的逐步实现

1. 首先补齐用户态系统调用入口和异常返回路径，确定用户寄存器、TrapFrame 和内核函数之间的参数约定。
2. 接着完成第一个用户进程的创建与 ELF 装载。建立新页表和用户栈后，已有的 Trap 返回路径才能切到 U 态执行。
3. 然后实现进程复制。父进程已经具备页表、VMA 和可恢复的寄存器现场，子进程便能继承这些状态并作为独立进程调度。
4. 最后完善退出、让出、终止和等待回收。子进程完成或被终止后，父进程能够取得退出码；所有用户进程退出后，init 检查物理页是否归还。

---

## 四、实验内容与实现

### 功能模块：用户态系统调用功能

**负责人：** 2413771-罗裕城

#### 模块功能描述

**需要实现/修改的函数：**

```c
void exception_handler(struct trapframe *tf);
void syscall(void);
static int sys_exit(uint64_t arg[]);
static int sys_fork(uint64_t arg[]);
static int sys_wait(uint64_t arg[]);
static int sys_exec(uint64_t arg[]);
static int sys_yield(uint64_t arg[]);
static int sys_kill(uint64_t arg[]);
static int sys_getpid(uint64_t arg[]);
static int sys_putc(uint64_t arg[]);
static int sys_pgdir(uint64_t arg[]);
```

**功能说明：**

用户库把调用号放在 `a0` 后执行 `ecall`。内核分发接口预留 `a1` 到 `a5` 五个参数寄存器。本实验参数最多的系统调用是 `exec`，需要四个参数，因此用户态封装实际显式设置 `a1` 到 `a4`。`exception_handler()` 识别用户态系统调用，将保存的 `epc` 推进 4 字节，再由 `syscall()` 读取 `current->tf`，检查调用号和表项，分派请求并把返回值写回 `a0`。涉及用户地址的操作由相应的内核函数完成权限检查。返回 U 态前，`RESTORE_ALL` 设置 `sscratch` 为内核栈顶，使下次用户态 Trap 能切换到正确的内核栈。

#### 最终提示词

以下是经过迭代优化后，最终成功实现该功能的提示词：

````markdown
[PROMPT]
在 Lab 5 框架中实现用户态系统调用分派，并补齐 Trap 恢复。以工程定义为准，保留实验标记及教师测试。

[RELY]
libs/unistd.h、user/libs/syscall.c、struct trapframe、current->tf、CAUSE_USER_ECALL、
sstatus.SPP、sscratch、E_INVAL。复用 do_exit、do_fork、do_wait、do_execve、
do_yield、do_kill、cputchar 和 print_pgdir。

[GUARANTEE]
实现 exception_handler(struct trapframe *tf)、syscall(void)，并按上述函数签名实现九个 sys_* 包装函数。

[SPECIFICATION]
前置条件：Trap 入口已经保存用户寄存器，current->tf 指向本次现场。
正常场景：用户 ecall 将 epc 增加 4，从 a0 取编号。内核读取预留的 a1 到 a5，
          目前用户封装显式设置 a1 到 a4。分派服务后把返回值写回 a0。
失败场景：编号越界或表项为空时写回 -E_INVAL。用户指针由对应服务检查。
返回约束：按 SPP 区分 U 态和 S 态返回。只有返回 U 态时才把内核栈顶写入 sscratch。
用户库约束：采用显式 RV64 寄存器绑定，按实际参数传递，直接读取 a0 的返回值。
````

#### 实现迭代过程

本模块的实现经历了 2 次迭代，过程如下：

---

##### 第一次迭代

**遇到的问题：**

- 核对用户库时发现，原可变参数封装固定读取五个参数，而部分调用没有传入这些参数。原代码还用 RV64 的 `sd` 向一个 `int` 对象写回结果。

**问题解决策略：**

- 在提示词中写明 RV64 的参数与返回 ABI。用户库改用定长参数和显式寄存器绑定，直接读取 `a0`，内核仍按统一的分发表处理。

---

##### 第二次迭代

**遇到的问题：**

- 首次链接报告 `undefined reference to interrupt_handler`，说明前序 Lab 3 的定时器入口尚未接入。

**问题解决策略：**

- 按 Lab 3 的定时器处理补齐 S 态中断函数，重新预约下一次时钟事件、更新计数，并在当前进程存在时设置 `need_resched`。

**最终结果：**

- ✅ 编译与链接通过。
- ✅ 教师系统调用检查通过，`hello`、`yield` 和 `badarg` 均通过对应评分项。

---

### 功能模块：创建加载第一个用户进程功能

**负责人：** 2411865-王泽浩

#### 模块功能描述

**需要实现/修改的函数：**

```c
static int init_main(void *arg);
static struct proc_struct *alloc_proc(void);
int kernel_thread(int (*fn)(void *), void *arg, uint32_t clone_flags);
int do_wait(int pid, int *code_store);
static int user_main(void *arg);
static int kernel_execve(const char *name, unsigned char *binary, size_t size);
int do_execve(const char *name, size_t len, unsigned char *binary, size_t size);
static int load_icode(unsigned char *binary, size_t size);
```

**功能说明：**

`proc_init()` 初始化 idle 并创建 init，`init_main()` 再启动执行 `user_main()` 的过渡内核线程。过渡线程找到嵌入镜像的用户 ELF，`load_icode()` 按 `PT_LOAD` 建立 VMA 和页表映射，复制文件中实际存在的数据并清零 BSS，随后分配用户栈并保留栈底保护页。装载完成后，`kernel_execve()` 通过 `forkrets()` 进入通用返回路径，用新入口和栈指针开始执行用户程序。init 通过 `do_wait()` 等待并回收后续退出的用户进程。

#### 最终提示词

以下是经过迭代优化后，最终成功实现该功能的提示词：

````markdown
[PROMPT]
复用前序实验的物理页管理和内核线程机制，实现第一个用户程序的创建、装载和启动。

[RELY]
boot_pgdir_va、PGSIZE、USTACKTOP、USTACKSIZE、SSTATUS_SPP、SSTATUS_SPIE、
struct elfhdr、struct proghdr、KERNEL_EXECVE、mm_map、pgdir_alloc_page、forkrets。

[GUARANTEE]
按上述函数签名实现 alloc_proc、kernel_thread、init_main、user_main、kernel_execve、
do_execve、load_icode 和 do_wait。

[SPECIFICATION]
前置条件：内核页表和物理页分配器已初始化，过渡线程有内核栈及 TrapFrame。
装载场景：检查 ELF 头、程序头表及段的文件与虚拟地址范围，按段权限建立映射；
          复制文件数据并清零余部，建立用户栈并保留栈底保护页。
执行场景：旧地址空间释放前复制需要保留的用户参数。成功时安装新页表，刷新 TLB，
          将 TrapFrame 的 epc 设为 ELF 入口，sp 设为 USTACKTOP，清除 SPP 后进入 sret。
失败场景：释放装载过程中申请的页、页表和 VMA；参数非法时返回错误。
回收约束：do_wait 检查子进程关系与用户退出码指针；有子进程但没有僵尸时睡眠等待。
````

#### 实现迭代过程

本模块的实现经历了 2 次迭代，过程如下：

---

##### 第一次迭代

**遇到的问题：**

- 移植 Lab 2 物理页分配器后，`default_pmm.c` 的 `free_area` 使用 `static`，Lab 5 的头文件将其声明为外部符号，导致编译失败。

**问题解决策略：**

- 以 Lab 5 头文件的接口为约束，调整 `free_area` 的定义并保留原分配器行为。

---

##### 第二次迭代

**遇到的问题：**

- 使用 WSL 中的 GNU Linux 交叉工具链编译，QEMU 在 OpenSBI 输出后停住。指令跟踪显示，开启分页之前的入口指令通过 GOT 加载了高半区地址。

**问题解决策略：**

- 在 Makefile 中加入 `-fno-pic -fno-pie`，使启动阶段按内核的地址布局生成指令。重新验证进入内核、执行内存自检和启动用户程序的完整链路。
- 复核 ELF 装载时补齐 ELF64、小端、版本、RISC-V 机器类型和可执行文件类型检查。装载器同时核对程序头范围、段对齐，并要求入口位于可执行段的文件内容内。用户缓冲区逐页验证有效位、用户位及读写权限，保护栈底页。
- 对按虚拟地址排列、字节范围互不重叠的 `PT_LOAD` 段，允许相邻段落在同一页。装载器保留前一段的尾页，只在首次分配时清零，分别复制各段的文件数据，并合并该页和对应 VMA 的权限。硬件按整页执行权限检查，因此共享页使用各段权限的并集。

**最终结果：**

- ✅ 普通 QEMU 启动能够进入 `exit` 用户程序，默认首个用户进程的 PID 为 2。
- ✅ 教师进程创建检查和 `testbss` 通过，验证了用户程序启动与 BSS 清零。

---

### 功能模块：复制用户进程功能

**负责人：** 2412950-路浩斌

#### 模块功能描述

**需要实现/修改的函数：**

```c
int do_fork(uint32_t clone_flags, uintptr_t stack, struct trapframe *tf);
static int copy_mm(uint32_t clone_flags, struct proc_struct *proc);
int dup_mmap(struct mm_struct *to, struct mm_struct *from);
int copy_range(pde_t *to, pde_t *from, uintptr_t start, uintptr_t end, bool share);
```

**功能说明：**

`do_fork()` 分配 PCB 和内核栈，复制地址空间并保存子进程现场。普通 `fork` 为子进程创建独立页表与 VMA，当前实现使用 COW 保持物理页共享，写入时再分离。`CLONE_VM` 路径共享整个地址空间并增加 `mm` 引用计数。子进程的 TrapFrame 把 `a0` 设为 0，父进程从系统调用得到子进程 PID。进程树和 PID 哈希表在关中断区更新，完成登记后才唤醒子进程。

#### 最终提示词

以下是经过迭代优化后，最终成功实现该功能的提示词：

````markdown
[PROMPT]
完成普通 fork 和内核线程共用的创建路径，使父子进程能从同一个系统调用点继续执行。

[RELY]
alloc_proc、setup_kstack、copy_thread、mm_create、setup_pgdir、lock_mm、unlock_mm、
vma_create、insert_vma_struct、copy_range、get_pid、hash_proc、set_links、wakeup_proc、
CLONE_VM、exit_mmap、put_pgdir 和 mm_destroy。

[GUARANTEE]
int do_fork(uint32_t clone_flags, uintptr_t stack, struct trapframe *tf);
static int copy_mm(uint32_t clone_flags, struct proc_struct *proc);
int dup_mmap(struct mm_struct *to, struct mm_struct *from);
int copy_range(pde_t *to, pde_t *from, uintptr_t start, uintptr_t end, bool share);

[SPECIFICATION]
正常场景：依次准备 PCB、内核栈、地址空间和 TrapFrame。普通 fork 复制 VMA 和用户页表，
          COW 模式允许共享物理页。CLONE_VM 增加同一 mm 的引用计数，纯内核线程允许 mm 为空。
返回约束：父进程返回子进程 PID，子进程在保存现场中返回 0。设置 PID、哈希和父子关系
          后才能唤醒子进程。
失败场景：按分配的逆序回收资源，子进程不能出现在进程树或调度路径中。
页表回收约束：先解除 VMA 的页映射，再释放已空的末级页表和中间目录；目录中有有效项时保留。
````

#### 实现迭代过程

本模块的实现经历了 1 次迭代，过程如下：

---

##### 第一次迭代

**遇到的问题：**

- 审查页表回收时发现，一张 Sv39 中间目录可覆盖多个 VMA。仅检查当前区间所在的目录项，无法判断这张目录是否已经完全为空。

**问题解决策略：**

- 在提示词中明确回收顺序。`exit_mmap()` 先解除全部 VMA 的数据页映射，`exit_range()` 再检查相关的下级页表和目录，只有全部表项都无效时才释放相应表页。
- 复核 COW 权限更新时，为 `tlb_invalidate()` 的 `sfence.vma` 增加 `memory` clobber，约束编译器不得把相关内存访问跨过该指令移动。
- 启动页表自检改从 `PADDR(KERNBASE)` 开始，以物理地址逐页核对直接映射并断言检查数量大于零。页表查询识别 1 GiB 和 2 MiB 叶项，`get_page()` 按叶项内偏移返回对应的 4 KiB 物理页描述符。普通映射创建和删除接口仍以 4 KiB 为单位，避免覆盖或误删大页。
- `page_insert()` 在分配页表或修改引用计数前检查权限。只写、没有读或执行权限的叶项，以及不符合用户只读约束的 COW 叶项返回 `-E_INVAL`。自检用合法权限测试插入和替换，并验证非法请求不改动已有映射与引用计数。

**最终结果：**

- ✅ `forktest` 创建并回收 32 个子进程，父子返回值和等待行为通过教师测试。
- ✅ COW 独立程序通过父子进程写入隔离及进程退出后的内存检查。

---

### 功能模块：其余系统调用功能

**负责人：** 2413771-罗裕城

#### 模块功能描述

**需要实现/修改的函数：**

```c
int do_exit(int error_code);
int do_yield(void);
int do_kill(int pid);
```

**功能说明：**

`do_exit()` 在回到内核页表后撤销当前进程对用户地址空间的引用，记录退出码并进入 `PROC_ZOMBIE`。等待中的父进程被唤醒，尚存子进程交给 init。`do_yield()` 设置 `need_resched`，由 Trap 返回路径安排调度。`do_kill()` 标记目标进程的 `PF_EXITING`，必要时唤醒处在可中断等待中的进程。退出进程自身的内核栈和 PCB 在父进程执行 `do_wait()` 时释放。

#### 最终提示词

以下是经过迭代优化后，最终成功实现该功能的提示词：

````markdown
[PROMPT]
完成 exit、yield 和 kill，使退出、状态通知、调度和父进程回收相互衔接。

[RELY]
current、idleproc、initproc、schedule、wakeup_proc、PROC_ZOMBIE、WT_CHILD、
WT_INTERRUPTED、PF_EXITING、mm_count_dec、exit_mmap、local_intr_save/restore、find_proc。

[GUARANTEE]
int do_exit(int error_code);
int do_yield(void);
int do_kill(int pid);

[SPECIFICATION]
退出场景：保护 idle 和 init。切回内核页表后释放当前进程的 mm 引用，
          记录退出码，唤醒等待的父进程，将孤儿交给 init，再进入调度。
让出场景：设置 need_resched 并返回 0，由 Trap 返回路径触发调度。
终止场景：在关中断区查找并标记目标，唤醒可中断等待者。
          无效目标返回 -E_INVAL，重复标记返回 -E_KILLED。
回收约束：子进程的内核栈和 PCB 由等待方释放。多进程压力测试结束后，
          物理页空闲数量应恢复到运行用户程序之前。
````

#### 实现迭代过程

本模块的实现经历了 2 次迭代，过程如下：

---

##### 第一次迭代

**遇到的问题：**

- 退出与等待涉及两次释放。当前进程还在内核栈上执行退出代码时，该栈必须保留到其他进程接手回收。

**问题解决策略：**

- 将退出时释放的用户地址空间与等待时释放的内核栈、PCB 分开。检查子进程状态、设置睡眠和切换放在同一关中断区间，子进程退出时唤醒等待的父进程。

---

##### 第二次迭代

**遇到的问题：**

- 首轮教师评分为 123/130。`forktest` 已输出自身通过信息，但缺少 `init check memory pass.`。SLOB 仍占有已经没有活动对象的物理页。

**问题解决策略：**

- 核对分配器空闲链表，将空闲块合并限制在同一物理页内。释放对象后，若其所在页已全部空闲，就摘除该空闲块并归还物理页。继续保留 init 的空闲页数断言。
- 复核大块分配发现，原先直接右移字节数会让 `8193` 字节请求只分到 `8192` 字节。现在按向上取整的页数计算分配阶数，并以 `size_t` 处理字节数和页数。小块分配入口也为 SLOB 元数据保留空间，避免接近一页的请求触发断言。
- `ksize()` 对 SLOB 小块扣除通用分配头，对大块报告对应阶数的页容量，返回类型与申请大小统一为 `size_t`。
- `kallocated()` 统计仍在使用的 `kmalloc` 分配的可用容量，统计口径与 `ksize()` 一致。内核启动时验证大小块分配和释放后的计数，init 另外比较用户程序执行前后的分配量和空闲物理页数。

**最终结果：**

- ✅ `exit` 验证退出码和等待，`spin` 验证时钟抢占、终止和回收。
- ✅ `forktest` 通过最终内存检查，重新评分为 130/130。

---

### Challenge：实现 Copy on Write（COW）机制

**负责人：** 2412950-路浩斌

普通 `fork` 时，`dup_mmap()` 为子进程复制 VMA，`copy_range()` 为子进程建立指向原物理页的 PTE。原先可写的页清除 W，并在父子 PTE 中设置 `PTE_COW`。父进程原有的地址翻译通过 TLB 刷新失效。写异常发生后，`resolve_cow()` 根据物理页引用数决定恢复权限或新建副本。

| 当前状态   | 事件                           | 状态变化                                           |
| ---------- | ------------------------------ | -------------------------------------------------- |
| 私有可写   | 普通 `fork`                  | 父子共享原页，双方 PTE 清除 W 并标记 COW           |
| 共享 COW   | 某个持有者写入，页引用数大于 1 | 写入方复制一页并改用私有可写映射，原页减少一个引用 |
| 单引用 COW | 最后一个持有者写入             | 同一页恢复 W 并清除 COW，无需复制                  |
| 原始只读   | 进程写入                       | 保持只读，按用户异常处理                           |
| 已映射     | 进程退出                       | 移除当前映射，最后一个引用释放物理页               |

内核通过 `copy_to_user()` 写回 `waitpid` 的退出码时，先验证用户写权限和实际页表项，遇到 COW 页同样先恢复权限或复制。保持原始只读页没有 `PTE_COW` 标记，可以防止写异常把原始只读映射升级为可写。

Dirty COW（CVE-2016-5195）源于 Linux 内核处理私有只读映射的 COW 时发生的竞争。内核即使曾经检查过权限，也必须保证实际写入的仍是经过授权的私有页。并发的映射变化如果让权限判断、所持页引用和最后写入的页面失去对应，只读权限就可能被破坏。多核 Linux 需要在并发页表修改和缺页处理期间协调页表锁、页引用和权限复核，并在映射变化后同步有关 CPU 的 TLB。Lab 5 的 uCore 在单核模型下验证 VMA 权限、PTE 的 COW 标记和页引用数。新增的编译器内存屏障用于约束编译器重排，多核同步仍需相应的锁和跨核 TLB 失效机制。

`user/cow.c` 验证父子分别修改数据后的隔离、单引用 COW 页恢复写权限，以及 `waitpid` 写回退出码。扩展用例增加了三代进程隔离、拒绝只读退出码缓冲区，以及两个页面仍被其他进程共享时的跨页写回。QEMU 输出 `cow pass.` 后还通过了 init 的内存检查。

启动时的 `check_cow_oom()` 建立两个共享映射，暂时占用剩余空闲页，再请求复制。分配失败应返回 `-E_NO_MEM`，两个 PTE、原页引用数和原页数据保持有效。归还空闲页后重试，验证新页内容、写权限及拆分后的引用数，最后检查物理页回收。

以上用例验证 uCore 的只读权限、共享页隔离和分配失败回滚。Dirty COW 的实际漏洞复现未纳入本实验。

---

### Challenge：用户程序何时被预先加载

**负责人：** 2411865-王泽浩

构建时，Makefile 使用 `tools/user.ld` 把用户程序链接为 ELF，再将 ELF 文件作为二进制数据嵌入内核镜像。QEMU 把内核镜像装入内存时，用户 ELF 的原始字节随镜像一并进入物理内存。直到 `user_main()` 选中程序、`kernel_execve()` 调用装载路径后，ELF 的各个段才由 `load_icode()` 放到该进程的用户虚拟地址空间。

通用操作系统通常从文件系统读取可执行文件，建立段映射，并可按缺页按需调入，动态链接程序还要加载解释器和共享库。Lab 5 的文件系统尚未参与这一流程，所以将测试程序直接编入内核镜像，便于在独立环境中验证装载和特权级切换。

---

### 练习：双重 GDB 调试系统调用及返回

用 Lab 5 当前源码构建 `hello`，跟踪一次正常的 `getpid()` 调用。宿主 GDB 启动带调试符号的 QEMU 4.1.1，在 `helper_raise_exception()` 和 `helper_sret()` 记录处理器状态。来宾 `gdb-multiarch` 连接同一 QEMU 的本地 GDB stub，以 `bin/kernel` 加载内核符号，再用 `add-symbol-file obj/__user_hello.out` 加载用户符号。

| 观察点 | 来宾侧记录 | 宿主侧记录 |
| --- | --- | --- |
| 用户态发起调用 | `0x800092` 是 `ecall`，`a0=0x12`，对应 `SYS_getpid`。 | `helper_raise_exception()` 记录 `priv=0`、`exception=8`。 |
| 进入内核并分发 | 进入 `__alltraps` 时 `scause=8`、`sepc=0x800092`。到 `syscall()` 时 TrapFrame 中的 `epc` 已增加 4，变成 `0x800096`。 | QEMU 的异常投递路径按委托关系将用户态环境调用送入 S 态。 |
| 返回用户态 | 内核执行 `sret` 前 `a0=2`。返回后指令地址为 `0x800096`，`a0` 仍为 2，即 `hello` 的 PID。 | `helper_sret()` 记录当前 `priv=1`、`SPP=0`、`sepc=0x800096`，对应从 S 态返回 U 态。 |

TCG 先把来宾指令翻译成中间操作，再为翻译块生成宿主代码。实际的 `in_asm,op` 日志分别记录了用户 `ecall` 对应的 `call raise_exception`，以及内核 `sret` 对应的 `call sret`。宿主 GDB 的回溯都显示调用来自 `code_gen_buffer`。QEMU 通过异常处理逻辑保存来宾 PC 和异常编号，再按 `stvec` 进入 S 态。返回时，`helper_sret()` 根据 `SPP` 恢复特权级，取 `sepc` 作为下一条来宾指令的地址。这与 Lab 2 的地址翻译调试都涉及 QEMU 的软件模拟，Lab 2 关注取指或访存引起的地址转换，本次关注特权指令的翻译及执行。

第一次用来宾 GDB 在 `ecall` 处执行 `si`，结果直接停在用户态下一条指令。随后才设内核分发断点，抓到的是另一条系统调用。Codex 根据日志中调用号由 `0x12` 变成 `0x1e`、返回地址不一致的线索，把断点改为 `ecall → __alltraps → syscall → sret → 用户返回地址`，再用宿主断点的来宾 PC 和 `sepc` 对齐同一次 `getpid`。这次调试说明，单步停在哪一层取决于模拟器和调试器的行为，判断是否跟踪到同一次调用还要核对寄存器和地址。

复现时先执行 `make build-hello GCCPREFIX=riscv64-linux-gnu-`。宿主端用 `gdb -x logs/host.gdb --args` 启动带调试符号的 QEMU，参数为 `-machine virt -bios default -display none -monitor none -serial file:serial.log -device loader,file=bin/ucore.img,addr=0x80200000 -S -gdb tcp:127.0.0.1:12455`。来宾端执行 `gdb-multiarch -x logs/guest.gdb`。命令文件中的断点地址取自本次构建。启用 TCG 日志时加上 `-d in_asm,op -dfilter 0x800092..0x800096,0xffffffffc0200dfa..0xffffffffc0200dfa -D tcg.log`。

![双重 GDB 和 TCG 关键输出（摘自实跑日志）](./images/double_gdb.png)

---

## 五、测试与验证

用当前 Lab 5 源码在 WSL 中重新构建和运行。以下 Make 命令均采用 `GCCPREFIX=riscv64-linux-gnu-`。

| 验证项 | 运行方式 | 复测结果 |
| --- | --- | --- |
| 普通启动 | `make` 后执行 `make qemu` | 默认 `exit` 程序通过，启动阶段的 COW 内存不足自检通过。 |
| 自动评分 | `make grade` | 13 个用例全部通过，**130/130**。 |
| 用户态 COW | `make build-cow` 后执行 `make qemu` | 输出 `check_cow_oom() succeeded!`、`cow pass.` 和 `init check memory pass.`。[COW 日志](./logs/cow.log) |
| 用户态 exec | `make build-exectest` 后执行 `make qemu` | 非法指针、非法 ELF 和不支持的机器类型按预期处理。合法 ELF 和同页段 ELF 均能运行，输出 `exec shared page pass.` 和 `exectest pass.`。 |
| `ksize()` 专项 | 在临时内核副本的 `pmm_init()` 调用之后插入断言 | 检查 1、16、17、4063、4064、4097、8193 字节申请的可用容量、末字节写入和释放前后统计，输出 `ksize checks pass.`。 |

`ksize checks pass.` 来自临时验证副本，正式源码的启动自检输出 `kmalloc_init() succeeded!`。双重 GDB 的操作和记录见前一章的分支任务。

**测试截图：**

下图从本次复跑的终端日志截取关键行并排版。上表链接的运行日志保留了从构建到内存检查完成的输出。

![普通编译及 QEMU 启动输出](./images/make_qemu.png)

![COW 用例的 QEMU 输出](./images/make_qemu_cow.png)

![用户态 exec 与同页段用例输出](./images/make_qemu_exectest.png)

![临时内核副本的 ksize 专项测试](./images/make_qemu_ksize.png)

![测试结果截图](./images/test_result.png)

---

## 六、实验总结与收获

### 对操作系统的理解

| OS 原理知识点 | 本实验中的对应实现与关系 | 与通用操作系统的区别 |
| --- | --- | --- |
| 系统调用 | `ecall` 提供受控的内核入口，`syscall()` 完成分派，`sret` 恢复用户现场。 | 分发表主要覆盖本实验的进程管理和控制台操作。 |
| 进程管理 | `proc_struct` 记录进程状态和父子关系，`do_fork()` 准备新进程的页表、内核栈及寄存器现场。 | 实验用 `PF_EXITING` 标记退出，通用进程管理还需要完整的信号排队和递送。 |
| 虚拟内存 | `mm_struct` 管理地址空间，VMA 描述地址范围及逻辑权限，Sv39 页表决定实际翻译和硬件权限。 | 用户程序段和用户栈主要在装载时建立映射，通用系统还可在缺页时从文件按需调入。 |
| 写时复制 | VMA 保留逻辑写权限，页表用 `PTE_COW` 标记暂时只读的页。`resolve_cow()` 在写入前分离共享页。 | 实验采用单核模型。多核实现还需要协调页表修改、引用计数和 TLB 失效。 |
| 进程同步 | `do_wait()` 检查子进程状态后睡眠，退出路径通过 `wakeup_proc()` 唤醒父进程。 | 实验主要用关本地中断保护临界区，多核系统还需要跨 CPU 的锁或其他同步机制。 |
| 程序装载 | `load_icode()` 解释 ELF 程序头，设置段权限、用户栈和程序入口。 | ELF 预嵌入内核镜像，通用系统通常由文件系统提供可执行文件，还可启动动态链接器。 |
| 进程调度 | 时钟中断和 `yield` 设置 `need_resched`，`schedule()` 从进程链表选择可运行进程。 | 实验采用简单的轮转，通用系统还会考虑优先级、交互延迟和多核负载。 |

本实验尚未涉及完整的信号递送、文件描述符继承、按需文件映射、动态链接和跨核 TLB 同步。

### AI 协作开发的经验

这次印象比较深的是 QEMU 打印完 OpenSBI 信息就停住了。当时还没有看到内核的第一条输出，我们顺着实际执行的启动指令往下查，发现开启分页前已经尝试通过 GOT 取高地址。直到调整 Makefile 的编译参数，才看到内核进入用户程序。这让我们意识到，调一个用户进程功能也可能需要回头看启动代码和工具链。

另一次是 `forktest` 自己打印了通过，评分却少了 init 的内存检查。沿着子进程回收一路核对，才发现完全空闲的页还留在 SLOB。这次以后，我们写提示词时会提前交代每项资源由谁回收，以及用哪条日志或断言确认资源已经归还。

---
