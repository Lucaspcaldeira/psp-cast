<p align="center">
  <img src="assets/pspcast.png" width="128" alt="PSP Cast">
</p>

<h1 align="center">PSP Cast</h1>

<p align="center">
  <b>A tela, o som e os controles do PSP no PC, pelo cabo USB.</b><br>
  Uma alternativa leve ao RemoteJoyLite, com áudio, controle e até 60 fps.
</p>

<p align="center"><a href="README.en.md">English</a></p>

<p align="center">
  <img alt="Plataforma" src="https://img.shields.io/badge/PSP-CFW%20PRO%20%2F%20LME%20%2F%20ARK--4-1f6feb">
  <img alt="PC" src="https://img.shields.io/badge/PC-Windows%20%7C%20Linux-0078d4">
  <a href="../../actions/workflows/build.yml"><img alt="build" src="../../actions/workflows/build.yml/badge.svg"></a>
  <img alt="Linguagens" src="https://img.shields.io/badge/C%20%2B%20Python-informational">
  <img alt="Licença" src="https://img.shields.io/badge/licen%C3%A7a-MIT-green">
</p>

---

## O que é

O PSP Cast tem duas partes:

- **um plugin para o PSP** (`pspcast.prx`), que roda dentro do jogo ou do XMB, captura cada quadro da tela e o som, e manda tudo pelo cabo USB;
- **um programa para o PC** (`PSPCast.exe`), que mostra a imagem numa janela (ou em tela cheia), toca o som e devolve os botões do controle/teclado do PC para o PSP.

Dá para jogar o PSP na tela do PC com um controle de Xbox/PlayStation, gravar ou fazer live, ou só usar a tela grande.

<p align="center">
  <img src="docs/launcher.png" alt="Tela de configurações do PSP Cast" width="420">
</p>

## Recursos

- 🎮 **Imagem do jogo e do XMB** em tempo real, escalada para 2x, 3x, 4x ou tela cheia, com opção de escala inteira (pixels nítidos).
- 📸 **Captura de tela** em PNG no tamanho original (480 × 272) com F12.
- 🔊 **Som do PSP no PC**: captura todas as saídas de áudio (canais normais, SRC e Output2) e mistura no PC.
- 🕹️ **Controle do PC vira controle do PSP**: Xbox, DualShock 4, DualSense ou teclado. Funciona também no XMB.
- ⚡ **30 fps estáveis**, mesmo com o jogo oscilando entre 50 e 60 fps. Há também um modo de 60 fps **experimental**, que liga sozinho quando o jogo passa de ~45 fps.
- 🌈 **Cores de 32 bits automáticas**: jogos lentos vão em 32 bits (cores exatas); jogos rápidos são convertidos para 16 bits pela VFPU para caber no USB.
- 🔋 **Tela do PSP apagada** enquanto transmite (economiza bateria) e sem modo de espera por inatividade. Tirar o cabo reacende a tela.
- 🏠 **Sair do jogo pelo PC**: segurar o botão PS do controle (ou Home no teclado) por 1 s volta ao XMB.
- 💾 **Modo USB do XMB continua funcionando**: o plugin solta o USB quando você entra no Modo USB e religa sozinho depois.
- 🪶 **Leve**: o plugin não faz nada até o PC conectar. Com o PC conectado, a única conta pesada no PSP é a conversão de cor pela VFPU (menos de 1 ms por quadro).

## Requisitos

| | |
|---|---|
| **PSP** | Qualquer modelo com CFW (testado no PSP E-1000 "Street" com PRO/LME; ARK-4 também deve funcionar) |
| **Cabo** | USB de **dados** (cabo só de carga não serve) |
| **PC** | Windows 10/11 (Linux pelo código, ainda pouco testado: veja abaixo) |
| **Driver** | Windows: WinUSB, instalado uma vez pelo [Zadig](https://zadig.akeo.ie/). Linux: uma regra udev |

## Instalação

### 1. Plugin no PSP

1. Baixe o `pspcast.prx` na página de [Releases](../../releases) (ou compile, veja abaixo).
2. Copie para `ms0:/SEPLUGINS/pspcast.prx` no Memory Stick.
3. Ative o plugin para jogos e para o XMB:
   - **PRO / LME**: adicione esta linha em `SEPLUGINS/GAME.TXT` **e** em `SEPLUGINS/VSH.TXT`:
     ```
     ms0:/seplugins/pspcast.prx 1
     ```
   - **ARK-4**: em `SEPLUGINS/PLUGINS.TXT`:
     ```
     game, ms0:/seplugins/pspcast.prx, on
     vsh, ms0:/seplugins/pspcast.prx, on
     ```
4. **Desligue o PSP de verdade** (segure o botão de ligar por ~5 s) e ligue de novo. No modo de espera o plugin antigo continua carregado.

> Desative o **RemoteJoyLite** se usar: os dois disputam o USB.

### 2. Programa no PC

1. Baixe o `PSPCast-windows.zip` em [Releases](../../releases), extraia e abra o `PSPCast.exe`.
2. **Driver (só na primeira vez):**
   1. Abra um jogo (ou o XMB) no PSP com o plugin ativo e conecte o cabo.
   2. Abra o [Zadig](https://zadig.akeo.ie/), marque *Options → List All Devices*.
   3. Escolha o dispositivo **054C 01DC** (aparece como *Unknown Device*), selecione **WinUSB** e clique em *Install Driver*.
3. No PSP Cast, escolha as opções e clique em **Iniciar**. A imagem aparece em alguns segundos.

> Use o `pspcast.prx` e o `PSPCast.exe` da **mesma Release**. Com versões diferentes, a janela avisa e não transmite.

### Linux (experimental)

No Linux não há driver para instalar, só a permissão de acesso ao aparelho USB:

```bash
echo 'SUBSYSTEM=="usb", ATTR{idVendor}=="054c", ATTR{idProduct}=="01dc", MODE="0666"' \
  | sudo tee /etc/udev/rules.d/60-pspcast.rules
sudo udevadm control --reload-rules && sudo udevadm trigger
sudo apt install libportaudio2 python3-tk     # som e tela de configurações (Debian/Ubuntu)

python3 -m venv .venv && .venv/bin/pip install -r pc/requirements.txt
.venv/bin/python pc/launcher.py
```

As configurações e o log ficam em `~/.config/PSPCast/`.

## Uso

### Controles

| PC (controle) | PC (teclado) | PSP |
|---|---|---|
| A / B / X / Y | Z ou Espaço / X / A / S | ✕ / ○ / □ / △ |
| LB / RB (ou gatilhos) | Q / W | L / R |
| Back / Start | Backspace / Enter | SELECT / START |
| Direcional | Setas | Direcional |
| Analógico esquerdo | I J K L | Analógico |
| **PS (segurar 1 s)** | **Home (segurar 1 s)** | Sai do jogo para o XMB |

Os botões do PC somam com os do próprio PSP. O controle funciona mesmo com a janela fora de foco; o teclado, só com a janela em foco.

### Teclas da janela

| Tecla | Função |
|---|---|
| **F1** | Ajuda |
| **F10** | Volta para as configurações |
| **F11** / Esc | Tela cheia / sair da tela cheia |
| **F2** | Suavização da imagem |
| **F3** | Estatísticas (fps, MB/s, formato de cor, tempos) |
| **F5** | Acende/apaga a tela do PSP |
| **F6** | Escala inteira (pixels iguais, com bordas pretas) |
| **F12** | Salva a tela em PNG (480 × 272) em `Imagens/PSPCast` |
| **F4** | Modo de desentrelaçamento (só com 60 fps entrelaçado) |

### Opções

| Opção | O que faz |
|---|---|
| **30 fps** | Padrão e recomendado: estável e o mais leve para o PSP. |
| **60 fps** | **Experimental.** Quadros inteiros a 60 fps enquanto o jogo roda acima de ~45 fps (nos menus e carregamentos volta a 30). Fica no limite do USB e da memória do PSP: pode perder quadros e deixar o jogo mais lento. |
| **Entrelaçado** | Com 60 fps: manda meio quadro por vez (metade do USB). O PC reconstrói a imagem com desentrelaçamento adaptativo. Use se o 60 normal não chegar. |
| **Jogos de 32 bits** | *Automático* (recomendado), *sempre 32 bits* (cores exatas, ~20 fps) ou *sempre 16 bits*. |
| **Escala inteira** | Só aumenta por múltiplos inteiros (2x, 3x…): todos os pixels do mesmo tamanho, sobrando borda preta. |
| **Apagar a tela do PSP** | Economiza bateria enquanto transmite. |
| **Som** | Liga/desliga o áudio e escolhe a saída de som do PC. |

As configurações ficam em `%APPDATA%\PSPCast\config.json` e o log do programa em `%APPDATA%\PSPCast\pspcast.log` (acima de 1 MB ele vira `pspcast.log.1`). Um valor inválido no `config.json` volta ao padrão, com aviso no log.

## Como funciona

```mermaid
flowchart LR
    subgraph PSP["PSP (plugin kernel)"]
        G[Jogo / XMB] -- "sceDisplaySetFrameBuf" --> F[Gancho do flip]
        G -- "sceAudioOutput*" --> A[Ganchos de som]
        F --> C["Cópia da VRAM<br/>+ 8888→565 na VFPU"]
        C --> U[Driver USB próprio]
        A --> R[Anel de 128 KB] --> U
        U -- "botões" --> K[Ganchos do sceCtrl]
        K --> G
    end
    U == "0x81 imagem" ==> P
    U == "0x83 som + status" ==> P
    P == "0x02 controles" ==> U
    subgraph PC["PC (Python)"]
        P["PSPCast.exe<br/>pyusb + pygame + sounddevice"]
    end
```

**No PSP** (`psp/`, C com PSPSDK):

- O plugin registra um **dispositivo USB próprio** (VID `054C`, PID `01DC`) com três endpoints bulk: `0x81` para a imagem, `0x83` para som e estatísticas, `0x02` para os controles.
- A imagem é capturada **no momento do flip** (gancho no `sceDisplaySetFrameBuf`), ou seja, sempre um quadro inteiro, sem rasgos. Jogos que não avisam o flip caem na captura pelo vblank.
- Jogos em 32 bits (8888) são convertidos para 16 bits (565) pela **VFPU** com a instrução `vt5650.q`, e a conversão roda em paralelo ao envio. O plugin mede o fps do jogo e decide sozinho se vale mandar 32 bits.
- O som é copiado dos ganchos do `sceAudio` para um anel em memória de kernel e enviado num endpoint separado, para que um quadro grande não atrase o áudio.
- Os botões do PC entram pelos ganchos de `sceCtrl` (buffer, latch e a versão do XMB, `vshCtrlReadBufferPositive`).
- Para conviver com o Modo USB do XMB, o `sceUsbStart` é desviado (uma instrução de salto + trampolim): quando outro driver USB liga, o plugin solta o barramento e volta depois.

**No PC** (`pc/`, Python):

- `pyusb`/`libusb` lê as mensagens, `numpy` converte os formatos de cor do PSP (565, 5551, 4444, 8888), `pygame-ce` desenha, `sounddevice` mistura e toca o som.
- O protocolo está todo em [`common/pcast_protocol.h`](common/pcast_protocol.h): cabeçalho de 16 bytes (`"PCST"`, tipo, tamanho), handshake com versão, quadros, áudio, entrada e status.

Números típicos em USB 2.0: um quadro de 16 bits tem 261 KB, então 30 fps são ~7,8 MB/s e 60 fps ~15,7 MB/s, perto do limite prático do USB do PSP (~16 MB/s).

## Compilar

### Plugin (precisa do Docker)

```bash
bash build_psp.sh          # gera dist/SEPLUGINS/pspcast.prx
```

O script usa a imagem [`pspdev/pspdev`](https://hub.docker.com/r/pspdev/pspdev) (PSPSDK + toolchain), sem instalar nada no PC.

### Programa do PC

```bash
py -3.12 -m venv .venv
.venv/Scripts/pip install -r pc/requirements.txt

.venv/Scripts/python pc/launcher.py      # roda pelo código
bash build_pc.sh                         # gera dist/PSPCast/PSPCast.exe (PyInstaller)
```

`pc/pspcast.py` também roda direto pela linha de comando: `--fps 60`, `--interlace`, `--full-color`, `--convert`, `--no-audio`, `--audio-device N`, `--keep-screen`, `--fullscreen`, `--scale N`, `--integer-scale`.

### Testes e CI

```bash
.venv/Scripts/python -m pytest -q tests
```

Os testes não precisam do PSP. Eles conferem o protocolo do PC contra o `common/pcast_protocol.h` (constantes e tamanhos de struct), o tratamento das mensagens do plugin, o mixer de som e a validação das configurações.

O GitHub Actions ([`.github/workflows/build.yml`](.github/workflows/build.yml)) compila o plugin e o `PSPCast.exe` e roda os testes a cada push e PR. Numa tag `v*`, ele publica a Release com o `pspcast.prx` e o `PSPCast-windows.zip`.

## Problemas comuns

| Sintoma | O que fazer |
|---|---|
| Janela fica em "procurando o PSP" | Instale o driver **WinUSB** para `054C 01DC` no Zadig; confira se o cabo é de dados. |
| "versões diferentes" na janela | O `pspcast.prx` e o PSP Cast são de Releases diferentes: baixe os dois da mesma. |
| Nada aparece nem no Zadig | Plugin não carregou: confira as linhas no `GAME.TXT`/`VSH.TXT` e desligue o PSP de verdade. |
| Não existe `ms0:/pspcast.log` | O plugin não foi carregado naquele modo (jogo ou XMB). |
| `usb_init` com erro no log | Outro driver USB ativo (Modo USB, RemoteJoyLite). |
| Imagem trava depois do Modo USB | Espere 2 s após sair do Modo USB; ou segure **SELECT + L + R** por 1 s para desligar/religar o USB do plugin. |
| Imagem picotando em 60 fps | Ative **Entrelaçado** ou volte para 30 fps. |

O plugin grava cada etapa em `ms0:/pspcast.log`, e o **F3** mostra as estatísticas ao vivo.

## Estrutura

```
psp/        plugin do PSP (C, PSPSDK)
common/     protocolo USB compartilhado
pc/         programa do PC (Python): pspcast.py, launcher.py, audio.py, diag.py
tests/      testes do programa do PC (pytest, sem PSP)
assets/     ícone
tools/      gerador do ícone
```

## Créditos

- [PSPSDK / pspdev](https://github.com/pspdev): toolchain e SDK.
- O layout dos descritores USB segue o do `usbhostfs` do [PSPLink](https://github.com/pspdev/psplinkusb).
- RemoteJoyLite: a inspiração.
- [Zadig](https://zadig.akeo.ie/), [pyusb](https://github.com/pyusb/pyusb), [pygame-ce](https://github.com/pygame-community/pygame-ce), [sounddevice](https://github.com/spatialaudio/python-sounddevice).

## Licença

[MIT](LICENSE)
