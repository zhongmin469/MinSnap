# Screenshotool

Windows 上的轻量截图工具：**单文件绿色 exe、免安装、无运行库依赖、托盘常驻**。按下 `F2` 冻结全屏，拖选区、标注、贴图或直接复制，全程没有主窗口。

| 指标 | 数值 |
| --- | --- |
| 体积 | 418,304 字节（约 408 KB），单文件 |
| 依赖 | 无（`/MT` 静态链接，不需要 .NET / VC++ 运行库） |
| 空闲内存 | 工作集约 11 MB、私有约 2.7 MB |
| 截图时峰值 | 工作集约 55 MB（每块屏三张 1920×1080 位图） |
| 热键到画面 | 54–80 ms（抓屏 19–31 ms） |
| 拖动重绘 | 每帧约 2.5 ms（1920×1080，脏矩形） |
| 代码量 | C++17 / Win32 / GDI+，11 个 .cpp，约 7,100 行 |
| 系统要求 | Windows 10 / 11 x64 |

## 快速开始

1. 双击 `Screenshotool.exe`，程序进托盘，不弹窗口。
2. `F2` 截图 → 拖出选区（松手即定）→ 标注 → `Enter` 执行「截图后动作」（默认复制到剪贴板）。
3. `F3` 把剪贴板里的图片贴到屏幕上当参考。
4. 托盘图标：左键 = 截图；右键 = 截图 / 贴剪贴板 / 设置… / 打开保存目录 / 编辑设置文件… / 开机自启（勾选态）/ 退出。

首次运行会在 exe 同目录生成 `Screenshotool.ini`，并按需写运行日志 `s1-metrics.log`。

## 功能

**截图**

- 全屏冻结后框选；拖选区时按画面像素真实边界吸附（各边 ±10 px 内自动贴齐，直线、直角边、圆角对话框的直边都能吸，吸住亮一条品红参考线，按住 `Alt` 临时关闭）
- 悬停识别窗口、子控件与界面元素边界（Windows UI Automation，后台线程 + 缓存），滚轮换层，单击采纳；任务栏上的单个应用图标也能选中
- 放大镜取色：逐像素网格 + 中心红格 + 坐标与 RGB/HEX 值
- 尺寸标签实时显示选区大小；方向键微调 1 px，`Shift` + 方向键 10 px
- 已有选区时右键 = 清掉标注、重新拉选区（不退出截图）
- 多显示器：每屏一个覆盖层，选区坐标为虚拟桌面坐标

**标注**

- 矩形、椭圆、箭头（4 种风格：实心三角 / 细线 V / 圆点 / 燕尾）、直线、画笔、文字、马赛克（3 种风格）、步骤序号、移动选区
- 矢量标注全部 GDI+ 抗锯齿绘制
- 撤销 / 重做（`Ctrl+Z` / `Ctrl+Y`）
- 任何工具激活时，拖选区边框 / 四角仍是缩放（外侧 8 px 命中带，光标自动变化）
- 点「移动选区」可带着所有标注整体平移；`Ctrl` + 左键拖动单个标注图层（重叠时再点切下一层）
- 画框 / 圆时按 `Shift` 变正方形 / 正圆，画线 / 箭头时按 `Shift` 锁水平或竖直

**界面**

- 工具栏 15 个按钮，悬停出名称与快捷键：「移动选区 ‖ 矩形…步骤序号 ‖ 撤销/重做 ‖ 另存为/贴图/关闭/√复制」四段用短竖线分隔
- 工具栏跟随选区移动、常显不闪；圆角窗（工具栏、颜色面板、提示气泡）四角真透明
- 深色 / 浅色两套主题，设置窗里点选即预览；默认深色
- 颜色面板：6 个推荐色 + 彩虹环自定义取色器（SV 方块 / 色相条 / 吸管 / HEX 输入 / 24 色推荐）；5 档线宽 1/3/5/7/9 px（每次截图默认 3 px）
- 字号框自绘，支持键盘键入 8–120 px，`▲/▼` 微调
- 点工具展开面板，再点同一工具收起；自定义色 / 文字底色格再点也收起

**文字**

- 点 `T` 后在选区内拖框 → 多行输入（`Enter` 换行、`Ctrl+Enter` 或点框外提交）
- 背景默认透明，可另选底色（同一个取色器）；字体 5 种：雅黑 / 宋体 / 楷体 / 等宽 / 黑体
- **点已有文字图层继续编辑原图层**（带原内容与字体字号，提交就地更新，不会多出一层）

**输出**

- `Enter` 按配置执行：复制 / 存盘 / 贴图 / 无动作
- `Ctrl+C` 复制（CF_DIB）、`Ctrl+S` 另存为（对话框默认落在设置里的保存目录，文件名走命名模板）
- PNG 编码走 WIC

## 快捷键

| 键 | 作用 |
| --- | --- |
| `F2` | 截图（设置里可改） |
| `F3` | 把剪贴板图片贴到屏幕（设置里可改） |
| `Alt`（拖选区时按住） | 临时关闭边缘吸附 |
| 滚轮（悬停选窗口时） | 切换识别层级：整窗 → 子控件 → 元素 |
| 方向键 / `Shift`+方向键 | 微调选区 1 px / 10 px |
| `Enter` | 按 `after_action` 执行 |
| `Ctrl+C` / `Ctrl+S` | 复制 / 另存为 |
| `Ctrl+Z` / `Ctrl+Y` | 撤销 / 重做 |
| `Esc` | 分级退出：先关取色器 / 面板，再退出截图 |
| 右键（已有选区） | 清标注、重新拉选区 |
| `Ctrl` + 左键拖 | 拖动单个标注（重叠时逐层轮选） |
| `Shift` + 拖 | 正方形 / 正圆；线、箭头锁水平竖直 |
| `V` `R` `O` `A` `L` `P` `T` `M` `N` | 移动 / 矩形 / 椭圆 / 箭头 / 直线 / 画笔 / 文字 / 马赛克 / 步骤序号 |
| `Ctrl+Enter`（文字框内） | 提交文字（`Enter` 是换行） |

## 标注工具细节

| 工具 | 说明 |
| --- | --- |
| 矩形 / 椭圆 | GDI+ 抗锯齿描边，线宽跟随 5 档；`Shift` 出正方形 / 正圆 |
| 箭头 | 4 种风格；箭头长度随线宽自适应，太短时自动收头 |
| 直线 / 画笔 | 画笔按采样点连成折线；`Shift` 约束方向 |
| 文字 | 多行；透明底或自选底色；5 种字体；字号可键入；已有图层可再编辑 |
| 马赛克 | 普通马赛克（块内平均色，微信式）/ 加强高斯模糊 / 毛玻璃（模糊 + 量化 + 提亮 + 噪点），强度随线宽档联动 |
| 步骤序号 | 大红底（RGB 230,0,18）白字圆标，数字按墨迹包围盒居中、路径填充无毛边；直径 `18 + 2×线宽`，编号自动连续重排，不连线 |

## 贴图

- 截图后按「贴图」按钮（或把 `Enter` 动作设为 pin），选区变成置顶悬浮窗
- 拖动移动、滚轮缩放 20%–800%、右键调透明度、双击销毁
- `F3` 或托盘菜单可把剪贴板图片直接贴出来
- 是否默认置顶、默认不透明度都可以在设置里定

## 配置文件

`Screenshotool.ini`，与 exe 同目录，UTF-8 **带 BOM**（程序写盘时自己加，手改可保留或去掉）：

```ini
# Screenshotool 配置（UTF-8）
# save_dir 留空 = 图片\Screenshotool
# after_action: copy | save | pin | none
# name_template 可用 {yyyy} {MM} {dd} {HH} {mm} {ss}
# hotkey_shot / hotkey_pin 例：F1、Alt+A、Ctrl+Shift+S；留空 = 不注册

[general]
save_dir=
name_template=Screenshot_{yyyy}{MM}{dd}_{HH}{mm}{ss}
after_action=copy
pin_alpha=255
hotkey_shot=F2
hotkey_pin=F3
pin_topmost=1
theme=dark
cfg_ver=2
```

| 键 | 取值 | 说明 |
| --- | --- | --- |
| `save_dir` | 路径 / 空 | 空 = `<图片>\Screenshotool`（`FOLDERID_Pictures`） |
| `name_template` | 模板串 | 支持 `{yyyy}{MM}{dd}{HH}{mm}{ss}`，不含扩展名 |
| `after_action` | `copy` / `save` / `pin` / `none` | `Enter` 的执行动作 |
| `pin_alpha` | 25–255 | 贴图默认不透明度（越界自动夹紧） |
| `hotkey_shot` / `hotkey_pin` | 热键串 / 空 | 空 = 不注册；被占用时日志写 `rc=1/2` |
| `pin_topmost` | `0` / `1` | 贴图是否置顶 |
| `theme` | `dark` / `light` | 界面主题 |
| `cfg_ver` | `2` | 内部版本标记，用于一次性迁移；缺省时会把默认的 `F1` 改写成 `F2` 并补写本键 |

两种改法：托盘 →「设置…」可视化改（保存后立即生效，热键会重新注册，不用重启）；或托盘 →「编辑设置文件…」直接改 ini，改完重启生效。

## 命令行

```bat
Screenshotool.exe --settings        :: 启动后直接打开设置窗口
Screenshotool.exe --selftest        :: 抓全屏 → 复制到剪贴板 → 存 selftest.png → 退出
Screenshotool.exe --autostart-on    :: 写入 HKCU Run 项（不驻留）
Screenshotool.exe --autostart-off   :: 移除自启项
```

## 构建

**环境要求**

| 组件 | 说明 |
| --- | --- |
| Visual Studio 2022 Build Tools 或完整 VS 2022 | 需要 `MSVC v143` x64；`vcvars64.bat` 在 `<VS>\VC\Auxiliary\Build\` |
| Windows 10/11 SDK | 提供 `rc.exe` 与系统库 |
| 操作系统 | Windows 10 / 11 x64 |

`build.cmd` 里写死的是 **BuildTools** 默认路径：

```bat
set "VCVARS=C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
```

装的是完整 VS（Community / Professional）时改这一行，例如：

```bat
set "VCVARS=C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"
```

**命令**

```bat
build.cmd            :: 只编译，产物 build\Screenshotool.exe
build.cmd run        :: 编译后后台启动（托盘）
build.cmd selftest   :: 编译后跑一次自检
```

**编译参数**

```
cl /nologo /O2 /Gy /Gw /GR- /MT /EHsc /W3 /std:c++17 /utf-8 /DUNICODE /D_UNICODE
   src\*.cpp /Fo:build\ /Fe:build\Screenshotool.exe
   /link /SUBSYSTEM:WINDOWS /INCREMENTAL:NO /OPT:REF /OPT:ICF /MANIFEST:NO
   build\app.res user32.lib gdi32.lib shell32.lib psapi.lib msimg32.lib
   dwmapi.lib ole32.lib oleaut32.lib windowscodecs.lib uuid.lib advapi32.lib
```

- `/MT` 静态链接 CRT → 单文件免依赖
- `/Gy /Gw` 函数 / 数据分节，配合 `/OPT:REF` + `/OPT:ICF` 丢无用代码
- `/GR-` 关 RTTI（工程内无 `dynamic_cast` / `typeid`）
- `/GL` + `/LTCG` 实测无收益（体积、耗时都不变），已去掉

**常见构建问题**

| 现象 | 原因 / 处理 |
| --- | --- |
| `LNK1104: 无法打开文件 ...Screenshotool.exe` | 旧实例还在跑。`Stop-Process -Name Screenshotool -Force`，或托盘右键退出 |
| `vcvars64.bat` 找不到 | 没装 MSVC 或路径不同，改 `build.cmd` 的 `VCVARS` |
| `rc.exe` 找不到 | 缺 Windows SDK；`build.cmd` 会自动去 `%ProgramFiles(x86)%\Windows Kits\10\bin\10.*\x64\` 找，仍失败就装 SDK |
| 中文乱码 / C4819 | 源码按 UTF-8 保存，编译带 `/utf-8`；`overlay.cpp`、`annotate.cpp` 带 BOM，改写时保持 BOM |

## 打包与分发规范

**产物组成**

| 文件 | 随包分发 | 说明 |
| --- | --- | --- |
| `Screenshotool.exe` | ✅ 必须 | 全部功能都在这一个文件里 |
| `Screenshotool.ini` | ⬜ 可选 | 首次运行自动生成；要预置默认配置才带 |
| `s1-metrics.log` | ❌ 不要 | 运行日志，只用于排查 |
| `selftest.png` | ❌ 不要 | 自检产物 |
| `build\` 下其它文件 | ❌ 不要 | 中间产物与自动化脚本 |

**发布前检查清单**

1. `build.cmd selftest` 通过：日志里出现 `selftest clipboard ok` 与 `selftest png ok`。
2. 体积正常（当前约 408 KB；突然变大通常是链了调试库或 `/MTd`）。
3. 资源完整：右键 exe → 属性 → 详细信息，能看到文件说明、产品版本 `1.0.0.0`、`MIT License`；托盘图标正常。
4. exe 目录干净：删掉 `s1-metrics.log`、`selftest.png`；`Screenshotool.ini` 仅在有意预置时保留。
5. 冒烟：双击起托盘 → `F2` 截图并复制 → `F3` 贴图 → 托盘菜单七项齐全 → 退出后进程消失。
6. 目标机不装 VC++ 运行库也能跑（默认 `/MT`）。

**部署位置规范**

- **必须放在有写权限的目录**。程序把 `Screenshotool.ini` 和日志写在 **exe 同目录**；放 `C:\Program Files\` 会被 UAC 拦掉写入，表现为「设置保存失败」「每次启动都是默认配置」（日志里 `settings saved: FAILED`）。
- 推荐：`%LOCALAPPDATA%\Screenshotool\`、`D:\Tools\Screenshotool\`，或 U 盘任意可写目录（绿色版配置跟随目录走）。
- **开机自启**记录在 `HKCU\Software\Microsoft\Windows\CurrentVersion\Run`，存的是**绝对路径**：移动 exe 后要重新勾选一次「开机自启」。
- 一台机器只留一个实例：全局热键后注册者会失败（日志 `hotkeys: shot=[F2] off ... rc=1`），表现为热键没反应。

**升级 / 回退**

- 直接替换 exe，配置与保存目录不动。
- 老 ini（无 `cfg_ver`）首次启动会一次性迁移：默认 `F1` → `F2`，并补写 `cfg_ver=2`；用户自己改成别的键位不受影响。
- 回退旧版时，旧版会忽略不认识的键，不影响启动。

**对外分发注意**

- exe 未签名，杀软对「自编译 + 抓屏 + 全局热键」组合偶有误报；建议签名或同时公布 SHA-256。
- MIT 许可：二次分发保留 `LICENSE` 与版权声明。
- 不要附带 `docs/`（内部评审）与 `tools/`（开发脚本）。

## 常见问题

**`F2` 没反应？**
热键被别的软件先占了（有的工具默认就用 `F2` / `F1`）。看日志 `hotkeys: shot=[F2] off ... rc=1` 即可确认；改 `hotkey_shot` 为 `Ctrl+Shift+S` 一类组合，或先退掉占用者。

**截图颜色发灰？**
HDR / 广色域屏下 `BitBlt` 抓的是 SDR 合成结果，颜色会略偏；本项目不做 HDR 色调映射。

**为什么截图时要 55 MB？**
每块屏要留三张全屏位图（原图、压暗副本、离屏双缓冲），1920×1080 一张约 8 MB。退出截图后立即归还（工作集回到 1 MB 以内）。

**设置在 Program Files 下存不住？**
见上文「部署位置规范」，换到可写目录。

**能录屏 / 长截图 / OCR 吗？**
不能，本项目只做「截图 + 标注 + 贴图 + 输出」。需要这些能力见下一节。

## 代码结构

```
Screenshotool/
├─ build.cmd              构建脚本（rc → cl → link，支持 run / selftest）
├─ src/
│  ├─ app.h               公共声明、配置结构、主题、工具枚举（196 行）
│  ├─ main.cpp            入口、托盘、全局热键、自启、自检（323）
│  ├─ capture.cpp         多显示器抓屏、压暗副本、DIB 复用（160）
│  ├─ overlay.cpp         覆盖层：绘制（脏矩形）、命中、拖拽状态机、工具栏、色板、取色器、放大镜（3,760）
│  ├─ annotate.cpp        标注绘制与撤销重做（519）
│  ├─ snap.cpp            边缘吸附（像素级直线 / 圆角检测）（178）
│  ├─ uia.cpp             UI Automation 元素识别（261）
│  ├─ pin.cpp             贴图窗（367）
│  ├─ export.cpp          合成、PNG（WIC）、剪贴板（216）
│  ├─ settings.cpp        ini 读写、热键解析、命名模板（308）
│  ├─ settingswin.cpp     设置窗口（自绘控件）（789）
│  ├─ util.cpp            日志、内存统计（37）
│  └─ res/                图标、manifest、版本信息
├─ tools/                 图标生成、设置窗预览（开发用）
└─ docs/                  各轮设计与验收报告
```

分层：`capture` 只管像素，`annotate` / `snap` / `uia` 只管算，`overlay` 管交互状态与绘制编排，`export` / `pin` 管输出，`settings*` 管配置；跨模块只经 `app.h` 声明调用。

## 同类工具对比

| 工具 | 价格 | 体积 | 吸附 / 取色 | 标注 | 贴图 | 长截图 | OCR | 录屏 | 上传 / 自动化 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| **本项目** | 开源 MIT | 0.4 MB | 像素吸附 + UIA 元素 / 有 | 9 类，含步骤序号 | 有（20–800%、透明度） | 无 | 无 | 无 | 无 |
| Snipaste | 个人免费；企业 45 元/设备 | 约 4 MB | 元素识别 / 有 | 基础 + 高级 | 有（旋转 / 翻转 / 穿透） | 无 | 无 | 无 | 无 |
| PixPin | 基础免费；Pro 29 美元/年 | 约 66 MB | 元素识别 / 有 | 13 种 | 有（文字 / 颜色 / 文件也能贴） | 有 | 有（本地） | MP4 / GIF / WebP | 无 |
| ShareX | 开源免费 | 约 10 MB | 窗口 / 区域 / 有 | 18 种 + 大量特效 | 有 | 有 | 有 | 有 | 80+ 上传目标 + 工作流 |
| FastStone Capture | 29.95 美元买断 | < 10 MB | 窗口 / 对象 / 有 | 完整 | 有 | 有（强） | 有 | MP4 / WMV | FTP / Office 输出 |
| Windows 自带截图工具 | 免费 | 系统内置 | 窗口 / 无 | 基础 | 无 | 无 | 无 | 有 | 无 |

数据来源与逐项评测见 [`docs/S16-竞品对比与评测.md`](docs/S16-竞品对比与评测.md)，价格与版本以各家官网为准。

## 已知限制

- 仅 Windows 10/11 x64
- 圆角**弧段**不参与边缘吸附（只吸直边与能识别出的直线段）
- 无长截图、OCR、录屏、云上传
- 多显示器拼接、贴图缩放透明度、另存为对话框、UIA 滚轮换层这四项在 S15 未做系统回归
- 单实例运行；热键被占用时不会自动换键

## 文档索引

- [`docs/01-功能评审与UI设计方案-v0.1.md`](docs/01-功能评审与UI设计方案-v0.1.md) — 设计总纲、功能分级、UI 规范、技术选型
- `docs/S0-技术验证报告.md` — 空壳实测
- `docs/S1-核心截图报告.md` — 选区与标注
- `docs/S2-贴图与窗口识别报告.md` — 贴图、悬停识别、色板
- `docs/S3-设置与窗口复用报告.md` — 配置、窗口复用、贴图增强
- `docs/S4-打包发布报告.md` — 图标、版本信息、manifest、自启
- `docs/S5-设置窗口报告.md` — 设置窗口实现、录制与校验、内存观察
- `docs/S6-体验优化报告.md` — 闪屏、图标与提示、放大镜、保存框、文字框与字号
- `docs/S7-体验优化报告.md` — 双缓冲消闪、放大镜常显、选区整体移动、Ctrl 拖图层、Shift 约束、取色器、面板折叠、文字底色 / 字体 / 字号、5 档线宽
- `docs/S8-体验优化报告.md` — 面板二次点击收起、字号单组箭头、字体下拉、彩虹环自定义色、全控件悬停提示、工具激活时边缘缩放、小框命中
- `docs/S9-体验优化报告.md` — 马赛克四风格、默认 3 px、子窗口吸附、紧凑深色 UI
- `docs/S10-体验优化报告.md` — UIA 元素级吸附、浅色提示气泡、箭头 4 风格、抗锯齿、黑字修复、扁平图标
- `docs/S11-体验优化报告.md` — 工具栏重排、深色浅色主题、工具栏常显、文字图层再编辑、闪烁消除
- `docs/S12-体验优化报告.md` — 马赛克三风格重做、步骤序号工具
- `docs/S13-体验优化报告.md` — 工具栏跟随选区、圆角真透明、像素级边缘吸附、默认快捷键改 F2
- `docs/S14-体验优化报告.md` — 5 个图标重画、字号框自绘、序号居中与大红色、分组竖线、右键重选
- `docs/S15-性能与精简报告.md` — 脏矩形绘制、抓屏 DIB 复用、马赛克缓存、编译选项与 `/W4` 清零
- [`docs/S16-竞品对比与评测.md`](docs/S16-竞品对比与评测.md) — 与 Snipaste / PixPin / ShareX / FastStone / 系统截图的横评与差距分析

## 许可

MIT