import configparser
import tempfile
import unittest
from fractions import Fraction
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

from AviUtlSubtitler import SubtitlerApp
from file_export import text_to_exo_hex, transcribe_and_generate_exo
from subtitler_core import Caption, atomic_write, bridge_text, caption_frames, frame_rate, object_text


class SubtitleTests(unittest.TestCase):
    def test_repetition_detection_and_normal_repeated_words(self):
        from subtitler_core import excessive_repetition
        for text in ("う" * 20, "う" + "ぅ" * 40, "あ " * 30, "ありがとう" * 9):
            self.assertTrue(excessive_repetition(text))
        for text in ("うわぁ！助けて！", "念入りに念入りに念入りに", "本当にこの試合何もしていない"):
            self.assertFalse(excessive_repetition(text))

    def test_bad_recognition_is_retried_without_hints(self):
        import numpy as np
        from subtitler_core import transcribe
        with patch("faster_whisper.audio.decode_audio", return_value=np.ones(16000, dtype=np.float32)), \
                patch("faster_whisper.WhisperModel") as constructor:
            model = constructor.return_value
            model.transcribe.side_effect = [
                (iter([SimpleNamespace(start=0., end=1., text="ぅ" * 40, words=None)]), None),
                (iter([SimpleNamespace(start=0., end=1., text="助けて", words=None)]), None)]
            captions, _ = transcribe("mock.wav", device="cpu", log=lambda _: None, hotwords="リヴァイ")
            self.assertEqual(captions, [Caption(0, 29, "助けて")])
            retry = model.transcribe.call_args.kwargs
            self.assertIsNone(retry["hotwords"])
            self.assertIsNone(retry["initial_prompt"])
            self.assertEqual(retry["chunk_length"], 10)

    def test_repeated_failure_cannot_replace_existing_output(self):
        import numpy as np
        from subtitler_core import TranscriptionQualityError
        with tempfile.TemporaryDirectory() as directory:
            target = Path(directory) / "captions.object"
            atomic_write(target, "existing subtitles")
            with patch("faster_whisper.audio.decode_audio", return_value=np.ones(16000, dtype=np.float32)), \
                    patch("faster_whisper.WhisperModel") as constructor:
                constructor.return_value.transcribe.side_effect = [
                    (iter([SimpleNamespace(start=0., end=1., text="ぅ" * 40, words=None)]), None)
                    for _ in range(2)]
                with self.assertRaises(TranscriptionQualityError):
                    transcribe_and_generate_exo("mock.wav", target, device="cpu", log=lambda _: None)
            self.assertEqual(target.read_text(), "existing subtitles")

    def test_repetition_across_short_segments_is_retried(self):
        import numpy as np
        from subtitler_core import transcribe
        with patch("faster_whisper.audio.decode_audio", return_value=np.ones(16000, dtype=np.float32)), \
                patch("faster_whisper.WhisperModel") as constructor:
            model = constructor.return_value
            model.transcribe.side_effect = [
                (iter([SimpleNamespace(start=i / 10, end=(i + 1) / 10, text="ぅぅ", words=None)
                       for i in range(8)]), None),
                (iter([SimpleNamespace(start=0., end=1., text="助けて", words=None)]), None)]
            captions, _ = transcribe("mock.wav", device="cpu", log=lambda _: None)
            self.assertEqual(captions, [Caption(0, 29, "助けて")])
            self.assertEqual(model.transcribe.call_count, 2)

    def test_recovery_mode_does_not_discard_audio_as_silence(self):
        import numpy as np
        from subtitler_core import transcribe
        for recovery in (False, True):
            with patch("faster_whisper.audio.decode_audio", return_value=np.ones(16000, dtype=np.float32)), \
                    patch("faster_whisper.WhisperModel") as constructor:
                constructor.return_value.transcribe.return_value = (iter([
                    SimpleNamespace(start=0., end=1., text="短い声", words=None)]), None)
                captions, duration = transcribe("mock.wav", device="cpu", log=lambda _: None,
                    recover_speech=recovery, hotwords="人名、ゲーム用語")
                options = constructor.return_value.transcribe.call_args.kwargs
                self.assertEqual(options["vad_filter"], not recovery)
                self.assertIsNone(options["hallucination_silence_threshold"])
                self.assertTrue(options["word_timestamps"])
                self.assertEqual(options["hotwords"], "人名、ゲーム用語")
                if recovery:
                    self.assertIsNone(options["no_speech_threshold"])
                    self.assertEqual(options["chunk_length"], 15)
                    self.assertEqual(options["no_repeat_ngram_size"], 4)
                else:
                    self.assertEqual(options["vad_parameters"]["threshold"], .35)
                self.assertEqual(captions, [Caption(0, 29, "短い声")])

    def test_word_alignment_trims_coarse_segment_edges(self):
        segment = SimpleNamespace(start=0., end=5., text="こんにちは世界",
            words=[SimpleNamespace(start=.7, end=1.1, word="こんにちは"),
                   SimpleNamespace(start=1.1, end=1.4, word="世界")])
        self.assertEqual(caption_frames([segment], 60, 5), [Caption(42, 83, "こんにちは世界")])

    def test_internal_pause_is_not_covered_by_subtitle(self):
        segment = SimpleNamespace(start=0., end=5., text="最初。次。",
            words=[SimpleNamespace(start=.2, end=.8, word="最初。"),
                   SimpleNamespace(start=2., end=2.5, word="次。")])
        self.assertEqual(caption_frames([segment], 30, 5),
                         [Caption(6, 23, "最初。"), Caption(60, 74, "次。")])

    def test_word_times_and_vad_gaps_remain_in_original_timeline(self):
        segment = SimpleNamespace(start=100., end=105., text="再開",
            words=[SimpleNamespace(start=101.2, end=101.7, word="再開")])
        result = caption_frames([segment], "30000/1001", 110)
        self.assertGreater(result[0].start, 3000)
        self.assertLess(result[0].end, 3050)

    def test_zero_duration_punctuation_keeps_text(self):
        segment = SimpleNamespace(start=0., end=3., text="声。",
            words=[SimpleNamespace(start=.5, end=1., word="声"),
                   SimpleNamespace(start=1., end=1., word="。")])
        self.assertEqual(caption_frames([segment], 30, 3), [Caption(15, 29, "声。")])

    def test_invalid_word_times_fall_back_to_segment(self):
        segment = SimpleNamespace(start=0., end=1., text="残す",
            words=[SimpleNamespace(start=float("nan"), end=1., word="残す")])
        self.assertEqual(caption_frames([segment], 30, 2), [Caption(0, 29, "残す")])

    def test_zero_duration_prefix_does_not_pull_start_back(self):
        segment = SimpleNamespace(start=0., end=10., text="「声",
            words=[SimpleNamespace(start=0., end=0., word="「"),
                   SimpleNamespace(start=5., end=6., word="声")])
        self.assertEqual(caption_frames([segment], 30, 10), [Caption(150, 179, "「声")])

    def test_frame_boundaries_overlap_and_empty_segments(self):
        segments = [SimpleNamespace(start=0, end=1, text=" 日本語 "),
                    SimpleNamespace(start=.9, end=2, text="次の字幕"),
                    SimpleNamespace(start=2, end=3, text="  "),
                    SimpleNamespace(start=9.9, end=11, text="末尾")]
        self.assertEqual(caption_frames(segments, 30, 10),
                         [Caption(0, 29, "日本語"), Caption(30, 59, "次の字幕"), Caption(297, 299, "末尾")])

    def test_fractional_rate_and_invalid_rate(self):
        self.assertEqual(frame_rate("30000/1001"), Fraction(30000, 1001))
        for bad in ("0", "-1", "nan", "inf", "x"):
            with self.assertRaises(ValueError):
                frame_rate(bad)

    def test_native_object_format_matches_real_aviutl2_aliases(self):
        parser = configparser.ConfigParser(interpolation=None)
        parser.read_string(object_text([Caption(10, 29, "こんにちは😀"), Caption(30, 59, "続き")], offset=100))
        self.assertEqual(parser.sections(), ["0", "0.0", "0.1", "1", "1.0", "1.1"])
        self.assertEqual(parser["0"]["frame"], "110,129")
        self.assertEqual(parser["0.0"]["effect.name"], "テキスト")
        self.assertEqual(parser["0.0"]["テキスト"], "こんにちは😀")
        self.assertEqual(parser["0.1"]["effect.name"], "標準描画")

    def test_serializers_do_not_inject_alias_sections(self):
        text = "声\\名前\n[Object.0]\nサイズ=1"
        rendered = object_text([Caption(0, 1, text)])
        self.assertNotIn("\n[Object.0]", rendered)
        self.assertIn("声\\\\名前\\n[Object.0]\\nサイズ=1", rendered)
        self.assertEqual(bridge_text([Caption(0, 1, text)]), "0\t1\t声\\名前 [Object.0] サイズ=1\n")

    def test_exo_utf16_terminator_and_surrogate_boundaries(self):
        data = bytes.fromhex(text_to_exo_hex("あ" * 2046 + "😀"))
        self.assertEqual(len(data), 4096)
        self.assertEqual(data.decode("utf-16le").rstrip("\0"), "あ" * 2046)

    def test_export_formats_and_offsets(self):
        with tempfile.TemporaryDirectory() as directory:
            for suffix in (".object", ".exo"):
                target = Path(directory) / ("字幕" + suffix)
                with patch("file_export.transcribe", return_value=([Caption(0, 29, "試験")], 1)):
                    transcribe_and_generate_exo("input.wav", target, fps="30000/1001", offset=10,
                                               log=lambda _: None)
                content = target.read_text(encoding="utf-8" if suffix == ".object" else "cp932")
                if suffix == ".object":
                    self.assertIn("frame=300,329", content)
                else:
                    self.assertIn("rate=30000\nscale=1001", content)
                    self.assertIn("start=301\nend=330", content)
                    self.assertIn("_name=標準描画", content)

    def test_failure_does_not_replace_existing_output(self):
        with tempfile.TemporaryDirectory() as directory:
            target = Path(directory) / "字幕.object"
            atomic_write(target, "existing")
            with patch("file_export.transcribe", side_effect=RuntimeError("GPU failed")):
                with self.assertRaises(RuntimeError):
                    transcribe_and_generate_exo("input.wav", target)
            self.assertEqual(target.read_text(), "existing")
            self.assertEqual(len(list(Path(directory).iterdir())), 1)

    def test_gui_worker_preserves_error_for_main_thread(self):
        import queue
        app = SubtitlerApp.__new__(SubtitlerApp)
        app.events = queue.Queue()
        with patch("AviUtlSubtitler.transcribe_and_generate_exo", side_effect=RuntimeError("test error")):
            app._run("input.wav", "out.object", "base", 30)
        self.assertEqual(app.events.get()[0], "log")
        self.assertEqual(app.events.get(), ("finish", (False, "test error", "out.object")))


if __name__ == "__main__":
    unittest.main()
