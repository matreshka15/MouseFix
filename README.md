<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="assets/logo-lockup-dark.png">
    <img src="assets/logo-lockup-light.png" alt="MouseFix" width="360">
  </picture>
</p>

<p align="center">
  Your mouse isn't broken. The switch is.
</p>

<p align="center">
  <a href="https://apps.microsoft.com/detail/9PD5WFXK17TT?cid=readme-en">
    <picture>
      <source media="(prefers-color-scheme: dark)" srcset="assets/store-badge-en-light.svg">
      <img src="assets/store-badge-en-dark.svg" alt="Get MouseFix from Microsoft Store" height="56">
    </picture>
  </a>
</p>

<p align="center"><strong>English</strong> · <a href="README.zh-CN.md">简体中文</a> · <a href="README.es.md">Español</a> · <a href="README.ru.md">Русский</a></p>

<img src="assets/readme-hero-en.jpg" alt="MouseFix: one click stays one click." width="100%">

## Signs of a worn mouse

- Click a file name once, and it jumps into rename mode.

- Scroll down, and the page springs back up.

- Drag a file or select some text, and halfway through, the button lets go.

These usually come down to one cause. After a few years, the contacts in a switch or wheel encoder oxidize, and a single press starts producing several rapid contact bounces. Windows reads each one as a separate click.

A new mouse fixes it for good, but it costs money. If yours is otherwise fine, MouseFix keeps it working: nothing to disassemble, nothing to solder.

## How it works

MouseFix intercepts mouse input before Windows sees it. The extra chatter gets dropped; real clicks go through untouched.

There's nothing to set up after install. It sits in the system tray and stays out of your way.

Everyday clicks feel instant.

Drag/long-press protection is the one exception. When a press is held for more than 200 ms, or when you release a drag, it can take 150–165 ms to register, and that delay is how MouseFix tells a drag or a long press from a bounce. It's on for the left button by default.

## Install

Requires Windows 10 version 1809 (build 17763) or later, 64-bit (x64 or ARM64).

| | [Microsoft Store](https://apps.microsoft.com/detail/9PD5WFXK17TT?cid=readme-en) | Build from source |
| :--- | :--- | :--- |
| Price | $2.99, trial available | Free |
| Signing | Microsoft-signed, so SmartScreen stays quiet | Unsigned; SmartScreen may warn |
| Install / remove | Handled by Windows | Drop it in a folder, delete it when you're done |
| Updates | Automatic | Rebuild for each release |
| Startup | On by default; turn it off in `Settings > Apps > Startup` | Not registered; run `add_to_startup.ps1` once |
| Best for | Installing once and forgetting about it | Reading the code, running your own build |

Both columns come from the same codebase, and the Store build is compiled from this repository. Currently 1.0.15; see [CHANGELOG.md](CHANGELOG.md) for older changes.

<details>
<summary>Build from source</summary>

1. Open `MouseFix/MouseFix.sln` in Visual Studio 2022.
2. Build `Release` for `x64` or `ARM64`. MouseFix is 64-bit only, so there is no x86 release; run `build_release.bat` with no arguments to build both architectures.
3. Put `add_to_startup.ps1` next to the exe and run it once:
   `powershell -ExecutionPolicy Bypass -File .\add_to_startup.ps1 -Path .\MouseFix-x64.exe`
   Undo it with `.\add_to_startup.ps1 -Remove`; the default is a Startup folder shortcut, and `-Method Registry` writes the current user's Run entry.

Settings live in `HKCU\Software\MouseFix`.

</details>

There's also a legacy build: v1.0.4 on the [Releases](https://github.com/matreshka15/MouseFix/releases/tag/v1.0.4) page ([x64](https://github.com/matreshka15/MouseFix/releases/download/v1.0.4/MouseFix-x64.exe), [x86](https://github.com/matreshka15/MouseFix/releases/download/v1.0.4/MouseFix-x86.exe)), standalone exes you download and run.

## Start with a preset

| Preset | Buttons | Wheel |
| :--- | ---: | ---: |
| Default | 50 ms | 30 ms |
| Office | 60 ms | 35 ms |
| Strict | 40 ms | 20 ms |

Every mouse ages differently, so left, right, middle, X1, X2, and the wheel each get their own threshold, adjustable from 1–200 ms.

Since 1.0.9, drag/long-press protection (Smart Drag) can be switched on or off per button. By default it's on for the left button only. If a gesture tool starts a program when a button is released, turn drag/long-press protection off for that button; the delayed release can keep the launched window from taking the foreground.

When the foreground app runs as administrator, MouseFix lets the drag/long-press release through. Windows does not allow a normal-integrity process to inject input into a higher-integrity window, and holding that release would leave the button stuck. Click and wheel filtering still work.

<img src="assets/presets.jpg" alt="MouseFix threshold presets" width="100%">

Start with one of the three presets. If the double-clicks stop, you're done. Raise the value and filtering gets stricter, though a deliberate fast double-click may get swallowed. Lower it and clicks stay snappy, but some chatter slips through. Fine-tune from there if you need to.

## Troubleshooting

**How do I quit MouseFix?** Right-click the tray icon and choose Exit. The process exits within a second, even if a Store license query never returns.

**What happens when the trial ends?** Filtering pauses, and the tray menu and tooltip say so. Buy the full version in the Microsoft Store, then restart MouseFix to resume filtering.

**One button still misbehaves, or I want to test without MouseFix.** Open the tray menu and choose "Disable all" to stop filtering, or turn drag/long-press protection off per button in the same menu. Both are remembered.

**The double-clicks came back.** Security software can block the low-level mouse hook. Check whether MouseFix was quarantined or silently blocked, allow it, and start it again; MouseFix does not fight for the hook.

**The foreground window runs as administrator.** A normal-integrity process cannot inject input into a higher-integrity window, so MouseFix passes the drag/long-press release through there. Click and wheel filtering still work.

**Where are the logs?** Release builds contain no logging code. Debug builds report through the debugger output; read it with DebugView or Visual Studio.

**How do I update or uninstall?** The Store version updates through the Store: Settings > Apps > Installed apps > MouseFix > Uninstall. The portable build is updated by replacing the exe; to uninstall, delete the exe, delete `HKCU\Software\MouseFix`, and run `add_to_startup.ps1 -Remove`.

## Supporting MouseFix

If MouseFix got you a few more years out of your mouse, a copy from the Store is the simplest way to say thanks ❤️

The source stays open regardless, and you're welcome to build it yourself.

## Languages

The interface is English and Simplified Chinese, following the Windows display language. Any other display language — including Traditional Chinese — falls back to English.

## Privacy

MouseFix collects no telemetry and stores no mouse events. Settings and the cumulative blocked count are stored locally on your PC. This-session statistics live in memory and are cleared when MouseFix exits. The tray menu opens the statistics window, which shows Blocked this session and Cumulative blocked; **Reset session stats** clears only this session and keeps the cumulative total. Since 1.0.15 the cumulative count also includes drag/long-press protection, so it can grow faster after an upgrade than it did before.

The app reads the Windows Store license once when it starts; there are no runtime re-checks. Buying in the Store does not take effect while MouseFix is running, so restart it to resume filtering. That system API may use the network, but it does not carry mouse data. A browser or mail app opens only when you choose a Store or email link. In the About window, **Buy in store** appears only while the license is trial or expired.

Release builds contain no logging code.

## License

MIT License. Originally by [marvinlehmann](https://github.com/marvinlehmann); now maintained by Hank Li ([matreshka15](https://github.com/matreshka15)).

If something misbehaves, email [matreshka999@icloud.com](mailto:matreshka999@icloud.com). The About window's **Email feedback** button opens a mail compose page addressed to the same inbox. Include the mouse model, Windows version and threshold you used so it's reproducible.

The [GitHub repository](https://github.com/matreshka15/MouseFix) and [Releases](https://github.com/matreshka15/MouseFix/releases) stay up for source and older builds.
