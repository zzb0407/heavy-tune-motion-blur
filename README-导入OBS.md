# HEAVY TUNE Motion Blur — 导入 OBS 实时渲染动态模糊插件

这就是你要的：**把插件导入 OBS，在 OBS 里实时渲染动态模糊**。
不是后期处理，不是启动器里的假效果。

## 这个插件在 OBS 里是怎么工作的

1. 插件是一个 **滤镜（Filter）**，挂在某个来源或场景上。
2. OBS 每渲染一帧，都会调插件的 `video_render`，插件在 GPU 上处理完再输出。
3. 处理方法是时域累积：`output = lerp(当前帧, 上一帧, 模糊强度)`，
   静态像素有运动阈值保护，文字、UI 基本不糊；画面动起来才有拖影。
4. 参数实时可调：模糊强度、快门、运动阈值、衰减，不用重启推流。

诚实说明：现在是时域累积，**不是**运动矢量 / Optical Flow 估计。
方向性拖影是第二阶段的事。

## 这个仓库是怎么来的

用 OBS 官方推荐的 `obs-plugintemplate` 搭的骨架（OBS 31.1.1，
`buildspec.json` 里写着），第一次配置时会自动下载 obs-deps 并编 libobs，
不用你自己先编 OBS。原来的旧 `CMakeLists.txt`（直接
`find_package(libobs)`、没有模板）已经不用了，那个在干净机器上编不过。

## 在 Windows 上编译出 .dll（本地编译）

需要（全部免费）：Visual Studio 2022 Community（勾选“使用 C++ 的桌面开发”）、
CMake 3.28+、Git。

```powershell
git clone <这个仓库>
cd plugin-obs-motion-blur
cmake --preset windows-x64
cmake --build --preset windows-x64 --config RelWithDebInfo
```

产物：`build_x64\RelWithDebInfo\heavy-tune-motion-blur.dll`
（第一次配置要下载 obs-deps 并编 libobs，需要几分钟，有网就行。）

## 在 GitHub 上编译（不用在自己电脑上装编译器）

推上 GitHub，打个 tag，CI 会自动编 Windows/macOS/Linux 三个版：

```bash
git push -u origin main
git tag v1.0.0
git push origin v1.0.0
```

然后在 Releases 里下载 Windows 版。

## 导入 OBS（安装）

**先关掉 OBS**，再装：

新路径（官方推荐）：
- `heavy-tune-motion-blur.dll` →
  `C:\ProgramData\obs-studio\plugins\heavy-tune-motion-blur\bin\64bit\`
- `data\motion-blur.effect`、`data\locale\` →
  `C:\ProgramData\obs-studio\plugins\heavy-tune-motion-blur\data\`

旧路径（还能用，但官方说未来版本会停）：
`C:\Program Files\obs-studio\obs-plugins\64bit\`

装完重启 OBS。

## 在 OBS 里用

1. 选中一个来源（游戏捕获 / 摄像头 / 窗口）→ 右键 → 滤镜 → + →
   **实时动态模糊**。
2. 拖动窗口或播放一段运动视频，画面应该出现自然拖影；
   停下来后拖影在 1 秒内消失，文字、UI 不糊。
3. 先调“模糊强度”0.3–0.6，再调“运动阈值”0.02–0.05。
4. 打开 OBS 日志（帮助 → 日志文件），搜 `heavy-tune-motion-blur`，
   应该有 `loaded v1.0.0`。

## 今天就能试的免编译版

不想等编译：先装 [obs-shaderfilter](https://github.com/exeldro/obs-shaderfilter)，
在来源滤镜里加 **User-defined shader**，选 `shaders/motion-blur.shader`，
调 `blur_amount` 就能看到同样的时域模糊效果。

## 场景切换注意

- 切换场景时插件会清空历史帧，不会把上一个场景的画面残影带过来。
- 嵌套场景不要内外同时挂这个滤镜，会双倍模糊。
- Studio Mode 下预览和节目是两个场景，滤镜要挂在节目场景那边才会在
  直播画面里生效。
