"""Fetch and verify the LGPL shared FFmpeg build used for custom soundtracks."""
import hashlib
import os
import shutil
import subprocess
import sys
import urllib.request
import zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BASE = "https://github.com/FFmpeg-Builds/FFmpeg-Builds/releases/download/autobuild-2026-12-15-12-47"
ARCHIVE = "ffmpeg-n9.1-36-g6a99270c64-win64-lgpl-shared-9.1.zip"
MANIFEST_SHA256 = "31b92f2b273ba06dd96b8b07797367b78ec35364c36763c48164701d63942ede"
DEST = os.path.join(ROOT, "build", "ffmpeg")


def sha256(path):
    digest = hashlib.sha256()
    with open(path, "rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def download(url, path, total_mb=None, show_progress=True):
    request = urllib.request.Request(url, headers={"User-Agent": "Redline-Recompiled"})
    try:
        with urllib.request.urlopen(request, timeout=60) as response, open(path, "wb") as output:
            length = int(response.headers.get("Content-Length", "0"))
            expected = max(1, (length + (1 << 20) - 1) // (1 << 20)) if length else (total_mb or 1)
            received = 0
            while True:
                block = response.read(1024 * 1024)
                if not block:
                    break
                output.write(block)
                received += len(block)
                if show_progress:
                    print("progress: {}/{} MB".format(min(received >> 20, expected), expected), flush=True)
    except Exception:
        try:
            os.remove(path)
        except OSError:
            pass
        system_root = os.environ.get("SystemRoot", r"C:\Windows")
        curl = os.path.join(system_root, "System32", "curl.exe")
        if not os.path.isfile(curl):
            raise RuntimeError("HTTPS download failed and Windows curl.exe is unavailable.")
        result = subprocess.run([curl, "-fsSL", "--retry", "2", "--ssl-no-revoke", "-o", path, url],
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        if result.returncode:
            raise RuntimeError("Windows curl could not download the file: {}".format(result.stderr[-1200:]))
        if show_progress:
            size_mb = max(1, (os.path.getsize(path) + (1 << 20) - 1) // (1 << 20))
            print("progress: {}/{} MB".format(size_mb, size_mb), flush=True)


def main():
    os.makedirs(os.path.dirname(DEST), exist_ok=True)
    existing = []
    if os.path.isdir(DEST):
        for current, _, files in os.walk(DEST):
            if "ffmpeg.exe" in files:
                existing.append(os.path.join(current, "ffmpeg.exe"))
    if existing:
        print("FFmpeg is already available at {}".format(existing[0]), flush=True)
        return

    manifest = os.path.join(ROOT, "build", "ffmpeg-checksums.sha256")
    archive_path = os.path.join(ROOT, "build", ARCHIVE)
    staging = os.path.join(ROOT, "build", "ffmpeg-extracting")
    try:
        print("Downloading the FFmpeg checksum manifest...", flush=True)
        download(BASE + "/checksums.sha256", manifest, show_progress=False)
        if sha256(manifest) != MANIFEST_SHA256:
            raise RuntimeError("The FFmpeg checksum manifest failed verification.")
        with open(manifest, "r", encoding="utf-8") as source:
            expected = next((line.split()[0] for line in source if ARCHIVE in line), None)
        if not expected or len(expected) != 64:
            raise RuntimeError("The verified checksum manifest does not contain the expected FFmpeg archive.")

        print("Downloading FFmpeg (about 79 MB)...", flush=True)
        download(BASE + "/" + ARCHIVE, archive_path, 79)
        if sha256(archive_path) != expected.lower():
            raise RuntimeError("The FFmpeg archive failed SHA-256 verification; it was discarded.")

        shutil.rmtree(staging, ignore_errors=True)
        os.makedirs(staging)
        with zipfile.ZipFile(archive_path) as bundle:
            root = os.path.abspath(staging) + os.sep
            for member in bundle.infolist():
                target = os.path.abspath(os.path.join(staging, member.filename))
                if not target.startswith(root):
                    raise RuntimeError("The FFmpeg archive contains an unsafe path.")
            bundle.extractall(staging)
        if not any("ffmpeg.exe" in files for _, _, files in os.walk(staging)):
            raise RuntimeError("The verified archive did not contain ffmpeg.exe.")
        shutil.rmtree(DEST, ignore_errors=True)
        os.replace(staging, DEST)
        print("FFmpeg is ready under build\\ffmpeg.", flush=True)
    finally:
        for path in (manifest, archive_path):
            try:
                os.remove(path)
            except OSError:
                pass
        shutil.rmtree(staging, ignore_errors=True)


if __name__ == "__main__":
    try:
        main()
    except Exception as error:
        print("FFmpeg download failed: {}".format(error), file=sys.stderr, flush=True)
        sys.exit(1)
