<!-- SPDX-License-Identifier: GPL-3.0-or-later -->

# TODO list

README 路线图的详细版本。完成一项就打勾，并同步更新 `README.md` 和 `README.zh-CN.md` 的路线图。

## 已完成

- [x] SMB 2/3 后端，远端实时监测
- [x] 三种存储方案、存档 MD5 校验、取消和恢复

## 计划中

- [x] **双端删除游戏**（详见下文）
- [x] 查看已删除游戏的存档（优先级低，详见“双端删除游戏”一节最后）
- [x] 同时兼做 FTP server，可以同步调整 NS2 上的文件
- [ ] 执行同步之前要检查当前储存以及本次删除和下载的游戏，要确保下载游戏的时候空间充足的时候才能执行同步，如果游戏下载的容量>剩余容量+删除游戏的容量  报错空间不足，执行的时候先进行删除本地游戏操作，再执行下载，最后上传游戏
- [ ] FTP 后端（接口已有，`vfs_ftp.c` 目前是占位）
- [ ] 下载来的存档和本地相同时，跳过存档备份
- [ ] 可选的 `.trash` 保留策略
- [ ] 触屏支持和界面本地化
- [ ] 兼容 nx2-flow 的游戏，以及模拟器等更多类型的游戏同步

---

## 双端删除游戏

### 目标

在 Game sync 弹窗里增加第四个选项 **Delete game on both side**。用户用它把一个不再需要的游戏同时从本地和远端删除。**存档不删**，但这个游戏从本应用的游戏列表里消失。

### 界面

- 选项文字：`Delete game on both side (save files are kept)`。
- 选项前面的状态点：两个空心圈，左边绿色、右边橙色，表示两端都只留存档。主界面网格上这个游戏显示为模糊图标加这组空心圈，直到同步完成。
- 选中后先弹出警告框，用户确认后才记入待同步的修改：

  ```
  Delete this game on both sides?
    <游戏名>
  The game files will be removed from the SD card and from the NAS
  (NAS files go to .trash). Save files are kept on both sides.
  After the sync the game is no longer shown in this list.
                                              [Cancel] [Delete]
  ```

  焦点默认停在 `[Cancel]` 上，避免误按 A。
- Apply Sync 的任务列表里，这一项显示成 `Delete <游戏名> (both sides)`，用红色标出。
- NAS 未连接时，这个选项置灰，原因写 `NAS not connected`。

### 同步逻辑

按下面的顺序执行。任何一步失败，这个游戏就算失败，并且不再执行后面的删除：

1. **先保证存档最新、完整**：沿用“仅远端”的规则，以本地为准，把本地 `save/` 上传到远端（远端旧存档进 `.trash`），上传后回读校验 MD5；然后两端各读一遍存档，和 manifest 比对 MD5。
   - 只有一端有游戏时，只校验这一端的存档。
2. **删除本地游戏**：先删 `switch/nx2-relink/<name>.nro`，再删 `nx2-relink/<name>/` 里除了 `save/` 以外的文件。
3. **删除远端游戏**：先把 `.nro` 移进 `.trash/<时间戳>/`，再把数据目录里除了 `save/` 以外的文件也移进去。远端存档留在原位。
4. 更新两端的 manifest，只保留存档条目，并标记 `"deleted": true`。

取消、断电、崩溃时的恢复按需求文档第 7.5、7.6 节的规则处理：已经开始删除就把删除做完，避免留下半个游戏。

### 游戏列表规则

- 两端都只剩存档（都处于 RESIDUAL 状态）、manifest 标记了 `deleted` 的游戏，**不在网格中显示**。
- 以后用户把同名游戏重新放回本地或远端（`.nro` 和 romfs 回来了），游戏重新出现在列表里，并且直接用上保留的存档。

### 查看已删除游戏的存档（优先级低）

已经双端删除、只剩存档的游戏不是重要信息，**不放进主界面的游戏列表**。只提供一个入口按钮，让用户需要时查看。

- 入口：主界面底部、`Apply Sync (X)` 和 `Cancel all (Y)` 旁边加一个按钮 `Deleted saves (R)`，按手柄 **R** 键打开。R 键在主界面目前没有用到，只在软键盘里用来移动光标，不冲突。
  - 按钮样式比 X / Y 两个按钮弱一些（灰色），表示不是主要操作。
  - 没有这类存档时按钮置灰。
  - 以后加触屏支持时，点这个按钮也能打开。
  - 弹窗里按 **B** 关闭，列表长时用方向键滚动。
- 点击后打开一个只读的列表弹窗，每行显示：
  - 游戏名（NACP 标题，没有就用 `<name>`）；
  - 存档在哪一端（本地 / 远端 / 两端）和大小；
  - 删除时间。
- 只能查看，不提供恢复和删除操作。要恢复游戏，把同名游戏放回本地或远端即可；要彻底删除存档，在 SD 卡或 NAS 上手动删除。
- 没有这类游戏时，弹窗显示 `No saved games of deleted games`。
- 数据来源：扫描时已经读到的、标记了 `deleted` 的 manifest，不需要额外的网络操作。NAS 未连接时，只列本地的存档，并提示远端未知。

### 需要改动的地方

- `source/model/game.h`：新增 `GS_PLAN_DELETE`。
- `source/model/game.c`：`gs_game_current_plan` 加上 DELETE 状态；扫描时识别 manifest 的 `deleted` 标记，用来决定是否隐藏。
- `source/engine/plan.c`：生成删除任务，空间预检按“释放空间”处理，排在执行顺序的第一类。
- `source/engine/sync.c`：实现上面的执行顺序和回退。
- `source/ui/ui.c`：第四个选项、警告框、空心圈状态点、隐藏规则；主界面底部的 `Deleted saves (R)` 按钮、R 键处理和只读列表弹窗。
- `tests/test_sync.c`：测试以下情况：
  - 两端都有游戏；
  - 只有一端有游戏；
  - 存档 MD5 不一致时失败并且不删除；
  - 中途取消；
  - 删除后游戏被隐藏；
  - 游戏放回后重新出现。
- `requirements.md`：第 3.3、4.3、6.5、7.1 节补充这个方案。
