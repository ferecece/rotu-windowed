# rotu-windowed

Makes *The Incredibles: Rise of the Underminer* (the 2005 PC game) run in a normal window on Windows 10/11.

Out of the box the game goes fullscreen and kind of fights you about it. This is a drop-in `binkw32.dll` that talks it out of that: you get a regular window with a title bar, centered, that you can move around and alt-tab away from.

It picks the biggest 16:9 size that fits your screen. Want something else? Change it in `windowed.ini`. If the game ever locks up, Ctrl+Alt+F12 kills it.

Vsync is off by default. The game loads one chunk per frame, so with vsync on every load takes about twice as long. Downside: FPS is uncapped in gameplay too. If you'd rather have vsync, set `vsync=1`.

Grab it from [Releases](../../releases).

<details>
<summary>How it works, if you care</summary>

The game loads `binkw32.dll` from its own folder, so this one sits in front of the real one (renamed to `binkw32_orig.dll`) and forwards all the Bink video calls. On the side it wraps Direct3D 9: device creation and `Reset` are forced into windowed mode, the window gets its frame back and stays that size, and the game's resolution setting is kept in sync with the window so RenderWare doesn't trip over itself.

Build: `src\build.bat` (MSVC, x86).
</details>
