![5S dock](image.png)

# 5S Dock (`dock.py` & `dock.c`)

An auto-hiding desktop dock panel built with **GTK+ 3** that sorts applications by launch frequency, highlights high-usage apps using **ABC analysis** (Group **A** in green), flags inactive apps after a configurable threshold (default **30 days** in red), and stores all settings in an external JSON file. Both **Python 3** (`dock.py`) and **C11** (`dock.c`) implementations are provided with identical behavior and file formats.

---

## Features

* **Auto-hide Strip:** Collapses into a thin strip at the bottom center of the primary monitor when idle; expands on pointer hover and hides automatically after `hide_delay_ms` once the pointer leaves.
* **ABC Analysis & Full-Tile Highlighting:**
* **Group A** (cumulative click share up to `abc_a_cutoff`, default `0.80`) — green tile background.
* **Group B** (cumulative share up to `abc_b_cutoff`, default `0.95`) — neutral dark-gray tile background.
* **Group C** — neutral light-gray tile background.


* **Inactivity Detection (`stale_days`):** If a previously launched application has not been used for `stale_days` or more (default `30` days), its tile turns red and its hover tooltip displays `Unused for more than N days`.
* **Hover Tooltip:** Displays the application name in **bold** (plus the inactivity notice when `is_stale` is true).
* **Context Menu (Right-Click on Icon):**
* Non-clickable, high-contrast info rows showing the **bold** application name, ABC group and click count, last launch timestamp (`YYYY-MM-DD HH:MM:SS` + relative days), and stale status when applicable.
* **Reset counter** — resets the click count and last-used timestamp for the selected application.
* **Quit dock** — exits the dock cleanly.


* **Safe Persistence:** Automatically generates `dock_config.json` on first run and writes usage statistics atomically to `dock_clicks.json` with a `.bak` backup file.

---

## Requirements

### Python (`dock.py`)

* Python 3.10+
* GTK 3 and PyGObject bindings (`python3-gi`, `gir1.2-gtk-3.0`)

### C (`dock.c`)

* C11 compiler (`gcc` or `clang`)
* `pkg-config`
* **GTK+ 3** and **GLib** development headers (`libgtk-3-dev`)

---

## Build & Run

### Python Version (`dock.py`)

```bash
chmod +x dock.py
./dock.py

```

### C Version (`dock.c`)

```bash
gcc -O2 -Wall -Wextra -std=c11 dock.c -o dock $(pkg-config --cflags --libs gtk+-3.0) -lm
./dock

```

---

## Configuration & Data Files

Both implementations read and write their files in the same directory as the script or executable:

* `dock_config.json` — panel dimensions, ABC/staleness thresholds, CSS color values, and the application list.
* `dock_clicks.json` — click counts, timestamps (`last_used` and human-readable `last_used_at`), assigned `abc_group`, and `is_stale` flag.
* `dock_clicks.json.bak` — automatic backup of the previous valid `dock_clicks.json`.

### Example `dock_config.json`

```json
{
  "panel": {
    "full_height": 50,
    "hidden_height": 4,
    "icon_size": 32,
    "hide_delay_ms": 4000
  },
  "analytics": {
    "stale_days": 30,
    "abc_a_cutoff": 0.8,
    "abc_b_cutoff": 0.95
  },
  "colors": {
    "hidden_strip": "#dddddd",
    "menu_info_text": "#1f2937",
    "stale_bg": "rgba(229, 57, 53, 0.42)",
    "stale_border": "rgba(229, 57, 53, 0.85)",
    "stale_hover_bg": "rgba(229, 57, 53, 0.58)",
    "stale_hover_border": "rgba(229, 57, 53, 1.0)",
    "group_a_bg": "rgba(46, 125, 50, 0.36)",
    "group_a_border": "rgba(46, 125, 50, 0.80)",
    "group_a_hover_bg": "rgba(46, 125, 50, 0.52)",
    "group_a_hover_border": "rgba(46, 125, 50, 1.0)",
    "group_b_bg": "rgba(107, 114, 128, 0.22)",
    "group_b_border": "rgba(107, 114, 128, 0.45)",
    "group_b_hover_bg": "rgba(107, 114, 128, 0.36)",
    "group_b_hover_border": "rgba(107, 114, 128, 0.70)",
    "group_c_bg": "rgba(184, 190, 198, 0.16)",
    "group_c_border": "rgba(184, 190, 198, 0.35)",
    "group_c_hover_bg": "rgba(184, 190, 198, 0.30)",
    "group_c_hover_border": "rgba(184, 190, 198, 0.60)"
  },
  "apps": [
    {
      "name": "Firefox",
      "cmd": "firefox",
      "icon_names": ["firefox", "browser"]
    }
  ]
}

```

---

## 📄 License

Distributed under the [MIT License](LICENSE). Feel free to use, fork, and adapt it to your needs.
