<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="assets/logo-lockup-dark.png">
    <img src="assets/logo-lockup-light.png" alt="MouseFix" width="360">
  </picture>
</p>

<p align="center">
  别急着换鼠标。它只是微动老了。
</p>

<p align="center">
  <a href="https://apps.microsoft.com/detail/9PD5WFXK17TT?cid=readme-zh">
    <picture>
      <source media="(prefers-color-scheme: dark)" srcset="assets/store-badge-zh-light.svg">
      <img src="assets/store-badge-zh-dark.svg" alt="从微软商店获取 MouseFix" height="56">
    </picture>
  </a>
</p>

<p align="center"><a href="README.md">English</a> · <strong>简体中文</strong> · <a href="README.es.md">Español</a> · <a href="README.ru.md">Русский</a></p>

<img src="assets/readme-hero-zh.jpg" alt="MouseFix：点一下，还是一下。" width="100%">

## 鼠标老化的样子

- 点一下文件名，它跳进了重命名。

- 页面向下滚，它自己往回蹦一截。

- 拖文件、框选文字，拖到一半，键自己松了。

这些现象大多来自同一个原因：微动开关与滚轮编码器长期使用后，触点氧化，单次按压会产生多次通断信号，Windows 会把这些信号全部识别为独立点击。

更换新鼠标可以彻底解决，但成本较高。如果鼠标本体仍然可用，MouseFix 可以在不拆壳、不动烙铁的前提下继续使用。

## 工作原理

MouseFix 在 Windows 接收鼠标消息之前进行拦截：多余的抖动信号被过滤，正常点击原样放行。

安装后无需配置，程序驻留系统托盘静默运行。

日常使用无感知延迟。

拖拽/长按保护是唯一的例外：长按超过 200 毫秒，或按住拖动后松开，操作会延迟 150–165 毫秒才生效，用于区分拖拽/长按与抖动。该功能默认仅对左键开启。

## 安装

系统要求：Windows 10 版本 1809（build 17763）及以上，64 位系统（x64 或 ARM64）。

| | [微软商店](https://apps.microsoft.com/detail/9PD5WFXK17TT?cid=readme-zh) | 自己编译 |
| :--- | :--- | :--- |
| 多少钱 | $2.99，可试用 | 免费 |
| 签名 | 微软签过名，SmartScreen 不拦 | 没有签名，可能提示未知发布者 |
| 装和卸 | 交给 Windows | 自己找个目录放，不想要了自己删 |
| 更新 | 自动 | 每个新版自己重编 |
| 开机自启 | 默认开，能在「设置 > 应用 > 启动」里关 | 不自动注册，跑一次 `add_to_startup.ps1` |
| 适合谁 | 装完就忘，不想管版本 | 想看代码、自己定版本 |

两列对应同一份源码，商店版即由本仓库编译而成。当前版本 1.0.15，更早的改动记录在 [CHANGELOG.md](CHANGELOG.md)。

<details>
<summary>从源码编译</summary>

1. 用 Visual Studio 2022 打开 `MouseFix/MouseFix.sln`。
2. 选 `Release`，编 `x64` 或 `ARM64`。MouseFix 只有 64 位，不再提供 x86 版本；也可以跑不带参数的 `build_release.bat`，一次编出两个架构。
3. 把 `add_to_startup.ps1` 放到 exe 同目录，运行一次：
   `powershell -ExecutionPolicy Bypass -File .\add_to_startup.ps1 -Path .\MouseFix-x64.exe`
   想取消时运行 `.\add_to_startup.ps1 -Remove`；默认用 Startup 文件夹，也可以用 `-Method Registry` 写当前用户的 Run 项。

设置存在 `HKCU\Software\MouseFix`。

</details>

也可以用 legacy 版本：[Releases](https://github.com/matreshka15/MouseFix/releases/tag/v1.0.4) 里的 v1.0.4（[x64](https://github.com/matreshka15/MouseFix/releases/download/v1.0.4/MouseFix-x64.exe)、[x86](https://github.com/matreshka15/MouseFix/releases/download/v1.0.4/MouseFix-x86.exe)），独立 exe，下载下来双击就能跑。

## 从预设开始

| 预设 | 按键阈值 | 滚轮阈值 |
| :--- | ---: | ---: |
| 默认 | 50 毫秒 | 30 毫秒 |
| 办公 | 60 毫秒 | 35 毫秒 |
| 严格 | 40 毫秒 | 20 毫秒 |

不同鼠标的抖动特性存在差异。左键、右键、中键、两个侧键及滚轮，共六个输入通道，均可独立设置阈值，调节范围为 1–200 毫秒。

拖拽/长按保护（Smart Drag）从 1.0.9 起支持按按键开关，默认只开左键。如果手势软件在松开按键时启动程序，请关闭该按键的拖拽/长按保护；延迟发出的松开可能让新窗口无法拿到前台。

前台是管理员权限窗口时，MouseFix 会直接放行拖拽/长按松开。Windows 不允许普通权限进程往更高权限窗口补发输入，硬压住松开会让窗口以为按键一直按着。点击和滚轮过滤仍然工作。

<img src="assets/presets.jpg" alt="MouseFix 阈值预设" width="100%">

上手不需要理解参数：从三组预设里选一个，窗口关掉就生效。数值调大，过滤更彻底，快速连点可能被一并拦截；调小则更跟手，但会漏过少量抖动。不满意再在预设基础上微调一两个档位即可。

## 常见问题

**怎么退出 MouseFix？** 右键托盘图标，选「退出」。进程会在一秒内结束，即使商店许可证查询一直不返回也不会卡住。

**试用到期后会怎样？** 过滤会暂停，托盘菜单和提示会写明这一点。在 Microsoft Store 购买完整版后，重启 MouseFix 即可恢复过滤。

**某个按键还是不对，或者想先停掉过滤。** 打开托盘菜单点「全部停用」即可停止过滤，也可以在同一菜单里按按键关掉拖拽/长按保护。两者都会被记住。

**双击问题又回来了。** 安全软件可能拦住了低级鼠标钩子。先确认 MouseFix 是否被隔离或静默拦截，放行后重新启动；MouseFix 不会和它抢钩子。

**前台是管理员窗口。** 普通权限进程无法往更高权限窗口注入输入，所以 MouseFix 在这种窗口上直接放行拖拽/长按松开。点击和滚轮过滤仍然工作。

**日志在哪？** Release 版本完全没有日志代码。Debug 版本通过调试器输出，用 DebugView 或 Visual Studio 查看。

**怎么更新和卸载？** 商店版从商店更新：设置 > 应用 > 已安装的应用 > MouseFix > 卸载。便携版换掉 exe 就是更新；卸载时删掉 exe，删除 `HKCU\Software\MouseFix`，再运行一次 `add_to_startup.ps1 -Remove`。

## 支持 MouseFix

要是它帮你把手上这只多用几年，可以在商店买一份支持我 ❤️。不买也完全没关系，源码一直公开，想自己编一份随时都行。

## 支持语言

界面提供 English 与简体中文，跟随 Windows 显示语言。其他显示语言（包括繁体中文）一律回退到 English。

## 隐私

MouseFix 不收集遥测，也不保存鼠标事件。设置与累计拦截次数保存在本机；本次运行的统计只存在内存里，退出 MouseFix 即清零。托盘菜单可打开统计窗口，同时显示本次运行被拦截的事件与累计拦截；「重置本次统计」只清本次，保留累计。从 1.0.15 起，累计拦截次数也包含拖拽/长按保护，因此升级后可能比之前增长得更快。

MouseFix 只在启动时读一次 Windows 商店许可证，运行期间不再复查。在商店购买后，需要重启 MouseFix 才会恢复过滤。这个系统接口可能联网，但不会带走鼠标数据。只有你主动打开商店或邮件链接时，程序才会启动对应应用。关于窗口的「前往购买」按钮只在试用中或试用过期时出现。

Release 版本不包含日志代码。

## 许可

MIT License。原作者是 [marvinlehmann](https://github.com/marvinlehmann)，现在由 Hank Li（[matreshka15](https://github.com/matreshka15)）维护。

遇到问题，发邮件到 [matreshka999@icloud.com](mailto:matreshka999@icloud.com)。关于窗口的「邮件反馈」按钮会打开邮件写信页，收件人就是这个地址。附上鼠标型号、Windows 版本和当时用的阈值，方便复现。

也可以在 [GitHub 仓库](https://github.com/matreshka15/MouseFix) 里看源码，旧版本仍保留在 [Releases](https://github.com/matreshka15/MouseFix/releases)。
