"""mkconsole.py - puts tools/console.py into the program: writes src/console_py.c"""
import json, pathlib
here = pathlib.Path(__file__).parent
lines = (here / "console.py").read_text(encoding="utf-8").splitlines()
text = "/* console_py.c - made by tools/mkconsole.py from tools/console.py: change that one */\nextern const char console_py[];\nconst char console_py[] =\n"
text += "\n".join("    " + json.dumps(line + "\n") for line in lines) + ";\n"
(here.parent / "src" / "console_py.c").write_text(text, encoding="utf-8")
