"""Console windowを表示せずにGUI版を起動するWindows用ランチャー。"""

import subprocess
import sys
from pathlib import Path


if __name__ == "__main__":
    directory = Path(__file__).resolve().parent
    pythonw = directory / ".venv" / "Scripts" / "pythonw.exe"
    if pythonw.is_file() and Path(sys.prefix).resolve() != pythonw.parent.parent:
        subprocess.Popen([str(pythonw), str(directory / "AviUtlSubtitler.py")],
                         cwd=str(directory), creationflags=subprocess.CREATE_NO_WINDOW)
    else:
        from AviUtlSubtitler import launch_gui
        launch_gui()
