#!/usr/bin/env python3
from copy import deepcopy
from dataclasses import dataclass
from datetime import datetime
import json
import os
from pathlib import Path
import shlex
import subprocess
import time

import gi

gi.require_version("Gtk", "3.0")
gi.require_version("Gdk", "3.0")
from gi.repository import Gdk, GdkPixbuf, GLib, Gtk

SECONDS_PER_DAY = 86400

DEFAULT_CONFIG: dict = {
    "panel": {
        "full_height": 50,
        "hidden_height": 4,
        "icon_size": 32,
        "hide_delay_ms": 4000,
    },
    "analytics": {
        "stale_days": 30,
        "abc_a_cutoff": 0.80,
        "abc_b_cutoff": 0.95,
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
        "group_c_hover_border": "rgba(184, 190, 198, 0.60)",
    },
    "apps": [
        {"name": "Firefox", "cmd": "firefox", "icon_names": ["firefox", "browser"]},
        {"name": "GIMP", "cmd": "gimp", "icon_names": ["gimp"]},
        {"name": "Word", "cmd": "libreoffice --writer", "icon_names": ["libreoffice-writer"]},
        {"name": "Inkscape", "cmd": "inkscape", "icon_names": ["inkscape", "org.inkscape.Inkscape"]},
        {"name": "Sublime", "cmd": "subl", "icon_names": ["sublime-text", "subl"]},
        {"name": "Terminal", "cmd": "gnome-terminal", "icon_names": ["utilities-terminal", "terminal"]},
        {
            "name": "File Manager",
            "cmd": "thunar",
            "icon_names": ["system-file-manager", "thunar", "org.xfce.thunar"],
        },
        {"name": "LibreOffice", "cmd": "libreoffice", "icon_names": ["libreoffice-startcenter"]},
        {"name": "Draw", "cmd": "libreoffice --draw", "icon_names": ["libreoffice-draw"]},
    ],
}


@dataclass
class AppState:
    name: str
    cmd: str
    icon_names: list[str]
    clicks: int = 0
    last_used: float | None = None
    abc_group: str = "C"
    is_stale: bool = False


def write_atomic_file(target_path: Path, content: str) -> bool:
    tmp_path = target_path.with_name(f"{target_path.name}.{os.getpid()}.tmp")
    try:
        with open(tmp_path, "w", encoding="utf-8") as f:
            f.write(content)
            f.flush()
            os.fsync(f.fileno())
        os.replace(tmp_path, target_path)
        return True
    except OSError as exc:
        GLib.log_structured(
            "NeuroDock",
            GLib.LogLevelFlags.LEVEL_WARNING,
            {"MESSAGE": f"Failed to write {target_path}: {exc}"},
        )
        try:
            if tmp_path.exists():
                tmp_path.unlink()
        except OSError:
            pass
        return False


def load_or_create_config(config_path: Path) -> dict:
    cfg = deepcopy(DEFAULT_CONFIG)
    if not config_path.is_file():
        write_atomic_file(
            config_path, json.dumps(cfg, indent=2, ensure_ascii=False) + "\n"
        )
        return cfg

    try:
        raw = json.loads(config_path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        GLib.log_structured(
            "NeuroDock",
            GLib.LogLevelFlags.LEVEL_WARNING,
            {"MESSAGE": f"Failed to load config {config_path}, using defaults: {exc}"},
        )
        return cfg

    if not isinstance(raw, dict):
        return cfg

    for section in ("panel", "analytics", "colors"):
        if isinstance(raw.get(section), dict):
            cfg[section].update(raw[section])

    if isinstance(raw.get("apps"), list):
        valid_apps: list[dict] = []
        for item in raw["apps"]:
            if not isinstance(item, dict):
                continue
            name = item.get("name")
            cmd = item.get("cmd")
            icon_names = item.get("icon_names", [])
            if isinstance(name, str) and name.strip() and isinstance(cmd, str) and cmd.strip():
                clean_icons = (
                    [i for i in icon_names if isinstance(i, str) and i.strip()]
                    if isinstance(icon_names, list)
                    else []
                )
                valid_apps.append(
                    {
                        "name": name.strip(),
                        "cmd": cmd.strip(),
                        "icon_names": clean_icons,
                    }
                )
        if valid_apps:
            cfg["apps"] = valid_apps

    return cfg


def parse_stats_json(raw_json: str) -> dict[str, tuple[int, float | None]] | None:
    """Supports both {app: {clicks, last_used, ...}} and legacy {app: clicks}."""
    if not raw_json or not raw_json.strip():
        return None
    try:
        data = json.loads(raw_json)
    except json.JSONDecodeError:
        return None

    if not isinstance(data, dict):
        return None

    result: dict[str, tuple[int, float | None]] = {}
    max_int = 2**31 - 1

    for key, val in data.items():
        if not isinstance(key, str):
            continue

        if isinstance(val, int) and not isinstance(val, bool):
            if 0 <= val <= max_int:
                result[key] = (val, None)
        elif isinstance(val, dict):
            clicks = val.get("clicks", 0)
            last_used = val.get("last_used")
            if not (isinstance(clicks, int) and not isinstance(clicks, bool) and 0 <= clicks <= max_int):
                continue
            if last_used is not None and not isinstance(last_used, (int, float)):
                last_used = None
            result[key] = (clicks, float(last_used) if last_used is not None else None)

    return result


def evaluate_abc_and_staleness(
    apps: list[AppState],
    stale_days: int,
    abc_a_cutoff: float,
    abc_b_cutoff: float,
    now_ts: float | None = None,
) -> None:
    current_time = time.time() if now_ts is None else now_ts
    stale_seconds = max(1, stale_days) * SECONDS_PER_DAY
    total_clicks = sum(app.clicks for app in apps)

    ranked = sorted(apps, key=lambda a: (-a.clicks, a.name))

    if total_clicks <= 0:
        for app in apps:
            app.abc_group = "C"
    else:
        cumulative_clicks = 0
        for app in ranked:
            if app.clicks <= 0:
                app.abc_group = "C"
                continue

            prev_share = cumulative_clicks / total_clicks
            cumulative_clicks += app.clicks
            cum_share = cumulative_clicks / total_clicks

            if prev_share < abc_a_cutoff:
                app.abc_group = "A"
            elif cum_share <= abc_b_cutoff:
                app.abc_group = "B"
            else:
                app.abc_group = "C"

    for app in apps:
        app.is_stale = (
            app.last_used is not None and (current_time - app.last_used) >= stale_seconds
        )


def format_timestamp(ts: float | None) -> str:
    if ts is None:
        return "never"
    return datetime.fromtimestamp(ts).strftime("%Y-%m-%d %H:%M:%S")


def format_relative_days(last_used: float | None, now_ts: float | None = None) -> str:
    if last_used is None:
        return "never"
    current_time = time.time() if now_ts is None else now_ts
    days = max(0, int((current_time - last_used) // SECONDS_PER_DAY))
    if days == 0:
        return "today"
    if days == 1:
        return "1 day ago"
    return f"{days} days ago"


def create_app_icon_widget(icon_names: list[str], icon_size: int) -> Gtk.Image:
    theme = Gtk.IconTheme.get_default()
    for name in icon_names:
        try:
            pixbuf = theme.load_icon(name, icon_size, Gtk.IconLookupFlags.FORCE_SIZE)
            if pixbuf is not None:
                return Gtk.Image.new_from_pixbuf(pixbuf)
        except GLib.Error:
            pass

    fallback_dirs = [
        Path("/usr/share/icons/Yaru/48x48/apps"),
        Path("/usr/share/icons/hicolor/48x48/apps"),
        Path("/usr/share/pixmaps"),
    ]
    exts = [".png", ".xpm"]

    for name in icon_names:
        for base_dir in fallback_dirs:
            for ext in exts:
                path = base_dir / f"{name}{ext}"
                if path.is_file():
                    try:
                        pb = GdkPixbuf.Pixbuf.new_from_file_at_scale(
                            str(path), icon_size, icon_size, True
                        )
                        if pb is not None:
                            return Gtk.Image.new_from_pixbuf(pb)
                    except GLib.Error:
                        pass

    return Gtk.Image.new_from_icon_name(
        "application-x-executable", Gtk.IconSize.LARGE_TOOLBAR
    )


class DockApp:
    def __init__(self, script_dir: Path):
        self.config_path = script_dir / "dock_config.json"
        self.data_path = script_dir / "dock_clicks.json"
        self.backup_path = script_dir / "dock_clicks.json.bak"

        self.config = load_or_create_config(self.config_path)
        panel_cfg = self.config["panel"]
        analytics_cfg = self.config["analytics"]

        self.full_height = int(panel_cfg["full_height"])
        self.hidden_height = int(panel_cfg["hidden_height"])
        self.icon_size = int(panel_cfg["icon_size"])
        self.hide_delay_ms = int(panel_cfg["hide_delay_ms"])

        self.stale_days = int(analytics_cfg["stale_days"])
        self.abc_a_cutoff = float(analytics_cfg["abc_a_cutoff"])
        self.abc_b_cutoff = float(analytics_cfg["abc_b_cutoff"])

        self.panel_width = 300
        self.is_hidden = True
        self.hide_timer_id = 0
        self._css_provider = Gtk.CssProvider()

        self.apps: list[AppState] = [
            AppState(
                name=item["name"],
                cmd=item["cmd"],
                icon_names=list(item["icon_names"]),
            )
            for item in self.config["apps"]
        ]
        self.load_stats()
        self._recalculate_analytics()

        self.window = Gtk.Window(type=Gtk.WindowType.TOPLEVEL)
        self.window.set_type_hint(Gdk.WindowTypeHint.DOCK)
        self.window.set_decorated(False)
        self.window.set_keep_above(True)
        self.window.set_skip_taskbar_hint(True)
        self.window.set_skip_pager_hint(True)
        self.window.add_events(
            Gdk.EventMask.ENTER_NOTIFY_MASK | Gdk.EventMask.LEAVE_NOTIFY_MASK
        )
        self._setup_css()

        self.box = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=4)
        self.box.set_border_width(2)
        self.window.add(self.box)

        self.window.connect("enter-notify-event", self.on_enter_notify)
        self.window.connect("leave-notify-event", self.on_leave_notify)
        self.window.connect("map-event", self.on_map_event)
        self.window.connect("destroy", Gtk.main_quit)

        self.rebuild_dock_ui()
        self.window.show_all()
        self.apply_panel_state(True)

    def _recalculate_analytics(self) -> None:
        evaluate_abc_and_staleness(
            self.apps,
            stale_days=self.stale_days,
            abc_a_cutoff=self.abc_a_cutoff,
            abc_b_cutoff=self.abc_b_cutoff,
        )

    def _setup_css(self) -> None:
        c = self.config["colors"]
        menu_info_color = c.get("menu_info_text", "#1f2937")
        min_tile = self.icon_size + 8
        css = f"""
        window.dock-strip {{
          background-color: {c["hidden_strip"]};
          border-radius: 3px 3px 0 0;
          min-height: 0;
          min-width: 0;
          padding: 0;
          margin: 0;
        }}
        menuitem.menu-info,
        menuitem.menu-info:hover,
        menuitem.menu-info label,
        menuitem.menu-info:hover label {{
          color: {menu_info_color};
          background-color: transparent;
          opacity: 0.95;
        }}
        button.app-tile {{
          background-image: none;
          border-radius: 6px;
          padding: 4px;
          min-width: {min_tile}px;
          min-height: {min_tile}px;
          transition: background-color 120ms ease, border-color 120ms ease;
        }}
        button.app-tile.plate-stale {{
          background-color: {c["stale_bg"]};
          border: 1px solid {c["stale_border"]};
        }}
        button.app-tile.plate-stale:hover {{
          background-color: {c["stale_hover_bg"]};
          border-color: {c["stale_hover_border"]};
        }}
        button.app-tile.plate-a {{
          background-color: {c["group_a_bg"]};
          border: 1px solid {c["group_a_border"]};
        }}
        button.app-tile.plate-a:hover {{
          background-color: {c["group_a_hover_bg"]};
          border-color: {c["group_a_hover_border"]};
        }}
        button.app-tile.plate-b {{
          background-color: {c["group_b_bg"]};
          border: 1px solid {c["group_b_border"]};
        }}
        button.app-tile.plate-b:hover {{
          background-color: {c["group_b_hover_bg"]};
          border-color: {c["group_b_hover_border"]};
        }}
        button.app-tile.plate-c {{
          background-color: {c["group_c_bg"]};
          border: 1px solid {c["group_c_border"]};
        }}
        button.app-tile.plate-c:hover {{
          background-color: {c["group_c_hover_bg"]};
          border-color: {c["group_c_hover_border"]};
        }}
        """.encode("utf-8")

        self._css_provider.load_from_data(css)
        ctx = self.window.get_style_context()
        ctx.add_provider(self._css_provider, Gtk.STYLE_PROVIDER_PRIORITY_USER)

    def build_stats_json(self) -> str:
        payload = {
            app.name: {
                "clicks": app.clicks,
                "last_used": app.last_used,
                "last_used_at": format_timestamp(app.last_used),
                "abc_group": app.abc_group,
                "is_stale": app.is_stale,
            }
            for app in self.apps
        }
        return json.dumps(payload, indent=2, ensure_ascii=False) + "\n"

    def save_stats(self, make_backup: bool) -> None:
        serialized = self.build_stats_json()
        if make_backup and self.data_path.is_file():
            try:
                current = self.data_path.read_text(encoding="utf-8")
                if parse_stats_json(current) is not None:
                    write_atomic_file(self.backup_path, current)
            except OSError:
                pass
        write_atomic_file(self.data_path, serialized)

    def load_stats(self) -> None:
        for idx, path in enumerate([self.data_path, self.backup_path]):
            if not path.is_file():
                continue
            try:
                content = path.read_text(encoding="utf-8")
            except OSError:
                continue
            parsed = parse_stats_json(content)
            if parsed is not None:
                for app in self.apps:
                    if app.name in parsed:
                        app.clicks, app.last_used = parsed[app.name]
                if idx == 1:
                    self._recalculate_analytics()
                    self.save_stats(make_backup=False)
                return

    def apply_panel_state(self, hidden: bool) -> None:
        self.is_hidden = hidden
        height = self.hidden_height if hidden else self.full_height
        width = max(140, self.panel_width // 2) if hidden else self.panel_width

        ctx = self.window.get_style_context()
        if hidden:
            self.box.hide()
            ctx.add_class("dock-strip")
        else:
            ctx.remove_class("dock-strip")
            self.box.show()

        display = self.window.get_display()
        monitor = display.get_primary_monitor() if display else None
        if monitor is None and display and display.get_n_monitors() > 0:
            monitor = display.get_monitor(0)

        geom = Gdk.Rectangle()
        if monitor is not None:
            geom = monitor.get_geometry()
        if geom.width <= 0:
            geom.width = 1920
        if geom.height <= 0:
            geom.height = 1080

        if width > geom.width:
            width = geom.width
        x = geom.x + (geom.width - width) // 2
        y = geom.y + geom.height - height

        self.window.set_size_request(width, height)
        self.window.resize(width, height)
        self.window.move(x, y)

        gdk_win = self.window.get_window()
        if gdk_win is not None:
            gdk_win.move_resize(x, y, width, height)
            gdk_win.raise_()

    def on_map_event(self, _widget, _event) -> bool:
        self.apply_panel_state(self.is_hidden)
        return False

    def hide_panel_cb(self) -> bool:
        self.hide_timer_id = 0

        display = Gdk.Display.get_default()
        seat = display.get_default_seat() if display else None
        pointer = seat.get_pointer() if seat else None

        if pointer is not None:
            _, px, py = pointer.get_position()
            wx, wy = self.window.get_position()
            ww, wh = self.window.get_size()
            if wx <= px <= wx + ww and wy <= py <= wy + wh:
                self.hide_timer_id = GLib.timeout_add(self.hide_delay_ms, self.hide_panel_cb)
                return GLib.SOURCE_REMOVE

        self.apply_panel_state(True)
        return GLib.SOURCE_REMOVE

    def show_panel_now(self) -> None:
        if self.hide_timer_id > 0:
            GLib.source_remove(self.hide_timer_id)
            self.hide_timer_id = 0
        self.apply_panel_state(False)

    def on_enter_notify(self, _widget, _event) -> bool:
        self.show_panel_now()
        return False

    def on_leave_notify(self, _widget, _event) -> bool:
        if self.hide_timer_id > 0:
            GLib.source_remove(self.hide_timer_id)
        self.hide_timer_id = GLib.timeout_add(self.hide_delay_ms, self.hide_panel_cb)
        return False

    def launch_detached(self, cmd: str) -> None:
        try:
            argv = shlex.split(cmd)
        except ValueError as exc:
            GLib.log_structured(
                "NeuroDock",
                GLib.LogLevelFlags.LEVEL_WARNING,
                {"MESSAGE": f"Failed to parse command '{cmd}': {exc}"},
            )
            return

        if not argv:
            return

        try:
            subprocess.Popen(
                argv,
                stdin=subprocess.DEVNULL,
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
                start_new_session=True,
            )
        except OSError as exc:
            GLib.log_structured(
                "NeuroDock",
                GLib.LogLevelFlags.LEVEL_WARNING,
                {"MESSAGE": f"Failed to launch '{cmd}': {exc}"},
            )

    def _refresh_after_change(self, make_backup: bool = True) -> None:
        self._recalculate_analytics()
        self.save_stats(make_backup=make_backup)
        self.rebuild_dock_ui()
        self.show_panel_now()

    def on_reset_clicks(self, _item, app: AppState) -> None:
        app.clicks = 0
        app.last_used = None
        self._refresh_after_change(make_backup=True)

    def on_quit_dock(self, _item) -> None:
        Gtk.main_quit()

    def _add_info_item(self, menu: Gtk.Menu, text: str, bold: bool = False) -> None:
        item = Gtk.MenuItem()
        label = Gtk.Label()
        label.set_xalign(0.0)
        if bold:
            label.set_markup(f"<b>{GLib.markup_escape_text(text)}</b>")
        else:
            label.set_text(text)
        item.add(label)

        ctx = item.get_style_context()
        ctx.add_provider(self._css_provider, Gtk.STYLE_PROVIDER_PRIORITY_USER)
        ctx.add_class("menu-info")
        item.connect("button-press-event", lambda _w, _e: True)
        item.connect("button-release-event", lambda _w, _e: True)
        item.connect("activate", lambda _w: True)
        menu.append(item)

    def on_button_press(self, _widget, event: Gdk.EventButton, app: AppState) -> bool:
        if event.type == Gdk.EventType.BUTTON_PRESS and event.button == 3:
            menu = Gtk.Menu()

            self._add_info_item(menu, app.name, bold=True)
            self._add_info_item(
                menu, f"ABC group: {app.abc_group} ({app.clicks} clicks)"
            )
            self._add_info_item(
                menu,
                f"Last used: {format_timestamp(app.last_used)} ({format_relative_days(app.last_used)})",
            )
            if app.is_stale:
                self._add_info_item(
                    menu, f"Status: unused for more than {self.stale_days} days"
                )

            menu.append(Gtk.SeparatorMenuItem())

            reset_item = Gtk.MenuItem.new_with_label("Reset counter")
            reset_item.connect("activate", self.on_reset_clicks, app)
            menu.append(reset_item)

            menu.append(Gtk.SeparatorMenuItem())

            quit_item = Gtk.MenuItem.new_with_label("Quit dock")
            quit_item.connect("activate", self.on_quit_dock)
            menu.append(quit_item)

            menu.show_all()
            menu.popup_at_pointer(event)
            return True

        return False

    def on_app_clicked(self, _button, app: AppState) -> None:
        app.clicks += 1
        app.last_used = time.time()
        self.launch_detached(app.cmd)
        self._refresh_after_change(make_backup=True)

    def _plate_css_class(self, app: AppState) -> str:
        if app.is_stale:
            return "plate-stale"
        if app.abc_group == "A":
            return "plate-a"
        if app.abc_group == "B":
            return "plate-b"
        return "plate-c"

    def _build_app_button(self, app: AppState) -> Gtk.Button:
        btn = Gtk.Button()
        btn.set_relief(Gtk.ReliefStyle.NONE)

        btn_ctx = btn.get_style_context()
        btn_ctx.add_provider(self._css_provider, Gtk.STYLE_PROVIDER_PRIORITY_USER)
        btn_ctx.add_class("app-tile")
        btn_ctx.add_class(self._plate_css_class(app))

        icon = create_app_icon_widget(app.icon_names, self.icon_size)
        btn.add(icon)

        safe_name = GLib.markup_escape_text(app.name)
        stale_line = (
            f"\nUnused for more than {self.stale_days} days"
            if app.is_stale
            else ""
        )
        btn.set_tooltip_markup(f"<b>{safe_name}</b>{stale_line}")

        btn.connect("clicked", self.on_app_clicked, app)
        btn.connect("button-press-event", self.on_button_press, app)
        return btn

    def rebuild_dock_ui(self) -> None:
        self.apps.sort(key=lambda a: (-a.clicks, a.name))

        for child in self.box.get_children():
            self.box.remove(child)
            child.destroy()

        for app in self.apps:
            btn = self._build_app_button(app)
            self.box.pack_start(btn, False, False, 0)

        self.box.show_all()
        _, nat_req = self.box.get_preferred_size()
        self.panel_width = max(120, nat_req.width + 16)


def main() -> int:
    Gtk.init([])
    script_dir = Path(__file__).resolve().parent
    DockApp(script_dir)
    Gtk.main()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
