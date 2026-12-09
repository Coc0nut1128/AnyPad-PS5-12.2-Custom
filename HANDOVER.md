# AnyPad PS5 — 开发交接（2.2.6）

这份文档给“下一个对话 / 下一个维护者”用：先读完它，再读 `src/vib.c`、`src/vibhook.c`、`src/ps5_vpad.c`。
文末“排查记录”尤其重要 —— 那里列着**已经被排除的假设**，别再走一遍。

## 项目与环境

- 工作区：`/home/euibiel/projects/AnyPad-PS5-English`（Windows 侧是 `\\wsl.localhost\...`）
- 构建：`PS5_PAYLOAD_SDK=/opt/ps5-payload-sdk make ps5`
- 产物：`dist/AnyPad-PS5-<version>.elf`，版本写在 `src/version.h`
- 测试机：PS5 **13.60** + **kstuff-ng v1.01**；手柄：AnyPad 接的一只 LE Xbox 手柄 + 原生 DualSense
- 加载：Payload Manager，ELF 放 U 盘根目录

## 当前能力（2.2.6）

- **经典马达震动 + handle → 虚拟手柄映射**：游戏调 `scePadSetVibration` 时，把值转发给**它真正想震的那只**手柄。
  一只 AnyPad 手柄 + 原生 DualSense，各自震动、互不干扰（已上机验证，映射判定到最高级）。
- **切账号后游戏内可用**：检测到新的游戏进程时自动重建虚拟手柄。
- **停止**：超过 1.2 秒没有新样本、或钩子进程退出时，主动发 `0,0`。
- 最多 4 只手柄（`HOST_MAX_PADS`）。

## 实现要点

1. **进程枚举**：遍历内核 `allproc`（`KERNEL_ADDRESS_ALLPROC`），进程身份 = `pid + struct proc 地址 + 模块链表头`（内核三者都可能复用）。
2. **函数定位**：`nid_encode()` 算符号 NID → 遍历模块 `dynsec` 的重定位表，按 NID 匹配 GOT 槽。
   挂 5 个：`scePadSetVibration`、`scePadReadState`、`scePadRead`、`scePadOpen`、`scePadGetHandle`。
   注意：重定位表里的符号串就是 **NID**（如 `q1cHNfGycLI`），不是函数名；日志里的 tag 是按“哪个 NID 命中”查表得到的。
3. **借页**：`cave_alloc()` 给每个**进程**借**一页**（不是每个钩子一页）。布局：
   stub 区 `page+0..6*96`，信箱 `page+0x800+0x100*n`，每片分配前现场验零。
   2.0.1 曾尝试每钩子一页，结果游戏数据段凑不出 4~5 个全零页，`scePadSetVibration` 没装上 —— **完全没震动**。
4. **映射**：读接口的 stub 把游戏读到的整帧 `ScePadData`（120 字节）抄到信箱，`ps5_vpad.c` 保存自己插入过的帧，
   `vpad_slot_for_frame()` 三级判定并写进日志：
   - `3` 整帧一致（只有时间戳不同，系统会改写）；
   - `2` 只比对 0..76 字节（按键/摇杆/扳机/体感/触摸）；
   - `1` 只有朝向标记 `(0,0,0,1)`（虚拟手柄必写、真手柄不会出现），**只在只有一个虚拟手柄时使用**。
   映射带 `pid`（libScePad handle 是进程内的），`vpad_generation()` 变化时全部作废。
   全零帧（没人写过，`scePadRead` 回“无新数据”时）不参与判断；**已映射的 handle 不会被“无标记帧”改判**。
5. **转发**：已知映射 → `host_set_rumble()`；没有映射时只在“仅一只虚拟手柄”时兜底；非零值每 250 ms 重发。
   真手柄的 handle 会被记成“非我族类”并拒绝转发（日志 `is a real controller: its motors are left alone`）。
6. **虚拟手柄**：`scePadVirtualDeviceAddDevice` + `InsertData`；`ps_tick()` 每 50 ms 保活重发（让映射能用到第 2/3 级）。
   **只在手柄发出第一帧输入报告后才创建** —— 一个“存在但手柄还不能用”的虚拟手柄会弹选账号窗口，
   **把整个控制台卡死**（实测 107 秒两只手柄都动不了）。`/data/anypad/vpad_when` 可覆盖，但 `connect` 是坑。
7. **蓝牙层**：LE 与 Classic 两条路径。配对模式判定靠广播里的 **Flags 位**（`flags & 0x03` 即可发现位）；
   可发现说明手柄在配对模式，此时**丢弃旧密钥重新配对**（Classic 路径一直这么做，LE 2.0.9 才补上）。

## 关键文件

| 文件 | 作用 |
|---|---|
| `src/vib.c` | 进程扫描、NID 识别、GOT 钩子安装、借页 |
| `src/vibhook.c` | stub 机器码生成、信箱轮询、handle→槽位映射表、转发/停止 |
| `src/ps5_vpad.c` | 虚拟手柄创建/识别/输入注入、插入帧历史与比对、保活 |
| `src/host.c` | 蓝牙主机：配对、重连、L2CAP、SDP、HID、`host_set_rumble()` |
| `src/le.c` | BLE：扫描、SMP 配对、GATT、通知、输出报告 |
| `src/ps5_main.c` | 主循环、手柄连接事件 → 何时创建虚拟手柄 |

## 已知限制 / 待办

1. **LE Xbox 手柄首次配对后约两分钟不可用**（灯一直闪、零输入），之后自行恢复；重连是秒连。
   **只影响 Xbox 这只**（NS Pro 这类 Classic 手柄是秒连的），别把它写成"所有手柄"。
   已确认是**手柄自己退出配对模式的节奏**，主机侧无解（见排查记录）。产品上按“一次性代价”处理：
   不卡控制台、文档里写明“等灯停”。
1b. **Xbox 手柄"激活重连"后要按一下键才弹选账号窗口**。原因：虚拟手柄故意等到第一帧输入才创建
   （否则可能卡死控制台），而 Xbox 手柄不碰它就不发。**候选修法（未验证）**：`vpad_when=auto`
   恢复成"配对模式 → 等第一帧；普通重连 → 连上就建"（2.0.9 的行为，当时实测 B 场景弹窗即时
   且没卡死），风险是普通重连时若手柄其实还没就绪，会退化成卡死。要改先量一次重连时
   `first input report` 的耗时。
2. **两只以上 AnyPad 虚拟手柄未验证**。第 1 级标记判定在 `vpad_live_count() > 1` 时被跳过；
   2.0.5 的保活本意是让第 2/3 级成为常态，但没实测过。接第二只之前先看单手柄日志里映射等级是否已是 `the data` / `the whole frame`。
3. **多人局的扫描策略没做**：现在是配对窗口内一轮接一轮 inquiry（会占掉约一半射频）。
   建议方案（未实现、未验证）：分轮次 inquiry（跑一轮停 10~20 秒）、已连接时降低 LE 扫描占空（0x100/0x30）、
   只在“手柄正在建立链路”时完全静默。
4. **音频触觉游戏**（Astro Bot）不支持：`scePadSetVibration` 只收到 0。
5. **PS4 兼容层游戏**（星露谷）不走这个调用路径。
6. P2 账号流程受 PS5 会话归属限制（游戏由哪个账号启动，谁就是 P1）。

## 多手柄虚拟设备：先做这个验证（5 分钟，别先改代码）

**现状**：两只手柄都能连上、都能读到输入，但只有第一只拿到虚拟 DualSense。日志：

```
slot 1: the device did not answer the probe; 1 id(s) do:
slot 1:   0x9030d answers          ← 只有 slot 0 的那只在应答
slot 1: retrying in 3000 ms
slot 1: giving up on this controller for now
```

这是项目第一次尝试**同时**存在两个虚拟设备（以前都是"一只 AnyPad + 原生 DualSense"）。

**要在动手之前分清的三件事**，它们的修法完全不同：

| 假设 | 判据 | 若成立怎么办 |
|---|---|---|
| A. 控制台只允许一个虚拟设备 | 创建第二个时 `AddDevice` 直接返回错误码，且没有任何新 id 应答 | 硬件/系统限制，只能做"轮换"（第二人用原生手柄） |
| B. 第一个必须先"分配"才能建第二个 | 插上两只手柄、但**在分配界面什么都不做**时，第二个必然失败；把第一只分配完（选快速游玩）后再插第二只，第二个成功 | 不是 bug，是要引导用户先分配；代码里给提示 |
| C. 第二个设备的 id/tag 不是 `0x030d` | 把探测范围放宽到 `0x0300~0x031F`（先 tag 后 n）后，出现**新的**应答 id | 放宽探测范围即可 |

**结果（2026-12-09，已打通）**：两只手柄同时出虚拟手柄，实测可用。

- **第二个虚拟设备的 tag 是 `0x030c`，不是 `0x030d`**。第一条链路一直是 `0x?030d`，所以只扫
  `0x030d` 的版本永远只能找到第一个设备。这就是"第二只手柄建不出虚拟手柄"的真正原因。
  实测：`slot 0: device 0x19030d`、`slot 1: device 0x1a030c`。
- **控制台一次只分配一个虚拟设备**：第二个在第一只分配完之前创建了也不应答。创建必须**串行**，
  否则两个"待分配"界面同时挂着，用户会落在那个死的上面（`another_slot_is_unassigned()`）。
- **探测必须小**：为了找 tag 曾往两千个设备号里灌 `InsertData`，结果控制台的手柄管理模块被打乱，
  **两只手柄同时掉线重连，设备号还每次 +1**。现在只扫 `0x030d` / `0x030c`（128 次），
  全波段只作为最后手段、每槽一次。
- 掉线原因码参考：`0x13` 对端主动断开（手柄自己）、`0x08` 链路超时、`0x16` 本地主动断开（我们）。

**验证结果（2026-12-09，早期）**：假设 **B** 成立。实测：两只虚拟设备都被创建
（`slot 1: AddDevice 0x803b0006`），但第一个没分配前第二个**不响应数据**；探测 12 秒就放弃，
而用户分配第一只要更久，所以第二只永远找不到 —— 之后第二只的选账号界面其实弹出来了。
2.2.1 把探测改成**每 5 秒一次、共 24 次（2 分钟）**，分配完第一只就能找到第二只。
**不是"控制台只允许一个虚拟设备"**（已证伪）。

**验证步骤（不改代码，只看日志）**

1. 加载当前版本，**两只手柄都连上**（先连 A，再连 B）。
2. 进账户界面，**不要分配**，等 20 秒，记录日志里 `slot 1:` 的所有行。
3. 把第一只（slot 0）**分配掉**（选"快速游玩 / 访客"），等 10 秒。
4. 看日志里 slot 1 有没有变成 `virtual pad ready`。
5. 再补一次对照：**只连一只**，确认 slot 0 正常（排除回归）。

判读：第 2 步失败、第 4 步成功 → **假设 B**；两步都失败 → A 或 C，此时才去改探测范围。

**动手时必须保持的行为**

- **绝不能在收到第一帧输入之前创建虚拟手柄**（实测会让控制台冻结 107 秒）。
- 探测每轮要调几十次 `InsertData`，和喂手柄同线程，**必须限次数**（现在最多 4 轮）。
- `scePadVirtualDeviceAddDevice` 返回 `0x803b0006` 是"等待分配"，**不是失败**。
- `HOST_MAX_PADS = 4`，最终要能 4 只同时玩。

## 已知的坑：内核日志是单读者的

虚拟手柄的设备号只能从内核日志的 `SCE_MBUS_EVENT_DEVICE_ADDED` 读到，而 PS5 上 `/dev/klog`
只允许一个读者。别的插件（日志查看器、远程调试、某些 HEN 功能）先占了，我们就拿不到，
**虚拟手柄根本不会被创建** —— 表现是"蓝牙连上了、网页能看到手柄，但没有选账号的窗口、
手柄也不能操作"。

2.1.1：打不开就每 3 秒重试，并分别记录 `port 3232 errno` 和 `/dev/klog errno`。
**2.1.3 起不再依赖 klog**：打不开日志源时照常创建设备，然后**探测**设备号 ——
这台主机发出的虚拟设备号都是 `0x?030d` 形状（高位是序号、低 16 位固定），
所以创建后"开始接受 `InsertData` 的那个 id"就是我们的。创建前就能应答的 id 会被记下并跳过，
避免把上一次残留的设备认成新的。`/data/anypad/no_probe` 可关掉探测。

`0x803b0006` **不是失败**，含义是"选账号界面待确认"（社区实现 Ghostpad 的结论），
设备其实已经创建成功 —— 历次日志里一直如此。

**Switch 子命令必须带 CRC32**（`crc32_seal_switch`：同样的多项式、种子 0xFFFFFFFF、
**末尾不取反**、并且**不含 0xA2 头**——0xA2 是索尼的约定）。2.1.35 之前 `switch_subcmd()`
只发 11 字节、没有 CRC，手柄"半接受"：模式确实切了，但数据成串乱跳。查这类问题先核对包的
字节结构，不要先怀疑射频。

**震动钩子可能因为"代码页空间不足"整条失效**，表现是**所有手柄都不震**（不是手柄问题）。
日志特征：`no room in the cave page for scePadSetVibration` + `GOT: 0 slot(s) point at
scePadSetVibration`。原因：借用的页面只给了 0x400 字节放桩，而游戏的零字节区可能很短。
2.2.6 起桩区扩到 0x700，装不下时**再借一页**（`cave_alloc` 会遍历所有已借页面）。
这个故障**和游戏的内存布局有关**，所以会时好时坏——遇到"突然都不震了"，先查这两行日志。

**这只 Switch 手柄一被写就不发数据。** 实测：30 Hz 写 → 第一窗口 9 帧（46 个应答），
之后完全 0 帧，而我们每 5 秒仍发出 146 个包；250 Hz 写 → 直接关机。**Windows 上它流畅，
因为 Windows 只在震动变化时才写。** 所以正确做法就是"不写"，靠 5 秒的静默检测兜底。
不要再试图"用持续写包鼓励它发 60 fps"——已证伪两次。

**不要给"往手柄写包的频率"留可配置项。** 这个旋钮被做过两次，两次都把手柄写关机：
一次是固定 16 ms，一次是 `keepalive_ms=0` 被缓存成 `-1`（`if (cached) return cached;` 把
`-1` 当成有效值）导致每圈循环都发。**默认不写**，只在检测到手柄 5 秒内少于 5 帧时才唤醒一次。
如果日志里出现成片的 `l2cap: no controller buffer free, frame dropped`，就是写得太多了。

**绝对不要用高频往 Switch 手柄写包。** 实测每 16 ms 写一次：手柄 5 秒内回了 **43 个**应答，
然后停发数据、`never switched to its full report`，**最后自己关机了**（用户看到"手柄灭了"）。
`keepalive_ms` 只允许**比默认 100 ms 更慢**，代码里做了下限钳制。

**LE 扫描的占空比很关键**：扫描不只用于配对，还用于找"已配对但没连上"的手柄。两只手柄
配过、只连一只时，扫描会一直跑。旧参数是 `0x60/0x30` = **50% 占空**，实测把 Classic 手柄
的链路饿到不能玩。2.1.11 改成 `0x100/0x30` ≈ **19%**，发现延迟仍在百毫秒级。

**握手探测会卡顿**：设备号探测每轮要调用几十次 `InsertData`，和喂手柄是同一个线程。
2.1.11 起最多试 4 轮就放弃（`VPAD_PROBE_TRIES`），不再每 3 秒无限重试。

**连着用手柄的时候不能扫。** 配对窗口默认 5 分钟，旧代码在窗口内**一直** inquiry；而经典
inquiry 要遍历所有信道，会把手柄的链路饿死 —— 实测两只手柄都连着时每 10 秒一轮 inquiry，
NS Pro（Classic）基本没法用，同射频的 Xbox 也跟着卡。
2.1.9 起 `host_scan_wanted()`：**第一只手柄就绪后就停止搜索**；只有**用户主动要求配对**
（`/data/anypad/pair` 或菜单按钮，走 `host_pair_user()`）时才在有手柄连接的情况下继续扫。
要支持"边玩边加手柄"，就靠这个显式请求。

**别去"轮流占用"射频 —— 那是错的。** 2.1.6/2.1.7 曾让 LE 扫描和 inquiry 每 6 秒交替，
结果 inquiry 要么被拒（`0x0c`）、要么被接受但什么结果都不给（5 次 `started`、0 次
`finished`，连旁边的电视都搜不到）。**2.1.4 的日志证明两者本来可以并存**：LE 扫描一直在跑，
inquiry 也正常 `started` → `finished` → 报结果。所以 2.1.8 把相位逻辑整个删掉，
只在芯片**真的**拒绝 inquiry 时等 2 秒重试并记一行。**不要再加开关扫描的"优化"。**

（以下为当时的错误假设，留作记录）芯片回 `0x0c`（Command Disallowed）。
旧代码把这个状态当作"inquiry 没跑"然后立刻重发，**每 4 毫秒一次** —— 实测一份日志刷了
两万行，inquiry 永远没真正启动，于是 **Classic 手柄（Switch Pro 等）根本搜不到、配不上**。
2.1.6 起两者**轮流占用**（`scan_phase_tick()`），被拒的 inquiry 等 2 秒并只记一次。
**2.1.7 修正**：不能在中途取消 inquiry —— 取消命令本身也会被拒（`0x0c`），芯片和我们的状态就
对不上了，结果一个 Inquiry Result 都收不到（实测 27 次 `started`、0 次 `finished`）。
现在 **inquiry 一次跑完**（10.24 秒），靠 `Inquiry Complete` 事件把射频交回 LE 扫描，
外加 15 秒兜底。
新增 `host_t.scan_phase` / `scan_next` / `inq_retry_at`。

**Classic 手柄"密钥对不上"会永久连不上**：手柄主动发 Connection Request、我们接受，但之后
通道 20 秒建不起来（`dropped (no connection)`）。原因是 `pads.db` 里的 link key 和手柄持有
的不一致。2.1.5 起这种超时会**主动删掉该记录**，让手柄进入配对模式后能重新配对
（日志 `it did not accept the key on file; forgetting it`）。

**虚拟设备槽位是有限的**（社区实现 Ghostpad 里写死 `MAX_SLOTS = 4`）。反复重载/崩溃会留下
未删除的虚拟设备占住槽位，新设备就建不出来 —— 表现是"手柄连上了但什么都没发生"。
2.1.4 起启动时扫 `0x?030d` 空间并删除残留（`/data/anypad/keep_stale` 可保留）。

如果以后连探测也不可用，还有两条路：`/dev/hid` 的虚拟手柄 ABI（FGG-XSense 那套 ioctl，13.60 有验证），
或者订阅 MBus 设备事件（`libSceMbus` 是否有这类导出，2.1.2 已在日志里探测）。

## 排查记录（已排除的假设，别再走一遍）

现象：LE Xbox 手柄全新配对后，链路已加密、GATT 已完成、`ready as Xbox`，但**一条通知都没有**，
约 110~120 秒后才开始发输入（连续实测 96 / 115 / 116 / 115 / 114.6 / 114.85 / 118.5 秒）。

| 假设 | 怎么验的 | 结果 |
|---|---|---|
| 我们丢包 | 在 ATT 层统计**所有**通知（不管认不认得） | 0 条 —— 手柄真没发 |
| 射频被 Classic inquiry 抢 | 2.0.15 连上就取消 inquiry | 114.6 秒，**无变化**；已回退 |
| 连接参数不对 | 按 xpadneo 建议改成 8.75–11.25 ms | 无变化 |
| 没写 HID Control Point | 2.0.14 补写 `0x2A4C = 0x01` | 无变化 |
| 没发输出报告 / 发得不够 | 发 0x03 中性包，每 2 秒重发 15 次，全部 confirmed 写 | 无变化，无 ATT 错误 |
| 配对后的“坏状态” | 2.0.16 配对后主动断开改走重连（机制确认生效） | 114.85 秒，**无变化** |
| Secure Connections 有怪癖 | 2.0.17 改走 legacy Just Works | 118.5 秒，**无变化** |

外部资料：xpadneo 的 `TROUBLESHOOTING.md` 有一节 “Controller Keeps Blinking After Pairing”，
描述完全一致（“LED keeps blinking fast and it sends no input … after about 150 seconds the controller
drops the connection”），归因于**手柄固件**，建议 `Privacy = device` / `JustWorksRepairing = always`
/ 连接参数 —— 后两项都试过，无效。
**下一步只有空口抓包**：在 Windows 上配对一次、抓 HCI/BLE，对比它在配对完成后到底写了什么。

## 调试注意事项

- 工作区在 WSL UNC 路径上，Windows 侧 `write`/`edit` 工具会报 `GetFileSecurityW EIO`。
  改文件用 `wsl.exe` 跑 Python（`@'...'@ | wsl -d Ubuntu -- python3 -`）。
- 日志：`/data/anypad/anypad.log`，每次启动覆盖。
- **换版本必须完全关闭并重启游戏进程**，否则 GOT 里还留着旧 stub。
- 配置：`/data/anypad/vibration`（`off` / `dryrun`）、`vib_debug`（详细日志）、
  `vpad_when`（`input` 默认 / `connect`）、`bind_user`（强制绑账号）、`le_legacy`（强制 Just Works）。
- 看日志的顺序：
  ```
  grep -E 'hooked scePadSetVibration|cave page|stub at'        # 钩子都在吗
  grep -E 'is virtual pad slot|is a real controller'           # 谁是谁
  grep -E 'no virtual pad matches|first difference'            # 异常（带字节偏移）
  grep -E 'slot 0: rumble|sample handle'                       # 实际发出去的震动
  ```

## 下一步建议

1. **多手柄虚拟设备**：先按上面"先做这个验证"的 5 分钟实验分清是 A/B/C 哪种，再改代码。
2. 两只 AnyPad 的映射实测（第 2 条限制）。
3. 多人局扫描策略（第 3 条限制），做完要能用 4 只手柄同时玩。
4. 空口抓包解掉首次配对两分钟。
5. 音频触觉（hook `sceAudioOutOutput`，算 RMS 驱动马达），工程量大。
