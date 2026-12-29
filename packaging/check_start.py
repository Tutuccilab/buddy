"""
Used by .github/workflows/installer.yml: starts buddy as the shortcut does and checks, in napari itself, that the
window opens with the buddy pipeline panel. Writes a picture of the window to buddy-window.png.
"""
import os
import subprocess
import sys
import tempfile
import time
from pathlib import Path

PICTURE = Path("buddy-window.png").resolve()
# runs inside napari's process (sitecustomize): after 20 s, look at the window, then close it
INSIDE = f'''
import sys
if "napari" in " ".join(sys.orig_argv):
    import threading, time
    def look():
        import napari
        viewer = napari.current_viewer()
        panels = list(viewer.window.dock_widgets)
        print("PANELS", panels, flush=True)
        viewer.window._qt_window.grab().save({str(PICTURE)!r})
        viewer.close()
    def wait():
        while "napari._qt.qt_event_loop" not in sys.modules or sys.modules["napari"].current_viewer() is None:
            time.sleep(1)
        time.sleep(20)
        from superqt.utils import ensure_main_thread
        ensure_main_thread(look)()
    threading.Thread(target=wait, daemon=True).start()
'''

with tempfile.TemporaryDirectory() as folder:
    (Path(folder) / "sitecustomize.py").write_text(INSIDE, encoding="utf-8")
    start = time.time()
    code = subprocess.run([sys.executable, "-P", "-m", "buddy"], env={**os.environ, "PYTHONPATH": folder, "BUDDY_NO_DIALOG": "1"},
                          stdout=subprocess.PIPE, timeout=300).returncode
log = (Path.home() / ".buddy" / "buddy.log").read_text(encoding="utf-8", errors="replace")
print(log, f"exit code {code}, {time.time() - start:.0f} s")
if code or "buddy pipeline" not in log.partition("PANELS")[2].partition("\n")[0]:
    sys.exit("buddy did not open with its pipeline panel")
