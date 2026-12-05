# AnyPad PS5 — 开发交接（2.0.0 之后）

这份文档给“下一个对话”的我用：先读完它，再读 `src/vib.c`、`src/vibhook.c`、`src/ps5_vpad.c`。

## 项目与环境

- 工作区：`/home/euibiel/projects/AnyPad-PS5-English`（Windows 侧是 `\\wsl.localhost\...`）
- 构建：`PS5_PAYLOAD_SDK=/opt/ps5-payload-sdk make ps5`
- 产物：`dist/AnyPad-PS5-<version>.elf`，版本写在 `src/version.h`，每次改动 +1
- 测试机：PS5 **13.60** + **kstuff-ng v1.01**；手柄环境：一只 AnyPad 手柄 + 原生 DualSense
- 加载：Payload Manager，ELF 放 U 盘根目录

## 当前能力（2.0.0）

- **经典马达震动**：游戏调用 `scePadSetVibration` 时，把值转发给蓝牙手柄。
  已验证：《33号远征队》《双影奇境》。
- **切账号后游戏内可用**：检测到新的游戏进程时自动重建虚拟手柄，让游戏在启动后重新枚举到它。
- **停止**：超过 1.2 秒没有新样本、或钩子进程退出时，主动发 `0,0`。
- **双人**：在“P1 不走经典马达”的游戏里各自震；精确的 handle→vpad 映射**尚未实现**。

## 实现要点

1. **进程枚举**：遍历内核 `allproc`（`KERNEL_ADDRESS_ALLPROC`），进程身份 = `pid + struct proc 地址 + 模块链表头`（内核三者都可能复用）。
2. **函数定位**：`nid_encode()` 算符号 NID → 遍历模块 `dynsec` 的重定位表（`symtab`/`strtab`/`pltrela`），按 NID 匹配 GOT 槽。认不出就不挂钩子。
3. **钩子安装**：在槽附近找全零可写页 → 写入 stub → `kernel_set_vmem_protection` 加 RWX → 改 GOT 槽。
   - `scePadSetVibration`：stub 记录 handle + 2 字节马达 + seq，然后尾调用原函数。
   - `scePadRead` / `scePadReadState`：`call/ret` 变体，记录 handle + 返回数据里的字段（时间戳映射用，目前对不上）。
4. **转发**：轮询信箱 → `vpad_slot_for_handle()` → `host_set_rumble()`；只有一个虚拟手柄时兜底转发；非零值每 250 ms 重发。
5. **虚拟手柄**：`scePadVirtualDeviceAddDevice` + `InsertData`；新游戏进程出现时 `vpad_cycle_all()` 重建。

## 关键文件

| 文件 | 作用 |
|---|---|
| `src/vib.c` | 进程扫描、NID 识别、GOT 钩子安装、vpad 重建 |
| `src/vibhook.c` | stub 机器码生成、信箱轮询、转发/停止 |
| `src/ps5_vpad.c` | 虚拟手柄创建/识别/输入注入、槽位查询 |
| `src/host.c` | `host_set_rumble()`（保留灯色，只改马达） |
| `src/ps5_main.c` | 主循环，调用 `vib_poll()` |

## 已知限制 / 待办

1. **handle → 虚拟手柄映射未实现**：read 接口的时间戳和我们的时钟对不上（系统会改写）。下一步可试：hook `scePadOpen`/`scePadGetHandle` 拿 `账号→handle`，再从系统登录日志 `[LoginMgr] {"DeviceId":..., "UserId":...}` 拿 `虚拟手柄→账号`。
2. 音频触觉游戏（Astro Bot）不支持：`scePadSetVibration` 只收到 0。
3. PS4 兼容层游戏（星露谷）不走这个调用路径。
4. P2 账号流程受 PS5 会话归属限制（游戏由哪个账号启动，谁就是 P1）。
5. 风险：游戏若用经典马达驱动 DualSense，虚拟手柄会镜像震动。

## 调试注意事项

- 工作区在 WSL UNC 路径上，Windows 侧 `write`/`edit` 工具经常报 `GetFileSecurityW EIO`。改文件用 `wsl.exe` 跑 Python 脚本，或在 WSL 里直接改。
- 日志：`/data/anypad/anypad.log`，每次启动覆盖。
- **换版本必须完全关闭并重启游戏进程**，否则 GOT 里还留着旧 stub。
- 配置：`/data/anypad/vibration`（`off` / `dryrun`）、`/data/anypad/vib_debug`（详细日志）。
- 测试流程：停旧实例 → 加载新 ELF → 进游戏 → 复现 → 取日志。

## 下一步建议

- 映射：见上面第 1 条。
- 或：音频触觉（hook `sceAudioOutOutput`，算 RMS 驱动马达），工程量大。
