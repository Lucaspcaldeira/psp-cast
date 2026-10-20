"""Mixer do som do PSP: cada fonte (canal sceAudio 0-7, SRC, Output2) tem sua fila;
o callback da placa de som mistura todas a 44,1 kHz.

A latencia fica entre PRIME e MAX_BUF. Os relogios do PSP e do PC andam em
ritmos levemente diferentes; quando a fila passa de MAX_BUF o excesso antigo e
descartado, e quando esvazia a fonte volta a tocar com REPRIME na fila (menor
que PRIME, para um soluco nao virar uma pausa longa).
"""
from __future__ import annotations

import collections
import threading
import time

import numpy as np
import sounddevice as sd

OUT_RATE = 44100
PRIME = int(0.08 * OUT_RATE)     # fonte nova comeca a tocar com 80 ms na fila
REPRIME = int(0.04 * OUT_RATE)   # depois de secar, volta com 40 ms
MAX_BUF = int(0.30 * OUT_RATE)   # acima de 300 ms descarta o mais antigo
TRIM_TO = int(0.14 * OUT_RATE)
IDLE_DROP = 2.0                  # fonte sem dados ha 2 s sai do mixer


class _Source:
    __slots__ = ("chunks", "total", "primed", "last", "dried")

    def __init__(self):
        self.chunks: collections.deque[np.ndarray] = collections.deque()
        self.total = 0
        self.primed = False
        self.dried = False
        self.last = time.monotonic()


class Mixer:
    def __init__(self, device=None):
        self.lock = threading.Lock()
        self.sources: dict[int, _Source] = {}
        self.underruns = 0
        self.trimmed = 0
        self.stream = sd.OutputStream(samplerate=OUT_RATE, channels=2, dtype="float32",
                                      blocksize=1024, latency=0.1, device=device,
                                      callback=self._callback)
        self.stream.start()

    def push(self, sid: int, channels: int, vol_l: int, vol_r: int, rate: int, pcm) -> None:
        a = np.frombuffer(pcm, "<i2").astype(np.float32) * (1 / 32768)
        if channels == 1:
            a = np.repeat(a[:, None], 2, axis=1)
        else:
            a = a.reshape(-1, 2)
        if not len(a):
            return
        a *= np.array([min(vol_l, 0x8000) / 0x8000, min(vol_r, 0x8000) / 0x8000], np.float32)
        if rate and rate != OUT_RATE:
            n_out = max(1, round(len(a) * OUT_RATE / rate))
            x = np.linspace(0, len(a) - 1, n_out)
            idx = np.arange(len(a))
            a = np.stack([np.interp(x, idx, a[:, 0]), np.interp(x, idx, a[:, 1])], axis=1).astype(np.float32)
        with self.lock:
            src = self.sources.get(sid)
            if src is None:
                src = self.sources[sid] = _Source()
            src.chunks.append(a)
            src.total += len(a)
            src.last = time.monotonic()
            if src.total > MAX_BUF:
                self._trim(src, src.total - TRIM_TO)

    def _trim(self, src: _Source, n: int) -> None:
        self.trimmed += 1
        while n > 0 and src.chunks:
            c = src.chunks[0]
            if len(c) <= n:
                src.chunks.popleft()
                src.total -= len(c)
                n -= len(c)
            else:
                src.chunks[0] = c[n:]
                src.total -= n
                n = 0

    def _callback(self, outdata, frames, _time, _status) -> None:
        out = np.zeros((frames, 2), np.float32)
        now = time.monotonic()
        with self.lock:
            for sid in list(self.sources):
                src = self.sources[sid]
                if now - src.last > IDLE_DROP and not src.chunks:
                    del self.sources[sid]
                    continue
                if not src.primed:
                    if src.total < (REPRIME if src.dried else PRIME):
                        continue
                    src.primed = True
                pos = 0
                while pos < frames and src.chunks:
                    c = src.chunks[0]
                    take = min(len(c), frames - pos)
                    out[pos:pos + take] += c[:take]
                    if take == len(c):
                        src.chunks.popleft()
                    else:
                        src.chunks[0] = c[take:]
                    src.total -= take
                    pos += take
                if pos < frames:          # fila secou: volta a encher antes de tocar
                    src.primed = False
                    src.dried = True
                    self.underruns += 1
        np.clip(out, -1.0, 1.0, out=out)
        outdata[:] = out

    def status(self) -> str:
        with self.lock:
            n = len(self.sources)
            buf = max((s.total for s in self.sources.values()), default=0)
        return (f"som: {n} fonte(s)  fila {buf * 1000 // OUT_RATE} ms  "
                f"falhas {self.underruns}  cortes {self.trimmed}")

    def close(self) -> None:
        try:
            self.stream.stop()
            self.stream.close()
        except Exception:
            pass
