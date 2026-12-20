import bisect
import datetime
import json
import re
import subprocess
import threading
import time
import urllib.parse
import urllib.request

import psutil
import serial
from serial.tools import list_ports

BAUD = 115200
INTERVAL = 0.3            
RP_VID = 0x2E8A           
LYRIC_OFFSET_MS = 0       

LRC_TAG = re.compile(r"\[(\d+):(\d+(?:\.\d+)?)\]")
lyrics_cache = {}         
pending = set()
lock = threading.Lock()


def find_port():
    for p in list_ports.comports():
        if p.vid == RP_VID:
            return p.device
    return None


def get_temp():
    try:
        sensors = psutil.sensors_temperatures()
    except Exception:
        return 0.0
    for name in ("k10temp", "coretemp", "zenpower", "cpu_thermal"):
        entries = sensors.get(name)
        if entries:
            for e in entries:
                if any(k in (e.label or "") for k in ("Tctl", "Package", "Tdie")):
                    return e.current
            return entries[0].current
    for entries in sensors.values():
        if entries:
            return entries[0].current
    return 0.0


def clean(s, n):
    # The OLED font is ASCII only, and ';' would break the line format
    s = s.replace(";", ",").replace("\n", " ").replace("\t", " ")
    s = s.encode("ascii", "replace").decode()
    return s[:n]


def get_spotify():
    empty = dict(artist="", title="", album="", playing=0, pos_ms=0, len_ms=0)
    try:
        r = subprocess.run(
            ["playerctl", "-p", "spotify", "metadata", "--format",
             "{{status}}\t{{artist}}\t{{title}}\t{{album}}\t{{position}}\t{{mpris:length}}"],
            capture_output=True, text=True, timeout=1,
        )
        if r.returncode != 0:
            return empty
        parts = r.stdout.rstrip("\n").split("\t")
        if len(parts) != 6:
            return empty
        status, artist, title, album, pos, length = parts
        try:
            pos_ms = int(pos) // 1000
            len_ms = int(length) // 1000
        except ValueError:
            pos_ms = len_ms = 0
        return dict(artist=artist, title=title, album=album,
                    playing=1 if status == "Playing" else 0,
                    pos_ms=pos_ms, len_ms=len_ms)
    except Exception:
        return empty



def http_json(url):
    req = urllib.request.Request(url, headers={"User-Agent": "macropad-stats/1.0"})
    with urllib.request.urlopen(req, timeout=5) as resp:
        return json.load(resp)


def fetch_synced(artist, title, album, dur_s):
    params = urllib.parse.urlencode({
        "artist_name": artist, "track_name": title,
        "album_name": album, "duration": dur_s,
    })
    try:
        data = http_json("https://lrclib.net/api/get?" + params)
        if data.get("syncedLyrics"):
            return data["syncedLyrics"]
    except urllib.error.HTTPError as e:
        if e.code != 404:
            raise
    q = urllib.parse.urlencode({"q": f"{artist} {title}"})
    for item in http_json("https://lrclib.net/api/search?" + q):
        if item.get("syncedLyrics"):
            return item["syncedLyrics"]
    return ""


def parse_lrc(text):
    entries = []
    for line in text.splitlines():
        tags = LRC_TAG.findall(line)
        if not tags:
            continue
        body = LRC_TAG.sub("", line).strip()
        for m, s in tags:
            entries.append((int((int(m) * 60 + float(s)) * 1000), body))
    entries.sort(key=lambda e: e[0])
    return [e[0] for e in entries], [e[1] for e in entries]


def ensure_lyrics(key, album, dur_s):
    with lock:
        if key in lyrics_cache or key in pending:
            return
        pending.add(key)

    def work():
        try:
            result = parse_lrc(fetch_synced(key[0], key[1], album, dur_s))
        except Exception:
            result = ([], [])
        with lock:
            lyrics_cache[key] = result
            pending.discard(key)

    threading.Thread(target=work, daemon=True).start()


def lyric_state(sp):
    """Returns (status, line): status 0 = none, 1 = loading, 2 = ok."""
    if not sp["title"]:
        return 0, ""
    key = (sp["artist"], sp["title"])
    ensure_lyrics(key, sp["album"], sp["len_ms"] // 1000)
    with lock:
        entry = lyrics_cache.get(key)
    if entry is None:
        return 1, ""
    times, texts = entry
    if not times:
        return 0, ""
    i = bisect.bisect_right(times, sp["pos_ms"] + LYRIC_OFFSET_MS) - 1
    return 2, (texts[i] if i >= 0 else "")


def build_line():
    cpu = psutil.cpu_percent(interval=None)
    ram = psutil.virtual_memory().percent
    temp = get_temp()
    now = datetime.datetime.now().strftime("%H:%M:%S")
    sp = get_spotify()
    lys, lyr = lyric_state(sp)
    return (f"CPU:{cpu:.0f};RAM:{ram:.0f};TEMP:{temp:.1f};TIME:{now};"
            f"PLAY:{sp['playing']};POS:{sp['pos_ms']};LEN:{sp['len_ms']};"
            f"ARTIST:{clean(sp['artist'], 60)};TITLE:{clean(sp['title'], 60)};"
            f"LYS:{lys};LYR:{clean(lyr, 63)}\n")

def handle_commands(ser):
    cmds = {"PLAYPAUSE": "play-pause", "NEXT": "next", "PREV": "previous"}
    while ser.in_waiting:
        line = ser.readline().decode(errors="ignore").strip()
        if line.startswith("CMD:") and line[4:] in cmds:
            subprocess.Popen(
                ["playerctl", "-p", "spotify", cmds[line[4:]]],
                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
            )

def main():
    psutil.cpu_percent(interval=None)
    ser = None
    while True:
        try:
            if ser is None:
                port = find_port()
                if port is None:
                    print("Macropad not found, retrying...")
                    time.sleep(2)
                    continue
                ser = serial.Serial(port, BAUD, timeout=1, write_timeout=1)
                print(f"Connected on {port}")
            handle_commands(ser)
            ser.write(build_line().encode())
            time.sleep(INTERVAL)
        except (serial.SerialException, OSError) as e:
            print(f"Serial error: {e}. Reconnecting...")
            try:
                if ser:
                    ser.close()
            except Exception:
                pass
            ser = None
            time.sleep(2)


if __name__ == "__main__":
    main()
