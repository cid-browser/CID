# Benchmark: CID vs Brave

Measures page load time, memory and CPU of CID and Brave on Windows and Linux, with
Node.js 22 or later.

On Linux, `run.sh` runs both (three rounds), also from VS Code's Flatpak sandbox:

```sh
tools/bench/run.sh            # seq, then first; or: run.sh seq | first | all
```

Or directly:

```sh
# Eight sites opened one after another, like someone browsing; three rounds.
MODE=seq ROUNDS=3 RUNS='["brave","cid"]' node tools/bench/bench.js

# A restored session: eight tabs at start, until the visible one has loaded.
MODE=first RUNS='["brave","cid"]' node tools/bench/bench.js
```

The options are described at the top of `bench.js`. Results go to `tools/bench/.work/`
(`log.txt`, `results.json`).

How it keeps the numbers fair and the machine usable:

- Every run uses a fresh profile, and one discarded warm-up run per browser comes first.
- The order of the runs alternates between rounds.
- Only the processes a run starts are counted, by process tree. Browsers that were
  already open are never measured or closed, but the CPU that other Brave instances use
  meanwhile is logged, because they compete for the machine.
- Windows are started without focus and kept off the screen and off the taskbar
  (`launch-offscreen.ps1`). Native window occlusion is turned off in Chromium-based
  browsers so that they keep rendering, and the visible page's frame rate is logged to
  check it.
- Nothing makes a sound: both browsers run with `--mute-audio` (sites such as YouTube
  start videos by themselves).
- CID runs with data folders of its own (`CID_PROFILE=bench`): the CID in use and its
  data are never touched, and it may stay open.

## Linux

- The windows go to a virtual KWin session the benchmark starts (`kwin_wayland
  --virtual`, 1920×1080, GPU-accelerated): nothing shows on the desktop, and any
  Wayland or X11 desktop works as long as KWin is installed. It keeps its settings in
  `.work/kwin-config`, never in the user's. Both browsers run on Wayland.
- CID defaults to `build/linux/bin/cid` (`CID_EXE` to change it); Brave to
  `/usr/bin/brave-browser`, `brave-origin` or `brave` (`BRAVE_EXE`). Brave Origin's
  welcome page is accepted on the first run.
- Memory: besides private and RSS (the working set), PSS, where the memory shared
  between processes is split among them, so it adds up to what the browser really
  uses. Linux's private memory is resident only, so it is not comparable with Windows'.
- The ad block lists are copied from `~/.local/share/CID/filters`, or from
  `.work/filters` if it already exists.
