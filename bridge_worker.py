"""Private, file-based protocol used by the AviUtl2 plugin."""
import argparse
import sys
import traceback
from pathlib import Path

from subtitler_core import atomic_write, bridge_text, object_text, transcribe


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("input")
    parser.add_argument("output")
    parser.add_argument("--fps", required=True)
    parser.add_argument("--model", default="large-v3")
    parser.add_argument("--device", choices=("auto", "cpu", "cuda"), default="auto")
    parser.add_argument("--hotwords", default="", help="固有名詞・専門用語の認識ヒント")
    parser.add_argument("--recover-speech", action="store_true", help="無音判定による認識漏れを避ける")
    args = parser.parse_args()
    captions, _ = transcribe(args.input, args.model, args.fps,
                             log=lambda text: print(text, flush=True), device=args.device,
                             hotwords=args.hotwords, recover_speech=args.recover_speech)
    atomic_write(Path(args.output).with_suffix(".object"), object_text(captions))
    atomic_write(args.output, bridge_text(captions))


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8")
    sys.stderr.reconfigure(encoding="utf-8")
    try:
        main()
    except Exception:
        traceback.print_exc()
        sys.exit(1)
