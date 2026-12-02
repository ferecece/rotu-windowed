# rotu-windowed

Makes *The Incredibles: Rise of the Underminer* (the 2005 PC game) run in a normal window on Windows 10/11.

Out of the box the game goes fullscreen and kind of fights you about it. This is a drop-in `binkw32.dll` that talks it out of that: you get a regular window with a title bar, centered, that you can move around and alt-tab away from.

It picks the biggest 16:9 size that fits your screen. Want something else? Change it in `windowed.ini`. If the game ever locks up, Ctrl+Alt+F12 kills it.

The game loads one chunk per frame, so vsync makes every load take about twice as long. Pick what you like in `windowed.ini`:

- `vsync=0` (default): no vsync anywhere. Fastest loads, but FPS is uncapped in gameplay too.
- `vsync=1`: vsync everywhere. Smooth, but slow loads.
- `vsync=2`: vsync in gameplay, off while loading. Fast loads and capped FPS when you're playing.

Grab it from [Releases](../../releases).

<details>
<summary>How it works, if you care</summary>

The game loads `binkw32.dll` from its own folder, so this one sits in front of the real one (renamed to `binkw32_orig.dll`) and forwards all the Bink video calls. On the side it wraps Direct3D 9: device creation and `Reset` are forced into windowed mode, the window gets its frame back and stays that size, and the game's resolution setting is kept in sync with the window so RenderWare doesn't trip over itself. With `vsync=2` it watches the game read its level packs (`.hip`/`.hop`): a big burst means a load, so it stops waiting for vsync until the reading stops.

Build: `src\build.bat` (MSVC, x86).
</details>
