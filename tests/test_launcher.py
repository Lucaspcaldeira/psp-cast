import os

import pytest

import launcher
import pspcast as pc


def test_config_valida_passa_inteira():
    raw = dict(launcher.DEFAULTS, fps=60, color="full", scale=4, integer_scale=True)
    assert launcher.sanitize_config(raw) == raw


@pytest.mark.parametrize("key,bad", [
    ("color", "roxo"), ("fps", 45), ("scale", 7), ("fps", "60"), ("audio", 1), ("skip", "sim"),
])
def test_valor_invalido_volta_ao_padrao(key, bad):
    cfg = launcher.sanitize_config({key: bad})
    assert cfg[key] == launcher.DEFAULTS[key]


def test_chave_desconhecida_e_arquivo_estranho():
    assert launcher.sanitize_config({"xyz": 1}) == launcher.DEFAULTS
    assert launcher.sanitize_config(["nao", "e", "dict"]) == launcher.DEFAULTS


def test_config_saneada_vira_argv_aceito_pelo_pspcast():
    cfg = launcher.sanitize_config({"fps": 60, "interlace": True, "color": "convert", "integer_scale": True,
                                    "fullscreen": True, "screen_off": False, "audio": False})
    args = pc.build_parser().parse_args(launcher.to_argv(cfg))
    assert args.fps == 60 and args.interlace and args.convert and args.integer_scale
    assert args.fullscreen and args.keep_screen and args.no_audio


def test_rotacao_do_log(tmp_path):
    log = tmp_path / "pspcast.log"
    log.write_bytes(b"x" * 200)
    launcher.rotate_log(str(log), limit=100)
    assert not log.exists() and (tmp_path / "pspcast.log.1").exists()
    log.write_bytes(b"x" * 50)
    launcher.rotate_log(str(log), limit=100)
    assert log.exists()


@pytest.mark.parametrize("sw,sh,integer,esperado", [
    (960, 544, False, (0, 0, 960, 544)),
    (1920, 1080, False, (7, 0, 1905, 1080)),
    (1920, 1080, True, (240, 132, 1440, 816)),     # 4x = 1920x1088 nao cabe: fica 3x
    (1000, 600, True, (20, 28, 960, 544)),
    (300, 200, True, (0, 15, 300, 170)),           # menor que 1x: sem escala inteira possivel
])
def test_area_da_imagem(sw, sh, integer, esperado):
    assert pc.fit_rect(sw, sh, integer) == esperado
