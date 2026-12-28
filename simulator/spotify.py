# SPDX-License-Identifier: MIT OR GPL-3.0-or-later
"""Read-only Spotify playback bridge for the SDL preview."""
import os
from pathlib import Path
import base64
import getpass
import hashlib
import io
import json
import secrets
import subprocess
import sys
import webbrowser
from urllib.error import HTTPError, URLError
from urllib.parse import urlencode, urlsplit
from urllib.request import Request, urlopen

from PIL import Image, ImageOps

PLAYER = "https://api.spotify.com/v1/me/player/currently-playing"
TOKEN = "https://accounts.spotify.com/api/token"


def request(url, *, form=None, token=None):
    headers = {"Authorization": "Bearer " + token} if token else {}
    data = urlencode(form).encode() if form else None
    with urlopen(Request(url, data, headers), timeout=12) as response:
        return {} if response.status == 204 else json.load(response)


def authorize(client, redirect):
    verifier = secrets.token_urlsafe(64)
    challenge = base64.urlsafe_b64encode(hashlib.sha256(verifier.encode()).digest())
    state = secrets.token_hex(24)
    params = dict(client_id=client, redirect_uri=redirect, response_type="code",
                  scope="user-read-currently-playing", state=state,
                  code_challenge_method="S256", code_challenge=challenge.decode().rstrip("="))
    url = "https://accounts.spotify.com/authorize?" + urlencode(params)
    if not webbrowser.open(url):
        print(url)
    if sys.platform == "darwin":
        dialog = ('display dialog "After signing in to Spotify, click Copy pairing response '
                  'on the callback page. Paste it here." with title "Vintage TV" '
                  'default answer "" with hidden answer')
        result = subprocess.run(["osascript", "-e", dialog, "-e", "text returned of result"],
                                stdout=subprocess.PIPE, text=True)
        if result.returncode:
            sys.exit("Pairing cancelled.")
        reply = json.loads(result.stdout)
    else:
        reply = json.loads(getpass.getpass("Paste the callback page's pairing response here: "))
    if not secrets.compare_digest(reply.get("state", ""), state):
        raise ValueError("Pairing state mismatch")
    return request(TOKEN, form=dict(grant_type="authorization_code", client_id=client,
                                    redirect_uri=redirect, code_verifier=verifier,
                                    code=reply["code"]))


def cover(url):
    if not url:
        return bytes(240 * 240)
    if urlsplit(url).scheme != "https" or urlsplit(url).hostname != "i.scdn.co":
        raise ValueError("Unexpected artwork host")
    with urlopen(url, timeout=12) as response:
        data = response.read(5_000_001)
    if len(data) > 5_000_000:
        raise ValueError("Oversized cover")
    with Image.open(io.BytesIO(data)) as image:
        return ImageOps.pad(image.convert("L"), (240, 240), Image.Resampling.LANCZOS).tobytes()


def playback(data):
    item = data.get("item") or {}
    if not item:
        return "No active track", "", ""
    album = item.get("album") or {}
    images = album.get("images") or item.get("images") or []
    image = min(images, key=lambda x: abs((x.get("width") or 0) - 300), default={})
    artist = ", ".join(a["name"] for a in item.get("artists", []))
    title = "Playing" if data.get("is_playing") else "Paused"
    title += " · " + " — ".join(filter(None, [artist, item.get("name")]))
    link = (item.get("external_urls") or {}).get("spotify", "")
    return title, link, image.get("url", "")


def packet(title, link, pixels):
    def field(value):
        return value.encode()[:255].decode(errors="ignore").encode().ljust(256, b"\0")
    return field(title if not link else "Spotify · " + title) + field(link) + pixels


def stream(process, client, tokens):
    previous = last_url = None
    while process.poll() is None:
        delay = 2
        try:
            try:
                data = request(PLAYER, token=tokens["access_token"])
            except HTTPError as error:
                if error.code != 401:
                    raise
                tokens.update(request(TOKEN, form=dict(grant_type="refresh_token",
                              client_id=client, refresh_token=tokens["refresh_token"])))
                data = request(PLAYER, token=tokens["access_token"])
            current = playback(data)
            if current != previous:
                title, link, url = current
                if url != last_url:
                    pixels = cover(url)
                    last_url = url
                process.stdin.write(packet(title, link, pixels))
                process.stdin.flush()
                print(title, link, flush=True)
                previous = current
        except HTTPError as error:
            if error.code in (400, 401, 403):
                raise
            delay = max(5, int(error.headers.get("Retry-After", "30")))
            print(f"Spotify HTTP {error.code}, retrying in {delay}s", file=sys.stderr)
        except (URLError, OSError, ValueError) as error:
            if isinstance(error, BrokenPipeError):
                break
            print(f"Playback unavailable ({type(error).__name__}), retrying", file=sys.stderr)
            delay = 15
        try:
            process.wait(timeout=delay)
        except subprocess.TimeoutExpired:
            pass


def main():
    if sys.argv[1:2] == ["--art"]:
        if len(sys.argv) != 3:
            sys.exit("Usage: ./simulate.sh --art image.jpg")
        path = Path(sys.argv[2])
        with Image.open(path) as image:
            pixels = ImageOps.pad(image.convert("L"), (240, 240), Image.Resampling.LANCZOS)
        with subprocess.Popen(["build/vintagetv", "--local"], stdin=subprocess.PIPE) as process:
            process.stdin.write(packet(path.name, "", pixels.tobytes()))
            process.stdin.flush()
            return process.wait()
    settings = {}
    if Path(".env").exists():
        for line in Path(".env").read_text().splitlines():
            key, _, value = line.partition("=")
            if key.strip() in ("SPOTIFY_APP_CLIENT_ID", "REDIRECT_URI"):
                settings[key.strip()] = value.strip().strip(chr(34) + chr(39))
    client = os.getenv("SPOTIFY_APP_CLIENT_ID") or settings.get("SPOTIFY_APP_CLIENT_ID")
    redirect = os.getenv("REDIRECT_URI") or settings.get("REDIRECT_URI")
    if not client or not redirect or not redirect.startswith("https://"):
        sys.exit("Set SPOTIFY_APP_CLIENT_ID and an HTTPS REDIRECT_URI in .env")
    tokens = authorize(client, redirect)
    with subprocess.Popen(["build/vintagetv", "--stream"], stdin=subprocess.PIPE) as process:
        try:
            stream(process, client, tokens)
        finally:
            if process.poll() is None:
                process.terminate()
    return process.returncode


if __name__ == "__main__":
    try:
        sys.exit(main())
    except HTTPError as error:
        sys.exit(f"Spotify HTTP {error.code}: check app registration and account access.")
    except (ValueError, KeyError, URLError, EOFError):
        sys.exit("Pairing failed. Check the callback response and network, then try again.")
