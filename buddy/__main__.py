"""
`python -m buddy` (and the buddy shortcut): opens napari with the buddy pipeline panel. Files given as arguments are
opened too. Started without a terminal, everything napari prints goes to ~/.buddy/buddy.log, and a window says so when
it stops with an error.
"""
import os
import subprocess
import sys
from pathlib import Path


LINUX_LIBRARIES = ("sudo apt install libgl1 libegl1 libxkbcommon-x11-0 libxcb-xinerama0 libxcb-icccm4 libxcb-image0 "
                   "libxcb-keysyms1 libxcb-render-util0 libxcb-randr0 libxcb-shape0")


def environment():
    """What activating the environment would set: its programs on the PATH, and Java for .vsi files."""
    env, prefix = dict(os.environ), Path(sys.prefix)
    if (prefix / "conda-meta").is_dir():
        if sys.platform == "win32":
            folders, java = [prefix, prefix / "Library" / "bin", prefix / "Scripts"], prefix / "Library" / "lib" / "jvm"
        else:
            folders, java = [prefix / "bin"], prefix / "lib" / "jvm"
        env["PATH"] = os.pathsep.join([*map(str, folders), env.get("PATH", "")])
        if java.is_dir():
            env["JAVA_HOME"] = str(java)
    return env


def main():
    # -P: a folder called "buddy" in the current directory must not be imported instead of the package
    command = [sys.executable, "-P", "-m", "napari", *sys.argv[1:], "-w", "napari-buddy", "buddy pipeline"]
    if sys.stdout is not None and sys.stdout.isatty():
        return subprocess.call(command, env=environment())
    log = Path.home() / ".buddy" / "buddy.log"
    log.parent.mkdir(exist_ok=True)
    with open(log, "w", encoding="utf-8") as f:
        code = subprocess.call(command, env=environment(), stdin=subprocess.DEVNULL, stdout=f, stderr=subprocess.STDOUT)
    if code:
        end = "\n".join(log.read_text(encoding="utf-8", errors="replace").splitlines()[-12:])
        message = f"buddy stopped with an error. The full text is in {log}\n\n{end}"
        if sys.platform == "linux" and 'platform plugin "xcb"' in end:
            message = f"Some Linux desktop libraries are missing. Install them in a terminal:\n\n{LINUX_LIBRARIES}\n\n" + message
        if sys.stderr is not None:
            print(message, file=sys.stderr)
        if os.environ.get("BUDDY_NO_DIALOG"):       # automatic tests
            return code
        try:
            import tkinter
            from tkinter import messagebox
            tkinter.Tk().withdraw()
            messagebox.showerror("buddy", message)
        except Exception:  # noqa: BLE001 - no screen: the log has it
            pass
    return code


if __name__ == "__main__":
    sys.exit(main())
