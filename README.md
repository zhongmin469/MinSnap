# Screenshotool

轻量级 Windows 截图工具：单文件 exe（约 334 KB）、托盘常驻（空闲约 10.6 MB）、F1 到画面 45–85 ms。

## 功能

- **F1 截图**：全屏冻结、拖拽选区、悬停识别窗口边界、放大镜取色（80 px，逐像素网格 + 中心红格）、尺寸标签
- **标注**：矩形、椭圆、箭头、画笔、文字、马赛克、序号；6 色 + 3 档线宽；撤销/重做；13 个按钮悬停出名称与快捷键
- **文字**：点 `T` 后在选区内拖出文本框，框内多行输入（Enter 换行、Ctrl+Enter 提交、点框外提交），4 档字号（16/22/30/40）可在输入过程中随时切换
- **输出**：Enter 按配置执行（复制 / 存盘 / 贴图 / 无动作）；Ctrl+C 复制、Ctrl+S 另存为（对话框开在设置里的保存目录，文件名走命名模板）
- **贴图**：常驻悬浮窗，拖动、滚轮缩放 20%–800%、右键调透明度；F3 把剪贴板图片贴到屏幕
- **设置窗口**：热键录制、截图后动作、保存目录与命名模板、贴图默认透明度与置顶、开机自启

## 快捷

| 键 | 作用 |
| --- | --- |
| F1 | 截图（可在设置里改） |
| F3 | 把剪贴板图片贴到屏幕（可在设置里改） |
| Enter | 按 `after_action` 执行 |
| Ctrl+C / Ctrl+S | 复制 / 另存为 |
| Ctrl+Z / Ctrl+Y | 撤销 / 重做 |
| Esc | 先退出当前工具，再退出截图 |
| 方向键 / Shift+方向键 | 微调选区 1px / 10px |
| Ctrl+Enter | 结束文字输入（Enter 是换行） |

## 构建

需要 VS2022 Build Tools（MSVC v143）与 Windows SDK（`rc.exe`）。

```bat
build.cmd           :: 只编译
build.cmd run       :: 编译并后台运行
build.cmd selftest  :: 编译并自检（抓屏 -> 剪贴板 -> 退出）
```

产物：`build\Screenshotool.exe`（静态链接，无 VC 运行时依赖）。

## 配置

托盘右键 →「设置…」可视化修改，保存后立即生效（热键会重新注册，不用重启）。
也可以直接改 `Screenshotool.ini`（与 exe 同目录，UTF-8 带 BOM），改完需重启。

```ini
[general]
save_dir=                       ; 空 = 系统图片库\Screenshotool
name_template=Shot_{yyyy}{MM}{dd}_{HH}{mm}{ss}
after_action=copy               ; copy | save | pin | none
pin_alpha=230                   ; 25-255
hotkey_shot=F1                  ; 留空 = 不注册
hotkey_pin=F3
pin_topmost=1                   ; 贴图是否置顶
```

## 命令行

```bat
Screenshotool.exe --settings        :: 直接打开设置窗口
Screenshotool.exe --selftest        :: 抓全屏存 selftest.png 后退出
Screenshotool.exe --autostart-on    :: 写入 HKCU Run 键（静默，不驻留）
Screenshotool.exe --autostart-off   :: 移除自启项
```

## 文档

- `docs/01-功能评审与UI设计方案-v0.1.md` — 设计总纲、功能分级、UI 规范、技术选型
- `docs/S0-技术验证报告.md` — 空壳实测
- `docs/S1-核心截图报告.md` — 选区与标注
- `docs/S2-贴图与窗口识别报告.md` — 贴图、悬停识别、色板
- `docs/S3-设置与窗口复用报告.md` — 配置、窗口复用、贴图增强
- `docs/S4-打包发布报告.md` — 图标、版本信息、manifest、自启、纳管
- `docs/S5-设置窗口报告.md` — 设置窗口实现、录制与校验、内存观察
- `docs/S6-体验优化报告.md` — 闪屏、图标与提示、放大镜、保存框、文字框与字号

## 许可

MIT
