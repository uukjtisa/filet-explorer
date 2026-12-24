"""Writes publish/mods/terminal-browser-tabs.wh.cpp from the Terminal tab mod used
here. Only the header, the names and the logging differ."""
import re
from pathlib import Path

root = Path(__file__).resolve().parent.parent
code = (root / "explorer/mod/filet-terminal-tabs.wh.cpp").read_text(encoding="utf-8").replace("\r\n", "\n")
head = (root / "publish/terminal-header.txt").read_text(encoding="utf-8").replace("\r\n", "\n")

code = code[code.index("#include <windhawk_utils.h>"):]
code, cut = re.subn(r"// Written only while %TEMP%.*?\nvoid Note\(.*?\n}\n\n?", "", code, flags=re.S)
assert cut == 1, "the logging moved"
code = code.replace("Note(L", "Wh_Log(L").replace("FiletTerminalTabStrip", "TerminalBrowserTabsPost").replace("FiletTerminal.", "TerminalBrowserTabs.")
assert "Note(" not in code and "ilet" not in code, "something of this project is left in"
(root / "publish/mods/terminal-browser-tabs.wh.cpp").write_text(head.rstrip() + "\n\n" + code, encoding="utf-8", newline="\n")
