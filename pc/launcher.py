"""PSP Cast - lancador: tela de configuracoes e a janela de transmissao.

As escolhas ficam em %APPDATA%\\PSPCast\\config.json. Com "abrir direto" marcado
a tela de configuracoes e pulada; F10 na janela de transmissao volta a ela.
Empacotado (PSPCast.exe) nao ha terminal: as mensagens vao para
%APPDATA%\\PSPCast\\pspcast.log.
"""
from __future__ import annotations

import json
import os
import subprocess
import sys
import tkinter as tk
from tkinter import ttk


def _app_dir() -> str:
    """%APPDATA%\\PSPCast no Windows; ~/.config/PSPCast (ou $XDG_CONFIG_HOME) no Linux/macOS."""
    if sys.platform == "win32":
        base = os.environ.get("APPDATA") or os.path.expanduser("~")
    else:
        base = os.environ.get("XDG_CONFIG_HOME") or os.path.join(os.path.expanduser("~"), ".config")
    return os.path.join(base, "PSPCast")


APP_DIR = _app_dir()
CONFIG = os.path.join(APP_DIR, "config.json")
LOG = os.path.join(APP_DIR, "pspcast.log")
LOG_MAX = 1024 * 1024             # acima de 1 MB o log vira pspcast.log.1 no proximo inicio

DEFAULTS = {
    "fps": 30,
    "interlace": False,
    "color": "auto",          # auto | full | convert
    "scale": 2,
    "fullscreen": False,
    "integer_scale": False,
    "screen_off": True,
    "audio": True,
    "audio_device": "",       # nome; "" = padrao do sistema
    "skip": False,
}

# Valores aceitos por chave; o resto e bool ou str. Um config.json editado a mao
# (ou de outra versao) com valor fora daqui derrubava o programa sem mensagem.
ALLOWED = {
    "fps": (30, 60),
    "color": ("auto", "full", "convert"),
    "scale": (2, 3, 4),
}

COLOR_LABELS = {
    "auto": "Automatico (32 bits em jogos lentos, 16 nos rapidos)",
    "full": "Sempre 32 bits (cores exatas, ate ~20 fps)",
    "convert": "Sempre 16 bits (mais fps)",
}
SCALE_LABELS = {2: "2x (960 x 544)", 3: "3x (1440 x 816)", 4: "4x (1920 x 1088)"}
DEFAULT_DEVICE = "Padrao do sistema"


def resource(name: str) -> str:
    """Arquivo em assets/, tanto rodando do codigo quanto empacotado."""
    base = getattr(sys, "_MEIPASS", os.path.dirname(os.path.abspath(__file__)))
    for p in (os.path.join(base, "assets", name), os.path.join(base, "..", "assets", name)):
        if os.path.exists(p):
            return p
    return ""


def rotate_log(path: str = LOG, limit: int = LOG_MAX) -> None:
    """Log grande vira .1 (o .1 anterior e descartado): o arquivo so crescia."""
    try:
        if os.path.getsize(path) > limit:
            os.replace(path, path + ".1")
    except OSError:
        pass


def setup_logging() -> None:
    os.makedirs(APP_DIR, exist_ok=True)
    if getattr(sys, "frozen", False) or sys.stdout is None:
        rotate_log()
        f = open(LOG, "a", encoding="utf-8", buffering=1)
        sys.stdout = sys.stderr = f


def sanitize_config(raw: dict) -> dict:
    """DEFAULTS + o que vier do arquivo, descartando chave desconhecida e valor invalido."""
    cfg = dict(DEFAULTS)
    if not isinstance(raw, dict):
        return cfg
    for k, v in raw.items():
        if k not in DEFAULTS:
            continue
        default = DEFAULTS[k]
        if k in ALLOWED:
            ok = v in ALLOWED[k] and type(v) is type(default)
        else:
            ok = type(v) is type(default)   # bool nao passa por int, e vice-versa
        if ok:
            cfg[k] = v
        else:
            print(f"[config] {k}={v!r} invalido; usando {default!r}", flush=True)
    return cfg


def load_config() -> dict:
    try:
        with open(CONFIG, encoding="utf-8") as f:
            return sanitize_config(json.load(f))
    except (OSError, ValueError):
        return dict(DEFAULTS)


def open_folder(path: str) -> None:
    if sys.platform == "win32":
        os.startfile(path)
    else:
        subprocess.Popen(["open" if sys.platform == "darwin" else "xdg-open", path])


def save_config(cfg: dict) -> None:
    os.makedirs(APP_DIR, exist_ok=True)
    with open(CONFIG, "w", encoding="utf-8") as f:
        json.dump(cfg, f, indent=2, ensure_ascii=False)


def output_devices() -> list[tuple[int, str]]:
    """Saidas de som da mesma API do dispositivo padrao (evita a lista repetida MME/WASAPI/...)."""
    try:
        import sounddevice as sd
        default_out = sd.default.device[1]
        api = sd.query_devices(default_out)["hostapi"] if default_out is not None and default_out >= 0 else None
        return [(i, d["name"]) for i, d in enumerate(sd.query_devices())
                if d["max_output_channels"] > 0 and (api is None or d["hostapi"] == api)]
    except Exception as e:
        print(f"[som] nao listou as saidas: {e!r}", flush=True)
        return []


def to_argv(cfg: dict) -> list[str]:
    argv = ["--fps", str(cfg["fps"]), "--scale", str(cfg["scale"])]
    if cfg["fps"] >= 60 and cfg["interlace"]:
        argv.append("--interlace")
    if cfg["color"] == "full":
        argv.append("--full-color")
    elif cfg["color"] == "convert":
        argv.append("--convert")
    if cfg["fullscreen"]:
        argv.append("--fullscreen")
    if cfg["integer_scale"]:
        argv.append("--integer-scale")
    if not cfg["screen_off"]:
        argv.append("--keep-screen")
    if not cfg["audio"]:
        argv.append("--no-audio")
    elif cfg["audio_device"]:
        idx = {name: i for i, name in output_devices()}.get(cfg["audio_device"])
        if idx is not None:   # sumiu (fone desconectado): usa o padrao
            argv += ["--audio-device", str(idx)]
    return argv


def show_settings(cfg: dict) -> dict | None:
    """Tela de configuracoes. Devolve as escolhas, ou None se fechou/saiu."""
    root = tk.Tk()
    root.title("PSP Cast")
    root.resizable(False, False)
    ico = resource("pspcast.ico")
    if ico:
        try:
            root.iconbitmap(ico)
        except tk.TclError:
            pass
    style = ttk.Style(root)
    if "vista" in style.theme_names():
        style.theme_use("vista")

    v_fps = tk.IntVar(value=cfg["fps"])
    v_inter = tk.BooleanVar(value=cfg["interlace"])
    v_color = tk.StringVar(value=COLOR_LABELS[cfg["color"]])
    v_scale = tk.StringVar(value=SCALE_LABELS.get(cfg["scale"], SCALE_LABELS[2]))
    v_full = tk.BooleanVar(value=cfg["fullscreen"])
    v_int = tk.BooleanVar(value=cfg["integer_scale"])
    v_screen = tk.BooleanVar(value=cfg["screen_off"])
    v_audio = tk.BooleanVar(value=cfg["audio"])
    devices = output_devices()
    v_dev = tk.StringVar(value=cfg["audio_device"] or DEFAULT_DEVICE)
    v_skip = tk.BooleanVar(value=cfg["skip"])
    result: dict = {}

    pad = {"padx": 10, "pady": 4}
    main = ttk.Frame(root, padding=14)
    main.grid()
    ttk.Label(main, text="PSP Cast", font=("Segoe UI", 16, "bold")).grid(row=0, column=0, sticky="w")
    ttk.Label(main, text="Tela, som e controles do PSP no PC pelo cabo USB").grid(row=1, column=0, sticky="w", pady=(0, 8))

    img = ttk.LabelFrame(main, text="Imagem", padding=8)
    img.grid(row=2, column=0, sticky="ew", pady=4)
    ttk.Radiobutton(img, text="30 fps (recomendado: estavel e leve para o PSP)", variable=v_fps, value=30).grid(row=0, column=0, sticky="w")
    ttk.Radiobutton(img, text="60 fps (experimental: no limite do USB, pode falhar e pesar no jogo)", variable=v_fps,
                    value=60).grid(row=1, column=0, sticky="w")
    chk_inter = ttk.Checkbutton(img, text="Entrelacado (metade do USB; use se os 60 fps nao chegarem)",
                                variable=v_inter)
    chk_inter.grid(row=2, column=0, sticky="w", padx=(20, 0))
    ttk.Label(img, text="Jogos de 32 bits:").grid(row=3, column=0, sticky="w", pady=(6, 0))
    ttk.Combobox(img, textvariable=v_color, values=list(COLOR_LABELS.values()), state="readonly",
                 width=52).grid(row=4, column=0, sticky="w")

    win = ttk.LabelFrame(main, text="Janela", padding=8)
    win.grid(row=3, column=0, sticky="ew", pady=4)
    ttk.Label(win, text="Tamanho inicial:").grid(row=0, column=0, sticky="w")
    ttk.Combobox(win, textvariable=v_scale, values=list(SCALE_LABELS.values()), state="readonly",
                 width=18).grid(row=0, column=1, sticky="w", padx=6)
    ttk.Checkbutton(win, text="Abrir em tela cheia (F11 alterna)", variable=v_full).grid(row=1, column=0,
                                                                                       columnspan=2, sticky="w")
    ttk.Checkbutton(win, text="Escala inteira: pixels nitidos, com bordas (F6 alterna)",
                    variable=v_int).grid(row=2, column=0, columnspan=2, sticky="w")

    psp = ttk.LabelFrame(main, text="PSP", padding=8)
    psp.grid(row=4, column=0, sticky="ew", pady=4)
    ttk.Checkbutton(psp, text="Apagar a tela do PSP enquanto transmite (economiza bateria; F5 alterna)",
                    variable=v_screen).grid(row=0, column=0, sticky="w")

    snd = ttk.LabelFrame(main, text="Som", padding=8)
    snd.grid(row=5, column=0, sticky="ew", pady=4)
    ttk.Checkbutton(snd, text="Transmitir o som do PSP", variable=v_audio).grid(row=0, column=0, sticky="w")
    cb_dev = ttk.Combobox(snd, textvariable=v_dev, values=[DEFAULT_DEVICE] + [n for _, n in devices],
                          state="readonly", width=52)
    cb_dev.grid(row=1, column=0, sticky="w", pady=(4, 0))

    def refresh(*_):
        chk_inter.state(["!disabled"] if v_fps.get() >= 60 else ["disabled"])
        cb_dev.state(["!disabled"] if v_audio.get() else ["disabled"])
    v_fps.trace_add("write", refresh)
    v_audio.trace_add("write", refresh)
    refresh()

    ttk.Checkbutton(main, text="Abrir direto da proxima vez (F10 na transmissao volta aqui)",
                    variable=v_skip).grid(row=6, column=0, sticky="w", pady=(8, 0))

    def start(*_):
        result.update(
            fps=v_fps.get(), interlace=v_inter.get(),
            color=next(k for k, lbl in COLOR_LABELS.items() if lbl == v_color.get()),
            scale=next(k for k, lbl in SCALE_LABELS.items() if lbl == v_scale.get()),
            fullscreen=v_full.get(), integer_scale=v_int.get(), screen_off=v_screen.get(), audio=v_audio.get(),
            audio_device="" if v_dev.get() == DEFAULT_DEVICE else v_dev.get(), skip=v_skip.get())
        root.destroy()

    def open_logs():
        os.makedirs(APP_DIR, exist_ok=True)
        open_folder(APP_DIR)

    bar = ttk.Frame(main)
    bar.grid(row=7, column=0, sticky="ew", pady=(12, 0))
    ttk.Button(bar, text="Pasta de logs", command=open_logs).pack(side="left")
    ttk.Button(bar, text="Sair", command=root.destroy).pack(side="right")
    btn = ttk.Button(bar, text="Iniciar", command=start)
    btn.pack(side="right", padx=6)
    btn.focus_set()
    root.bind("<Return>", start)

    root.update_idletasks()
    w, h = root.winfo_width(), root.winfo_height()
    root.geometry(f"+{(root.winfo_screenwidth() - w) // 2}+{(root.winfo_screenheight() - h) // 3}")
    root.mainloop()
    return result or None


def main() -> None:
    setup_logging()
    import pspcast   # depois do log: em modo empacotado nao ha terminal

    if "--selftest" in sys.argv:   # confere o empacotamento sem abrir janelas
        import libusb_package
        import sounddevice
        import pygame
        print(f"[selftest] pygame {pygame.version.ver}, portaudio {sounddevice.get_portaudio_version()[1]}, "
              f"libusb {libusb_package.get_libusb1_backend() is not None}, saidas {len(output_devices())}, "
              f"icone {bool(resource('pspcast.ico'))}, PSP {libusb_package.find(idVendor=0x054C, idProduct=0x01DC) is not None}",
              flush=True)
        return

    cfg = load_config()
    force = "--settings" in sys.argv
    while True:
        if force or not cfg["skip"]:
            chosen = show_settings(cfg)
            if chosen is None:
                return
            cfg.update(chosen)
            save_config(cfg)
        argv = to_argv(cfg)
        print(f"[inicio] {' '.join(argv)}", flush=True)
        if pspcast.main(argv) != "settings":
            return
        force = True


if __name__ == "__main__":
    main()
