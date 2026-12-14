"""Mixer do som do PSP: cada fonte (canal sceAudio 0-7, SRC, Output2) tem sua fila;
o callback da placa de som mistura todas a 44,1 kHz.

A latencia fica perto de TARGET. Os relogios do PSP e do PC andam em ritmos
levemente diferentes: em vez de deixar a fila crescer e cortar um pedaco (um
pulo audivel), cada fonte e reamostrada com um ajuste fino de ate +-0,5% na
taxa, conforme a fila esta acima ou abaixo de TARGET. O corte em MAX_BUF fica
so como seguranca. Quando a fila esvazia, a fonte volta a tocar com REPRIME
(menor que PRIME, para um soluco nao virar uma pausa longa).
"""
from __future__ import annotations

import collections
import threading
import time

import numpy as np

OUT_RATE = 44100
PRIME = int(0.08 * OUT_RATE)     # fonte nova comeca a tocar com 80 ms na fila
REPRIME = int(0.04 * OUT_RATE)   # depois de secar, volta com 40 ms
TARGET = int(0.10 * OUT_RATE)    # nivel medio de fila que o ajuste de taxa persegue (folga sobre PRIME)
MAX_ADJ = 0.005                  # ajuste maximo da taxa (0,5% ~ 9 cents: inaudivel)
ADJ_GAIN = 0.03                  # fila 100% acima do alvo -> +3% (limitado a MAX_ADJ)
MAX_BUF = int(0.30 * OUT_RATE)   # acima de 300 ms descarta o mais antigo (seguranca)
TRIM_TO = int(0.14 * OUT_RATE)
IDLE_DROP = 2.0                  # fonte sem dados ha 2 s sai do mixer


class Resampler:
    """Reamostragem linear com estado: a fase continua de um bloco para o outro.

    Reamostrar cada bloco sozinho (linspace do primeiro ao ultimo frame) recomeca
    a fase a cada bloco e arredonda o tamanho, e isso estala nas emendas.
    """

    def __init__(self) -> None:
        self.prev: np.ndarray | None = None   # ultimo frame de entrada ja visto
        self.pos = 0.0                        # proximo frame de saida, em frames de entrada a partir de prev

    def process(self, a: np.ndarray, step: float) -> np.ndarray:
        """a: (n, 2) float32. step: frames de entrada por frame de saida."""
        x = a if self.prev is None else np.concatenate([self.prev[None], a])
        last = len(x) - 1
        if last < 0:
            return a[:0]
        count = int((last - self.pos) // step) + 1 if self.pos <= last else 0
        t = self.pos + step * np.arange(count)
        i0 = np.minimum(t.astype(np.int64), last)
        i1 = np.minimum(i0 + 1, last)
        frac = (t - i0)[:, None].astype(np.float32)
        out = x[i0] * (1 - frac) + x[i1] * frac
        self.prev = x[-1].copy()
        self.pos = self.pos + step * count - last
        return out.astype(np.float32, copy=False)


def rate_adjust(level: float) -> float:
    """Fator de taxa pelo nivel da fila: > 1 consome a entrada mais rapido (fila desce)."""
    adj = (level - TARGET) / TARGET * ADJ_GAIN
    return 1.0 + max(-MAX_ADJ, min(MAX_ADJ, adj))


class _Source:
    __slots__ = ("chunks", "total", "primed", "last", "dried", "rs", "level")

    def __init__(self):
        self.chunks: collections.deque[np.ndarray] = collections.deque()
        self.total = 0
        self.primed = False
        self.dried = False
        self.last = time.monotonic()
        self.rs = Resampler()
        self.level = float(TARGET)   # media da fila (a fila oscila a cada bloco)


class Mixer:
    def __init__(self, device=None):
        import sounddevice as sd   # aqui, para o Resampler ser testavel sem placa de som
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
        with self.lock:
            src = self.sources.get(sid)
            if src is None:
                src = self.sources[sid] = _Source()
            # O ajuste de relogio so vale tocando; enchendo (primed False) a fila sobe de proposito.
            ratio = rate_adjust(src.level) if src.primed else 1.0
        # Fora da trava (o callback da placa de som espera por ela). O Resampler
        # da fonte so e usado aqui, pela thread de leitura do som.
        a = src.rs.process(a, (rate or OUT_RATE) / OUT_RATE * ratio)
        if not len(a):
            return
        with self.lock:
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
                    src.level = float(TARGET)
                    self.underruns += 1
                else:                     # media movel (~1 s) da fila para o ajuste de taxa
                    src.level += (src.total - src.level) * 0.02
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
