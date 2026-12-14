"""O cliente do PC replica common/pcast_protocol.h a mao. Estes testes leem o
header e conferem constantes e tamanhos de struct contra pc/pspcast.py."""
import os
import re

import pytest

import pspcast as pc
from conftest import ROOT

HEADER = os.path.join(ROOT, "common", "pcast_protocol.h")


def _header() -> str:
    with open(HEADER, encoding="utf-8") as f:
        text = f.read()
    return re.sub(r"/\*.*?\*/", "", text, flags=re.S)


def _constants() -> dict[str, int]:
    text = _header()
    out = {}
    for name, val in re.findall(r"#define\s+(PCAST_\w+)\s+(0x[0-9A-Fa-f]+|\d+)u?\b", text):
        out[name] = int(val, 0)
    for name, val in re.findall(r"\b(PCAST_PKT_\w+)\s*=\s*(0x[0-9A-Fa-f]+|\d+)", text):
        out[name] = int(val, 0)
    return out


def _sizes() -> dict[str, int]:
    return {name: int(n) for name, n in
            re.findall(r"PCAST_STATIC_ASSERT\(sizeof\(pcast_(\w+)\)\s*==\s*(\d+)", _header())}


C = _constants()

# nome no header -> nome em pspcast.py
PAIRS = {
    "PCAST_USB_VID": "VID", "PCAST_USB_PID": "PID",
    "PCAST_EP_IN": "EP_IN", "PCAST_EP_OUT": "EP_OUT", "PCAST_EP_AUDIO": "EP_AUDIO",
    "PCAST_MAGIC": "MAGIC", "PCAST_VERSION": "VERSION",
    "PCAST_SCREEN_W": "W", "PCAST_SCREEN_H": "H", "PCAST_BLOCK_HDR": "BLOCK_HDR",
    "PCAST_FRAME_FIELD": "FRAME_FIELD",
    "PCAST_CMD_EXIT_GAME": "CMD_EXIT_GAME", "PCAST_CMD_SCREEN_TOGGLE": "CMD_SCREEN_TOGGLE",
}
PAIRS.update({k: k[len("PCAST_"):] for k in C if k.startswith(("PCAST_PKT_", "PCAST_CFG_"))})


@pytest.mark.parametrize("c_name,py_name", sorted(PAIRS.items()))
def test_constante_igual_ao_header(c_name, py_name):
    assert c_name in C, f"{c_name} sumiu do header"
    assert getattr(pc, py_name) == C[c_name], f"{py_name} difere de {c_name}"


def test_todo_cfg_e_pkt_do_header_existe_no_python():
    faltando = [k for k in C if k.startswith(("PCAST_PKT_", "PCAST_CFG_")) and not hasattr(pc, k[len("PCAST_"):])]
    assert not faltando


@pytest.mark.parametrize("c_struct,py_struct", [
    ("hdr", "HDR"), ("config", "CONFIG"), ("info", "INFO"), ("frame", "FRAME"),
    ("audio", "AUDIO"), ("status", "STATUS"), ("input", "INPUT"),
])
def test_tamanho_de_struct_igual_ao_header(c_struct, py_struct):
    sizes = _sizes()
    assert c_struct in sizes, f"sem PCAST_STATIC_ASSERT para pcast_{c_struct}"
    assert getattr(pc, py_struct).size == sizes[c_struct]


def test_status_keys_cobrem_a_struct():
    assert len(pc.STATUS_KEYS) == len(pc.STATUS.unpack(bytes(pc.STATUS.size)))


def test_pkt_nunca_termina_em_multiplo_de_64():
    # Toda escrita do PC precisa terminar em pacote curto.
    for n in range(0, 200):
        assert len(pc.pkt(pc.PKT_INPUT, bytes(n))) % 64 != 0
