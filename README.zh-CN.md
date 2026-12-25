<!-- SPDX-License-Identifier: GPL-3.0-or-later -->

<div align="center">

<img src="icon.jpg" alt="NAS Game Shelf for Switch 2 图标" width="160">

# NAS Game Shelf for Switch 2

**把 Switch 2 的 homebrew 游戏库放在 NAS 上，想玩时几分钟就能拉回 SD 卡。**

[![License: GPL v3+](https://img.shields.io/badge/license-GPL--3.0--or--later-blue.svg)](LICENSE)
![Platform](https://img.shields.io/badge/platform-Switch%202%20homebrew-e60012.svg)
![Language](https://img.shields.io/badge/language-C11-555.svg)
![Protocol](https://img.shields.io/badge/remote-SMB%202%2F3%20%7C%20FTP-orange.svg)
![Status](https://img.shields.io/badge/status-0.1.0%20preview-yellow.svg)

[English](README.md) | 简体中文

</div>

## ⚠️ 警告

> [!WARNING]
> **NS2 接入的网络必须不能访问外网（互联网）。**
>
> NS2 运行自制系统时如果能连上互联网，可能出现无法预测的错误，同步结果也无法保证。使用本程序前请确认：
>
> - 在路由器上屏蔽 NS2 的外网访问（例如按 MAC 或 IP 加防火墙规则），只允许它访问局域网；
> - NS2 和 NAS 在同一个局域网内，可以直接互通；
> - 设置里的远端地址只填局域网里的 NAS 地址。
>
> 本程序本身只连接你配置的 NAS，不会访问互联网，但这不能代替网络层面的隔离。

## 这是什么

NAS Game Shelf for Switch 2 是一个 Nintendo Switch 2 上的 homebrew 程序（`.nro`），在 homebrew 加载器里运行。它管理用 nx2-relink 转换过的游戏，以及 nx2-flow 的游戏（`nx2-flow/games/` 和对应的存档），每个游戏放在哪一端由你决定：

| 方案 | 含义 |
|---|---|
| **Save at both side**（双端） | SD 卡和 NAS 上各有一份完整副本 |
| **Save only at local**（仅本地） | 游戏只留在 SD 卡。NAS 上的副本连同存档移进 NAS 的回收目录 `.trash` |
| **Save only at remote**（仅远端） | 游戏只留在 NAS。删除本地的游戏文件，但**存档仍保留在 SD 卡上**，NAS 上也有一份经过 MD5 校验的存档 |

## 带来哪些便利

- **SD 卡容量不再是限制。** 大型游戏动辄几十 GB。常玩的留在卡上，其余放在空间充足的 NAS 里。
- **局域网速度。** 拉回一个游戏只是局域网复制，不用从互联网下载。主机可以一直不联网。
- **一个界面搞定，不用电脑。** 不用拔 SD 卡，不用手动拷目录，也不用自己保证 `.nro` 和数据目录成对。
- **在 Shelf 里直接开玩。** 在游戏上选 **Play this game**，Shelf 退出后直接启动游戏，不用去 homebrew 菜单里找。nx2-flow 游戏通过 nx2-flow 的 game loader 启动，关闭后回到 Shelf。
- **存档是最重要的数据。** 存档每次都读回比对 MD5；没有经过校验的副本绝不删除；被覆盖之前先备份。
- **需要玩的时候再同步到设备上。** 可以先将游戏解压到远端，免去反复拷贝腾空间之苦。

## 截图

<!-- 截图放在 docs/screenshots/，例如 ![主界面](docs/screenshots/main.png) -->


## 工作原理

### 架构

```mermaid
flowchart LR
    subgraph NS2["Switch 2（homebrew 加载器）"]
        UI["UI 线程<br/>网格 · 弹窗 · 设置<br/>（SDL2）"]
        W["Worker 线程<br/>负责全部 I/O"]
        ENG["同步引擎<br/>计划 → 复制 → 校验 → 提交"]
        VFS["VFS 抽象层<br/>list · stat · read · write · rename · df"]
        SD[("SD 卡<br/>switch/nx2-relink/*.nro<br/>nx2-relink/&lt;name&gt;/<br/>nx2-flow/games/<br/>nx2-flow/&lt;tid&gt;/save*/")]
        UI -- "命令" --> W
        W -- "状态快照（互斥锁）" --> UI
        W --> ENG --> VFS
        VFS -- "POSIX" --> SD
    end
    subgraph NAS["NAS 共享目录"]
        RT[("&lt;远端根目录&gt;<br/>switch/nx2-relink/*.nro<br/>nx2-relink/&lt;name&gt;/<br/>nx2-flow/games/<br/>nx2-flow/&lt;tid&gt;/save*/<br/>.gameshelf/ · .trash/")]
    end
    VFS -- "SMB 2/3（libsmb2）<br/>FTP（被动模式）" --> RT
```

远端根目录的布局和 SD 卡完全一样，所以也可以手动把游戏拷到 NAS 上。程序会识别出来，并在第一次同步时生成 manifest。



## 运行要求

| 项目 | 说明 |
|---|---|
| 主机 | 装了能运行 `.nro` 的 homebrew 加载器的 Nintendo Switch 2。开发时使用 kaiHEN + ounce-hbloader / hbmenu |
| 游戏 | 用 nx2-relink 转换过的游戏（`switch/nx2-relink/<name>.nro` + `nx2-relink/<name>/`），以及 nx2-flow 的游戏（`nx2-flow/games/` 里的条目，加上 `nx2-flow/<title id>/` 下的存档目录 `save*/`、`lfs-save*/`；nx2-flow 的其他文件不同步） |
| NAS | 任何支持 SMB 2.1 / 3.x 和 NTLMv2 认证的服务器，例如群晖、威联通、TrueNAS、Samba、Windows（不支持 SMB1）；或任何支持被动模式的 FTP 服务器（`ftp://host[:port]/folder`，明文传输，不支持 FTPS） |
| 网络 | 主机和 NAS 在同一个局域网。程序不需要、也不会访问互联网 |
| SD 卡 | FAT32 或 exFAT |

## 安装

1. 获取 `nasgameshelf.nro`：从 Release 下载，或者[自己编译](#从源码编译)。
2. 拷到 SD 卡上，例如 `sdmc:/switch/nasgameshelf/nasgameshelf.nro`。
   > ⚠️ **不要**放进 `switch/nx2-relink/`，那里的每个 `.nro` 都会被当成游戏。
3. 在 NAS 上建一个放游戏库的目录，例如 `\\NAS\share\game_shelf`，再建一个**专用账号**，只给这个目录的权限。
4. 在 homebrew 菜单里启动 **NAS Game Shelf for Switch 2**，按 **−** 进入设置，填写：

   | 字段 | 示例 |
   |---|---|
   | Remote link type | `SMB` 或 `FTP`（按 **A** 或左右方向键切换） |
   | Remote url | SMB：`\\192.168.1.10\share\game_shelf` 或 `smb://192.168.1.10/share/game_shelf`；FTP：`ftp://192.168.1.10:21/game_shelf`（不写端口时用 21） |
   | Username / Password | NAS 上的专用账号。FTP 的用户名留空时以 `anonymous` 匿名登录 |
   | Strict verify | 默认关闭。开启后每个文件写完都会读回校验，耗时大约翻倍 |

   按 **Test connection** 测试，再按 **Apply**。NAS 上没有 `switch/nx2-relink/` 和 `nx2-relink/` 目录时，程序会自动创建。
   > FTP 的密码和数据都是明文传输（不支持 FTPS），只能在隔离的局域网里用。FTP 服务器支持 `AVBL` 命令时才能显示剩余空间，否则显示 unknown。

5. **从 Shelf 直接启动游戏**：在游戏上按 **A**，再选 **Play this game** 并确认。Shelf 退出后，homebrew 加载器会启动这个游戏的
   `.nro`（用 `envSetNextLoad`，和 hbmenu 自己启动程序的方式一样）。游戏关闭后回到 homebrew 菜单。
   - 必须从**按住 R 启动游戏进入的 hbmenu** 里打开 Shelf，因为移植游戏需要整台主机的内存。否则这个选项置灰，并显示原因。
   - 只有本地完整的游戏能启动；同步进行中或 FTP 正在写文件时不能启动。未同步的修改会丢失，确认框里会写明有几个。
   - 小技巧：在 hbmenu 里给 Shelf 加星标（或者新建空文件 `sdmc:/switch/.nasgameshelf.nro.star`），加星标的程序排在最前面。
   - **nx2-flow 游戏**的选项是 **Play this game (nx2-flow game loader)**。Shelf 把游戏交给 `sdmc:/switch/nx2-flow/nx2-game.nro`，
     并传入 `menu=<Shelf 自己>`（游戏的 `game.cfg` 里设置了 `room=` 时也一并传入），游戏直接从 `nx2-flow/games/` 运行：
     不走 LayeredFS（忽略 `menu.cfg` 里的 `start=layered`），也不解包；游戏关闭后回到 Shelf。
     `nx2-flow/.layered` 存在、loader 不存在、本地副本不完整、同步进行中或 FTP 正在写文件时，这个选项置灰并显示原因。

### nx2-flow 游戏

- **同步范围：** `nx2-flow/games/` 里的每个条目（`.nup`、分片的 `.nup.00`…、`.nsp`、`.xci` 或解包后的游戏目录），以及
  `nx2-flow/<title id>/` 下的存档目录 `save/`、`saves/`、`lfs-save/`、`lfs-saves/`，同步到远端根目录下的相同路径。
  `game.cfg`、日志、mod 和缓存只留在本地，不会上传。
- 本地的 `nx2-flow/<title id>/` 目录 Shelf 从不删除，选 **Save only at remote** 也一样；NAS 上被删除的游戏照常移进 `.trash`。
- nx2-flow 游戏的 manifest 放在本地的 `manifests/flow/` 和 NAS 上的 `.gameshelf/manifests/flow/`。
- 限制：`nx2-flow/.layered` 存在（LayeredFS 模式）时不同步任何 nx2-flow 内容；只支持默认的 `games` 目录（不支持 `menu.cfg`
  里自定义的 `games=`）；`.xci` 的 title id 只能从文件名或已有的 manifest 得到；通过 loader 启动 `.nsp`/`.xci` 还是实验性的，
  测试过的是 `.nup` 和解包后的目录。

程序自己的文件放在 `sdmc:/config/nasgameshelf/`：

| 文件 | 内容 |
|---|---|
| `config.json` | 远端设置。密码只做了混淆，**没有加密** |
| `log.txt`、`log.prev.txt` | 运行日志，不会写入密码 |
| `manifests/`、`journal.json` | 每个游戏带 MD5 的文件清单，以及正在进行的同步的 journal |
| `cache/icons/` | 远端游戏的图标和标题缓存 |
| `save_backup/<name>/<时间>/` | 下载覆盖本地存档之前做的备份 |

## 从源码编译

### 工具链

- [devkitPro](https://devkitpro.org/) 的 **devkitA64** 和 **libnx**；
- **libounce**（Switch 2 homebrew 支持库）。Makefile 会引用 `$(DEVKITPRO)/libounce/switch2_rules`；
- portlibs：`SDL2`、`SDL2_ttf`、`SDL2_image`，以及它们的静态依赖；
- switch-tools 里的 `nacptool` 和 `elf2nro`。

libsmb2 和 cJSON 已经放在 `third_party/` 里，不需要另外下载。

### 编译

```sh
git clone <本仓库地址> nas-game-shelf-switch2
cd nas-game-shelf-switch2
make -j"$(nproc)"          # 生成 nasgameshelf.nro
make clean
```

应用图标是仓库根目录的 `icon.jpg`（256×256），由 `tools/mkicon.py` 绘制。运行 `python3 tools/mkicon.py`（需要 Pillow）可以重新生成，也可以直接换成你自己的图片。

### 用 Docker 编译（推荐）

把工具链装在容器里，宿主机保持干净。任何包含 devkitA64 + libnx + libounce + SDL2 portlibs 的镜像都可以：

```sh
docker run --rm -v "$PWD":/work -w /work <你的-devkita64-libounce-镜像> make -j"$(nproc)"
```

## 测试

引擎、模型和 VFS 都不依赖主机，可以在 Linux 上开着 AddressSanitizer 和 UBSan 编译测试：

```sh
make -C tests check        # 单元测试：配置、URL 解析、manifest、任务计划、同步、取消、恢复、存档损坏、
                           # nx2-flow 扫描/同步/启动，以及连本机测试 ftpd 的 FTP 客户端
make -C tests smbcheck     # 编译 SMB 集成检查工具：smbcheck、smbls、workercheck
```

集成检查要连接真实的 SMB 服务器。凭据**只从环境变量读取**，不会出现在命令行里。检查工具会在目录里创建和删除文件，所以一定要用临时目录：

```sh
export GS_URL='\\192.168.1.10\share\scratch' GS_USER='testuser'
read -rs GS_PASS && export GS_PASS
build/host/smbcheck
mkdir -p /tmp/gs_wc && build/host/workercheck /tmp/gs_wc   # 可选：GS_BAD_HOST=<局域网里没人用的 IP>
```

## 路线图

- [x] SMB 2/3 后端，远端实时监测
- [x] 三种存储方案、存档 MD5 校验、取消和恢复
- [x] 同时兼做 FTP server（端口 6700，主界面按 L 开关），可以同步调整 NS2 上的文件
- [x] 双端删除游戏（存档保留），按 R 查看已删除游戏的存档
- [x] 宿主游戏检测：显示 hbmenu 当前所在的宿主游戏；可能无法在它上面运行的游戏，图标左下角显示红色或黄色“!”
  （比较 GPU remote memory、system resource 和 0400/0100 栈，数据来自游戏的 nx2-relink 日志或 r/switch2hacks 的宿主表）
- [x] 同步前检查空间：先删本地游戏，再下载，最后上传；峰值需求加 2 GB 预留放不下时不开始同步，每个任务写入前再查一次剩余空间
- [x] 从 Shelf 直接启动游戏（游戏弹窗里的 “Play this game”，需要从按住 R 进入的 hbmenu 打开）
- [x] FTP 后端（被动模式 EPSV/PASV，MLSD/MLST，不支持时退回 LIST/SIZE/MDTM，用 REST/APPE 断点续传）
- [x] nx2-flow 游戏：`nx2-flow/games/` 和 `nx2-flow/<title id>/` 下的存档目录同步到远端的相同路径；
  `nx2-flow/.layered` 存在（LayeredFS 模式）时不同步；“Play this game” 通过 nx2-flow 的 game loader
  （`/switch/nx2-flow/nx2-game.nro`）直接启动，不走 LayeredFS、不解包，游戏关闭后回到 Shelf
- [ ] 下载来的存档和本地相同时，跳过存档备份
- [ ] 可选的 `.trash` 保留策略
- [ ] 触屏支持和界面本地化
- [ ] 模拟器等更多类型的游戏同步

## 许可证

NAS Game Shelf for Switch 2 是自由软件，以 **GNU General Public License v3.0 或更高版本** 发布，详见 [LICENSE](LICENSE)。

第三方组件：

| 组件 | 许可证 | 路径 |
|---|---|---|
| [libsmb2](https://github.com/sahlberg/libsmb2) | LGPL-2.1-or-later（库部分） | `third_party/libsmb2` |
| [cJSON](https://github.com/DaveGamble/cJSON) | MIT | `third_party/cjson` |
| SDL2、SDL2_ttf、SDL2_image | zlib | 从 portlibs 链接 |

*本项目与任天堂没有任何关联，也没有得到任天堂的认可。“Nintendo Switch”是任天堂的商标。请只用于你合法拥有的游戏。*
