"""The window's own logic, with GTK stubbed out: python3 tests/test_gui.py"""
import importlib.machinery
import importlib.util
import json
import os
import pathlib
import random
import sys
import tempfile
import types


class Any:
    def __init__(self, *a, **k): pass
    def __getattr__(self, _name): return Any()
    def __call__(self, *a, **k): return Any()


class Module(types.ModuleType):
    def __getattr__(self, _name): return type("Base", (), {})


gi = types.ModuleType("gi")
gi.require_version = lambda *_: None
repo = types.ModuleType("gi.repository")
for name in ("Adw", "Gio", "GLib", "Gtk"):
    setattr(repo, name, Module(name))
sys.modules.update({"gi": gi, "gi.repository": repo})
sys.dont_write_bytecode = True
path = str(pathlib.Path(__file__).parent.parent / "gui" / "nitro-fan-gui")
spec = importlib.util.spec_from_loader("gui", importlib.machinery.SourceFileLoader("gui", path))
gui = importlib.util.module_from_spec(spec)
spec.loader.exec_module(gui)

# the same rules as the service
for text in ("60:10 80:50", "60: 10 80: 50", "60:10,80:50", " 60:10, 80:50 "):
    assert gui.parse_curve(text) == [(60, 10), (80, 50)], text
for text in ("", "60", "60:10x", "60:101", "60:20 70:10", "60:20 60:30", "60 :10", " ".join(f"{t}:10" for t in range(17))):
    assert gui.parse_curve(text) is None, text

# commands go out one at a time, in order, and only the last of those waiting
sent, finish = [], []


class Process:
    @staticmethod
    def new(args, _flags):
        sent.append(args[2:])
        return Process()
    def communicate_utf8_async(self, _in, _cancel, done): finish.append(lambda: done(self, None))
    def communicate_utf8_finish(self, _result): return True, "", ""
    def get_exit_status(self): return 0


gui.Gio.Subprocess = Process
gui.Gio.SubprocessFlags = Any()
gui.COMMAND = "nitro-fan"
window = gui.Window.__new__(gui.Window)
window.running, window.waiting, loads = False, None, []
window.load = lambda: loads.append(1)
window.run("set", "20", "10")
window.run("set", "30", "10")
window.run("auto")
assert sent == [["set", "20", "10"]] and not loads
finish.pop(0)()
assert sent[1:] == [["auto"]] and not loads
finish.pop(0)()
assert loads == [1] and not window.running

# a slider moved just before the mode doesn't undo the mode
removed = []
gui.GLib.source_remove = removed.append
window.busy, window.timer, window.show_for = False, 7, lambda _mode: None
check = Any()
check.get_active = lambda: True
window.on_mode(check, "off")
assert removed == [7] and window.timer == 0 and sent[-1] == ["off"]

# pkexec can't be started: said, and the next click works again
class Missing(Exception): message = "no pkexec"
toasts = []
class Toast:
    def __init__(self, title): toasts.append(title)
gui.GLib.Error = Missing
gui.Adw.Toast = Toast
window.toasts = Any()
finish.clear()
window.running = False
class Broken:
    @staticmethod
    def new(*_): raise Missing()
gui.Gio.Subprocess = Broken
window.run("off")
assert not window.running and "no pkexec" in toasts[-1]
gui.Gio.Subprocess = Process
window.run("auto")
assert sent[-1] == ["auto"]

# what the command said
def answer(code, err=""):
    Process.get_exit_status = lambda self: code
    Process.communicate_utf8_finish = lambda self, _r: (True, "", err)
    toasts.clear()
    finish.pop(0)()
answer(0); assert not toasts
window.run("off"); answer(126); assert toasts == ["Not allowed, nothing changed"]
window.run("off"); answer(1, "first\nlast\n"); assert toasts == ["last"]
window.run("off"); window.run("auto"); answer(1, "x"); assert sent[-1] == ["auto"] and window.running
answer(0)


# with widgets that call back when they are set, as the real ones do
class Scale:
    def __init__(self): self.v = 10
    def set_value(self, v): self.v = v; window.on_scale(self)
    def get_value(self): return float(self.v)
class Check:
    on = False
    def __init__(self, mode): self.mode = mode
    def set_active(self, on): self.on = on; window.on_mode(self, self.mode)
    def get_active(self): return self.on
timers = []
gui.GLib.timeout_add = lambda _ms, f: timers.append(f) or len(timers)
gui.Curve.queue_draw = lambda self: None
gui.Curve.get_width = lambda self: 400
gui.Curve.get_height = lambda self: 170
def curve():
    c = gui.Curve.__new__(gui.Curve)
    c.points, c.source, c.held, c.changed, c.now = [(60, 10)], "60:10", None, window.set_curves, None
    return c
del window.load
conf = {"mode": "fixed", "cpu": "12%", "gpu": "x", "cpu_curve": "60: 10 80:50", "gpu_curve": "55:0 90:20"}
gui.read_conf = lambda: dict(conf)
window.scales = {"cpu": Scale(), "gpu": Scale()}
window.checks = {m: Check(m) for m in ("fixed", "curve", "off", "auto")}
window.curves = {"cpu": curve(), "gpu": curve()}
window.timer, count = 0, len(sent)
window.load()
assert len(sent) == count and not timers and window.timer == 0, "opening the window changes nothing"
assert window.scales["cpu"].v == 12 and window.scales["gpu"].v == 10 and window.checks["fixed"].on
assert window.curves["cpu"].points == [(60, 10), (80, 50)]
conf["mode"] = "nonsense"
window.load()
assert window.checks["curve"].on and len(sent) == count

# the right fan first, whole numbers, and a curve nobody edited goes back as it was
window.scales["cpu"].v, window.scales["gpu"].v = 35.0, 60.0
window.set_speeds(); assert sent[-1] == ["set", "35", "60"]; answer(0)
window.set_curves(); assert sent[-1] == ["curve", "60: 10 80:50", "55:0 90:20"]; answer(0)
window.timer = 5; window.scales["cpu"].v = 77; window.load(); assert window.scales["cpu"].v == 77; window.timer = 0
window.curves["gpu"].held = 0; window.curves["gpu"].points = [(1, 1)]; window.load()
assert window.curves["gpu"].points == [(1, 1)]

# whatever the mouse does, the curve stays one the service takes
class Drag:
    def __init__(self, x, y): self.at = (x, y)
    def get_start_point(self): return True, *self.at
random.seed(4)
c = curve()
c.changed = lambda: None
for _ in range(20000):
    x, y = random.uniform(-50, 450), random.uniform(-50, 220)
    if random.random() < 0.3:
        c.on_remove(None, 1, x, y)
    else:
        c.on_begin(None, x, y)
        for _ in range(3): c.on_move(Drag(x, y), random.uniform(-400, 400), random.uniform(-200, 200))
        c.on_end()
    assert gui.parse_curve(" ".join(f"{t}:{p}" for t, p in c.points)) == c.points, c.points

# the service's report: fresh, old, broken
with tempfile.TemporaryDirectory() as d:
    gui.STATUS = d + "/status.json"
    assert gui.read_status() is None
    fan = {"rpm": 600, "percent": 10, "temp": 50}
    for rescued in (False, True):
        with open(gui.STATUS, "w") as f: json.dump({"mode": "fixed", "rescued": rescued, "cpu": fan, "gpu": fan}, f)
        window.rows = {"cpu": (Any(), Any()), "gpu": (Any(), Any())}
        assert gui.read_status()["cpu"] == fan and window.tick() is True
    os.utime(gui.STATUS, (1, 1))
    assert gui.read_status() is None and window.tick() is True
    with open(gui.STATUS, "w") as f: f.write("{")
    assert gui.read_status() is None
print("window: all good")
