# TurboAPU 测试套件说明

本目录包含 `TurboAPU` 的宿主机离线单元测试与跨 macOS 13–26 内核集合（KC）静态符号验证工具，用于在缺乏全套实体硬件（如 Ryzen 2000–5000、未来 RDNA 2、无 eDP 台式机/迷你主机、AMD/NVIDIA 双显卡）的情况下，最大化覆盖逻辑验证。

## 一键运行命令
在仓库根目录执行：
```bash
make test       # 编译并运行全部 C++17 宿主机单元测试
make verify-kc  # 扫描 macOS 13 / 14 / 15 / 26 SystemKernelExtensions.kc 符号
make audit      # 运行仓库卫生与来源合规审计（SPDX、二进制、路径、来源文件检查）
```

## 测试文件清单

| 文件 | 功能说明 | 覆盖场景 |
| :--- | :--- | :--- |
| `test_hardware_profile.cpp` | APU 家族画像与双显卡识别测试 | 覆盖 Raven / Picasso / Raven2 / Renoir / Lucienne / Cezanne / Barcelo / 预留 RDNA 2 / Navi 10–23 独显 |
| `test_pattern_match.cpp` | 通配特征码扫描引擎测试 | 精确匹配、`0x00` 通配掩码、空指针与越界保护 |
| `test_vega_regs.cpp` | DCN 寄存器偏移与固件映射测试 | DCN 1.0 vs DCN 2.1 管线参数、`FirmwareStore` 官方 `linux-firmware` 映射 |
| `test_backlight_vram.cpp` | 背光（含 OLED）与 ATOMBIOS VRAM 测试 | 外接屏屏蔽（`None`）、PWM、OLED AUX nits（含 `-taoled`）、VRAM 描述符 |
| `test_topology_vrr_dualgpu.cpp` | 多形态拓扑、VRR 与双显卡矩阵模拟 | 台式机/迷你主机（FB0/FB1/FB2）、笔记本合盖（Clamshell）、唤醒重训、VRR 范围、AMD+AMD 与 AMD+NVIDIA（`nvidia-macos-driver`）让渡策略 |
| `test_subsystems.cpp` | Phase 3 子系统逻辑测试 | `PagePatchCache`、VCN 1.0/2.2 编解码掩码与配额自愈、512 MB UMA 显存预算、DCN 1.0/2.1 音频配置 |
| `verify_kc_symbols.py` | 跨版本 KC 静态验证脚本 | 验证 macOS 13.6.7 / 14.8.9 / 15.8.1 / 26.7.1 中 6 个目标 Kext 与 17 个核心 C++ 符号 |
| `audit_compliance.py` | 仓库卫生与来源合规审计 | 检查全量 BSD-3-Clause SPDX 头、无二进制固件/系统样本入库、无本地 `/Users/` 路径、根目录 `LICENSE`、`Firmware/manifest.json` 与 `docs/PROVENANCE.md` |

> **说明**：涉及真实物理硬件寄存器时序、屏幕点亮画面、睡眠唤醒实机波形与音频硬件 DMA 的行为，仍需在真机（如 7730U 笔记本）上做最终回归验证。
