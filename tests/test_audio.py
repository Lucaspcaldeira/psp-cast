import numpy as np
import pytest

import audio


def sine(n, rate, freq=440.0):
    t = np.arange(n) / rate
    s = np.sin(2 * np.pi * freq * t).astype(np.float32)
    return np.stack([s, s], axis=1)


@pytest.mark.parametrize("rate", [22050, 44100, 48000])
def test_reamostragem_em_blocos_igual_a_de_uma_vez(rate):
    x = sine(rate, rate)                       # 1 s de entrada
    step = rate / audio.OUT_RATE
    inteiro = audio.Resampler().process(x, step)

    rs = audio.Resampler()
    rng = np.random.default_rng(1)
    partes, i = [], 0
    while i < len(x):
        n = int(rng.integers(50, 1500))
        partes.append(rs.process(x[i:i + n], step))
        i += n
    em_blocos = np.concatenate(partes)

    # Mesma quantidade de saida (sem arredondar por bloco) e mesmas amostras (sem emendas).
    assert abs(len(em_blocos) - len(inteiro)) <= 1
    n = min(len(em_blocos), len(inteiro))
    assert np.max(np.abs(em_blocos[:n] - inteiro[:n])) < 1e-5
    assert abs(len(inteiro) - audio.OUT_RATE) <= 2


def test_sem_saltos_na_emenda_dos_blocos():
    rate = 48000
    x = sine(4800, rate, 1000.0)
    rs = audio.Resampler()
    out = np.concatenate([rs.process(x[i:i + 480], rate / audio.OUT_RATE) for i in range(0, len(x), 480)])
    # Senoide de 1 kHz a 44,1 kHz: a diferenca entre amostras vizinhas nunca passa de 2*pi*f/fs.
    assert np.max(np.abs(np.diff(out[:, 0]))) < 2 * np.pi * 1000 / audio.OUT_RATE * 1.05


def test_ajuste_de_taxa_limitado_e_no_sentido_certo():
    assert audio.rate_adjust(audio.TARGET) == 1.0
    assert audio.rate_adjust(audio.TARGET * 3) == pytest.approx(1 + audio.MAX_ADJ)
    assert audio.rate_adjust(0) == pytest.approx(1 - audio.MAX_ADJ)
    assert 1.0 < audio.rate_adjust(audio.TARGET * 1.1) < 1 + audio.MAX_ADJ
