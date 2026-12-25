# Neko歌姬计划 PC版
![](https://count.getloli.com/get/@:NekoMusicPC?theme=moebooru)

> [!TIP]
> 🐾 **移动端入口**：[点击这里查看 Neko歌姬计划 安卓版仓库](https://github.com/MinecraftNekoServer/NekoMusicForAndroid)
> 🐾 **后端**：[点击这里查看 Neko歌姬计划 后端仓库](https://github.com/FantasyNetworkCN/NekoMusic)

# 本平台唯一官网 https://music.nekocore.cn
- ## 请勿通过非官方渠道获取安装包。本站被大量非法黑产生成盗版客户端诈骗，如你通过第三方平台获取安装包导致被骗本站拒绝一切赔偿

<p align="center">
  <img src="docs/images/readme/pc-hero.png" alt="Neko 歌姬计划 PC 首页与沉浸播放页" width="100%">
</p>

## 项目介绍

Neko 歌姬计划 PC 客户端基于 Qt 6 与 C++ 构建，面向 Windows、Linux 与 macOS。
客户端连接 Neko 自托管曲库，在同一套桌面界面中提供在线播放、本地曲库、收藏、歌单、
逐字歌词、下载、外部歌单导入和一起听。

- **桌面级播放体验**：沉浸播放页、桌面歌词、系统媒体控制、播放队列与音质切换。
- **本地与在线统一**：在线歌曲、本地文件、最近播放和下载管理共用同一播放队列。
- **外观自定义**：浅色 / 深色 / 跟随系统，支持自定义图片、纯色背景与玻璃效果。
- **外部歌单迁移**：从网易云音乐、QQ 音乐、酷狗音乐导入歌单并匹配站内曲库。
- **一起听**：服务端统一同步房间播放状态，支持成员头像与房间临时播放列表。
- **Discord 状态展示**：播放时在 Discord 个人资料中显示当前歌曲、歌手、专辑、封面与播放进度，暂停时保留歌曲并显示暂停状态；一起听时显示加入按钮与队伍信息，并提供歌曲页面跳转按钮。
- **内置 MCP 服务**：可让支持 MCP 的 AI 客户端查询和控制播放。

### 界面预览

| 发现音乐 | 沉浸播放页 |
| --- | --- |
| ![PC 首页](docs/images/readme/pc-home.png) | ![PC 播放页](docs/images/readme/pc-player.png) |

| 热门音乐列表 | 设置与外观 |
| --- | --- |
| ![PC 歌曲列表](docs/images/readme/pc-songs.png) | ![PC 设置页](docs/images/readme/pc-settings.png) |

### 获取外部歌单api
获取qq歌单列表`https://music.nekocore.cn/loser1/getSongListDetail?disstid=歌单id`
获取网易云歌单列表`https://music.nekocore.cn/loser/playlist/track/all?id=歌单id`

> [!NOTE]
> 本仓库 **默认分支 `main`** 为 **Qt 6 + C++** 客户端。  
> 旧版 **Electron + Vue** 工程已单独放在 Git 分支 **`old`**（仅存档 / 按需构建），见该分支根目录的 [README](https://github.com/FantasyNetworkCN/NekoMusicForPc/blob/old/README.md)。

---

## 前置要求

| 依赖 | 最低版本 |
| --- | --- |
| CMake | ≥ 3.20 |
| Qt 6 | ≥ 6.2（需 Multimedia、Widgets、WebSockets 等，与 `CMakeLists.txt` 一致） |
| C++17 编译器 | GCC ≥ 9 / MSVC 2019 / Clang ≥ 10 |

**Debian / Ubuntu 示例：**

```bash
sudo apt install cmake qt6-base-dev qt6-multimedia-dev qt6-websockets-dev libssl-dev libvulkan-dev glslc
```

---

## 配置与编译

项目可使用 CMake Presets，也可直接用脚本构建：

液态玻璃的 Vulkan 着色器在构建时由 `glslc` 编译。Windows 原生构建从 `VULKAN_SDK` 读取 SDK，交叉编译可用 `NEKO_VULKAN_HEADERS` 和 `NEKO_GLSLC` 指定头文件目录和宿主编译器。不具备 Vulkan 支持时使用全分辨率的栅格折射。

```bash
# Linux（推荐）
bash build_linux.sh

# Windows：在 Linux 上交叉编译（需自备 MinGW 版 Qt，见脚本内说明）
QT_WIN_ROOT=./qt-win/6.10.2/mingw_64 ./build_windows.sh
```

使用 Presets 时：

```bash
# Linux
cmake --preset linux-debug
cmake --preset linux-release
cmake --build build/linux-release -j"$(nproc)"

# Windows / macOS（需在对应系统或 CI 上）
cmake --preset windows-release
cmake --preset macos-release

# macOS 一键打通用 pkg（arm64 + x86_64）
./build_macos.sh
```

手动配置示例：

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
```

### 测试（若启用）

```bash
ctest --test-dir build/linux-debug --output-on-failure
```

### 界面与主题

客户端采用统一的冰蓝强调色、雾面侧栏和圆角悬浮播放栏，支持浅色、深色及跟随系统。
首页包含每日推荐、热门/最新音乐入口和自动换行的歌单网格；歌单导入集中在侧栏「导入歌单」菜单。
「设置 → 外观」可以选择默认氛围、自定义图片或纯色背景。

玻璃效果在应用内绘制：背景在尺寸、图片或主题变化时进行降采样模糊并缓存，
侧栏、播放栏和设置面板共享缓存。滚动时不隐藏控件、不递归截取窗口，也不会模糊文字。

可选 UI 回归测试需要 Qt Test，使用独立临时配置和离线数据，不会读取真实账户或曲库：

```bash
cmake -S . -B build-linux -DBUILD_TESTING=ON
cmake --build build-linux --parallel
ctest --test-dir build-linux --output-on-failure

# Linux：可选保存深浅主题、紧凑窗口、列表、播放页等截图
QT_QPA_PLATFORM=offscreen NEKO_UI_ARTIFACT_DIR=/tmp/nekomusic-ui-preview \
  ./build-linux/tests/NekoMusicUiSmoke
```

### 一起听

播放栏右侧的「一起听」入口会直接创建一个空房间，并把当前在线歌曲加入房间临时播放列表；
创建成功后自动复制 `https://music.nekocore.cn/together/{token}` 分享地址。PC 不提供独立房间页面：

- 播放栏、沉浸播放页、桌面歌词、系统媒体控制和播放队列抽屉仍是唯一操作入口。
- 房间内所有播放、暂停、切歌、进度跳转和播放模式操作都会先通过 WebSocket 提交给服务端，
  再由服务端广播的权威状态驱动本机播放器；不会继续操作本机播放队列。
- 播放队列抽屉会切换为「房间临时播放列表」，支持选曲、移除、清空，成员与列表变化由 WebSocket 实时推送。
- 沉浸播放页歌词区域顶部固定显示房内成员头像，不随歌词滚动；房间内封面会适当缩小。
- 房间最多 10 人，同一首歌不能重复加入；房间内禁止播放本地文件，离开房间后恢复本机播放能力。
- `nekomusic://together/{token}` 与网页分享地址都会由单实例客户端接管；未登录时会先进入登录流程，
  登录成功后自动加入待处理房间。

### 安装（Linux）

```bash
cmake --install build/linux-release --prefix /usr/local
```

Debian 安装包会在安装时注册 `x-scheme-handler/nekomusic`；客户端启动后也会为当前用户刷新
`nekomusic.desktop` 和默认协议关联。从旧版本升级后需要重新启动一次客户端，再重试网页登录回跳
或一起听房间邀请。

---

## MCP 服务端

桌面端内置一个本地 MCP（Model Context Protocol）服务器，可被 Claude Desktop、Cursor、Cherry Studio
等支持 MCP 的 AI 客户端调用，用于查询与控制播放。

### 开启方式

进入「设置 → MCP」：

- **启用内置 MCP 服务**：打开后在监听端口上启动服务。
- **监听端口**：默认 `7788`，取值 `1024-65535`。
- **访问令牌**：可选；填写后客户端需携带 `Authorization: Bearer <token>` 头。
- **允许局域网/远程设备访问**：默认仅监听 `127.0.0.1`，开启后监听所有网卡（请务必同时设置访问令牌）。
- **复制客户端配置**：一键把标准 `mcpServers` 配置写入剪贴板。

修改后点击「应用并重启服务」即时生效，状态栏会显示运行中地址或失败原因。

### 传输与端点

| 端点 | 方法 | 说明 |
| --- | --- | --- |
| `/mcp` | POST / GET / DELETE | Streamable HTTP（推荐） |
| `/sse` | GET | 旧版 SSE 连接入口 |
| `/messages?sessionId=…` | POST | 旧版 SSE 消息回传 |
| `/health` | GET | 健康检查 |

### 工具

共 102 个工具，覆盖播放与音质、队列、内容检索、收藏、歌单、本地库、下载、外部歌单导入、
分享视频渲染、账户消息、界面偏好与导航。所有工具均返回 `content` 文本；多数还附带
`structuredContent` 便于程序化处理。

**播放控制**：`get_playback_state`、`get_current_track`、`play`、`pause`、`toggle_playback`、
`stop`、`next_track`、`previous_track`、`seek`、`set_volume`、`set_play_mode`

**播放队列**：`get_queue`、`play_queue_index`、`add_to_queue`、`add_search_result_to_queue`、
`play_next`（插队作为下一首）、`remove_from_queue`、`clear_queue`

**音质/输出/偏好**：`get_audio_quality`、`set_audio_quality`、`get_desktop_lyrics`、
`set_desktop_lyrics`、`get_theme_mode`、`set_theme_mode`、`get_mic_sync`、`set_mic_sync`

**局域网**：`list_lan_devices`、`select_lan_device`、`get_remote_queue`

**搜索与内容**：`search_music`、`play_music`、`play_search_result`、`search_artists`、
`get_ranking`、`get_latest_music`、`get_daily_recommendations`、`get_recommended_playlists`、`get_music_detail`、
`get_lyrics`、`get_comments`

**收藏**：`get_favorites`、`is_favorite`、`add_favorite`、`remove_favorite`、`toggle_favorite`

**在线歌单**：`list_playlists`、`get_playlist_detail`、`get_playlist_tracks`、`play_playlist`、
`create_playlist`、`update_playlist`、`delete_playlist`、`add_music_to_playlist`、
`remove_music_from_playlist`、`list_favorite_playlists`、`favorite_playlist`、`unfavorite_playlist`、
`search_playlists`、`get_uploaded_music`

**本地库**：`list_local_playlists`、`get_local_playlist_tracks`、`create_local_playlist`、
`delete_local_playlist`、`add_music_to_local_playlist`、`remove_music_from_local_playlist`、
`play_local_playlist`、`update_local_playlist`、`get_recently_played`、`clear_recently_played`、
`open_local_file`、`resume_last_played`

**下载**：`list_downloads`、`download_music`、`download_playlist`、`cancel_download`、`remove_download`

**外部歌单导入**：`get_external_playlist`、`start_external_import`、`get_import_status`

**分享视频渲染**：`create_video_render`、`get_video_render_status`、`download_video_render`

**批量操作**：`batch_search_music`、`batch_add_favorites`、`batch_add_to_playlist`

**评论与消息**：`get_comments`、`post_comment`、`delete_comment`、`get_notifications`、
`mark_notifications_read`

**账户**：`get_user_info`、`get_vip_status`、`get_vip_pricing`、`logout`、`change_nickname`

**界面导航 / 一键播放**：`open_page`（`home` / `favorites` / `recent` / `downloads` / `hot` /
`latest` / `daily` / `settings`）、`open_playlist_page`、`open_artist_page`、`check_update`、
`play_ranking`、`play_latest_music`、`play_daily_recommendations`、`play_favorites`

### 客户端配置示例

```json
{
  "mcpServers": {
    "nekomusic": {
      "url": "http://127.0.0.1:7788/mcp",
      "headers": { "Authorization": "Bearer <token>" }
    }
  }
}
```

> `headers` 仅在设置了访问令牌时需要。

---

## 构建产物

| 平台 | 说明 |
| --- | --- |
| Linux | 可执行文件在构建目录；`build_linux.sh` 可用 CPack 打 deb（若已配置） |
| Windows | `build_windows.sh`（Linux 交叉编译）或 CI 原生构建，产物为 `dist/` 下的 NSIS 安装包 |
| macOS | `build_macos.sh` 完成后在 `dist/` 下生成通用架构 `.pkg`（arm64 + x86_64） |

---

## 贡献与反馈

构建或使用中遇到问题，欢迎提交 **Issue** 或 **Pull Request**。

---

## 法律与声明

用户协议与隐私政策由「Neko歌姬计划」服务端统一维护，客户端通过
`GET /api/legal/documents` 获取，不再在本仓库保存本地正文文件。

应用内可在「设置 → 关于」中查看上述文档；首次启动需阅读并同意后方可使用本软件。
