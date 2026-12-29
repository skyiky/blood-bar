# Blood Bar

A flat Windows taskbar for any edge of the screen, written in [Blood](https://github.com/anomalyco/blood), where each app is a small creature. The lamp in the middle opens apps and asks [OpenCode](https://opencode.ai). The Windows taskbar is hidden while the bar runs.

<img src="docs/bar.png" width="700" alt="The left end of the bar: sixteen creatures in a row. Those of open apps are awake, the one in use is crimson, and those of closed apps sleep and are dark grey">

There's no download, so you [build it yourself](#build-and-run). It's a personal project, only tried on Windows 11.

| Do this | To |
| --- | --- |
| Click an app | Open it, switch to it, or minimize it. With several windows, it shows them all. |
| Hover | See live previews. Click one to switch, or its x to close it. |
| Middle-click or Shift+click | Open a new window. Middle-click a preview to close that window. |
| Right-click an app | Pin, unpin, close, run as administrator, and what the app itself offers |
| Drag an app | Reorder it. The others make room, and the order changes when you let go |
| Click the three dots after the apps | List the apps that don't fit. They take the same clicks as on the bar. |
| Click the lamp or press the Windows key | Open an app, or ask OpenCode something |
| Press Win+1 to Win+9, or Win+0 for the tenth | Open an app, switch to it, or minimize it |
| Click Wi-Fi, volume or battery | Open quick settings |
| Click the clock | Open the calendar and your notifications |
| Right-click Wi-Fi, volume, battery or the clock | Open its settings |
| Scroll or middle-click Wi-Fi, volume or battery | Change the volume, or mute |
| Click the arrow | List the tray icons. Click or right-click one as you would on the Windows taskbar. The list stays open next to a menu, and closes with it. |
| Click an empty part | Spatter some blood |
| Right-click an empty part | Bar menu: preferences, custom icons, quit |

Creatures sleep while their app is closed, and are dark grey. They're awake while it has a window, even a minimized one. The one in use is crimson, blinks and watches the pointer. Others only watch it when you point at them or when they want attention. With animation effects off in Windows, they still sleep and wake but don't move.

A crimson mark is the active app. A dark red button wants attention. A button that fills from the left shows progress, in crimson if it failed. Badges sit on the icon's corner, even if they're turned off in Windows. The bar hides while a fullscreen app covers its screen.

The window title is off at first. Turned on in the preferences, it's next to the apps: what the window in use shows, such as a page or a file, and then where it belongs. The app's name is left out, as its creature already tells. A crimson dot means unsaved changes.

The bar is one piece of dark glass that gets lighter towards the windows and ends in a lit rim. A small gap with a soft shadow separates it from them. Its ends lean in from the corners of the screen to the rounded corners of the rim. While a window is maximized they close: they straighten until the bar fills the corners, and the gap turns into a thin black line, so the desktop doesn't show through. Afterwards both go back. Blood that lands there shines through in red until it dries.

## An app's menu

<img src="docs/menu.png" width="264" alt="A mail app's menu, with New Message, New Event and Open Calendar below the bar's own entries">

Below what the bar can do, an app's menu has its jump list: shortcuts such as **New Message** in Outlook, and the files and folders you pinned or opened last. Over a bar at the bottom it's above. Long lists are cut to eight entries for each group, or fewer on a low screen. The bar only shows them. Pinning a file or removing one still needs the Windows taskbar.

The list is read while you point at an app. If Windows takes longer than a quarter of a second after the click, the menu opens without it, so nothing moves under the pointer. Windows has no documented way to read another app's list, so an update could make these entries disappear. The rest of the menu would still work.

## More apps than fit

When the apps need more space, the lamp first shrinks to a button. After that, the last apps move behind three dots at the end of the row. The dots have the marks of the apps behind them: crimson for the one in use, dark red when one wants attention, and a light dot when one has a badge. Apps never change places by themselves, so each stays where you put it. To bring one out, right-click it in the list and choose **Move to the bar**, which swaps the last app on the bar for it. To put one away, drag it onto the dots. Every screen works this out for itself.

## The edge of the screen

The bar is at the top at first. **Position** in Preferences moves it to the bottom, the left or the right, on every screen. Everything turns with it: the rim faces the windows, and menus and panels open next to the bar.

At the bottom, the launcher opens above the bar and grows upwards. Its text field stays next to the lamp, with the best match right above it, so the up arrow goes through the list and opens recent sessions.

The left and right bar run down the screen and are as wide as the top one is high. That's too narrow for some things:

- The window title isn't shown.
- The clock has the time above the month and day, without the year.
- The volume's percentage takes the place of its symbol while you change it.
- A new notification doesn't write on the lamp. The lamp lights up and a card opens next to it.
- Blood runs down the bar and off its end.

If the Windows taskbar doesn't hide automatically, Windows keeps its space free even while the bar hides it. The bar then sits above that space at the bottom, and ends there at the left and right. Turn on **Automatically hide the taskbar** in Windows' settings to avoid that.

## Several screens

Every screen has a bar with all apps, whichever screen their windows are on. It follows the screen's own scale, and comes and goes when you plug a screen in or out. Menus and panels open on the screen you clicked, and the Windows key opens the launcher on the screen of the app in use. The ends of a bar close only for windows on its own screen, and a fullscreen app hides only the bar there. A new notification shows on all of them.

## The lamp and the launcher

The lamp in the middle is dark until you click it or press the Windows key. Then it lights up, and the launcher appears next to the bar: a text box that opens apps and asks OpenCode. It has the bar's lit rim, on the side of the text field. It's only as wide as what you type. Longer names in the list are cut off until you go there with the arrow keys. An answer takes its full width.

Type an app's name, a word in it or its initials, and press Enter to open it. Apps you open often come first, then names that start with what you typed. When no app matches, Enter asks OpenCode instead. Ctrl+Enter always asks. The list also searches your files and the web, and typing `lock`, `sleep`, `hibernate`, `restart` or `shut down` does that. The last two need a second Enter. `hibernate` is only there if it's turned on in Windows.

The answer appears under the text as it's written. Type again to reply, or press Enter with nothing typed to continue in the terminal. You can close the launcher while OpenCode works, and the lamp tells how it's going:

| Lamp | Meaning |
| --- | --- |
| Dark | Nothing is waiting |
| Breathes slowly | OpenCode is working |
| Stays bright | The answer is ready |
| Crimson | OpenCode needs you, or something went wrong |

A click on it then goes straight to the answer or to what OpenCode needs. If the bar restarts or loses OpenCode for a moment, it finds the question again, along with anything that's waiting.

Permissions and questions are answered in the launcher too. You see the command or change first, then choose with a click, or the arrows and Enter. Enter only takes what you chose with the arrows, never what the pointer is on, so a stray Enter doesn't allow anything. While you've typed something, you can only refuse. **Always allow** shows what it would cover and takes a second press. **Don't allow** stops OpenCode, unless you type what it should do instead. For a question, choose an option or type your own answer. The few kinds of question that don't fit are left to the terminal.

What you ask runs in the folder of your latest OpenCode session. Tab changes it, and shows it if there wasn't enough room. With nothing typed, the down arrow or the clock at the right lists recent sessions, and choosing one opens it in the terminal. The bar follows one question at a time. Asking another leaves the first one running in OpenCode.

This uses the `opencode` command, so it needs OpenCode 2 and uses its default model and permissions. The bar never reads OpenCode's password.

Shortcuts such as Win+E still belong to Windows, and so does the Windows key while a fullscreen app is in front. To give it back for good, turn off **Windows key belongs to the bar** in Preferences.

## Win plus a number

Win+1 is the first app on the bar, and Win+0 the tenth. After the ones on the bar, it counts on through those behind the three dots. If an app has several windows, it goes to the one you used last, and each further press goes to the next. These work with a number too:

| Hold Win and | To |
| --- | --- |
| Shift | Open a new window |
| Ctrl | Switch to the window you used last |
| Alt | Open the app's menu |
| Ctrl+Shift | Run it as administrator |

## Quick settings

Quick settings has volume, sound outputs, the built-in screen's brightness, Bluetooth and Wi-Fi.

Click an output to send the sound there, calls included. Paired Bluetooth headphones are listed while Bluetooth is on, even when they aren't connected. A click connects them, which can take a few seconds, and then the sound follows. The list only appears when there's something to choose from. New headphones are paired in Windows, under **Bluetooth settings**. Windows has no documented way to choose the output, so an update could stop that from working.

Click a network to join it, or the connected one to disconnect. Passwords are shown as you type them. Networks that need more than a password, such as work accounts, open Windows' own list. There's a link to the Windows version.

## Calendar and notifications

The calendar turns its months with the arrows, the arrow keys or the mouse wheel, and a click on the month's name goes back to today. Weeks start on the day set in Windows.

Below it are the notifications Windows collected, grouped by app with the newest first. Click one to go to its app, or its x to dismiss it in Windows too. A crimson dot next to the clock means something arrived since you last looked. Notifications are only read, never saved.

For a new notification the lamp grows into a lit sign for six seconds. Point at it to keep it there and read all of it, click it to go to its app, or click its x to dismiss it. If several arrive at once, the newest three take turns. It never appears under the pointer, or while the launcher or a menu is open. With **Do not disturb** on, only the dot tells.

For this, the bar keeps Windows' own do not disturb on, so notifications make no sound. Windows still shows what it always lets through, such as calls and reminders. Turning do not disturb on or off in Windows changes the bar's switch too. When the bar quits, is killed or you sign out, Windows gets the bar's setting. Only a power cut can leave do not disturb on until the bar runs again. To have Windows' pop-ups back, turn off **Show new notifications in the bar** in Preferences. Apps whose pop-ups are off in Windows don't get one here either.

Windows doesn't let the bar press a notification's buttons or tell it what exactly the notification was about, so those need the link to Windows' own list.

## The Windows taskbar

The bar hides it but keeps it running, because tray icons, badges and notifications come through it. The same goes for its copies on other screens. It returns when the bar quits or is killed. To keep it visible, turn off **Hide the Windows taskbar** in Preferences.

## Preferences

Right-click an empty part of the bar and choose **Preferences**. Drag anywhere on a slider, or scroll over it. **Size** scales the whole bar together: its height, icons, text and badges. **Spacing** is the room between icons. The bar changes as you drag, and other windows move to fit when you let go. **Position** is the edge of the screen the bar is on. The proportions are in `prefs.blood`, where 100% is a bar 42 points high, plus 3 for its rim, with 30 point icons and 13 point text. The switches cover creatures, their colors and movement, the window title, the blood that drips from the mouse, the Windows key, the Windows taskbar, new notifications and starting at login. The blood also stays off when animations are turned off in Windows.

Everything except starting at login is saved in `%LOCALAPPDATA%\BloodBar\settings.txt`.

## If the bar crashes

A second, tiny `bar.exe` waits in the background. If the bar crashes, or doesn't respond for 30 seconds, it starts the bar again. After three restarts in a row, each within ten minutes, it gives up, brings the Windows taskbar back and says so. Quitting the bar or ending it in Task Manager doesn't start it again.

What happened is in `%LOCALAPPDATA%\BloodBar\log.txt`: every start and end, changes to the screens, and for a crash the file, line and functions it was in. Keep `bar.pdb` next to `bar.exe`, because the names come from there. After a hang there's also `hang.dmp`, which a debugger can open.

## How tray icons and badges work

Apps send these to the first window named like the Windows taskbar. The bar keeps a hidden window with that name in front, reads what arrives and passes everything on, so the Windows taskbar keeps working. When the bar starts and quits, it asks apps to send everything again, as Windows does after Explorer restarts. If the bar is killed, tray icons aren't affected, but some apps may not show progress or badges on the Windows taskbar until they or the bar restart.

Badges that Store apps send through Windows notifications don't reach the bar, and neither do icons of apps that don't answer when asked again.

## Creatures and custom icons

A creature stands for what an app does, so every browser looks the same. There are twenty-one: files, browser, store, code, terminal, agent, remote, notes, sheet, slides, planner, chat, mail, photos, music, video, games, calculator, vault, settings and a drop of blood for every app the bar doesn't know. Apps of the same kind share a color. To give another app a creature, add part of its ID or program name to `hints` in `creatures.blood`. With creatures turned off in Preferences, apps show their own icons in grey.

To use your own icon for any app, put a PNG named after the app, such as `Google Chrome.png`, in `%LOCALAPPDATA%\BloodBar\icons`, then choose **Reload icons**. It's converted to grey too. Pins are in `%LOCALAPPDATA%\BloodBar\pins.txt`, copied from the Windows taskbar on the first run.

## Build and run

```powershell
.\build.ps1
.\bar.exe
```

This needs an x86-64 PC (not ARM) with:

- [Blood 0.0.22](https://github.com/anomalyco/blood/releases/tag/v0.0.22) in `%LOCALAPPDATA%\Programs\Blood`. Other versions may not work, because Blood still changes a lot.
- [LLVM 23](https://github.com/llvm/llvm-project/releases) in `%LOCALAPPDATA%\Programs\LLVM-23`.
- Visual Studio's C++ tools with the Windows SDK.

If Blood or LLVM is somewhere else, change the paths in `dev.ps1`. The build runs the tests first. Use `.\dev.ps1` for other Blood commands, such as `.\dev.ps1 check`.

To try the launcher without using the screen, mouse or keyboard, write a script and run it with `play.exe`. It prints what `say` asks for and saves pictures in the folder. `play.blood` lists the steps.

```powershell
.\dev.ps1 build bar.play.main -o play.exe
.\play.exe script.txt pictures
```

```text
pretend Look something up
open
event {"type":"permission.asked","data":{"id":"per_1","sessionID":"ses_play","action":"webfetch","resources":["https://example.com"]}}
rest 14
key down
say after one arrow
shot request
```

| File | Contents |
| --- | --- |
| `main.blood` | State, messages and the app loop |
| `screens.blood` | The screens and the bar on each: noticing changes, and putting windows in their place |
| `edge.blood` | The edge the bar is on: where everything goes, and turning what's drawn for the top |
| `open.blood` | Finding open windows, and switching, starting and closing apps |
| `popups.blood` | Opening and closing previews, menus and panels |
| `pictures.blood` | Icons, creatures, badges and live previews |
| `store.blood` | Loading and saving pins, preferences and the open question |
| `apps.blood` | Grouping, ordering and pins |
| `jumps.blood`, `jumps.c` | The shortcuts and recent files in an app's menu |
| `more.blood` | The apps that don't fit, their button and their list |
| `drag.blood` | Dragging an app to another place |
| `creatures.blood` | The creatures, which app gets which, and their faces |
| `paint.blood` | Turns SVG paths into pictures |
| `icons.blood` | Greyscale conversion |
| `view.blood` | The bar, previews and menus |
| `prefs.blood` | Preferences: limits, saving and the panel |
| `blood.blood` | The blood that follows the mouse: how it moves, and drawing it as small squares |
| `caption.blood` | The text about the window in use |
| `tiles.blood` | Draws small shapes that change often as boxes, because sending a new picture to the screen takes longer than a frame should
| `glass.blood` | The glass the bar is made of: its light, its rim and corners, its shadow, and the red of the blood |
| `lamp.blood` | The lamp in the middle of the bar: its light, and how bright it is |
| `prompt.blood` | The launcher: finding apps, recent sessions and the answer |
| `talk.blood` | What the launcher does with a choice or a question |
| `ask.blood` | Requests to OpenCode, its events, and laying out the answer |
| `needs.blood` | Permissions and questions from OpenCode: reading, showing and answering them |
| `quick.blood` | The quick settings panel: volume, brightness and Wi-Fi |
| `sound.blood`, `sound.c` | Sound outputs and Bluetooth in quick settings |
| `day.blood` | The panel behind the clock: the calendar and the notifications |
| `toast.blood` | New notifications on the lamp |
| `win.blood` | Win32 calls and window filtering |
| `native.c` | What Blood can't reach yet: right and middle clicks, COM (icons, app IDs, volume), live previews, and sleeping until something happens |
| `notes.c` | Reads and dismisses Windows' notifications, and keeps do not disturb on for the bar |
| `guard.blood`, `guard.c` | Starts the bar again after a crash, and writes the log |
| `opencode.c` | Runs the `opencode` command in the background, and opens sessions in the terminal |
| `panels.c` | What the launcher and quick settings need from Windows: the app list, the Windows key, brightness, power and Wi-Fi |
| `tray.c` | Tray icons, badges and progress from other apps |
| `bar_tests.blood` | Tests |
| `play.blood` | Tries the bar off screen |

## License

[MIT](LICENSE)
