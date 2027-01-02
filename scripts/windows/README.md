# TB375FC Windows 侧只读预检与 Agent 入口

> 严格只读：本目录脚本**不执行任何刷机、解锁、分区或删除操作**，仅用于 2027-01-10 后在 Windows 主机上做物料预检、双副本备份 SHA-256 核对，以及为 Windows Agent 提供统一启动门禁。

## 推荐 Windows 目录布局（短 ASCII 路径）

兼容两种常见布局：扁平根目录布局，或与 `precheck-tb375fc.ps1` / `op-cards.md` 对齐的分层布局（`images\` 与 `backup\stock-091\`）：

```text
C:\tb375fc\
  TB375FC-Flash.cmd
  tb375fc-agent-entry.ps1
  backup\stock-091\boot_a_stock_16020091.bin   # 或直接放在 C:\tb375fc\
  images\unixnu-boot_a-gpuaddonsfw-2d185e7e-mali3.img  # 或直接放在 C:\tb375fc\
  images\unixnu-boot_a-gpuaddonsfw-2d185e7e-mali4.img
  images\unixnu-boot_a-stage0-eea7872-f0-timeout15s.img
  images\unixnu-userdata-root-v2.img
  images\unixnu-userdata-root-v2.img.json
```

## 三种运行模式

1. **只读物料与 seed 配对预检**：
   ```bat
   TB375FC-Flash.cmd -CheckOnly
   ```
2. **交给 Windows Agent 执行前初始化（预检 + 输出硬门禁摘要）**：
   ```bat
   TB375FC-Flash.cmd -Agent
   ```
   配合主文档 `docs/windows-agent-flash-playbook.md` 使用。
3. **解锁前双副本备份逐文件 SHA-256 一致性校验**（支持位置参数与显式具名参数两种写法）：
   ```bat
   TB375FC-Flash.cmd -VerifyBackup C:\tb375fc\backup\copy1 D:\tb375fc-backup\copy2
   TB375FC-Flash.cmd -VerifyBackup -CopyA C:\tb375fc\backup\copy1 -CopyB D:\tb375fc-backup\copy2
   ```

## 说明
- 兼容 Windows PowerShell 5.1+（纯 ASCII 源码，避免中文编码乱码）。
- 如设备仓内同目录存在 `precheck-tb375fc.ps1`，可配合执行完整四固件包与驱动校验。
