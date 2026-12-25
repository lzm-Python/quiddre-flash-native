# Quiddre Flash（原生版）

iOS 与 Samsung 设备识器 + 验机工具，Windows 原生实现。控件层是 Win32 + Direct2D 自绘，产物是 **426 KB** 的单文件 exe：不依赖运行时、不依赖任何 DLL、不释放临时目录、冷启动 0.3 秒内出窗口。

## 为什么单开一个原生版

Python + PySide6 那版压到 24.7 MB 已经是 Qt 的下限，而且 PyInstaller 单文件每次启动都要解包到临时目录。原生版把这两件事一起解决：

- 体积 24.7 MB → 426 KB
- 启动从 2–4 秒降到 0.3 秒，无临时目录解包
- 依赖只剩系统自带的 d2d1.dll / dwrite.dll / setupapi.dll / bcrypt.dll
- 静态编译、无壳、无自解压，杀软误报面小

## 技术构成

- 界面：Win32 窗口 + Direct2D 绘制 + DirectWrite 文字。所有控件自绘：圆角卡片、模式 pill、平台徽章、按钮、滚动列表，没有一张位图贴图
- 平台徽章：几何矢量，Apple 是带刘海的圆角机身，Samsung 是带居中打孔的圆角机身，随 DPI 缩放
- 应用图标：唯一的外部资源，编进 PE 资源段（多尺寸 ico）
- 识别：`SetupDiGetClassDevsW(NULL, "USB", NULL, DIGCF_PRESENT | DIGCF_ALLCLASSES)` 遍历 USB 枚举器，读 `SPDRP_DEVICEDESC` / `SPDRP_FRIENDLYNAME` / `SPDRP_LOCATION_INFORMATION`，从实例 ID 解 VID / PID / 序列号，`&MI_xx` 子接口归并回父设备
- 模式判定：先用内置 PID 表，未命中退回描述关键字（DFU / Recovery / Download / MTP）
- 轮询：`SetTimer` 1.5 秒一次，生成设备签名，变了才重绘
- CRT：静态链接 `/MT`，加 `/GL /LTCG /OPT:REF /OPT:ICF`

## 1.6 新增

### 台账汇总页

顶部点 `汇总`，右侧面板换成一张按供应商的账：

- 每个供应商一行：台数、其中几台重号、均价、最近一次到货日期
- 没填供应商的单独归成「（未填供应商）」，不丢掉，方便回头补
- 底部一行合计：总台数、已记价台数、总成本
- 按台数降序排，货进得多的排前面；再点一次按钮回到设备明细
- 数据全来自 `ledger.csv` 与 `history.csv`，不联网、不新增文件

## 1.5 新增

### 收机台账

选中一台设备，点顶部 `标记`，会弹出一个小窗填三项：供应商、收机价、备注。都按序列号存进 `%LOCALAPPDATA%\QuiddreFlash\ledger.csv`，跟机器绑定，不跟这次插拔绑定。

- 详情面板「台账」行显示 `华强北A档·老陈 · ¥1700`，没记就显示「未标记」
- 导出表和批量验机的档案里都多了「供应商」「收机价」两列，月底按供应商排序就能看哪家给的货重号最多
- 输入窗用的是系统原生编辑框，中文输入法、粘贴、全选都按系统习惯走，不用自绘
- 同一台机器再标记一次是覆盖，不追加行

## 1.4 新增

### 本地验机档案

每次 `批量验机` 跑完，结果追加进 `%LOCALAPPDATA%\QuiddreFlash\history.csv`，不联网、不传云端，只在你这台机器上。

- 详情面板多一行「历史」：首次见到的机器写「首次出现」，见过的写「档案 N 次 · 最近 日期」
- 顶部新增 `档案` 按钮，直接打开这份 CSV（第一次点会先建表头）
- 为什么要跨会话留档：同一串序列号今天是这台、下周出现在另一台，这才是克隆板/翻新机反复流入的证据。只看当前插着的几台，永远只能发现"同时插着的两台重号"

档案列：时间, 平台, 型号, 序列号, 固件, 电量, 激活状态, 重复, 供应商, 收机价, 来源。同一台机器测两次就是两行，方便按时间回看。

## 1.3 新增

### 重复清单直接进表

导出 CSV 多一列「重复」：同序列号的行写成 `重复 x2`，其余写 `-`。批量验机跑完直接导出，拿去和供应商对账、或者贴给同行看货，不用再手工筛。

### 固件包机型匹配

选完包不再是"认得出是什么包"就完了，还要回答"这个包能不能刷当前这台"。

- 从包内条目名提取机型：`AP_SM-S928B_....tar.md5` → `SM-S928B`，`iPhone15,4_18.2_Restore.ipsw` → `iPhone15,4`
- 和当前选中设备的型号比对（优先用验机读到的 ProductType / 型号，读不到退回 USB 描述里的型号）
- 三种结论分开显示：绿色「型号匹配 SM-S928B」、黄色「型号不符，包是 SM-G991B」、灰色「设备型号未知 / 包里没有型号信息」
- 配套把详情面板行距收了一档，固件条不再压住最后两行

## 1.2 新增

### 批量验机

一次读完插着的所有设备，不是选中一台读一台。

- `批量验机` 逐台读，状态栏显示进度（正在读取 3/8 · Galaxy S24 Ultra）
- 读完结果留在缓存里，切换选中不再重复读；`导出表` 直接用缓存，不会二次打机
- 卡片扩到 96 高，一屏就能横向比：名称、型号 · 固件、序列号、电量、激活状态，不用点开详情
- 序列号查重：两台机器的序列号一致时，两张卡片都挂红色“序列号重复”，状态栏汇总“N 组序列号重复”
- 设备身份改成按 USB 实例路径判定，不再用序列号。翻新机、克隆板会出现两条同序列号的记录，以前会被合并成一台，查重永远查不出东西

## 1.1 新增能力

### 验机

选中一台设备即读一次信息，字段缺失就显示 `—`，不猜、不填假值。

- Apple：本地 usbmuxd（TCP 27015）→ lockdown 62078 → `GetValue` 读 ProductType / ProductVersion / SerialNumber / ActivationState。未配对时读取会被拒，界面直接写"需先在手机上点「信任」"，不做任何绕过
- Samsung：Windows Portable Devices（MTP，系统自带驱动）读型号、厂商、固件版本、序列号、电量百分比
- 导出：`导出表` 写 CSV（UTF-8 BOM，Excel 直接打开），一台一行，含平台 / 名称 / 模式 / 型号 / 序列号 / 固件 / 电量 / 激活状态 / 重复 / 供应商 / 收机价 / VID / PID / 数据来源

### 固件包预检

`固件包` 按钮选一个 `.tar.md5` / `.tar` / `.ipsw` / `.zip`，先在本地过一遍再谈刷：

- 认包类型：Samsung 官方包 / Apple IPSW
- 列内部条目，判断 AP / BL / CP / CSC 结构是否齐全，或 IPSW 是否含 BuildManifest
- 算 SHA256 与 MD5（CNG，与 `Get-FileHash` 逐位对齐验证过）
- 结论写在详情面板底部条与状态栏

## 边界（明确未做）

1.1 只有"读"和"校验"，**没有写入**。DFU / Download 下的闪存写入（Apple `idevicerestore` 流程、Samsung Odin 协议）尚未实现，按钮也不存在，不会让人误以为能刷。

同一套红线继续生效，永久不做：改 IMEI、绕过激活锁、注入未签名固件、任何"一键秒解"。

## 功能

- 实时监听插拔与模式切换，列表自动刷新
- Apple：正常模式、恢复模式、DFU 模式
- Samsung：正常模式、Download（Odin）模式、Recovery 模式
- 每台设备卡片：机型名、型号 · 固件、序列号、电量、激活状态、模式 pill
- 批量验机一次读完所有设备，序列号重复自动标红
- 详情面板：基本信息、连接信息、验机信息、当前可执行操作
- 空态引导、状态栏原因提示、重新扫描、导出表、批量验机、固件包预检、滚轮滚动、高 DPI 适配、深色标题栏

## 构建

需要 Visual Studio 2022 Build Tools，勾选 MSVC v143 x64 生成工具与 Windows 11 SDK（`d2d1.lib`、`dwrite.lib` 来自 SDK）。

```powershell
pwsh -File build.ps1
```

脚本默认在 `D:\VSBuildTools\VC\Auxiliary\Build\vcvars64.bat` 找编译环境，换机器改 `$VcVars` 即可。产物 `dist\QuiddreFlash.exe`。

仓库只收源码，不收二进制。`res/app.ico` 缺失时，`build.ps1` 会调 `tools/make_icon.py`（Pillow，按 `src/ui.cpp` 里同一套几何重绘 Q 环与折线尾），生成多尺寸 ico 后再编译。

## 目录

```
src/
  main.cpp      入口、窗口过程、定时器、DPI
  ui.cpp        全部绘制与命中测试（Direct2D / DirectWrite）
  ui.h          绘制层对外接口
  device.cpp    SetupAPI 枚举、VID/PID 分类、模式判定
  device.h      设备数据结构
  inspect.cpp   usbmuxd / lockdown 与 MTP 读取、CSV 导出
  inspect.h     验机层接口
  firmware.cpp  固件包识别、条目解析、SHA256 / MD5
  firmware.h    固件预检接口
  theme.h       配色与尺寸（DIP）
res/
  app.rc        图标资源
  app.ico       多尺寸图标（本地生成，不入库）
tools/
  make_icon.py  按 UI 同源几何重绘图标
build.ps1       编译脚本（静态链接、LTCG、大小优化）
```

## 与 Python 版的关系

两版并存、互不覆盖：Python 版在 `QuiddreFlash` 目录（24.7 MB），原生版在 `QuiddreFlashCpp` 目录（426 KB）。原生版是主推版本，Python 版留作参照与功能试验田。

## 已知限制

- 未做代码签名，首次运行有 SmartScreen 提示
- 点「档案」会调用系统默认程序打开 CSV；这台机器若没设默认程序，会先弹一次「如何打开」，勾选「始终」后不再出现
- 只覆盖 USB 有线连接
- 低层模式（DFU / Recovery / Download）下读不到设备信息，属正常现象
- MTP 属性取决于固件是否开放，缺字段不报错，显示 `—`
