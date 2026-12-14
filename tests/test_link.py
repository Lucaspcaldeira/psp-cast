"""Tratamento das mensagens do PSP sem USB: monta pacotes como o plugin e chama _handle."""
import numpy as np
import pytest

import pspcast as pc


def frame_msg(fmt=0, y0=0, rows=pc.H, stride=pc.W, field=False, pixels=None):
    bpp = 4 if fmt == 3 else 2
    need = rows * stride * bpp
    if pixels is None:
        pixels = bytes(need)
    body = pc.FRAME.pack(1, y0, rows, stride, fmt, 0, 0, 0, 0, 0)
    blk = pc.HDR.pack(pc.MAGIC, pc.PKT_FRAME, pc.FRAME_FIELD if field else 0, 0,
                      pc.BLOCK_HDR - pc.HDR.size + need, 0) + body
    blk += bytes(pc.BLOCK_HDR - len(blk))
    return memoryview(blk + pixels)


def ack_msg(version=pc.VERSION):
    info = pc.INFO.pack(1024, 2048, 1, 20, 0, b"ms0:/PSP/GAME/TESTE")
    return memoryview(pc.HDR.pack(pc.MAGIC, pc.PKT_HELLO_ACK, 0, 0, len(info), version) + info)


@pytest.fixture
def link():
    return pc.Link(30)


def test_quadro_565_inteiro_vira_rgb(link):
    px = np.full((pc.H, pc.W), 0xF800, "<u2")   # azul puro no 565 do PSP (B nos bits 11-15)
    link._handle(frame_msg(fmt=0, pixels=px.tobytes()))
    assert link.frame_seq == 1
    img = np.frombuffer(link.frame, np.uint8).reshape(pc.H, pc.W, 3)
    assert tuple(img[0, 0]) == (0, 0, 255)


def test_quadro_8888_com_stride_512(link):
    px = np.zeros((pc.H, 512, 4), np.uint8)
    px[..., 0] = 200   # R
    px[..., 1] = 100   # G
    link._handle(frame_msg(fmt=3, stride=512, pixels=px.tobytes()))
    img = np.frombuffer(link.frame, np.uint8).reshape(pc.H, pc.W, 3)
    assert tuple(img[10, 10]) == (200, 100, 0)


def test_quadro_em_pedacos_so_publica_no_ultimo(link):
    half = pc.H // 2
    link._handle(frame_msg(fmt=0, y0=0, rows=half))
    assert link.frame_seq == 0
    link._handle(frame_msg(fmt=0, y0=half, rows=pc.H - half))
    assert link.frame_seq == 1


@pytest.mark.parametrize("modo", ["adaptativo", "juntar", "dobrar"])
def test_meio_quadro_nos_tres_modos(link, modo):
    link.deint = modo
    for par in (0, 1, 0, 1):
        link._handle(frame_msg(fmt=0, y0=par, rows=pc.H // 2, field=True))
    assert link.frame_seq == 4


@pytest.mark.parametrize("y0,rows", [(2, pc.H // 2), (0, 100)])
def test_meio_quadro_fora_do_formato_e_ignorado(link, y0, rows):
    link._handle(frame_msg(fmt=0, y0=y0, rows=rows, field=True))
    assert link.frame_seq == 0


@pytest.mark.parametrize("kw", [dict(stride=100), dict(fmt=7), dict(y0=200)])
def test_quadro_invalido_e_ignorado(link, kw):
    link._handle(frame_msg(**kw))
    assert link.frame_seq == 0


def test_quadro_truncado_e_ignorado(link):
    msg = frame_msg(fmt=0)
    link._handle(msg[:len(msg) - 10])
    assert link.frame_seq == 0


def test_ack_da_mesma_versao_preenche_info(link):
    link._handle(ack_msg())
    assert link.info["hooks"] == 20 and link.info["game"] == "ms0:/PSP/GAME/TESTE"
    assert link.peer_version is None


def test_ack_de_outra_versao_marca_e_ignora_quadros(link):
    link._handle(ack_msg(pc.VERSION - 1))
    assert link.info is None and link.peer_version == pc.VERSION - 1
    link._handle(frame_msg(fmt=0))
    assert link.frame_seq == 0


def test_som_e_estado_no_endpoint_de_audio():
    class FakeMixer:
        def __init__(self):
            self.calls = []

        def push(self, *a):
            self.calls.append(a)

    mixer = FakeMixer()
    link = pc.Link(30, mixer)
    pcm = bytes(256 * 2 * 2)
    rec = pc.AUDIO.pack(3, 2, 0x8000, 0x8000, 0, 44100, 256) + pcm
    rec_len = (pc.HDR.size + len(rec) + 63) // 64 * 64 - pc.HDR.size
    audio = pc.HDR.pack(pc.MAGIC, pc.PKT_AUDIO, 0, 0, rec_len, 0) + rec + bytes(rec_len - len(rec))
    status = pc.HDR.pack(pc.MAGIC, pc.PKT_STATUS, 0, 0, pc.STATUS.size, 0) + bytes(pc.STATUS.size)
    nop = pc.HDR.pack(pc.MAGIC, pc.PKT_NOP, 0, 0, 16, 0) + bytes(16)
    link._handle_audio(memoryview(audio + status + nop))
    assert len(mixer.calls) == 1 and mixer.calls[0][0] == 3
    assert link.status is not None


def test_excecao_no_tratamento_e_registrada_sem_propagar(link, capsys):
    link._log_bad("quadro", ValueError("teste"))
    assert "descartada" in capsys.readouterr().out
