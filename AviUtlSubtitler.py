from __future__ import annotations

import argparse
import queue
import threading
import traceback
from collections.abc import Callable
from pathlib import Path


LogFunction = Callable[[str], None]


from file_export import text_to_exo_hex, transcribe_and_generate_exo
from subtitler_core import frame_rate


class SubtitlerApp:
    VIDEO_TYPES = [
        ("動画・音声ファイル", "*.mp4 *.mkv *.avi *.mov *.webm *.mp3 *.wav *.m4a *.aac *.flac"),
        ("すべてのファイル", "*.*"),
    ]

    def __init__(self, root) -> None:
        import tkinter as tk
        from tkinter import ttk

        self.root = root
        self.root.title("AviUtl2 テロップ作成")
        self.root.geometry("820x620")
        self.root.minsize(620, 420)

        self.events = queue.Queue()
        self.start_var = tk.StringVar(value="0")
        self.end_var = tk.StringVar()
        self.hotwords_var = tk.StringVar()
        self.input_var = tk.StringVar()
        self.output_var = tk.StringVar()
        self.model_var = tk.StringVar(value="large-v3")
        self.fps_var = tk.StringVar(value="30")
        self.status_var = tk.StringVar(value="入力ファイルを選択してください。")

        frame = ttk.Frame(root, padding=16)
        frame.pack(fill="both", expand=True)
        frame.columnconfigure(1, weight=1)
        frame.rowconfigure(7, weight=1)

        ttk.Label(frame, text="入力ファイル").grid(row=0, column=0, sticky="w", pady=5)
        ttk.Entry(frame, textvariable=self.input_var).grid(row=0, column=1, sticky="ew", padx=8)
        ttk.Button(frame, text="選択...", command=self.choose_input).grid(row=0, column=2)

        ttk.Label(frame, text="出力字幕").grid(row=1, column=0, sticky="w", pady=5)
        ttk.Entry(frame, textvariable=self.output_var).grid(row=1, column=1, sticky="ew", padx=8)
        ttk.Button(frame, text="選択...", command=self.choose_output).grid(row=1, column=2)

        options = ttk.Frame(frame)
        options.grid(row=2, column=0, columnspan=3, sticky="w", pady=(8, 4))
        ttk.Label(options, text="モデル").pack(side="left")
        ttk.Combobox(
            options,
            textvariable=self.model_var,
            values=("large-v3", "medium", "small", "base"),
            width=14,
        ).pack(side="left", padx=(8, 24))
        ttk.Label(options, text="FPS").pack(side="left")
        ttk.Entry(options, textvariable=self.fps_var, width=8).pack(side="left", padx=8)

        ranges = ttk.Frame(frame)
        ranges.grid(row=3, column=0, columnspan=3, sticky="w", pady=6)
        ttk.Label(ranges, text="開始（秒）").pack(side="left")
        ttk.Entry(ranges, textvariable=self.start_var, width=12).pack(side="left", padx=8)
        ttk.Label(ranges, text="終了（秒・空欄で最後まで）").pack(side="left")
        ttk.Entry(ranges, textvariable=self.end_var, width=12).pack(side="left", padx=8)
        hints = ttk.Frame(frame)
        hints.grid(row=4, column=0, columnspan=3, sticky="ew")
        hints.columnconfigure(1, weight=1)
        ttk.Label(hints, text="用語ヒント").grid(row=0, column=0)
        ttk.Entry(hints, textvariable=self.hotwords_var).grid(row=0, column=1, sticky="ew", padx=8)

        self.run_button = ttk.Button(frame, text="テロップを作成", command=self.start)
        self.run_button.grid(row=5, column=0, columnspan=3, pady=10)
        ttk.Label(frame, textvariable=self.status_var).grid(row=6, column=0, columnspan=3, sticky="w")

        log_frame = ttk.Frame(frame)
        log_frame.grid(row=7, column=0, columnspan=3, sticky="nsew", pady=(6, 0))
        log_frame.columnconfigure(0, weight=1)
        log_frame.rowconfigure(0, weight=1)
        self.log_widget = tk.Text(log_frame, height=12, state="disabled", wrap="word")
        scrollbar = ttk.Scrollbar(log_frame, orient="vertical", command=self.log_widget.yview)
        self.log_widget.configure(yscrollcommand=scrollbar.set)
        self.log_widget.grid(row=0, column=0, sticky="nsew")
        scrollbar.grid(row=0, column=1, sticky="ns")
        self.root.after(100, self.poll_events)

    def choose_input(self) -> None:
        from tkinter import filedialog

        selected = filedialog.askopenfilename(title="動画・音声ファイルを選択", filetypes=self.VIDEO_TYPES)
        if selected:
            self.input_var.set(selected)
            if not self.output_var.get():
                self.output_var.set(str(Path(selected).with_suffix(".object")))

    def choose_output(self) -> None:
        from tkinter import filedialog

        initial = self.output_var.get() or "subtitles.object"
        selected = filedialog.asksaveasfilename(
            title="字幕ファイルの保存先を選択",
            defaultextension=".object",
            filetypes=[("AviUtl2 オブジェクト", "*.object"), ("旧AviUtl EXO", "*.exo")],
            initialfile=Path(initial).name,
            initialdir=str(Path(initial).parent) if Path(initial).parent != Path(".") else None,
        )
        if selected:
            self.output_var.set(selected)

    def append_log(self, message: str) -> None:
        self.events.put(("log", message))

    def poll_events(self) -> None:
        while True:
            try:
                kind, value = self.events.get_nowait()
            except queue.Empty:
                break
            if kind == "finish":
                self._finish(*value)
            else:
                self.log_widget.configure(state="normal")
                self.log_widget.insert("end", value + "\n")
                self.log_widget.see("end")
                self.log_widget.configure(state="disabled")
        self.root.after(100, self.poll_events)

    def start(self) -> None:
        from tkinter import messagebox

        input_path = self.input_var.get().strip()
        output_path = self.output_var.get().strip()
        if not input_path or not Path(input_path).is_file():
            messagebox.showwarning("入力エラー", "存在する入力ファイルを選択してください。")
            return
        if not output_path:
            messagebox.showwarning("入力エラー", "出力先を指定してください。")
            return
        try:
            fps = frame_rate(self.fps_var.get())
            start = float(self.start_var.get())
            end = float(self.end_var.get()) if self.end_var.get().strip() else None
            import math
            if not math.isfinite(start) or start < 0 or (end is not None and (not math.isfinite(end) or end <= start)):
                raise ValueError
        except (ValueError, ZeroDivisionError):
            messagebox.showwarning("入力エラー", "FPSは正数、開始は0秒以上、終了は開始より後を入力してください。")
            return

        if Path(input_path).resolve() == Path(output_path).resolve():
            messagebox.showwarning("入力エラー", "入力と出力には異なるファイルを指定してください。")
            return
        if Path(output_path).exists() and not messagebox.askyesno("上書き確認", f"上書きしますか？\n{output_path}"):
            return
        Path(output_path).parent.mkdir(parents=True, exist_ok=True)
        self.run_button.configure(state="disabled")
        self.status_var.set("処理中です。しばらくお待ちください...")
        self.append_log("-" * 50)
        threading.Thread(
            target=self._run,
            args=(input_path, output_path, self.model_var.get().strip(), fps, start, end, self.hotwords_var.get()),
            daemon=True,
        ).start()

    def _run(self, input_path: str, output_path: str, model: str, fps, start=0., end=None, hotwords="") -> None:
        try:
            transcribe_and_generate_exo(input_path, output_path, model, fps, self.append_log, start=start, end=end, hotwords=hotwords)
        except Exception as error:
            self.append_log(traceback.format_exc())
            self.events.put(("finish", (False, str(error), output_path)))
        else:
            self.events.put(("finish", (True, "", output_path)))

    def _finish(self, success: bool, error: str, output_path: str) -> None:
        from tkinter import messagebox

        self.run_button.configure(state="normal")
        if success:
            self.status_var.set("テロップの作成が完了しました。")
            messagebox.showinfo("完了", f"字幕ファイルを作成しました。\n\n{output_path}")
        else:
            self.status_var.set("エラーが発生しました。下のログを確認してください。")
            messagebox.showerror("エラー", f"処理に失敗しました。\n\n{error}")


def launch_gui() -> None:
    import tkinter as tk

    root = tk.Tk()
    SubtitlerApp(root)
    root.mainloop()


def main() -> None:
    parser = argparse.ArgumentParser(description="動画・音声からAviUtl2用.object字幕を作成します。")
    parser.add_argument("input", nargs="?", help="入力する動画・音声ファイル")
    parser.add_argument("output", nargs="?", help="出力する.object（AviUtl2）または.exo（旧AviUtl）")
    parser.add_argument("--model", default="large-v3", help="Whisperモデル名")
    parser.add_argument("--fps", default="30", help="プロジェクトのFPS")
    parser.add_argument("--start", type=float, default=0., help="入力の開始秒")
    parser.add_argument("--end", type=float, help="入力の終了秒（省略で最後まで）")
    parser.add_argument("--offset", type=float, default=0., help="字幕の配置開始秒")
    parser.add_argument("--device", choices=("auto", "cpu", "cuda"), default="auto")
    parser.add_argument("--hotwords", default="", help="固有名詞・専門用語の認識ヒント")
    parser.add_argument("--recover-speech", action="store_true", help="無音判定を使わず認識漏れを再確認")
    args = parser.parse_args()

    if args.input or args.output:
        if not args.input or not args.output:
            parser.error("コマンドライン実行では input と output の両方が必要です。")
        transcribe_and_generate_exo(args.input, args.output, args.model, args.fps, start=args.start, end=args.end, offset=args.offset, device=args.device, hotwords=args.hotwords, recover_speech=args.recover_speech)
    else:
        launch_gui()


if __name__ == "__main__":
    main()
