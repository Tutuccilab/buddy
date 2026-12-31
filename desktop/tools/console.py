# console.py - the Python side of the console in Plots (src/console.c). The program writes it next to its settings and keeps it
# running: a line on stdin says that a request file is ready, the answer is one line of JSON. After a change: tools/mkconsole.py
import sys, os, io, json, ast, contextlib, traceback, warnings
out = os.fdopen(os.dup(1), "w", encoding="ascii", newline="\n")
os.dup2(2, 1)                                     # what libraries print must not end up between the answers
def say(**answer):
    out.write(json.dumps(answer) + "\n"); out.flush()
here = os.path.dirname(sys.executable)
if os.name == "nt":                               # a conda environment that was not activated
    lib = os.path.join(here, "Library", "bin")
    if os.path.isdir(lib):
        os.environ["PATH"] = lib + os.pathsep + os.environ.get("PATH", ""); os.add_dll_directory(lib)
warnings.simplefilter("ignore")
try:
    import numpy as np, pandas as pd, matplotlib
    matplotlib.use("Agg")
    import matplotlib.pyplot as plt, seaborn as sns
except ImportError as e:
    say(missing=str(e.name or e)); sys.exit()
sns.set_theme(style="ticks", palette=["#257de0", "#f47230", "#00b894", "#f2a600", "#ee7fac", "#008a17", "#6a4ce2", "#ec4647"])
plt.rcParams.update({"svg.fonttype": "none", "pdf.fonttype": 42})
chosen = None
def select(cells):
    """Selects these cells in buddy: select(cells[cells.SRL1 > 20]), or select(cells.SRL1 > 20)"""
    global chosen
    if isinstance(cells, pd.Series) and cells.dtype == bool: cells = cells[cells]
    chosen = [int(i) for i in cells.index]
space = {"np": np, "pd": pd, "plt": plt, "sns": sns, "select": select, "__name__": "console"}
figure = None
def run(code):
    tree = ast.parse(code, "console")
    last = tree.body.pop() if tree.body and isinstance(tree.body[-1], ast.Expr) else None
    exec(compile(tree, "console", "exec"), space)
    if last is not None:
        value = eval(compile(ast.Expression(last.value), "console", "eval"), space)
        if value is not None and not type(value).__module__.startswith(("matplotlib", "seaborn")) and not isinstance(value, (list, tuple, np.ndarray)): print(value)
        elif isinstance(value, (list, tuple, np.ndarray)) and not any(type(v).__module__.startswith("matplotlib") for v in np.ravel(np.array(value, dtype=object))): print(value)
say(ready=sys.version.split()[0], seaborn=sns.__version__)
for line in sys.stdin:
    with open(sys.argv[1], encoding="utf-8") as f: ask = json.load(f)
    text, picture, error, chosen = io.StringIO(), None, False, None
    with contextlib.redirect_stdout(text), contextlib.redirect_stderr(text):
        try:
            if ask.get("save"):
                figure.savefig(ask["save"], dpi=300, bbox_inches="tight")
            else:
                if ask.get("cells"):
                    order = ask["order"]
                    cells = pd.read_csv(ask["cells"], keep_default_na=False, na_values=[""], dtype={c: str for c in list(order) + ["folder", "image", "phase"]})
                    for c, values in order.items():
                        there = set(cells[c].dropna())
                        cells[c] = pd.Categorical(cells[c], [v for v in values if v in there])
                    space["cells"] = cells
                plt.close("all")
                plt.rcParams.update({"figure.dpi": ask["dpi"], "figure.figsize": (ask["w"] / ask["dpi"], ask["h"] / ask["dpi"])})
                run(ask["code"])
                if plt.get_fignums():
                    figure = plt.gcf()
                    try: figure.tight_layout()
                    except Exception: pass
                    figure.canvas.draw()
                    w, h = figure.canvas.get_width_height(physical=True)
                    with open(ask["picture"], "wb") as f: f.write(bytes(figure.canvas.buffer_rgba()))
                    picture = [int(w), int(h)]
        except SyntaxError as e:
            error = True; print(f"Line {e.lineno}: {e.msg}")
        except BaseException as e:
            error = True
            at = [s.lineno for s in traceback.extract_tb(e.__traceback__) if s.filename == "console"]
            print((f"Line {at[-1]}: " if at else "") + type(e).__name__ + ": " + str(e))
    say(text=text.getvalue()[-6000:], error=error, picture=picture, select=chosen)
