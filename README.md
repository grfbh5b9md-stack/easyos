# easyOS

[![build](https://github.com/grfbh5b9md-stack/easyos/actions/workflows/build.yml/badge.svg)](https://github.com/grfbh5b9md-stack/easyos/actions/workflows/build.yml)

一个能真正启动的简易 Linux 系统：官方内核 + GNU 用户空间 + Xorg + 一个现代感的轻量桌面。
没有发行版、没有 systemd——内核、一个 shell 脚本写的 init、一个只当渲染表面的 X 服务器，
以及自己烘的启动画面、壁纸和图标。

![desktop](docs/screen-desktop.png)

## 直接下载镜像

不用自己编译，成品都在仓库和 Release 里：

| 文件 | 位置 | 用途 |
|---|---|---|
| `easyos-usb.img` | [Release v0.1](https://github.com/grfbh5b9md-stack/easyos/releases/tag/v0.1) | 128 MB，dd 到 U 盘，或当虚拟机的 IDE 磁盘 |
| `build/easyos.qcow2` | 仓库 | 77 MB，UTM / QEMU 直接挂载 |
| `build/easyos-initramfs.cpio.gz` | 仓库 | 62 MB，initramfs（含整个 rootfs） |
| `build/vmlinuz` | 仓库 | 14 MB，内核 |

> 128 MB 的 `.img` 超过 GitHub 单文件 100 MB 的硬限制，所以放在 Release 附件里；
> 其余产物直接进仓库。`build/` 下的中间目录（rootfs、esp、bin）和 `.cache/`
> 不入库——前者可由 `make` 重建，后者是 `make fetch` 下载的 Alpine 包缓存。

## 它是什么

| 层 | 内容 | 来源 |
|---|---|---|
| 内核 | Linux 6.18.64 x86_64（Alpine `linux-lts` 官方构建） | 原版 bzImage，未改一行 |
| 用户空间 | GNU coreutils 9.11、bash 5.3.9、grep/sed/gawk/findutils/tar、nano、less | Alpine 软件包，musl libc |
| init | `/init`，约 90 行 POSIX shell：挂载、加载 13 个内核模块、拉起桌面和 shell | 本仓库 |
| 图形 | Xorg 21.1 + **fluxbox**（WM）+ **polybar**（顶栏）+ **tint2**（dock）+ **xterm** | Alpine 包 |
| 自研桌面 | `easyDE`（帧缓冲与 X11 两个版本）仍在镜像里，作为 X 起不来时的回退 | 本仓库 |
| 文本界面 | `easytui`：没有帧缓冲时的全屏终端界面 | 本仓库 |

完整 rootfs 约 141 MiB（Xorg + fluxbox + polybar + tint2 + xterm + 字体），initramfs 压缩后约 50 MiB，全部跑在内存里。
x86 模拟（TCG）下从点播放到桌面约 40 秒；真机上快得多。

## 开机画面

![boot](docs/boot-splash.png)

开机后先是一屏启动画面（生成的深蓝夜色 + 青色字标 + 进度线），约 1.2 秒后进桌面。

- 时长可以用内核参数改：`easyos.splash=6`（秒），设 `0` 直接跳过
- 画面素材是 256 色索引位图，由 `scripts/mksplash.py` 从 `docs/art/*.png` 预烘成
  `splash.bin` 打进 initramfs —— 启动时没有 PNG 解码器，也不需要
- 启动画面和桌面是**同一个进程**（`easyde`）：早先拆成独立程序时，退出时把 VT 还给了
  fbcon，控制台立刻把桌面刷成黑屏

## 界面

三个窗口都能拖动、关闭、点 dock 图标切换：

| 系统监视器 | 文件管理器 | 关于 |
|---|---|---|
| ![](docs/screen-system.png) | ![](docs/screen-files.png) | ![](docs/screen-about.png) |

- 壁纸：生成的夜色山影，左下角压了 easyOS 字标（同启动画面的方块字形，构建时叠印）
- 顶栏：`easyOS | root@easyos … 状态 | 应用名 | cpu/mem | 日期 时间`
- 左 dock：System / Files / About，底部 `F2` 提示切到虚拟终端
- 鼠标：PS/2 与 USB 鼠标均可（evdev 相对/绝对两种路径都支持），滚轮在文件列表里翻页
- 键盘：`Ctrl+Alt+F2` 切到 tty2 上的 GNU bash，`Ctrl+Alt+F1` 回桌面，`Esc` 退出桌面

## 构建

macOS 或 Linux 都行，全程不需要 root、不需要 Linux 容器：

```sh
# 依赖：curl、python3、mtools（做 FAT 镜像）、zig（交叉编译 C）
pip install ziglang pillow          # zig 与图片工具，走 PyPI 很快
brew install mtools qemu            # 只在 macOS 上需要
export PATH="$(python3 -c 'import ziglang,os;print(os.path.dirname(ziglang.__file__))'):$PATH"

make            # fetch -> 编译 GUI -> 组装 rootfs -> initramfs -> 启动 U 盘镜像
make run        # 用 qemu + UEFI 启动
```

Makefile 的每一步都可以单独跑：

```sh
make fetch      # 从阿里云 Alpine 镜像取内核与软件包
make rootfs     # 解包、装 init、解出需要的 10 个 .ko
make initramfs  # 打包成 newc cpio（uid/gid 归零）
make x11sys     # 组装 X11 头文件 sysroot（首次编译 X 客户端前需要）
make image      # 手写 GPT + FAT32 ESP，写入 systemd-boot 与内核
make utm        # 转成 UTM 用的 qcow2
```

`scripts/` 里的工具各管一件事：`build.sh` 流水线、`mkcpio.py` 写 cpio、`mkmodules.py`
只挑需要的模块并解析 `depends=` 排序、`mkdisk.py` 手写 GPT、`checklibs.py` 静态检查
ELF 依赖是否齐全（不启动也能发现缺库）、`uitest.py` 用 QMP 模拟点击并截图。

## 启动

**qemu（推荐先这样看）**

```sh
make run                 # UEFI 固件 + 图形窗口
scripts/run.sh --headless   # 无窗口，VNC 127.0.0.1:9
```

**UTM（macOS，图形界面）**

```sh
make utm        # 生成 build/easyos.qcow2
```

新建虚拟机 → 模拟 / 其他 / x86_64 → 系统里勾选 **UEFI 启动** → 驱动器挂
`build/easyos.qcow2`（VirtIO）。完整步骤和踩坑见 [docs/UTM.md](docs/UTM.md)。

**真机**

把 `build/easyos-usb.img` 写到 U 盘即可（256 MB 以上的盘都行）：

```sh
diskutil list                     # 找到 U 盘，比如 /dev/disk4
sudo dd if=build/easyos-usb.img of=/dev/rdisk4 bs=4m
```

插上，开机按 F12/F10 选 U 盘，进入 `easyOS 0.1`（systemd-boot，超时 0 秒直启）。

需要 UEFI 机器：内核里的 `simpledrm` 走固件帧缓冲，老式 BIOS 没有 VESA 帧缓冲，
没有 `/dev/fb0`，init 会自动退回 `easytui` 文本界面。

## 开机流程

```
固件 → systemd-boot → vmlinuz + initrd.gz
  → /init (PID 1)
       mount proc/sys/dev/devpts/shm/run
       insmod hid, hid-generic, usb-common, usbcore, usbhid,
              evdev, psmouse, mousedev,
              ehci-hcd, ohci-hcd, uhci-hcd, xhci-hcd, xhci-pci
       hostname easyos
       tty1: /usr/bin/easyde   （有 /dev/fb0 时）
       tty2: bash -i           （GNU bash 5.3.9）
       wait 循环回收孤儿进程
```

`/etc/modules.load` 由构建脚本生成，顺序按 `.modinfo` 里的 `depends=` 拓扑排序，
所以不需要 `modprobe` 和 `modules.dep`，一个 `busybox insmod` 循环就够。

## 目录

```
src/
  gui/easyde.c      桌面：帧缓冲、8x16 字体、窗口管理器、三个应用（约 1100 行）
  gui/font8x16.h    由 scripts/mkfont.py 从系统等宽字体渲染出来的点阵字体
  tui/tui.c         无图形时的全屏终端界面
  rootfs/           init、os-release、profile、motd
scripts/            构建与测试工具
build/              产物：vmlinuz、initramfs.cpio.gz、easyos-usb.img、rootfs/
```

## 已知限制

- 没有网络、没有包管理器、没有持久化存储：根文件系统在 RAM 里，重启即复原
- X11 只当"画布"用：桌面是唯一的 X 客户端，全屏 override-redirect 窗口，没有窗口管理器；
  想跑 xterm 之类的 X 程序还需要一个 WM 与更多库（当前没装）
- 输入不走 X：桌面直接读 evdev，好处是键鼠不依赖 X 的输入栈，代价是 X 客户端拿不到输入
- 桌面只支持三档窗口、没有键盘快捷键（除 Esc），文件管理器只读
- USB 镜像只走 UEFI；BIOS 机器需要自己配 isolinux/GRUB

## 想继续改

- 加应用：在 `easyde.c` 里加一个 `APP_*`、一个绘制函数、一个 dock 图标即可
- 加持久化：init 里把 `/dev/vda2` 挂到 `/home`，界面里把文件管理器指向它
- 加 X11：装 `xorg-server` + `xterm`，`easyDE` 就退化成启动器

## 许可

`src/` 与 `scripts/` 以 MIT 授权（见 [LICENSE](LICENSE)）。

内核（linux-lts）与用户空间来自 Alpine Linux，各自遵循其原有许可（GPL-2.0 等）；
本仓库只是把它们组装成一个可启动镜像，并不修改这些组件。

## 构建产物

推送到 `main` 会触发 GitHub Actions：[build](.github/workflows/build.yml) 在干净的
Ubuntu 上重新编译桌面、下载内核与软件包、生成磁盘镜像，并作为 artifact 上传；
同时有一个可选任务在 QEMU 里真启动一次并截图（`boot-screenshot`）。
打 `v*` 标签时，两个镜像会自动附加到 Release。
