"""Convert a selected batch of audio songs into one Forza soundtrack folder.
Supports MP3, WMA, WAV, FLAC, M4A, AAC, OGG, AIFF and other formats FFmpeg can decode.
Outputs Xbox-compatible WMA v8 (wmav2, 128kbps, 44.1kHz, stereo) for skip support."""
import glob
import os
import re
import shutil
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUILD = os.path.join(ROOT, "build")
MANIFEST = os.path.join(BUILD, "custom_music_selection.txt")
DEST = os.path.join(BUILD, "custom_music")
STAGING = DEST + ".new"
BACKUP = DEST + ".old"

# Audio extensions FFmpeg can decode (case-insensitive)
SUPPORTED_EXTS = {".mp3", ".wma", ".wav", ".flac", ".m4a", ".aac", ".ogg", ".aiff", ".aif", ".opus", ".alac"}


def ffmpeg_path():
    candidates = glob.glob(os.path.join(BUILD, "ffmpeg", "*", "bin", "ffmpeg.exe"))
    candidates += [os.path.join(BUILD, "ffmpeg", "ffmpeg.exe")]
    for candidate in candidates:
        if os.path.isfile(candidate):
            return candidate
    raise RuntimeError("FFmpeg is missing. Use Download FFmpeg & convert from the Custom music menu.")


def output_name(index, source):
    stem = os.path.splitext(os.path.basename(source))[0]
    stem = re.sub(r'[<>:"/\\|?*\x00-\x1f]', "_", stem).strip(" .") or "Track"
    return "{:04d} - {}.wma".format(index, stem[:100])


def is_supported(source):
    ext = os.path.splitext(source)[1].lower()
    return ext in SUPPORTED_EXTS


def main():
    with open(MANIFEST, "r", encoding="utf-8-sig") as manifest:
        sources = [line.strip() for line in manifest if line.strip()]
    if not sources:
        raise RuntimeError("No songs were selected.")
    if len(sources) > 500:
        raise RuntimeError("Forza supports at most 500 songs in this playlist.")
    
    # Filter to supported formats
    valid_sources = [s for s in sources if is_supported(s)]
    if not valid_sources:
        raise RuntimeError("No supported audio files selected. Supported: MP3, WMA, WAV, FLAC, M4A, AAC, OGG, AIFF, OPUS, ALAC")
    if len(valid_sources) != len(sources):
        skipped = len(sources) - len(valid_sources)
        print("Skipped {} unsupported file(s).".format(skipped), flush=True)
    
    ffmpeg = ffmpeg_path()
    shutil.rmtree(STAGING, ignore_errors=True)
    os.makedirs(STAGING)
    try:
        for index, source in enumerate(valid_sources, 1):
            if not os.path.isfile(source):
                raise RuntimeError("Selected song no longer exists: {}".format(source))
            target = os.path.join(STAGING, output_name(index, source))
            result = subprocess.run(
                [ffmpeg, "-hide_banner", "-loglevel", "error", "-nostdin", "-y", "-i", source,
                 "-map", "0:a:0", "-vn", "-c:a", "wmav2", "-b:a", "128k", "-ar", "44100", "-ac", "2",
                 "-f", "asf", target],
                stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
            )
            if result.returncode:
                raise RuntimeError("Could not convert {}:\n{}".format(source, result.stderr[-2500:]))
            print("progress: {}/{} songs".format(index, len(valid_sources)), flush=True)

        shutil.rmtree(BACKUP, ignore_errors=True)
        if os.path.isdir(DEST):
            os.replace(DEST, BACKUP)
        try:
            os.replace(STAGING, DEST)
        except Exception:
            if os.path.isdir(BACKUP) and not os.path.exists(DEST):
                os.replace(BACKUP, DEST)
            raise
        shutil.rmtree(BACKUP, ignore_errors=True)
        print("Converted {} songs into one skippable Forza playlist.".format(len(valid_sources)), flush=True)
    finally:
        shutil.rmtree(STAGING, ignore_errors=True)


if __name__ == "__main__":
    try:
        main()
    except Exception as error:
        print("Custom music conversion failed: {}".format(error), file=sys.stderr, flush=True)
        sys.exit(1)
