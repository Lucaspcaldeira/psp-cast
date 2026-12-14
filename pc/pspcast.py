"""PSP Cast - lado do PC: mostra a tela do PSP e manda controle/teclado de volta.

Uso:
    python pspcast.py              janela 960x544 (redimensionavel)
    python pspcast.py --fps 60     pede 60 quadros/s ao PSP (padrao 30)
    python pspcast.py --scale 3    janela inicial 3x

Teclas: F11 tela cheia, F2 suavizacao on/off, F3 estatisticas, Esc sai da tela cheia.
"""

from __future__ import annotations

import argparse
import os
import struct
import sys
import threading
import time

os.environ.setdefault("SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS", "1")  # controle sem foco na janela
os.environ.setdefault("PYGAME_HIDE_SUPPORT_PROMPT", "1")

import numpy as np
import pygame
from pygame._sdl2 import controller as sdlctrl

# ---------------------------------------------------------------- protocolo
# Espelho de common/pcast_protocol.h. Mudou la, mude aqui.
VID, PID = 0x054C, 0x01DC
EP_IN, EP_OUT, EP_AUDIO = 0x81, 0x02, 0x83
MAGIC = 0x54534350
VERSION = 10
PKT_NOP, PKT_HELLO, PKT_HELLO_ACK, PKT_FRAME, PKT_INPUT, PKT_BYE = 0x00, 0x01, 0x02, 0x10, 0x30, 0xFF
PKT_AUDIO = 0x20
CFG_AUDIO = 0x01
CFG_FULLCOLOR = 0x02
CFG_INTERLACE = 0x04
CFG_NOFLIP = 0x08
CFG_CONVERT = 0x10
CFG_FIELDS = 0x20
CFG_SCREEN_OFF = 0x40
PKT_STATUS = 0x50
STATUS = struct.Struct("<IIIIIHBBiIIBBBB") # ..., busy_us, method, color, field_on, field_method
STATUS_KEYS = ("loops", "flips", "frames", "stage", "top", "bw", "fmt", "flip_mode", "last_rc", "skips", "busy_us",
               "method", "color", "field_on", "field_method")
COLORS = {0: "16 bits", 1: "32 bits (jogo lento)", 2: "32 bits (--full-color)"}
METHODS = {0: "medindo", 1: "DMA", 2: "VRAM pelo cache"}
STAGES = {1: "topo", 2: "esperando flip", 3: "esperando vblank", 4: "DMA", 5: "conversao", 6: "enviando", 7: "enviado"}
FRAME_FIELD = 0x01
W, H = 480, 272
BLK_R, BLK_C = (H // 2) // 4, W // 8   # blocos de movimento do meio quadro: 34 x 60
BLOCK_HDR = 64
HDR = struct.Struct("<IBBHII")            # magic, type, flags, reserved, len, arg
INFO = struct.Struct("<IIBBH40s")         # buf_bytes, kfree, hispeed, hooks, reserved, game
FRAME = struct.Struct("<IHHHBBIIII")      # frame_no, y0, rows, stride, fmt, conv, copy_us, send_us, dma_fail, conv_us
INPUT = struct.Struct("<IBBBBI")          # buttons, lx, ly, analog, cmd, seq
CMD_EXIT_GAME = 1
CMD_SCREEN_TOGGLE = 2
EXIT_HOLD_S = 1.0                         # segurar PS/Home por 1 s sai do jogo
CONFIG = struct.Struct("<BBH")            # fps, flags, reserved
AUDIO = struct.Struct("<BBHHHII")         # stream, channels, vol_l, vol_r, res, rate, samples

BTN = {
    "SELECT": 0x000001, "START": 0x000008,
    "UP": 0x000010, "RIGHT": 0x000020, "DOWN": 0x000040, "LEFT": 0x000080,
    "L": 0x000100, "R": 0x000200,
    "TRIANGLE": 0x001000, "CIRCLE": 0x002000, "CROSS": 0x004000, "SQUARE": 0x008000,
}


def pkt(ptype: int, payload: bytes = b"", arg: int = 0) -> bytes:
    data = HDR.pack(MAGIC, ptype, 0, 0, len(payload), arg) + payload
    if len(data) % 64 == 0:  # a escrita precisa terminar em pacote curto
        data += HDR.pack(MAGIC, PKT_NOP, 0, 0, 0, 0)
    return data


# ---------------------------------------------------------------- cores
def _build_luts() -> dict[int, np.ndarray]:
    v = np.arange(65536, dtype=np.uint32)

    def five(x):
        return ((x << 3) | (x >> 2)).astype(np.uint8)

    lut565 = np.stack([five(v & 31), (((v >> 5) & 63) << 2 | ((v >> 5) & 63) >> 4).astype(np.uint8),
                       five((v >> 11) & 31)], axis=-1)
    lut5551 = np.stack([five(v & 31), five((v >> 5) & 31), five((v >> 10) & 31)], axis=-1)
    lut4444 = np.stack([((v & 15) * 17).astype(np.uint8), (((v >> 4) & 15) * 17).astype(np.uint8),
                        (((v >> 8) & 15) * 17).astype(np.uint8)], axis=-1)
    return {0: lut565, 1: lut5551, 2: lut4444}


LUTS = _build_luts()


# ---------------------------------------------------------------- USB
class Link:
    def __init__(self, fps: int, mixer=None, full_color: bool = False):
        import libusb_package
        self._find = libusb_package.find
        self.fps = fps
        self.mixer = mixer
        self.full_color = full_color
        self.interlace = fps >= 60   # modo 60 fps (quadros inteiros; --interlace = meio quadro)
        self.deint = "adaptativo"   # F4: adaptativo -> juntar -> dobrar
        self._prev_field: list = [None, None]   # ultimo meio quadro de cada paridade (int16)
        self._moved: list = [None, None]        # mapa de movimento (blocos) de cada um quando chegou
        self._hold: list = [None, None]         # contagem regressiva de movimento por bloco
        self.noflip = False
        self.force_convert = False
        self.fields = False   # --interlace
        self.screen_off = True   # apaga a tela do PSP (F5 alterna)
        self.status: dict | None = None
        self.dev = None
        self.alive = False
        self.info: dict | None = None
        self.peer_version: int | None = None   # versao do plugin, quando diferente da nossa
        self.lock = threading.Lock()
        self._release_lock = threading.Lock()
        self._threads: list[threading.Thread] = []
        self._bad = {"quadro": 0, "som": 0}
        self.work = np.zeros((H, W, 3), np.uint8)
        self.frame: bytes | None = None         # ultimo quadro completo (RGB)
        self.frame_seq = 0
        self.last_frame_t = 0.0
        self.stats = {"fmt": None, "conv": 0, "copy_us": 0, "send_us": 0, "dma_fail": 0, "conv_us": 0,
                      "bytes": 0}

    def open(self) -> bool:
        import usb.core
        import usb.util
        dev = self._find(idVendor=VID, idProduct=PID)
        if dev is None:
            return False
        try:
            try:
                dev.set_configuration()
            except usb.core.USBError:
                pass
            usb.util.claim_interface(dev, 0)
        except Exception:
            usb.util.dispose_resources(dev)  # WinUSB so aceita um handle: nao deixar aberto
            raise
        self.dev = dev
        self.info = None
        self.peer_version = None
        self.alive = True
        self._threads = [threading.Thread(target=self._reader, daemon=True)]
        if self.mixer is not None:
            self._threads.append(threading.Thread(target=self._audio_reader, daemon=True))
        for t in self._threads:
            t.start()
        return True

    def _log_bad(self, kind: str, e: Exception) -> None:
        """Mensagem que quebrou o tratamento: descarta e segue (a thread nao pode morrer)."""
        self._bad[kind] += 1
        n = self._bad[kind]
        if n <= 5 or n % 100 == 0:
            print(f"[{kind}] mensagem descartada ({n}): {e!r}", flush=True)

    def write(self, data: bytes, timeout_ms: int = 500) -> None:
        dev = self.dev
        if dev is None or not self.alive:
            return
        try:
            dev.write(EP_OUT, data, timeout=timeout_ms)
        except Exception:
            pass  # o leitor detecta a queda

    def hello(self) -> None:
        flags = (CFG_AUDIO if self.mixer is not None else 0) | (CFG_FULLCOLOR if self.full_color else 0)
        if self.interlace:
            flags |= CFG_INTERLACE
        if self.noflip:
            flags |= CFG_NOFLIP
        if self.force_convert:
            flags |= CFG_CONVERT
        if self.fields:
            flags |= CFG_FIELDS
        if self.screen_off:
            flags |= CFG_SCREEN_OFF
        self.write(pkt(PKT_HELLO, CONFIG.pack(self.fps, flags, 0), VERSION))

    def _reader(self) -> None:
        import usb.core
        import usb.util
        buf = usb.util.create_buffer(600 * 1024)  # pyusb so aceita array.array
        errors = 0
        while self.alive:
            dev = self.dev
            if dev is None:
                break
            try:
                n = dev.read(EP_IN, buf, timeout=1000)
                errors = 0
            except usb.core.USBTimeoutError:
                continue
            except usb.core.USBError as e:
                print(f"[leitura USB] {e!r}", flush=True)
                errors += 1
                if e.errno == 19 or errors >= 5:  # 19 = aparelho sumiu
                    self.alive = False
                    break
                try:
                    dev.clear_halt(EP_IN)
                except Exception:
                    pass
                time.sleep(0.05)
                continue
            except Exception as e:
                print(f"[leitura USB] {e!r}", flush=True)
                self.alive = False
                break
            try:
                self._handle(memoryview(buf)[:n])
            except Exception as e:
                self._log_bad("quadro", e)

    def _audio_reader(self) -> None:
        """Endpoint 0x83: sequencia de registros AUDIO terminada por um NOP."""
        import usb.core
        import usb.util
        buf = usb.util.create_buffer(256 * 1024)
        while self.alive:
            dev = self.dev
            if dev is None:
                break
            try:
                n = dev.read(EP_AUDIO, buf, timeout=1000)
            except usb.core.USBTimeoutError:
                continue
            except ValueError:
                print("[som] o plugin no PSP e antigo (sem canal de som); atualize o pspcast.prx", flush=True)
                break
            except Exception as e:
                if not self.alive:
                    break
                print(f"[leitura som] {e!r}", flush=True)
                time.sleep(0.2)
                continue
            if self.peer_version is not None:
                continue   # plugin de outra versao: layout das mensagens pode ser outro
            try:
                self._handle_audio(memoryview(buf)[:n])
            except Exception as e:
                self._log_bad("som", e)

    def _handle_audio(self, m: memoryview) -> None:
        n = len(m)
        off = 0
        while off + HDR.size <= n:
            magic, ptype, _, _, ln, _ = HDR.unpack_from(m, off)
            if magic != MAGIC:
                break
            if ptype == PKT_STATUS and off + HDR.size + STATUS.size <= n:
                d = dict(zip(STATUS_KEYS, STATUS.unpack_from(m, off + HDR.size)))
                now = time.monotonic()
                prev = self.status
                if prev and now > prev["t"]:  # taxas a partir de dois estados seguidos
                    dt = now - prev["t"]
                    d["game_fps"] = (d["flips"] - prev["flips"]) / dt
                    d["sent_fps"] = (d["frames"] - prev["frames"]) / dt
                d["t"] = now
                self.status = d
            elif ptype == PKT_AUDIO and off + HDR.size + AUDIO.size <= n and self.mixer is not None:
                sid, ch, vl, vr, _, rate, samples = AUDIO.unpack_from(m, off + HDR.size)
                start = off + HDR.size + AUDIO.size
                pcm = m[start:start + samples * ch * 2]
                if len(pcm) == samples * ch * 2:
                    self.mixer.push(sid, ch, vl, vr, rate, pcm)
            off += HDR.size + ln

    def release(self) -> None:
        """Para as threads de leitura e solta o USB. Pode vir de duas threads ao mesmo tempo."""
        import usb.util
        with self._release_lock:
            self.alive = False
            # Esperar as leituras em curso (timeout de 1 s) antes de liberar o
            # aparelho: liberar com um read em andamento corria com ele.
            me = threading.current_thread()
            for t in self._threads:
                if t is not me:
                    t.join(timeout=2.5)
            self._threads = []
            dev, self.dev = self.dev, None
            if dev is not None:
                try:
                    usb.util.release_interface(dev, 0)
                except Exception:
                    pass
                usb.util.dispose_resources(dev)
            self.info = None

    def _handle(self, msg: memoryview) -> None:
        if len(msg) < HDR.size:
            return
        magic, ptype, hflags, _, ln, arg = HDR.unpack_from(msg)
        if magic != MAGIC:
            return  # resto de um envio interrompido
        if ptype == PKT_HELLO_ACK and len(msg) >= HDR.size + INFO.size:
            if arg != VERSION:
                if self.peer_version != arg:
                    print(f"[conexao] plugin na versao {arg}, programa na {VERSION}: atualize os dois", flush=True)
                self.peer_version = arg
                return
            self.peer_version = None
            buf_bytes, kfree, hispeed, hooks, _, game = INFO.unpack_from(msg, HDR.size)
            self.info = {"version": arg, "buf": buf_bytes, "kfree": kfree, "hispeed": bool(hispeed),
                         "hooks": hooks, "game": game.split(b"\0")[0].decode("latin-1")}
        elif self.peer_version is not None:
            return   # plugin antigo que transmite mesmo assim: nao interpretar
        elif ptype == PKT_FRAME and len(msg) >= BLOCK_HDR:
            fno, y0, rows, stride, fmt, conv, copy_us, send_us, dma_fail, conv_us = FRAME.unpack_from(msg, HDR.size)
            bpp = 4 if fmt == 3 else 2
            need = rows * stride * bpp
            field = bool(hflags & FRAME_FIELD)
            last_row = y0 + 2 * (rows - 1) if field else y0 + rows - 1
            if stride < W or last_row >= H or len(msg) < BLOCK_HDR + need or fmt > 3:
                return
            if field and (rows != H // 2 or y0 > 1):
                return   # meio quadro e sempre 136 linhas, comecando na 0 ou na 1
            data = msg[BLOCK_HDR:BLOCK_HDR + need]
            if fmt == 3:  # 8888 na memoria = R, G, B, A
                rgb = np.frombuffer(data, np.uint8).reshape(rows, stride, 4)[:, :W, :3]
            else:
                rgb = LUTS[fmt][np.frombuffer(data, "<u2").reshape(rows, stride)[:, :W]]
            if field:
                self._place_field(y0, rgb)
            else:
                self.work[y0:y0 + rows] = rgb
            self.stats.update(fmt=fmt, conv=conv, copy_us=copy_us, send_us=send_us, dma_fail=dma_fail,
                              conv_us=conv_us)
            self.stats["bytes"] += len(msg)
            if field or y0 + rows >= H:
                with self.lock:
                    self.frame = self.work.tobytes()
                    self.frame_seq += 1
                    self.last_frame_t = time.monotonic()

    MOTION_T = 40   # mudanca (0-255) que conta como movimento: brilho pulsando ou fade fica abaixo
    COMB_T = 40     # linha antiga tao diferente das vizinhas que juntar daria pente visivel


    def _place_field(self, par: int, cur8) -> None:
        """Junta um meio quadro (linhas par, par+2, ...) na imagem.

        juntar: so escreve as linhas dele; as outras ficam do meio quadro anterior
        (nitido parado, listras em movimento). dobrar: as outras linhas viram a
        media das vizinhas dele (sem listras, menos nitido). adaptativo: dobrar so
        onde ha movimento -- comparando com o meio quadro anterior da MESMA
        paridade -- e juntar no resto. As linhas do outro meio quadro que
        estavam em movimento quando ELE chegou tambem nao sao reaproveitadas:
        algo que so apareceu no meio quadro do meio (menus rapidos do XMB) nao
        aparece como mudanca entre os de mesma paridade e ficava de rastro.
        """
        work = self.work
        other = work[1 - par::2]                 # linhas que este meio quadro nao tem
        work[par::2] = cur8
        if self.deint == "juntar":
            self._prev_field = [None, None]
            self._moved = [None, None]
            self._hold = [None, None]
            return
        cur = cur8.astype(np.int16)
        # vizinhas de cada linha que falta, dentro deste meio quadro
        if par == 0:   # linha 2k+1 fica entre 2k e 2k+2
            a, b = cur, np.concatenate([cur[1:], cur[-1:]])
        else:          # linha 2k fica entre 2k-1 e 2k+1
            a, b = np.concatenate([cur[:1], cur[:-1]]), cur
        interp16 = (a + b) >> 1
        interp = interp16.astype(np.uint8)
        if self.deint == "dobrar":
            other[:] = interp
            self._prev_field = [None, None]
            self._moved = [None, None]
            self._hold = [None, None]
            return
        prev = self._prev_field[par]
        self._prev_field[par] = cur
        if prev is None:
            self._moved[par] = None
            other[:] = interp
            return
        # Movimento por blocos de 8x8 pixels da tela (4 linhas deste meio quadro
        # x 8 colunas): decidir pixel a pixel deixava buracos dentro de areas
        # animadas (pixels que por acaso nao mudaram) e bordas tortas.
        moved = np.abs(cur - prev).max(axis=2) > self.MOTION_T          # (136, 480)
        blk = moved.reshape(BLK_R, 4, BLK_C, 8).any(axis=(1, 3))        # (34, 60)
        grown = blk.copy()                                              # + vizinhos (bordas)
        grown[1:] |= blk[:-1]; grown[:-1] |= blk[1:]
        g2 = grown.copy()
        g2[:, 1:] |= grown[:, :-1]; g2[:, :-1] |= grown[:, 1:]
        # memoria: bloco que mexeu continua "em movimento" por mais 2 meios
        # quadros da mesma paridade (evita pisca-pisca entre os dois modos)
        hold = self._hold[par]
        hold = np.where(g2, 3, np.maximum(hold - 1, 0)) if hold is not None else np.where(g2, 3, 0)
        self._hold[par] = hold
        mine = hold > 0
        self._moved[par] = mine
        stale = self._moved[1 - par]
        mask_blk = mine | stale if stale is not None else np.ones_like(mine)
        m = np.repeat(np.repeat(mask_blk, 4, axis=0), 8, axis=1)        # (136, 480)
        # So reconstruir onde juntar DE FATO faria pente: a linha antiga destoa
        # das vizinhas novas. Um brilho pulsando (item selecionado no XMB) muda
        # pouco e fica perfeito juntando; reconstruir ali fazia o texto tremer
        # meia linha para cima e para baixo a cada meio quadro.
        comb = np.abs(other.astype(np.int16) - interp16).max(axis=2) > self.COMB_T
        comb[:, 1:] |= comb[:, :-1]
        comb[:, :-1] |= comb[:, 1:]
        m &= comb
        other[m] = interp[m]

    def close(self) -> None:
        if self.dev is None:
            return
        self.write(pkt(PKT_BYE))
        self.release()


def connection_loop(link: Link, state: dict) -> None:
    while state["running"]:
        state["status"] = "procurando o PSP (abra um jogo com o plugin ativo)"
        try:
            opened = link.open()
        except Exception as e:  # driver errado, etc.
            state["status"] = f"erro USB: {e}"
            print(f"[abrir USB] {e!r}", flush=True)
            opened = False
        if not opened:
            time.sleep(1)
            continue
        state["status"] = "handshake"
        last_hello = 0.0
        while state["running"] and link.alive:
            now = time.monotonic()
            if link.peer_version is not None:
                # Versoes diferentes: o plugin nao transmite; nao adianta insistir.
                state["status"] = (f"versoes diferentes: plugin {link.peer_version}, programa {VERSION} "
                                   f"- atualize o pspcast.prx e o PSPCast")
                time.sleep(0.2)
                continue
            # Sem ACK ainda, ou sem imagem ha 3 s (plugin parou o envio): pede de novo.
            if (link.info is None or now - link.last_frame_t > 3) and now - last_hello > 1:
                link.hello()
                last_hello = now
            if link.info:
                state["status"] = "conectado"
            time.sleep(0.1)
        if state["running"]:
            print("[conexao] perdida; reconectando", flush=True)
        link.release()


# ---------------------------------------------------------------- controles
KEYMAP = {
    pygame.K_UP: "UP", pygame.K_DOWN: "DOWN", pygame.K_LEFT: "LEFT", pygame.K_RIGHT: "RIGHT",
    pygame.K_z: "CROSS", pygame.K_SPACE: "CROSS", pygame.K_x: "CIRCLE",
    pygame.K_a: "SQUARE", pygame.K_s: "TRIANGLE",
    pygame.K_q: "L", pygame.K_w: "R",
    pygame.K_RETURN: "START", pygame.K_BACKSPACE: "SELECT", pygame.K_RSHIFT: "SELECT",
}
PADMAP = {
    pygame.CONTROLLER_BUTTON_A: "CROSS", pygame.CONTROLLER_BUTTON_B: "CIRCLE",
    pygame.CONTROLLER_BUTTON_X: "SQUARE", pygame.CONTROLLER_BUTTON_Y: "TRIANGLE",
    pygame.CONTROLLER_BUTTON_LEFTSHOULDER: "L", pygame.CONTROLLER_BUTTON_RIGHTSHOULDER: "R",
    pygame.CONTROLLER_BUTTON_BACK: "SELECT", pygame.CONTROLLER_BUTTON_START: "START",
    pygame.CONTROLLER_BUTTON_DPAD_UP: "UP", pygame.CONTROLLER_BUTTON_DPAD_DOWN: "DOWN",
    pygame.CONTROLLER_BUTTON_DPAD_LEFT: "LEFT", pygame.CONTROLLER_BUTTON_DPAD_RIGHT: "RIGHT",
}
STICK_DEADZONE = 7000


class _NoKeys:
    """Teclado 'vazio' para quando a janela esta sem foco (codigos do pygame vao alem de 2^30)."""
    def __getitem__(self, key: int) -> bool:
        return False


NO_KEYS = _NoKeys()


def read_input(pads: dict, keys) -> tuple[int, int, int, int, bool]:
    buttons = 0
    home = bool(keys[pygame.K_HOME])
    for k, name in KEYMAP.items():
        if keys[k]:
            buttons |= BTN[name]
    lx = ly = 0.0
    if keys[pygame.K_j]: lx -= 1
    if keys[pygame.K_l]: lx += 1
    if keys[pygame.K_i]: ly -= 1
    if keys[pygame.K_k]: ly += 1
    for pad in pads.values():
        for b, name in PADMAP.items():
            if pad.get_button(b):
                buttons |= BTN[name]
        if pad.get_button(pygame.CONTROLLER_BUTTON_GUIDE):
            home = True
        if pad.get_axis(pygame.CONTROLLER_AXIS_TRIGGERLEFT) > 16000:
            buttons |= BTN["L"]
        if pad.get_axis(pygame.CONTROLLER_AXIS_TRIGGERRIGHT) > 16000:
            buttons |= BTN["R"]
        ax, ay = pad.get_axis(pygame.CONTROLLER_AXIS_LEFTX), pad.get_axis(pygame.CONTROLLER_AXIS_LEFTY)
        if abs(ax) > STICK_DEADZONE or abs(ay) > STICK_DEADZONE:
            lx, ly = ax / 32767, ay / 32767
    analog = 1 if (lx or ly) else 0
    to8 = lambda f: max(0, min(255, round(128 + f * 127)))
    return buttons, to8(lx), to8(ly), analog, home


# ---------------------------------------------------------------- janela
HELP_LINES = [
    "PSP Cast - teclas",
    "",
    "F1   esta ajuda               F10  configuracoes",
    "F11  tela cheia (Esc sai)     F2   suavizacao da imagem",
    "F3   estatisticas             F5   acende/apaga a tela do PSP",
    "F6   escala inteira (pixels nitidos, com bordas)",
    "F12  salva a tela (PNG)",
    "F4   desentrelacamento (so com 60 fps entrelacado)",
    "",
    "Controle: A/B/X/Y = X/O/quadrado/triangulo, LB/RB = L/R,",
    "          Back/Start = SELECT/START, analogico esquerdo.",
    "          PS segurado 1 s = sair do jogo para o XMB.",
    "Teclado:  setas, Z/X/A/S, Q/W = L/R, Enter/Backspace,",
    "          I J K L = analogico, Home segurado 1 s = sair.",
]


def build_parser() -> argparse.ArgumentParser:
    ap = argparse.ArgumentParser(description="Mostra a tela do PSP no PC via USB.")
    ap.add_argument("--fps", type=int, default=30, choices=[10, 12, 15, 20, 30, 60],
                    help="60: ate 60 quadros inteiros por segundo quando o jogo passa de ~45 fps")
    ap.add_argument("--interlace", action="store_true",
                    help="com --fps 60: meio quadro por envio (metade do USB; o PC desentrelaca, F4)")
    ap.add_argument("--scale", type=int, default=2)
    ap.add_argument("--no-audio", action="store_true", help="nao pede o som ao PSP")
    ap.add_argument("--no-flip", action="store_true", help="captura no vblank (diagnostico)")
    ap.add_argument("--keep-screen", action="store_true", help="nao apagar a tela do PSP ao conectar")
    ap.add_argument("--convert", action="store_true",
                    help="jogos 8888: sempre converter para 16 bits (sem escolha automatica)")
    ap.add_argument("--full-color", action="store_true",
                    help="jogos 8888: manda 32 bits sem converter (cores exatas, ~20 fps)")
    ap.add_argument("--audio-device", help="saida de som (nome ou numero; ver python -m sounddevice)")
    ap.add_argument("--fullscreen", action="store_true", help="abre em tela cheia")
    ap.add_argument("--integer-scale", action="store_true",
                    help="escala so por multiplos inteiros (pixels iguais; sobra borda preta). F6 alterna")
    return ap


def screenshot_dir() -> str:
    """Pasta das capturas (F12): Imagens/PSPCast, ou a pasta pessoal se nao houver Imagens."""
    home = os.path.expanduser("~")
    for name in ("Pictures", "Imagens"):
        if os.path.isdir(os.path.join(home, name)):
            return os.path.join(home, name, "PSPCast")
    return os.path.join(home, "PSPCast")


def fit_rect(sw: int, sh: int, integer: bool) -> tuple[int, int, int, int]:
    """Area da imagem do PSP numa janela sw x sh: (x, y, largura, altura), centrada."""
    s = min(sw / W, sh / H)
    if integer and s >= 1:
        s = int(s)
    dw, dh = max(1, int(W * s)), max(1, int(H * s))
    return (sw - dw) // 2, (sh - dh) // 2, dw, dh


def main(argv: list[str] | None = None) -> str:
    return run(build_parser().parse_args(argv))


def run(args) -> str:
    """Janela de transmissao. Devolve "settings" se o usuario apertou F10."""

    pygame.init()
    sdlctrl.init()
    screen = pygame.display.set_mode((W * args.scale, H * args.scale), pygame.RESIZABLE)
    pygame.display.set_caption("PSP Cast")
    for icon_dir in (getattr(sys, "_MEIPASS", ""), os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")):
        icon = os.path.join(icon_dir, "assets", "pspcast.png")
        if os.path.exists(icon):
            pygame.display.set_icon(pygame.image.load(icon))
            break
    font = pygame.font.SysFont("consolas", 16)
    clock = pygame.time.Clock()

    mixer = None
    if not args.no_audio:
        try:
            from audio import Mixer
            dev = int(args.audio_device) if args.audio_device and args.audio_device.isdigit() else args.audio_device
            mixer = Mixer(dev)
        except Exception as e:
            print(f"[som] desligado: {e!r}", flush=True)
    link = Link(args.fps, mixer, args.full_color)
    link.noflip = args.no_flip
    link.force_convert = args.convert
    link.fields = args.interlace
    link.screen_off = not args.keep_screen
    state = {"running": True, "status": ""}
    threading.Thread(target=connection_loop, args=(link, state), daemon=True).start()

    pads: dict[int, sdlctrl.Controller] = {}
    for i in range(sdlctrl.get_count()):
        if sdlctrl.is_controller(i):
            c = sdlctrl.Controller(i)
            pads[c.as_joystick().get_instance_id()] = c

    smooth, show_stats, fullscreen, show_help = True, False, False, False
    integer = args.integer_scale
    notice, notice_until = "", 0.0          # aviso curto no canto (ex.: captura salva)
    scaled, scaled_key, dest = None, None, (0, 0)   # imagem escalada em cache
    surf_buf = None                          # bytes por tras da surf (frombuffer nao copia)
    result = "quit"
    if args.fullscreen:
        fullscreen = True
        screen = pygame.display.set_mode((0, 0), pygame.FULLSCREEN)
    last_in, last_in_t, seq = None, 0.0, 0
    home_since, home_fired = 0.0, False
    screen_toggle = False
    surf, shown_seq = None, -1
    fps_count, fps_t, fps_val, rate = 0, time.monotonic(), 0.0, 0.0

    while state["running"]:
        for ev in pygame.event.get():
            if ev.type == pygame.QUIT:
                state["running"] = False
            elif ev.type == pygame.CONTROLLERDEVICEADDED:
                c = sdlctrl.Controller(ev.device_index)
                pads[c.as_joystick().get_instance_id()] = c
            elif ev.type == pygame.CONTROLLERDEVICEREMOVED:
                pads.pop(ev.instance_id, None)
            elif ev.type == pygame.KEYDOWN:
                if ev.key == pygame.K_F11 or (ev.key == pygame.K_ESCAPE and fullscreen):
                    fullscreen = not fullscreen
                    screen = pygame.display.set_mode((0, 0) if fullscreen else (W * args.scale, H * args.scale),
                                                     pygame.FULLSCREEN if fullscreen else pygame.RESIZABLE)
                elif ev.key == pygame.K_F1:
                    show_help = not show_help
                elif ev.key == pygame.K_F10:
                    result = "settings"
                    state["running"] = False
                elif ev.key == pygame.K_F2:
                    smooth = not smooth
                elif ev.key == pygame.K_F6:
                    integer = not integer
                    notice, notice_until = f"escala inteira {'ligada' if integer else 'desligada'}", time.monotonic() + 2
                elif ev.key == pygame.K_F12 and surf is not None:
                    try:
                        folder = screenshot_dir()
                        os.makedirs(folder, exist_ok=True)
                        name = "pspcast-" + time.strftime("%Y%m%d-%H%M%S") + ".png"
                        pygame.image.save(surf, os.path.join(folder, name))   # 480x272, sem escala
                        notice = f"salvo: {os.path.join(folder, name)}"
                        print(f"[captura] {os.path.join(folder, name)}", flush=True)
                    except Exception as e:
                        notice = f"captura falhou: {e}"
                        print(f"[captura] {e!r}", flush=True)
                    notice_until = time.monotonic() + 3
                elif ev.key == pygame.K_F3:
                    show_stats = not show_stats
                elif ev.key == pygame.K_F5:
                    screen_toggle = True
                    link.screen_off = not link.screen_off   # vale tambem para a proxima conexao
                    print(f"[psp] tela {'apagada' if link.screen_off else 'acesa'}", flush=True)
                elif ev.key == pygame.K_F4:
                    modes = ["adaptativo", "juntar", "dobrar"]
                    link.deint = modes[(modes.index(link.deint) + 1) % 3]
                    print(f"[imagem] 60 fps: {link.deint}", flush=True)

        # Controles -> PSP: na mudanca e a cada 100 ms (o plugin solta tudo apos 1 s sem nada).
        now = time.monotonic()
        cur = read_input(pads, pygame.key.get_pressed() if pygame.key.get_focused() else NO_KEYS)
        # PS/Home segurado por 1 s: sair do jogo (uma vez por aperto).
        cmd = 0
        if cur[4]:
            home_since = home_since or now
            if not home_fired and now - home_since >= EXIT_HOLD_S:
                cmd, home_fired = CMD_EXIT_GAME, True
                print("[controle] PS segurado: saindo do jogo para o XMB", flush=True)
        else:
            home_since, home_fired = 0.0, False
        if screen_toggle and not cmd:
            cmd, screen_toggle = CMD_SCREEN_TOGGLE, False
        if link.info and (cur != last_in or cmd or now - last_in_t > 0.1):
            seq += 1
            link.write(pkt(PKT_INPUT, INPUT.pack(cur[0], cur[1], cur[2], cur[3], cmd, seq)), 100)
            last_in, last_in_t = cur, now

        with link.lock:
            if link.frame_seq != shown_seq and link.frame is not None:
                # link.frame e trocado (bytes novo a cada quadro), nunca alterado:
                # da para usar sem copiar, guardando a referencia em surf_buf.
                surf_buf = link.frame
                surf = pygame.image.frombuffer(surf_buf, (W, H), "RGB")
                shown_seq = link.frame_seq
                fps_count += 1
        if now - fps_t >= 1:
            fps_val = fps_count / (now - fps_t)
            rate = link.stats["bytes"] / (now - fps_t)
            link.stats["bytes"] = 0
            fps_count, fps_t = 0, now
            info = link.info
            title = "PSP Cast"
            if info:
                title += f" - {fps_val:.0f} fps - {'USB 2.0' if info['hispeed'] else 'USB 1.1'}"
                if pads:
                    title += f" - {len(pads)} controle(s)"
            else:
                title += f" - {state['status']}"
            pygame.display.set_caption(title)

        sw, sh = screen.get_size()
        screen.fill((0, 0, 0))
        if surf is not None and link.info:
            # Escalar custa caro (smoothscale para 1080p/4K): so quando muda o
            # quadro, o tamanho da janela ou o modo -- nao a cada volta do laco.
            key = (shown_seq, sw, sh, smooth, integer)
            if key != scaled_key:
                x, y, dw, dh = fit_rect(sw, sh, integer)
                if (dw, dh) == (W, H):
                    scaled = surf
                else:
                    scale_fn = pygame.transform.smoothscale if smooth and not integer else pygame.transform.scale
                    scaled = scale_fn(surf, (dw, dh))
                scaled_key, dest = key, (x, y)
            screen.blit(scaled, dest)
        else:
            lines = [state["status"] or "iniciando...", ""]
            if "erro USB" in state["status"]:
                if sys.platform == "win32":
                    lines += ["Driver do PSP Cast: no Zadig, instale WinUSB no",
                              "dispositivo 054C 01DC (aparece como Unknown Device)."]
                else:
                    lines += ["Sem permissao no USB: instale a regra udev do README", "(054C 01DC) e reconecte o cabo."]
            elif "versoes diferentes" in state["status"]:
                lines += ["Use o pspcast.prx e o PSPCast da mesma versao (pagina de Releases)."]
            else:
                lines += ["Abra um jogo ou o XMB no PSP com o cabo conectado."]
            lines += ["", "F1 ajuda   F10 configuracoes"]
            for i, t in enumerate(lines):
                msg = font.render(t, True, (200, 200, 200))
                screen.blit(msg, ((sw - msg.get_width()) // 2, sh // 2 - 40 + i * 20))

        if show_stats and link.info:
            st, info = link.stats, link.info
            fmt = {0: "565", 1: "5551", 2: "4444", 3: "8888"}.get(st["fmt"], "?")
            conv_name = {0: "nenhuma", 1: "VFPU", 2: "CPU"}.get(st["conv"], "?")
            lines = [
                f"{fps_val:4.1f} fps   {rate/1024/1024:5.2f} MB/s   formato {fmt}",
                f"copia {st['copy_us']/1000:.1f} ms   conversao {conv_name} {st['conv_us']/1000:.1f} ms   "
                f"envio {st['send_us']/1000:.1f} ms   dma falhou {st['dma_fail']}",
                f"buffer {info['buf']//1024} KB   kernel livre {info['kfree']//1024} KB   hooks {info['hooks']}",
                link.mixer.status() if link.mixer else "som: desligado",
                (lambda d: f"jogo {d.get('game_fps', 0):4.1f} fps   enviados {d.get('sent_fps', 0):4.1f} fps   "
                           f"CPU do plugin {d['busy_us'] / 10000:4.1f}%   8888: {COLORS.get(d['color'], '?')}, "
                           f"{METHODS.get(d['method'], '?')}"
                           + (f"   60 fps: {('ativo, ' + ('entrelacado, ' + link.deint if link.fields else 'quadro inteiro')) if d['field_on'] else 'aguardando jogo > 45 fps'}"
                              if link.interlace else "")
                 )(link.status) if link.status else "psp: -",
                (lambda d: f"psp: {STAGES.get(d['stage'], d['stage'])}  buf {d['top']:08X} {d['bw']}/{d['fmt']}  "
                           f"{'flip' if d['flip_mode'] else 'vblank'}  rc {d['last_rc']}  pulados {d['skips']}"
                 )(link.status) if link.status else "",
                f"{info['game']}",
            ]
            for i, t in enumerate(lines):
                img = font.render(t, True, (255, 255, 0), (0, 0, 0))
                screen.blit(img, (6, 6 + i * 18))

        if notice and now < notice_until:
            img = font.render(notice, True, (255, 255, 255), (0, 0, 0))
            screen.blit(img, (6, sh - img.get_height() - 6))

        if show_help:
            box = pygame.Surface((sw, sh), pygame.SRCALPHA)
            box.fill((0, 0, 0, 200))
            screen.blit(box, (0, 0))
            for i, t in enumerate(HELP_LINES):
                img = font.render(t, True, (255, 255, 255))
                screen.blit(img, (max(10, (sw - 520) // 2), max(10, (sh - len(HELP_LINES) * 20) // 2) + i * 20))

        pygame.display.flip()
        clock.tick(120)

    link.close()
    if mixer is not None:
        mixer.close()
    pygame.quit()
    return result


if __name__ == "__main__":
    main()
