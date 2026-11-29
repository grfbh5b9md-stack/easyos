# 在 UTM 里跑 easyOS

easyOS 是一个 **UEFI 直接引导**的裸机系统（GPT + FAT32 ESP + systemd-boot），
所以 UTM 里不需要 ISO、不需要"安装"，把磁盘镜像挂上去就能启动。

Apple Silicon 上跑 x86_64 只能**模拟**（TCG），启动大约 1–3 分钟，之后操作是流畅的。

## 0. 准备镜像

```sh
make utm          # 生成 build/easyos-usb.img 与 build/easyos.qcow2
```

UTM 用 `qcow2` 更省空间（128 MB 镜像实际只占 23 MB），两者内容一样。

**其实 `easyos-usb.img` 也能直接用**——它就是一块标准的 GPT 磁盘（raw 格式），
UTM 原生支持 `.img`。两者唯一的区别是占用空间：

| 文件 | 格式 | 占用 | 用途 |
|---|---|---|---|
| `build/easyos-usb.img` | raw | 128 MB（全量） | `dd` 到 U 盘；也能直接挂进 UTM |
| `build/easyos.qcow2` | qcow2 | 23 MB（按需增长） | 只给 UTM / qemu 用，省空间 |

## 1. 新建虚拟机

1. UTM 左上角 **＋** → **新建虚拟机**
2. 选 **模拟**（Emulate；不要选"虚拟化"，x86_64 在 ARM 上不能虚拟化）
3. 选 **其他**（Other）
4. 操作系统：**其他**
5. 取消勾选"引导 ISO 镜像"
6. 硬件：内存 **1024 MB**，CPU 核心 **2**
7. 存储：保持默认 64 MB 即可（下一步会换成我们的镜像）
8. 名称填 **easyOS** → **保存**

## 2. 挂上镜像、打开 UEFI

保存后点右上角 **编辑**（或右键虚拟机 → 编辑）：

| 位置 | 设置 |
|---|---|
| 系统 → **UEFI 启动** | **勾选**（必须，否则没有 `/dev/fb0`，桌面起不来） |
| 系统 → 架构 | `x86_64` |
| 系统 → 机器 | 默认 `pc` 或 `q35` 都行 |
| 驱动器 → 新建驱动器 | 类型 **磁盘映像**，接口 **VirtIO**，文件选 `build/easyos.qcow2`（或 `easyos-usb.img`） |
| 驱动器 → 原来那个 64 MB 空盘 | 删掉（避免系统从空盘找不到东西） |

## 3. 启动

点 ▶︎。启动过程：

```
UEFI 固件 → systemd-boot（0 秒超时直启）→ linux 6.18 + initramfs
→ easyOS 启动横幅 → 蓝色 wordmark + dock 的桌面
```

进桌面后：

- 左 dock 三个图标：**System / Files / About**，点一下开窗，再点关窗
- 窗口可以按住标题栏拖动，右上角 × 关闭
- 滚轮在 Files 列表里翻页
- `Ctrl+Alt+F2` 切到 tty2 上的 GNU bash（`ls --version`、`free -h` 随便玩）
- `Ctrl+Alt+F1` 回桌面

## 想用"U 盘"而不是"硬盘"的感觉？

UTM 的驱动器接口除了 **VirtIO**，还提供 **USB**（USB Mass Storage）。
把镜像用 USB 接口挂上，UTM 的设备菜单里就会出现一个可插拔的 U 盘设备，
行为和真插一根 U 盘一致（我们的 ESP 也不挑接口，VirtIO / USB / SATA 都能引导）。

VirtIO 更快，USB 更"像真机"，自己挑一个就行。

## 常见问题

**落在 `UEFI Interactive Shell`**
固件的 NVRAM 里没有可用启动项时会掉进 Shell（常见于改过虚拟机硬件之后）。
镜像的 ESP 根目录放了一个 `startup.nsh`，Shell 会自动执行它、直接引导 `BOOTX64.EFI`，
多数情况下你会看到它自己跳过去启动。如果 Shell 停住不动，可以手动敲：

```
fs0:\EFI\BOOT\BOOTX64.EFI
```

另外确认"系统 → UEFI 启动"是勾选状态、磁盘接口是 VirtIO、那个 64 MB 空盘已删除。

**只有文字界面，没有图形**
内核没拿到固件帧缓冲 —— 基本就是 UEFI 没开。所以 init 自动退回了 `easytui`
文本界面（`Ctrl+Alt+F2` 仍然是 bash）。

**键盘、鼠标都不动（最常踩的坑）**

UTM 对 pc/q35 机器会传 `-machine pc,i8042=off`（**彻底关掉 PS/2**）并只用 `-usb`
（老式 **UHCI**）挂 `usb-kbd / usb-mouse / usb-tablet`。也就是说 guest 里既没有 PS/2
设备，键鼠全在 UHCI 控制器上。

早期版本的 easyOS 只带了 xHCI 驱动，所以在 UTM 里键鼠完全没反应——现在把
`uhci-hcd / ehci-hcd / ohci-hcd / xhci-hcd` 都带上了（共 13 个内核模块），
已在 `-machine q35,i8042=off -usb` 的等价环境里验证：启动 4 秒后
`easyde: kbd QEMU QEMU USB Keyboard`、`easyde: ptr abs QEMU QEMU USB Tablet`。

**用旧镜像的话，重新生成再挂一次就好**：

```sh
make utm          # 重新生成 build/easyos.qcow2
```

然后在 UTM 里编辑虚拟机 → 驱动器 → 重新选一次这个文件（UTM 会复制进 VM 包）。

**鼠标不动**
UTM 默认给的是 **USB 平板**（绝对坐标）。easyOS 的桌面在启动后 1 秒内会重扫
一次输入设备并自动切换过去（日志里会看到 `easyde: ptr abs QEMU QEMU USB Tablet`）。
如果还是不动，把虚拟机设置里的"输入"改成 PS/2，桌面也支持相对坐标鼠标。

**想改键位**
`Ctrl+Alt` 在 macOS 上可能被系统占用。UTM → 设置 → 输入，把"Option 键"或修饰键换掉即可。

**想看启动日志**
虚拟机设置 → 串口 → 新建 → 类型 **伪终端**，然后 `screen /dev/ttysXXX`；
或者直接用命令行 `scripts/run.sh --serial` 看串口输出。

## 想要一个 .utm 包？

UTM 没有"从磁盘镜像生成 .utm"的功能；`.utm` 只是一个目录包：

```
easyOS.utm/
  config.plist     虚拟机配置（架构、内存、驱动器接口、UEFI 开关…）
  Data/            磁盘镜像、EFI 变量
  Screenshots/
```

正规做法是**先让 UTM 建一台，再导出**：右键虚拟机 → **导出** → 得到一个可以双击导入的 `.utm`。

我写了个脚本把前面建好：

```sh
make utm                 # 生成 build/easyos.qcow2
./scripts/mkutm.sh       # 让 UTM 建虚拟机 + 自动挂盘 + 打开 UEFI
```

第一次运行 macOS 会弹"终端/WorkBuddy 想要控制 UTM"，点允许即可（没有授权会报
`-10004 权限违例`，去"系统设置 → 隐私与安全性 → 自动化"里勾上 UTM 再跑一次）。

不建议手写 `config.plist`：里面每个 section（System / QEMU / Display / Drive / Network…）
都必须填合法的枚举值，而这些值随 UTM 版本变化，拼错就是"导入失败"。让 UTM 自己生成、
我们只补一个 `Drive` 和 `UEFIBoot` 最稳——脚本就是这么做的。

## 用命令行建（可选）

UTM 支持 AppleScript，但需要在系统设置里给终端/WorkBuddy 授予"自动化 → UTM"权限，
否则会报 `-10004 权限违例`：

```applescript
tell application "UTM"
    make new virtual machine with properties {backend:qemu, configuration:{¬
        name:"easyOS", architecture:"x86_64", memory:1024, cores:2}}
end tell
```

建出来的虚拟机是空壳，仍然要在图形界面里挂镜像、勾 UEFI（脚本接口没有暴露驱动器设置），
所以第一次还是按上面的图形步骤最省事。

## 为什么不是 ISO

UTM 里 ISO 只是多一层：我们的磁盘已经是 UEFI 可直接引导的 FAT32 ESP，
挂成磁盘比挂 ISO 少一次"从光盘启动"的变数。要让传统 BIOS 机器也能从 U 盘启动，
才需要再做 isolinux 的混合 ISO（当前镜像只走 UEFI）。
