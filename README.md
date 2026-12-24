# Blood Bar

A flat taskbar for the top of the primary screen, written in Blood, where each app is a small creature. It runs beside the Windows taskbar and doesn't replace or modify it.

| Do this | To |
| --- | --- |
| Click an app | Open it, switch to it, or minimize it. With several windows, it shows them all. |
| Hover | See live previews. Click one to switch, or its x to close it. |
| Middle-click or Shift+click | Open a new window. Middle-click a preview to close that window. |
| Right-click an app | Pin, unpin, close, run as administrator |
| Drag an app | Reorder it |
| Scroll or middle-click the status area | Change the volume, or mute |
| Click the status area or clock | Open quick settings or notifications |
| Click or right-click a tray icon | Use it as you would on the Windows taskbar |
| Click the arrow beside the tray icons | Hide or show them. Right-click it for Windows' own hidden icons. |
| Right-click an empty part | Bar menu: preferences, custom icons, quit |

Creatures sleep until you use them. The one in use is crimson, blinks and watches the pointer. Others wake when you point at them or when they want attention, and closed apps are dimmed. With animation effects off in Windows, they still sleep and wake but don't move.

A crimson mark is the active app. A dark red button wants attention. A button that fills from the left shows progress, in crimson if it failed. Badges sit on the icon's corner, even if they're turned off in Windows. The bar hides while a fullscreen app is in front.

## Preferences

Right-click an empty part of the bar and choose **Preferences**. Drag anywhere on a slider, or scroll over it. **Size** scales the whole bar together: its height, icons, text, tray icons and badges. **Spacing** is the room between icons. The bar changes as you drag, and other windows move to fit when you let go. The proportions are in `prefs.blood`, where 100% is a bar 38 points high with 30 point icons and 13 point text. The switches cover creatures, their colors and movement, the window title, tray icons and starting at login.

Everything except starting at login is saved in `%LOCALAPPDATA%\BloodBar\settings.txt`.

## How tray icons and badges work

Apps send these to the first window named like the Windows taskbar. The bar keeps a hidden window with that name in front, reads what arrives and passes everything on, so the Windows taskbar keeps working. When the bar starts and quits, it asks apps to send everything again, as Windows does after Explorer restarts. If the bar is killed, tray icons aren't affected, but some apps may not show progress or badges on the Windows taskbar until they or the bar restart.

Badges that Store apps send through Windows notifications don't reach the bar.

## Creatures and custom icons

A creature stands for what an app does, so every browser looks the same. There are twelve: files, browser, code, terminal, notes, chat, mail, sheet, photos, music, agent and settings. Apps of the same kind share a color. To give another app a creature, add part of its ID or program name to `hints` in `creatures.blood`. Apps without one show their own icon in grey.

To use your own icon for any app, put a PNG named after the app, such as `Google Chrome.png`, in `%LOCALAPPDATA%\BloodBar\icons`, then choose **Reload icons**. It's converted to grey too. Pins are in `%LOCALAPPDATA%\BloodBar\pins.txt`, copied from the Windows taskbar on the first run.

## Build and run

```powershell
.\build.ps1
.\bar.exe
```

This needs Blood 0.0.22 in `%LOCALAPPDATA%\Programs\Blood`, LLVM 23 in `%LOCALAPPDATA%\Programs\LLVM-23`, and Visual Studio's C++ tools with the Windows SDK. Use `.\dev.ps1` for other Blood commands, such as `.\dev.ps1 check`.

| File | Contents |
| --- | --- |
| `main.blood` | State, messages and the app loop |
| `apps.blood` | Grouping, ordering and pins |
| `creatures.blood` | The creatures, which app gets which, and their faces |
| `paint.blood` | Turns SVG paths into pictures |
| `icons.blood` | Greyscale conversion |
| `view.blood` | The bar, previews and menus |
| `prefs.blood` | Preferences: limits, saving and the panel |
| `win.blood` | Win32 calls and window filtering |
| `native.c` | What Blood can't reach yet: right and middle clicks, COM (icons, app IDs, volume) and live previews |
| `tray.c` | Tray icons, badges and progress from other apps |
| `bar_tests.blood` | Tests |
