# cvAutoTrack — GenshinImpact AutoTrack DLL

通过屏幕截图与图像特征匹配，从《原神》客户端画面中获取角色位置、朝向等信息的 Windows x64 动态链接库。

cvAutoTrack 只处理游戏窗口画面，不读取、不修改游戏内存。它先定位小地图，再将小地图特征与大地图特征进行匹配，从而输出角色坐标、角色朝向、相机朝向、UID 与所在地图区域。

[更新日志](https://github.com/kongying-tavern/docs/blob/main/pages/zh/blog/posts/changelog-autotrack.md) · [发布页](https://cvat-ota.cocogoat.cn/download/cvautotrack/api/beta/versions.json) · [接口头文件](cvAutoTrack/include/cvAutoTrack.h) · [C++ 调用示例](impl/Cpp/TEST_cvAutoTrack_Cpp/TEST_cvAutoTrack_Cpp.cpp)

![platform](https://img.shields.io/badge/platform-Windows%20x64-blue.svg)
![language](https://img.shields.io/badge/C%2B%2B-20-blue.svg)
![license](https://img.shields.io/badge/license-MIT-green.svg)

## 当前实现

| 环节 | 当前实现 |
| --- | --- |
| 画面采集 | 默认 Windows Graphics Capture（WGC），可切换 Bitblt；支持原生 HDR、NVIDIA RTX HDR、Windows Auto HDR。目前云·原神支持存疑 |
| 特征提取 | FAST 角点 + TEBLID-256 二值描述子 |
| 特征匹配 | 多尺度金字塔（1.0 / 0.666 / 0.5 / 0.333）+ 多亮度增益（1.0 / 1.75 / 3.0）；局部网格 LSH 检索 + 全局 Faiss HNSW 索引；全局匹配限制线程并带失败退避 |
| 位姿求解 | 自研 3-DOF（缩放 + 平移）RANSAC + 最小二乘精化，替代 OpenCV 四自由度相似变换 |
| 地图数据 | 运行时热更新 `metadata.json` 与 AVIF 瓦片；DLL 与地图资源解耦，新地图通常无需更新 DLL |
| 缓存 | 单文件 zstd 压缩缓存（特征点 + Faiss 索引）；版本不匹配或文件损坏时自动回退 |
| 初始化 | 异步执行资源下载、缓存生成和索引构建，不阻塞调用线程 |
| 日志 | 基于 spdlog，文件为 `autoTrack.log`；错误栈可通过 `GetLastErrMsg` / `GetLastErrJson` 读取 |

### 定位流程

1. 截图并定位小地图（派蒙图标）区域。
2. 在小地图上提取 FAST + TEBLID 特征。
3. 优先进行局部匹配：通过网格 LSH 从已有位置附近取候选特征点，开销小、精度高。
4. 局部匹配失败（首次启动、传送、小地图不可见后恢复等）时切换全局匹配：Faiss HNSW 检索全图候选，再做局部精匹配。
5. 用 3-DOF 求解器计算缩放与平移，输出稳定坐标（卡尔曼滤波为可选实现，当前默认关闭）。
6. 根据 `metadata.json` 中的 `map_mapper` 将坐标转换到对应地图区域。

## 兼容性

- Windows 10 1903 及以上 / Windows 11，仅 x64。
- 官方客户端（国服、国际服）
- 键盘鼠标与手柄模式自动识别
- 支持HDR，但因为不同的HDR的LUT不同，需要获取debugCapture确定画面失真程度
- 支持常见 16:9、21:9 及超宽屏分辨率；画面会按 16:9 裁剪后处理。
- 小地图设置必须为 **锁定方向**，当前不支持 **跟随视角**。
- 首次使用通常需要联网下载地图资源；之后可离线使用已有资源与缓存。

## 快速开始

### 1. 获取发布版

从 [SteamBird](https://cvat-ota.cocogoat.cn/download/cvautotrack/api/beta/versions.json) 下载历史构建，解压得到 `cvAutoTrack.dll`。

DLL 为 x64、静态链接 OpenCV / Faiss / zstd / OpenSSL / cURL 等依赖，不需要额外安装 OpenCV 运行库，只需 Windows 系统组件。

### 2. 放置 DLL

将 `cvAutoTrack.dll` 放入宿主程序目录。以空荧酒馆地图为例，推荐结构：

```text
%USERPROFILE%\AppData\LocalLow\空荧酒馆\Map\
├─ DLL\
│  └─ Release\
│     └─ cvAutoTrack.dll
├─ CVAT_Resources_Beta\      ← 首次运行时自动创建
│  ├─ metadata.json
│  ├─ dependents.json
│  ├─ dependents.json.md5
│  └─ assets\*.avif
└─ ...
```

资源目录固定为 **DLL 所在目录的上两级** 下的 `CVAT_Resources_Beta`。例如 DLL 位于 `...\Map\DLL\Release\` 时，资源位于 `...\Map\CVAT_Resources_Beta\`。请确保该位置可写。

当前不支持通过 `SetResourcePath` 自定义资源路径。特征缓存和日志会写入进程的当前工作目录，也请确保该目录可写。

### 3. 首次初始化

首次调用 `init()` 时会在后台线程中：

1. 检查并下载 `dependents.json`、`metadata.json` 与缺失/变更的 AVIF 瓦片；
2. 从瓦片生成特征点缓存；
3. 构建 Faiss 索引并写入单文件缓存。

下载资源约 12 MB（随地图更新变化），缓存文件当前约 120 MB，生成过程可能持续数十秒到数分钟，取决于网络、CPU 与磁盘性能。下载或生成缓存时会显示进度窗口。

已有可用缓存时，即使下载失败也会回退到旧缓存，保证离线可用；只有本地同时缺少资源与缓存时才必须联网。

### 4. 游戏设置

- 小地图：设置为 **锁定方向**（必须）。
- 确保游戏小地图可见；小地图被 UI 遮挡或处于过场动画时可能暂时无法定位。

空荧酒馆的手动更新/测试流程见 [`doc/kyjg.md`](doc/kyjg.md)（历史文档，版本路径请以当前宿主程序为准）。

## 最小示例

```cpp
#include "cvAutoTrack.h"

#include <chrono>
#include <cstdio>
#include <thread>

int main()
{
    cvAutoTrackContextV1* ctx = create_cvAutoTrack_context_v1();
    if (ctx == nullptr || ctx->InitResource == nullptr || ctx->GetAllInfo == nullptr)
        return 1;

    // 异步初始化：立即返回，下载/缓存生成/建索引在后台线程执行
    ctx->InitResource();

    double x = 0, y = 0, angle = 0, rotation = 0;
    int mapId = 0, uid = 0;
    bool ok = false;

    // 初始化完成前 GetAllInfo 会返回 false（日志中为 code=30）
    for (int i = 0; i < 240; ++i)
    {
        ok = ctx->GetAllInfo(x, y, mapId, angle, rotation, uid);
        if (ok)
            break;
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
    }

    if (ok)
    {
        std::printf("map=%d pos=(%.2f, %.2f) avatar=%.2f camera=%.2f uid=%d\n",
                    mapId, x, y, angle, rotation, uid);
    }
    else
    {
        std::printf("初始化尚未完成，或未找到游戏窗口。详情见 autoTrack.log\n");
    }

    ctx->UnInitResource();
    destroy_cvAutoTrack_context_v1(ctx);
    return ok ? 0 : 2;
}
```

`init()` / `InitResource()` 是异步的，返回 `true` 只代表初始化已启动，不代表已经可以取坐标。取坐标接口会自动触发初始化，但在匹配器就绪前会返回 `false`，因此调用方需要轮询重试。

编译时链接 `cvAutoTrack.lib`，或使用 `LoadLibrary` / `GetProcAddress` 动态加载 DLL。完整示例工程见 [`impl/Cpp/TEST_cvAutoTrack_Cpp`](impl/Cpp/TEST_cvAutoTrack_Cpp)。

## 接口说明

完整声明与注释见 [`cvAutoTrack/include/cvAutoTrack.h`](cvAutoTrack/include/cvAutoTrack.h)。

### 顶层 C 接口

| 接口 | 状态 | 说明 |
| --- | --- | --- |
| `verison` | 兼容保留 | 旧版版本号接口，固定按 32 字节缓冲区处理；建议改用 `GetCompileVersion` |
| `init` | 可用 | 启动异步初始化，立即返回；重复调用无副作用 |
| `uninit` | 可用 | 卸载匹配器与资源，之后可再次 `init` |
| `startServe` / `stopServe` | 未实现 | 返回 `false` |
| `SetUseBitbltCaptureMode` | 可用 | 切换到 Bitblt 截图 |
| `SetUseDx11CaptureMode` | 可用 | 历史名称；当前实际切换到 Windows Graphics Capture（默认即 WGC） |
| `SetHandle` | 可用 | 指定游戏窗口句柄；传入 `0` 表示自动查找 |
| `SetWorldCenter` / `SetWorldScale` | 已废弃 | 空操作；坐标映射已改由 `metadata.json` 管理 |
| `ImportMapBlock` / `ImportMapBlockCenter` / `ImportMapBlockCenterScale` | 未实现 | 返回 `false` |
| `GetTransformOfMap` | 可用 | 触发截图与匹配，返回 x、y、角色朝向、`mapId` |
| `GetPositionOfMap` | 可用 | 触发截图与匹配，返回 x、y、`mapId` |
| `GetDirection` | 可用 | 返回最近一次成功画面的角色朝向；不触发新截图 |
| `GetRotation` | 可用 | 返回最近一次成功画面的相机朝向；不触发新截图 |
| `GetUID` | 可用 | 返回最近一次成功画面的 UID；不触发新截图 |
| `GetAllInfo` | 可用 | 一次性返回坐标、区域、角色朝向、相机朝向、UID |
| `GetStar` / `GetStarJson` | 已废弃 | 神瞳识别功能已移除，返回 `false` |
| `GetInfoLoadPicture` / `GetInfoLoadVideo` | 未实现 | 返回 `false` |
| `DebugCapture` | 可用 | 保存调试截图到 `Capture.png` |
| `DebugCapturePath` | 可用 | 保存调试截图到指定路径 |
| `GetLastErr` | 已废弃 | 恒返回 `0` |
| `GetLastErrMsg` / `GetLastErrJson` | 可用但已弃用 | 读取最近错误信息/错误栈；建议直接查看 `autoTrack.log` |
| `SetDisableFileLog` / `SetEnableFileLog` | 已废弃 | 空操作，返回 `true`；日志由 spdlog 统一管理 |
| `GetCompileVersion` / `GetCompileTime` | 可用 | 获取构建版本号与构建时间 |
| `GetMapIsEmbedded` | 兼容保留 | 历史接口，恒返回 `true` |
| `LoadDependModuleFromPath` | 兼容保留 | 当前为空操作，返回 `true`；依赖已静态链接 |
| `SetResourcePath` | 未实现 | 返回 `false`；资源路径固定为 DLL 上两级的 `CVAT_Resources_Beta` |

注意：

- `GetDirection`、`GetRotation`、`GetUID` 只读取最近一次成功截图的数据。首次调用前应先调用 `GetPositionOfMap` 或 `GetAllInfo` 触发截图，否则会返回 `false`。
- `GetAllInfo` 与 `GetTransformOfMap` 的返回值以坐标是否获取成功为准；角色朝向、相机朝向、UID 属于尽力而为，单个子项失败时其输出可能是 `0`、旧值或未变更，详细信息见日志。
- `GetLastErrMsg` / `GetLastErrJson` 的返回值表示 **是否成功写入缓冲区**（1/0），不是错误码；错误码在文本或 JSON 中。
- `verison` 的缓冲区至少需要 32 字节。

### Context V1

`create_cvAutoTrack_context_v1()` 返回一张函数表，便于宿主程序按上下文方式调用；`destroy_cvAutoTrack_context_v1()` 仅释放该结构体。

- 所有 context 共享同一份全局状态，它不是独立实例。
- 当前只有部分成员被赋值，其余成员为 `nullptr`，调用前必须判空。

当前已赋值的成员：

```text
InitResource / UnInitResource
SetUseBitbltCaptureMode / SetUseGraphicsCaptureMode
SetCaptureHandle
GetTransformOfMap / GetPositionOfMap / GetDirection / GetRotation
GetUID / GetAllInfo
DebugCapture
GetCompileVersion / GetCompileTime
GetLastErr / GetLastErrMsg / GetLastErrJson
SetDisableFileLog / SetEnableFileLog
SetWorldCenter / SetWorldScale          （已废弃）
LoadDependModuleFromPath                （空操作）
```

其余成员（如 `SetCacheConfig`、`SetCoreCachePath`、`StartServer`、`SetLogFilePath`、`SetUseLocalPictureMode`、`SetScreenSourceImage`、`SetTrackCachePath`、`DebugCapturePath`、`GetCoreModulePath` 等）在当前实现中为 `nullptr`。

### 线程与调用约定

- 导出为 C ABI，Windows x64。
- 接口未声明线程安全，建议在单线程中串行调用，或由调用方自行加锁。
- 匹配器内部使用后台初始化线程；初始化完成前数据接口返回 `false` 属于正常现象。

## 坐标与地图

`GetPositionOfMap` / `GetTransformOfMap` / `GetAllInfo` 返回的坐标已经按 `metadata.json` 中的映射参数转换过，`mapId` 表示该坐标所属的坐标系。

当前资源包中包含的地图映射：

| mapId | 地图 |
| --- | --- |
| `0` | `MAP:Teyvat` 提瓦特大陆 |
| `1` | `MAP:Enkanomiya` 渊下宫 |
| `2` | `MAP:UndergroundMines` 地下层岩 |
| `3` | `MAP:SeaOfBygoneEras` 旧日之海 |
| `4` | `MAP:AncientSacredMt` 远古圣山 |
| `5` | `MAP:TempleOfSpace` 空之神殿 |
| `6` | `MAP:FrostMoon`  霜月 |

`metadata.json` 会随热更新变化，新地图可能增加新的 `mapId`，使用时以实际返回值为准。

如果 `metadata.json` 未能成功加载（例如首次下载失败且本地没有资源），接口会返回未转换的原始坐标，此时 `mapId` 为 `0`，应优先排查资源加载失败的原因。

### 提瓦特坐标

提瓦特大陆沿用“天理坐标”模型：原点位于璃月港玉京台香炉附近，x 轴向右、y 轴向下，单tile为2048个单位，地图扩展时旧坐标保持不变

作为参考，天守阁“女士”周本附近的坐标约为 `(9894, 5458)`。

### 特殊地图坐标

特殊地图使用各自参考图的局部坐标系，映射参数由 `metadata.json` 的 `map_mapper` 定义。具体数值请以 `metadata.json` 为准。

一般情况下，特殊地图以左上角为原点，单tile为2048单位，但部分地图为了兼容酒馆的输出可能存在差异，需要自行确认

旧版的 `SetWorldCenter` / `SetWorldScale` 已不再生效。如果宿主程序需要将输出坐标转换到自己的地图坐标系，请在调用方完成换算，或直接使用 `metadata.json` 中的 `map_mapper` 参数。

## 热更新与缓存

### 热更新

- 资源目录：`<DLL 所在目录>/../../CVAT_Resources_Beta`。
- 资源文件：`dependents.json`、`dependents.json.md5`、`metadata.json`、`assets/*.avif`。
- 启动时先下载 `dependents.json.md5`，与本地摘要一致则跳过更新；不一致时再下载 `dependents.json`、`metadata.json` 和缺失/变更的瓦片。
- 下载带 MD5 校验、3 次重试；每次重试附加新的 `sid`，便于避开故障节点。
- 弱网检测：速度低于 1 KB/s 持续 10 秒时自动中止，错误信息中会给出具体服务器与最后一次重定向地址。
- 当前 DLL 仅兼容 `metadata.json` 的 `layer_version` 大版本 `1.x`。大版本不兼容时会弹窗提示更新 DLL。

### 缓存

- 新格式：进程当前工作目录下的 `cvAutoTrack_Cache.zstd`，单文件保存特征点、网格索引与 Faiss 索引。
- 旧格式：`cvAutoTrack_Cache.xml` + `cvAutoTrack_Cache.faiss`，仅用于兼容和回退。
- 缓存版本绑定 DLL 构建版本、`layer_version`、`game_version` 与 `metadata.update_time`。DLL 或地图数据更新后会重新生成。
- 版本不匹配时优先尝试重新生成；生成失败（例如离线或瓦片缺失）时回退到旧缓存。损坏的缓存文件会被删除后重建。
- 如需强制重建，删除 `cvAutoTrack_Cache.zstd`（以及旧的 `.xml` / `.faiss`）后重新启动即可。

### 日志

- 日志文件：进程当前工作目录下的 `autoTrack.log`，每次启动覆盖。
- 文件默认只记录 WARN 及以上级别；控制台 sink 输出到 MSVC 调试器（OutputDebugString）。
- 需要更详细日志时，可使用带日志的构建 preset，并在调试器中查看输出；文件 sink 的级别可在 `cvAutoTrack/src/utils/log/cvat_logger.cpp` 中调整。

## 构建

### 环境要求

- Windows 10/11 x64。
- Visual Studio 2026（CMake preset 使用 `Visual Studio 18 2026` 生成器；使用 VS 2022 时需修改 `CMakePresets.json` 的生成器）。
- CMake 3.20+。
- 已安装 “使用 C++ 的桌面开发” 工作负载（MSVC、Windows SDK、CMake）。

### 第三方依赖

依赖以预编译包形式放在 `C:/Packages/`，路径在 [`cmake/third_party.cmake`](cmake/third_party.cmake) 中配置。默认值如下：

| 依赖 | 默认路径 / CMake 变量 |
| --- | --- |
| OpenCV 4.10（静态，含 xfeatures2d） | `OpenCV_DIR = C:/Packages/opencv-static/staticlib` |
| Faiss | `faiss_DIR = C:/Packages/faiss/share/faiss` |
| zstd | `ZSTD_ROOT = C:/Packages/zstd` |
| OpenSSL | `OPENSSL_LIBRARY = C:/Packages/openssl-static` |
| cURL | `CURL_LIBRARY = C:/Packages/curl-static` |
| nlohmann-json | `NLOHMANN_JSON_DIR = C:/Packages/nlohmann_json` |
| spdlog / fmt | `SPDLOG_DIR = C:/Packages/spdlog`，`FMT_DIR = C:/Packages/spdlog` |
| OpenMP | MSVC 自带 |

如依赖放在其他位置，可在配置时覆盖：

```powershell
cmake --preset release -DOpenCV_DIR=D:/packages/opencv/staticlib -Dfaiss_DIR=D:/packages/faiss/share/faiss
```

### 编译

以下命令在 VS Developer PowerShell（x64）中执行：

```powershell
cmake --preset release
cmake --build --preset release
```

调试 OpenCV 或排查优化相关问题时，可使用关闭优化的 preset：

```powershell
cmake --preset relnoopz
cmake --build --preset relnoopz
```

构建产物：

```text
out/build/x64-Release/cvAutoTrack/Release/cvAutoTrack.dll
out/build/x64-Release/impl/Cpp/TEST_cvAutoTrack_Cpp/Release/TEST_cvAutoTrack_Cpp.exe
```

安装到 `out/install/bin`：

```powershell
cmake --install out/build/x64-Release --config Release
```

预设默认开启 `CVAT_COPY_TO_GAMEDIR`，编译后会尝试将 DLL/PDB 复制到

```text
%USERPROFILE%\AppData\LocalLow\空荧酒馆\Map\DLL\Release
```

如不需要自动部署，可关闭：

```powershell
cmake --preset release -DCVAT_COPY_TO_GAMEDIR=OFF
```

### 常用构建选项

| 选项 | 默认 | 说明 |
| --- | --- | --- |
| `RELEASE_NO_OPTIMIZE` | `OFF` | 关闭优化，便于调试；对应 `relnoopz` preset |
| `WITH_CVAT_DEBUG_LOG` | `OFF` | 输出更多调试日志；配置时传 `-DWITH_CVAT_DEBUG_LOG=ON` |
| `CVAT_BUILD_CACHE_CODEC_TEST` | `OFF` | 构建缓存单文件编解码往返验证工具 |
| `CVAT_COPY_TO_GAMEDIR` | 预设中为 `ON` | 编译后复制 DLL/PDB 到游戏目录 |
| `CVAT_GAMEDIR` | `%USERPROFILE%/AppData/LocalLow/空荧酒馆/Map` | 部署目标根目录 |

### 版本号

版本号由 [`cmake/generate_version.cmake`](cmake/generate_version.cmake) 在编译前自动生成：

- 源文件内容变化时，自动递增 `cvAutoTrack/src/version/version_tag.tag` 中的 revision；
- 生成 `cvAutoTrack/src/version/Version.h`，格式形如 `Beta 7.2.x-<branch>-<commit>`；
- `Version.h` 与版本指纹文件是构建产物，无需手动修改。

全新 clone 中如果缺少 `cvAutoTrack/src/version/version_tag.tag`，构建脚本会报错。首次构建前创建该文件并写入一个初始版本即可，例如：

```text
Beta-7.2.0
```

### 构建说明

- 当前 Release DLL 约 60 MB，原因是 OpenCV、Faiss、zstd、OpenSSL、cURL 等均静态链接。
- `appveyor.yml` 与 `ci/` 为历史 CI 配置，当前以 CMake 本地构建为准。
- 若需要裁剪 DLL 体积，可调整静态依赖的编译选项，或抽离为独立的运行时 DLL。

## 项目结构

```text
cvAutoTrack/
├─ cvAutoTrack/
│  ├─ include/cvAutoTrack.h      # 公开 C 接口（顶层接口 + context v1）
│  ├─ src/AutoTrack.cpp          # 接口实现与匹配流程编排
│  ├─ src/cvAutoTrack.cpp        # C 导出函数与 context 创建/销毁
│  ├─ src/genshin/               # 窗口、小地图、屏幕区域识别
│  ├─ src/frame/                 # WGC / Bitblt 截图
│  ├─ src/match/                 # FAST/TEBLID、Faiss/FLANN、3-DOF 求解、追踪
│  ├─ src/resources/             # 热更新、AVIF 瓦片、metadata、zstd 缓存
│  └─ src/utils/                 # spdlog 日志、进度窗口等
├─ impl/Cpp/
│  ├─ TEST_cvAutoTrack_Cpp/      # C++ 调用示例与控制台测试
│  └─ TEST_CacheCodec/           # 缓存编解码验证工具
├─ cmake/                        # 第三方依赖、版本生成、部署脚本
├─ api/                          # DLL 版本清单（versions.json / new_version.json）
├─ doc/                          # 历史文档（部分内容已过时）
├─ ci/                           # 历史 CI 脚本
└─ appveyor.yml                  # 历史 CI 配置
```

## 常见问题

### `init()` 返回 `true`，但取坐标一直失败

`init()` 是异步的。初始化完成前，数据接口会返回 `false`，日志中通常出现：

```text
[code=30] 匹配器尚未初始化完成
```

请轮询重试，并检查 `autoTrack.log`。首次运行还需要下载资源并生成缓存，耗时更长。

### 首次启动很慢，或长时间没有结果

首次启动通常需要下载约 12 MB 资源并生成约 120 MB 缓存。进度窗口会显示下载/生成进度；若网络不可用且本地同时缺少资源与缓存，初始化会失败。之后启动会直接加载缓存。

### 删除缓存后仍然无法初始化

请确认：

- `CVAT_Resources_Beta` 位于 DLL 上两级目录，且包含 `metadata.json` 与 `assets/`；
- 资源目录、进程当前工作目录均可写（缓存与日志会写入工作目录）；
- 网络可以访问热更新服务器；
- 日志中没有 `layer_version` 不兼容提示。

### 截图是黑屏或白屏

- 尝试切换截图模式：`SetUseBitbltCaptureMode()` 与 `SetUseDx11CaptureMode()`（后者当前为 WGC）。
- 更新显卡驱动；NVIDIA 用户可尝试 Studio 驱动。
- 确认游戏窗口未被最小化；WGC 在部分最小化/遮挡状态下无法取帧。
- HDR 用户请升级到当前版本；它已处理原生 HDR、RTX HDR 与 Windows Auto HDR。若仍异常，可先临时关闭 HDR 排查。

### 坐标漂移或频繁瞬移

- 确认小地图设置为 **锁定方向**。
- 避免在小地图被 UI 遮挡、过场动画或地图加载过程中取坐标。
- 如仍可复现，请附带 `autoTrack.log` 与 `DebugCapture()` 生成的截图反馈。

### 多个线程可以同时调用吗？

接口未声明线程安全。请串行调用，或由调用方自行加锁。

### 旧代码中的 `SetWorldCenter` / `SetWorldScale` 没有效果

这两个接口已废弃，调用不会改变输出坐标。坐标映射现在由 `metadata.json` 的 `map_mapper` 管理。如果宿主使用自己的地图坐标系，请在调用方完成换算。

## 反馈与许可

- 问题反馈与交流：QQ 群 [717355752](https://jq.qq.com/?_wv=1027&k=YvH6TsM4)
- 源码仓库：[GengGode/cvAutoTrack](https://github.com/GengGode/cvAutoTrack)
- 许可证：[MIT](LICENSE)

> 本项目仅通过屏幕图像识别实现功能，不读写游戏内存。但任何第三方工具都可能违反游戏用户协议，使用风险请自行承担。
