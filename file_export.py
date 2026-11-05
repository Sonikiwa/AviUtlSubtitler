"""Standalone file export, including compatibility with the original API."""
import math
from pathlib import Path

from subtitler_core import atomic_write, frame_rate, object_text, transcribe


def text_to_exo_hex(text):
    data = text.encode("utf-16le")[:4094]
    if len(data) >= 2 and 0xD800 <= int.from_bytes(data[-2:], "little") <= 0xDBFF:
        data = data[:-2]
    return data.ljust(4096, b"\0").hex()


def transcribe_and_generate_exo(file_path, output_filename, model_size="large-v3",
                                fps=30, log=print, *, start=0., end=None,
                                device="auto", offset=0., hotwords="", recover_speech=False):
    if Path(file_path).resolve() == Path(output_filename).resolve():
        raise ValueError("出力先に入力ファイルと同じパスは指定できません。")
    suffix = Path(output_filename).suffix.lower()
    if suffix not in (".object", ".exo"):
        raise ValueError("AviUtl2用には.object、旧AviUtl用には.exoを指定してください。")
    rate = frame_rate(fps)
    if not math.isfinite(offset) or offset < 0:
        raise ValueError("配置開始は0秒以上を指定してください。")
    captions, duration = transcribe(file_path, model_size, rate, log,
                                  start=start, end=end, device=device, hotwords=hotwords,
                                  recover_speech=recover_speech)
    first = round(offset * float(rate))
    if suffix == ".object":
        atomic_write(output_filename, object_text(captions, offset=first))
    else:
        lines = ["[exedit]", "width=1920", "height=1080", f"rate={rate.numerator}",
                 f"scale={rate.denominator}", f"length={first + math.ceil(duration * float(rate))}",
                 "audio_rate=44100", "audio_ch=2"]
        for index, c in enumerate(captions):
            lines += [f"[{index}]", f"start={first + c.start + 1}", f"end={first + c.end + 1}",
                      "layer=1", "overlay=1", "camera=0", f"[{index}.0]", "_name=テキスト",
                      "サイズ=50", "表示速度=0.0", "文字毎=1", f"text={text_to_exo_hex(c.text)}",
                      f"[{index}.1]", "_name=標準描画", "X=0.0", "Y=400.0", "Z=0.0",
                      "拡大率=100.00", "透明度=0.0", "回転=0.00", "blend=0"]
        atomic_write(output_filename, "\n".join(lines) + "\n", "cp932")
    log(f"完了: {output_filename} ({len(captions)}件)")
