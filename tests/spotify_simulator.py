# SPDX-License-Identifier: MIT OR GPL-3.0-or-later
import io
import sys
from unittest.mock import patch
from PIL import Image
from simulator import spotify

url = "https://i.scdn.co/image/test"
item = {"name": "Song", "artists": [{"name": "Artist"}],
        "external_urls": {"spotify": "https://open.spotify.com/track/test"},
        "album": {"images": [{"width": 64, "url": "small"}, {"width": 300, "url": url}]}}
assert spotify.playback({}) == spotify.playback({"item": None}) == ("No active track", "", "")
assert spotify.playback({"item": item})[0].startswith("Paused")
title, link, chosen = spotify.playback({"item": item, "is_playing": True})
assert chosen == url
data = io.BytesIO()
Image.frombytes("L", (240, 240), bytes(range(0, 256, 17)) * 3600).save(data, "PNG")
data.seek(0)
with patch.object(spotify, "urlopen", return_value=data):
    pixels = spotify.cover(chosen)
    sys.stdout.buffer.write(spotify.packet(title, link, pixels))
    sys.stdout.buffer.write(spotify.packet("Paused", link, pixels))
    sys.stdout.buffer.write(spotify.packet("Next song", link + "2", pixels))
