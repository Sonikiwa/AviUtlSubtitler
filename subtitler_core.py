"""Transcription and AviUtl2 object serialization (no GUI dependencies)."""
from __future__ import annotations

import math
import os
import re
import tempfile
from dataclasses import dataclass
from fractions import Fraction
from pathlib import Path


@dataclass(frozen=True)
class Caption:
    start: int  # Zero based, inclusive, relative to the supplied audio.
    end: int
    text: str


class TranscriptionQualityError(Exception):
    """Recognition failed validation; never replace existing captions with it."""


def excessive_repetition(text):
    # Ignore whitespace/elongation marks so token boundaries cannot hide a loop.
    compact = re.sub(r"[\sー〜～、。,.!！?？…・]", "", text)
    compact = compact.translate(str.maketrans("ぁぃぅぇぉァィゥェォ", "あいうえおアイウエオ"))
    return bool(re.search(r"(.{1,12})\1{7,}", compact))


def frame_rate(value: str | float) -> Fraction:
    rate = Fraction(str(value))
    if rate <= 0:
        raise ValueError("FPSには0より大きい数値を指定してください。")
    return rate


def subtitle_spans(segment):
    """Use aligned words, retaining text and pauses in the original audio timeline."""
    words = getattr(segment, "words", None)
    if not words or any(not math.isfinite(w.start) or not math.isfinite(w.end)
                        or w.end < w.start for w in words):
        yield segment.start, segment.end, segment.text
        return
    group = []
    for word in words:
        timed = [w for w in group if w.end > w.start]
        if timed and word.end > word.start and (
                word.start - timed[-1].end >= .65 or
                word.end - timed[0].start > 6 or
                len("".join(w.word for w in group)) + len(word.word) > 42):
            yield timed[0].start, timed[-1].end, "".join(w.word for w in group)
            group = []
        group.append(word)
    if group:
        timed = [w for w in group if w.end > w.start]
        if timed:
            yield timed[0].start, timed[-1].end, "".join(w.word for w in group)
        else:
            yield segment.start, segment.end, "".join(w.word for w in group)


def caption_frames(segments, fps, duration: float, log=None) -> list[Caption]:
    fps = float(frame_rate(fps))
    limit = max(1, round(duration * fps))
    captions = []
    previous_end = -1
    for segment in segments:
        for start_time, end_time, original_text in subtitle_spans(segment):
            text = " ".join(original_text.split()).replace("\x00", "")
            if not text or not math.isfinite(start_time) or not math.isfinite(end_time):
                continue
            start = max(previous_end + 1, 0, math.floor(start_time * fps + 1e-7))
            end = min(limit - 1, math.ceil(end_time * fps - 1e-7) - 1)
            if end < start:
                continue
            captions.append(Caption(start, end, text))
            previous_end = end
            if log:
                log(f"[{start / fps:.2f}s → {(end + 1) / fps:.2f}s] {text}")
    return captions


def transcribe(file_path, model_size="large-v3", fps=30, log=print, *,
               device="auto", start=0.0, end=None, prompt="", hotwords="", recover_speech=False):
    frame_rate(fps)
    if not math.isfinite(start) or start < 0 or (end is not None and
            (not math.isfinite(end) or end <= start)):
        raise ValueError("開始は0秒以上、終了は開始より後にしてください。")
    from faster_whisper import WhisperModel
    from faster_whisper.audio import decode_audio
    import numpy as np

    log("音声を読み込んでいます...")
    # decode_audio accepts Unicode paths and does not require an external ffmpeg.
    audio = decode_audio(str(file_path), sampling_rate=16000)
    if start >= len(audio) / 16000:
        raise ValueError("開始位置が音声の長さを超えています。")
    audio = audio[round(start * 16000):None if end is None else round(end * 16000)]
    duration = len(audio) / 16000
    if not len(audio):
        raise ValueError("選択範囲に音声がありません。")
    if float(np.max(np.abs(audio))) < 1e-6:
        log("選択範囲は無音です。字幕は追加しません。")
        return [], duration
    actual_device = device
    if device == "auto":
        import ctranslate2
        actual_device = "cuda" if ctranslate2.get_cuda_device_count() else "cpu"
    log(f"モデル {model_size} を読み込んでいます ({actual_device})...")
    model_cache = str(Path(__file__).resolve().parent / "models")
    options = dict(language="ja", vad_filter=not recover_speech, word_timestamps=True,
                   beam_size=8, patience=1.2, temperature=(0.0, 0.2, 0.4, 0.6),
                   chunk_length=15, repetition_penalty=1.1, no_repeat_ngram_size=4,
                   condition_on_previous_text=False, hallucination_silence_threshold=None,
                   initial_prompt=prompt or None, hotwords=hotwords or None)
    if recover_speech:
        options["no_speech_threshold"] = None
        options["chunk_length"] = 15
        options["repetition_penalty"] = 1.1
        options["no_repeat_ngram_size"] = 4
        options["temperature"] = (0.0, 0.2, 0.4, 0.6)
        log("認識漏れ対策: 無音判定による音声の除外をせず再認識します。")
    else:
        options["vad_parameters"] = dict(threshold=.35, min_speech_duration_ms=0,
                                         speech_pad_ms=400)

    def recognize(model):
        log("15秒単位で文字起こししています（繰り返し抑制・単語時刻推定あり）。")
        for attempt in range(2):
            current_options = dict(options)
            if attempt:
                # A prompt-induced loop can otherwise recur in every audio window.
                current_options.update(chunk_length=10, initial_prompt=None, hotwords=None)
            segments, _ = model.transcribe(audio, **current_options)
            collected = []
            suspicious = False
            for segment in segments:
                word_text = "".join(w.word for w in (getattr(segment, "words", None) or []))
                if excessive_repetition(segment.text) or excessive_repetition(word_text):
                    suspicious = True
                    break
                collected.append(segment)
            suspicious = suspicious or excessive_repetition("".join(s.text for s in collected))
            if suspicious:
                if not attempt:
                    log("異常な繰り返しを検出しました。用語ヒントを外し、10秒単位で再認識します。")
                    continue
                raise TranscriptionQualityError(
                    "再認識でも異常な繰り返しが残りました。字幕は出力しません。"
                    "範囲を発話ごとに短くして再実行してください。")
            return caption_frames(collected, fps, duration, log)

    try:
        model = WhisperModel(model_size, device=actual_device, download_root=model_cache,
                             compute_type="float16" if actual_device == "cuda" else "int8")
        # CUDA libraries can fail only when iteration starts; include it in fallback.
        captions = recognize(model)
    except (RuntimeError, ValueError):
        if device != "auto" or actual_device != "cuda":
            raise
        log("GPUを使用できないためCPUで再実行します。")
        model = WhisperModel(model_size, device="cpu", compute_type="int8", download_root=model_cache)
        captions = recognize(model)
    return captions, duration


def atomic_write(path, text, encoding="utf-8"):
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    fd, temporary = tempfile.mkstemp(dir=path.parent, prefix=path.name + ".", suffix=".tmp")
    try:
        with os.fdopen(fd, "w", encoding=encoding, newline="\r\n") as stream:
            stream.write(text)
        os.replace(temporary, path)
    finally:
        Path(temporary).unlink(missing_ok=True)


def object_text(captions, *, offset=0, layer=0, y=400):
    lines = []
    for index, caption in enumerate(captions):
        # The native format uses literal \n escapes in text field values.
        text = caption.text.replace("\\", "\\\\").replace("\r", "").replace("\n", "\\n")
        lines += [f"[{index}]", f"layer={layer}",
                  f"frame={caption.start + offset},{caption.end + offset}",
                  f"[{index}.0]", "effect.name=テキスト", "サイズ=50.00",
                  "文字揃え=中央揃え[中]",
                  "文字毎に個別オブジェクト=1", "オブジェクトの長さを自動調節=0", f"テキスト={text}",
                  f"[{index}.1]", "effect.name=標準描画", f"Y={y:.2f}"]
    return "\n".join(lines) + "\n"


def bridge_text(captions):
    return "".join(f"{c.start}\t{c.end}\t{' '.join(c.text.split())}\n" for c in captions)
