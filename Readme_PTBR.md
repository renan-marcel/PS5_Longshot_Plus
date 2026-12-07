# PS5 Longshot Plus (`PPSA99198`)

Port nativo para PlayStation 5 do **Longshot**, a recompilação estática de *The Legend of Zelda: Ocarina of Time* para
Nintendo Switch 2, com um **builder** para Windows, Linux e macOS.

**Versão atual: `v0.3.40-plus`** · [Releases](https://github.com/renan-marcel/PS5_Longshot_Plus/releases/latest)
· [English](README.md)

> **Nada do jogo está neste repositório nem nas releases.** O título é montado no seu computador a partir da sua
> própria cópia do jogo. Nunca compartilhe a pasta gerada (`PPSA99198`), os pacotes dela, nem nada feito a partir do
> seu jogo.

---

## Sumário

- [Como funciona](#como-funciona)
- [Novidades da v0.3.40-plus](#novidades-da-v0340-plus)
- [Requisitos](#requisitos)
- [Montar o título](#montar-o-título)
- [Enviar ao console](#enviar-ao-console)
- [Perfis de console](#perfis-de-console)
- [Menu e controles](#menu-e-controles)
- [Mods](#mods)
- [Amiibo](#amiibo)
- [Opcional: AMD FSR 4 (Lite)](#opcional-amd-fsr-4-lite)
- [Arquivos no console](#arquivos-no-console)
- [Atualização e saves](#atualização-e-saves)
- [Problemas conhecidos](#problemas-conhecidos)
- [Solução de problemas](#solução-de-problemas)
- [Para desenvolvedores](#para-desenvolvedores)
- [Licença e créditos](#licença-e-créditos)

---

## Como funciona

1. O builder lê o programa ARM64 do jogo no seu `.nup` e o traduz para LLVM IR (`longshot-builder`, em Rust).
2. Esse C é compilado para o PS5 (`x86_64-sie-ps5`) e ligado ao runtime do Longshot (`host/`), que faz o papel do
   sistema do Switch, e ao renderizador Vulkan (`gpu/vk/`), que reproduz os gráficos NVN2 do jogo no RADV, o driver
   Vulkan do Mesa para GPUs AMD, portado para o PS5 (`PS5_Vulkan`).
3. Os dados do jogo são empacotados na pasta do título, então o console nunca abre o `.nup`.
4. A geração de quadros no console vem do `PS5_MihawkGen`.

Mais detalhes: [docs/architecture-overview.md](docs/architecture-overview.md), [docs/PS5.md](docs/PS5.md),
[ps5/README.md](ps5/README.md) e [docs/design.md](docs/design.md).

---

## Novidades da v0.3.40-plus

- **Mods em `.zip` e aba Mods.** Mods de RomFS podem ser pastas ou arquivos `.zip` (Store ou Deflate). Cada ZIP é
  verificado, extraído uma vez para `modcache/` e reaproveitado enquanto não mudar. A aba **Mods** do menu reordena e
  liga ou desliga cada um, salvando as escolhas em `mods.json`.
- **Microfone do DualSense.** Capturado no console (com ganho de +6 dB) para a dica da ocarina e o medidor de nível do
  menu.
- **Amiibo virtual.** As chamadas `nn::nfp` do jogo são respondidas por um núcleo de amiibo embutido. O builder pode
  baixar o catálogo da AmiiboAPI e a aba **Amiibo** escolhe uma figura.
- **Memória no PS5.** Backend nativo de Direct Memory com pool OffsetAllocator, arena temporária para carregamento e
  envio de texturas, descarte de texturas por zona, liberação de memória não usada e devolução de páginas do heap.
- **Diagnóstico.** Cada textura é marcada com o arquivo de origem; `logs/memory.txt` é gravado a cada troca de zona e a
  cada minuto; um travamento ou congelamento deixa um relatório em `bug-reports/`.
- **Estabilidade.** Correção de uma condição de corrida no kick das vCPUs entre trocas de fiber, memória conservadora
  após um kernel panic, e o compute shader `02a3a0b9823e14ce` deixado de fora nos consoles base (ele travava a GPU).
- **Menu.** Gráfico de memória opcional sob o contador de FPS, relógio, e a versão do runtime no log e no menu.
- **Builder.** Revisões fixas do SDK do PS5 e do Mesa, perfis de console atualizados e pacotes para quatro sistemas.

---

## Requisitos

**Sua cópia do jogo**, como arquivo `.nup`: programa `0400486024DEC000`, atualização **v131072**, build `e0f3ccfa`.
Outras versões não são suportadas.

**Um PS5 que rode homebrew**: console desbloqueado, com ambiente de homebrew que inicie títulos de `/data/homebrew` e um
servidor FTP (porta 2121 ou 1337). Este repositório não explica como preparar isso.

**Um computador para montar o título:**

| | |
|---|---|
| **Sistema** | Windows 10/11 x64, Linux x64 com glibc 2.35 ou mais novo, ou macOS 12 ou mais novo (Apple Silicon ou Intel) |
| **Memória** | No mínimo 2 GB livres. Menos memória deixa o build mais lento |
| **Espaço** | Cerca de 30 GB livres onde você monta (os dados do jogo têm cerca de 24,4 GiB), mais 1 GB para o builder |
| **Tempo** | Aproximadamente 40 a 70 minutos num PC de 6 núcleos, a maior parte compilando. Um segundo build é bem mais curto |
| **Internet** | Só para baixar o builder (e o catálogo de amiibo, se você pedir) |

O builder traz o próprio Python, o compilador e as partes prontas do título: não há mais nada para instalar.

---

## Montar o título

### Baixar o builder

Da [release mais recente](https://github.com/renan-marcel/PS5_Longshot_Plus/releases/latest):

| Seu computador | Arquivo |
|---|---|
| Windows x64 | `PS5LongshotPlusBuilder-<versão>-windows-x64.zip` (pasta portátil, sem instalador) |
| Linux x64 | `PS5LongshotPlusBuilder-<versão>-linux-x64.AppImage` |
| macOS Apple Silicon | `PS5LongshotPlusBuilder-<versão>-macos-arm64.zip` |
| macOS Intel | `PS5LongshotPlusBuilder-<versão>-macos-x64.zip` |

Cada arquivo tem um `.sha256` ao lado.

### Iniciar

- **Windows:** descompacte o zip em qualquer lugar e inicie `PS5LongshotPlusBuilder-Windows-x64.exe`. Mantenha a pasta
  inteira. O Windows pode avisar que o programa não é assinado.
- **Linux:** `chmod +x PS5LongshotPlusBuilder-*.AppImage` e inicie. Ele precisa de FUSE (`libfuse2`); sem isso, use
  `--appimage-extract-and-run`.
- **macOS:** descompacte. Se o Gatekeeper bloquear o app não assinado, rode `xattr -cr <app>.app` no Terminal e abra.

### Build

1. **Game file:** escolha seu `.nup`.
2. **Build into:** escolha uma pasta no seu computador.
3. **Console:** **PS5 / PS5 Slim** ou **PS5 Pro** (veja [Perfis de console](#perfis-de-console)).
4. Opções:
   - **Download amiibo**: o catálogo e as imagens dos amiibo (cerca de 151 MB baixados uma vez, 42 MB no título).
   - **Game data as a folder**: arquivos soltos em `Data/` em vez de pacotes, só se você precisar.
   - **Skip shaders known to hang the GPU**: ligado por padrão (`ps5/builder/known_gpu_hangs.txt`).
   - **Memory to use**: reduza num PC com pouca memória livre.
5. Clique em **Build**. As etapas são: ler o programa do jogo, traduzir para C, compilar para o console, linkar,
   montar a pasta do título, listar os shaders do jogo, extrair os dados do jogo e, se escolhido, baixar os amiibo.
   **Stop** mantém o que já foi feito; o próximo Build continua dali.

O resultado é uma pasta chamada **`PPSA99198`**, mais `longshot-ps5-work` (os arquivos do próprio build, cerca de
3 GB). Mantenha a segunda para que os próximos builds sejam curtos.

**Sem a janela:** adicione `--cli` depois do nome do programa, por exemplo:

```sh
PS5LongshotPlusBuilder-cli.cmd --game jogo.nup --out D:\PS5 --model base   # Windows
./PS5LongshotPlusBuilder-*.AppImage --cli --game jogo.nup --out ~/PS5 --model pro
```

Outras opções: `--amiibo`, `--data-folder`, `--no-known-skips`, `--memory <GB>`, `--jobs <n>`, `--work <pasta>`.
`--cli --check` verifica as partes do próprio builder sem precisar do jogo.

---

## Enviar ao console

1. Copie a pasta `PPSA99198` inteira para `/data/homebrew/`, de forma a ficar `/data/homebrew/PPSA99198/eboot.bin`.
   Use o **Send to PS5** do builder (digite o endereço do console) ou qualquer programa de FTP.
2. A parte demorada é `Data/`: 53 pacotes, cerca de 24,4 GiB. Com outro programa de FTP, copie **`Data.idx` por
   último**. Um pacote copiado pela metade aparece no log (`[ps5] game data: ...`).
3. Inicie o **Longshot** pela tela inicial ou pelo seu launcher de homebrew.

A primeira visita a cada lugar engasga enquanto os shaders são criados. Eles ficam guardados, e as visitas seguintes
são suaves.

---

## Perfis de console

A pasta é montada para um modelo de console, e as configurações dele vão para `longshot_env.txt`. Uma pasta montada
para o console base também roda no Pro, no modo do console base.

| | PS5 / PS5 Slim (`base`) | PS5 Pro (`pro`) |
|---|---|---|
| Perfil do kernel (`attribute3`) | `0x140040` | `0x8540040` (CPU em frequência alta) |
| Limite de textura no modo Auto (`RX_VK_TEX_MAX_DIM`) | 256 texels | 1024 texels |
| Orçamento do renderizador (`HOS_PS5_RENDER_MB`) | 1280 MiB | 3584 MiB |
| Memória livre reservada ao jogo (`HOS_PS5_TEX_RESERVE_MB`) | 2048 MiB | 1600 MiB |
| Piso de memória (`HOS_PS5_MEM_FLOOR_MB`) | 256 MiB | padrão |
| Texturas sem uso mantidas por (`RX_VK_EVICT_MIN_UNUSED`) | 10 quadros | 60 quadros |
| Saída padrão (Auto do menu) | 1280x720 | 1920x1080 |

Em **Graphics → GPU and memory → Texture scale**, o padrão é **Original (100%)**. A escala vale após reiniciar o jogo. Materiais ASTC 2D com amostragem filtrada podem usar de 25% a 200% da largura e da altura originais, em passos de 25 pontos. Acima de 100%, o upload usa interpolação bilinear. Auto usa o perfil do console. Acesso exato a texels, alvos de renderização e limites de memória têm prioridade.

Os dois perfis também ligam a arena temporária, o descarte de texturas por zona, o pool de Direct Memory e a
devolução de páginas do heap. A lista exata é `MODELS` em [ps5/builder/pipeline.py](ps5/builder/pipeline.py). Uma
linha que você acrescentar ao `longshot_env.txt` no console fica até você copiar uma pasta nova por cima.

---

## Menu e controles

**Abrir o menu:** aperte **o clique do touch pad e Options juntos** (o − e o + do Switch).
**Navegar:** L1/R1 trocam de aba, o direcional escolhe uma linha e a altera, Círculo confirma, Xis volta ou fecha.

Abas: **Graphics**, **Audio**, **Gameplay**, **Controls**, **Amiibo**, **Debug** e **Mods**.

| Linha | No console |
|---|---|
| Output resolution (Graphics) | Escolhe o modo de vídeo no próximo início. 1280x720 é o mais seguro no console base |
| Upscaler (Graphics) | AMD FSR 3.1, ou FSR 4 quando os arquivos dele estiverem presentes ([abaixo](#opcional-amd-fsr-4-lite)) |
| Frame generation (Graphics) | Ligado desde o início, em 2x |
| Microphone (Audio) | O microfone do DualSense, com medidor de nível |
| Show clock, gráfico de memória (Gameplay) | Sobreposições opcionais |
| Game language (Gameplay) | *Follow the console* ou um idioma fixo; vale após reiniciar |
| GPU freeze shader, Shader probe (Debug) | Liga/desliga: pula um shader novo na sessão que travou a GPU, salvo no travamento |

As configurações ficam em `longshot_options.ini`; apague-o para voltar ao padrão. DLSS, XeSS, Reflex, Anti-Lag,
V-Sync, as linhas de teclado e mouse e o Discord não se aplicam ao console.

**Controles** (o DualSense do usuário que iniciou o título; a aba Controls permite remapear):

| Switch | DualSense |
|---|---|
| A / B / X / Y | Círculo / Xis / Triângulo / Quadrado |
| L, R / ZL, ZR | L1, R1 / L2, R2 |
| − / + | Clique do touch pad / Options |
| Analógicos, cliques dos analógicos, direcional | Os mesmos |

A vibração funciona. Os sensores de movimento e a superfície do touch pad não são lidos.

---

## Mods

Copie mods de RomFS para `/data/homebrew/PPSA99198/mods/`, como pasta (`mods/<nome>/romfs/...`) ou `.zip` (com
`romfs/...` ou `<nome>/romfs/...` dentro). Na aba **Mods** do menu, reordene ou ligue e desligue cada um (salvo em
`mods.json`); reinicie o jogo para aplicar.

- Mods em pasta e em `.zip` começam ativados, a menos que o nome comece com `-` ou `_`.
- Quando dois mods têm o mesmo arquivo, vence o que estiver mais abaixo na aba **Mods** (sem `mods.json`, vale a ordem
  alfabética pelo nome: `01-...`, `02-...`).
- Em tempo de execução só mods de RomFS são carregados. Patches de ExeFS (`.pchtxt`, `.ips`) são aplicados no build.
- Tabelas de tamanho de recursos de mods e arquivos maiores que os originais são mesclados automaticamente em
  `modcache/rsizetable.zs`.
- ZIPs ativos são extraídos para `modcache/zips/`; a pasta `modcache/` pode ser apagada com o jogo fechado.

Regras completas, limites e o formato dos arquivos: [docs/dev/reference/mods.md](docs/dev/reference/mods.md).

---

## Amiibo

Marque **Download amiibo** no builder (`--amiibo`) e escolha uma figura na aba **Amiibo**. Os nomes e imagens vêm da
AmiiboAPI, são baixados no seu PC para a pasta do título e nunca são compartilhados. Não são necessárias chaves nem
dumps. Detalhes: [docs/amiibo.md](docs/amiibo.md).

---

## Opcional: AMD FSR 4 (Lite)

O título usa AMD FSR 3.1 por padrão. Para usar o FSR 4 (Lite, INT8) na GPU RDNA 2 do PS5:

1. Baixe uma release de [Mob1K7105/beamng-fsr4-linux](https://github.com/Mob1K7105/beamng-fsr4-linux/releases) e
   descompacte.
2. Copie a pasta `lite/` dela para `/data/homebrew/PPSA99198/fsr4/lite/`.
3. Inicie o jogo: os arquivos são encontrados no início e o FSR 4 fica disponível.

Mais: [docs/PS5_FSR4.md](docs/PS5_FSR4.md).

---

## Arquivos no console

```text
/data/homebrew/PPSA99198/
├── eboot.bin, image.bin        o título, feito a partir do seu jogo
├── sce_sys/, sce_module/       metadados e módulos de sistema do título
├── Data/, Data.idx             os dados do jogo: 53 pacotes e o índice (copie Data.idx por último)
├── longshot_env.txt            as configurações do perfil de console
├── longshot_options.ini        suas configurações do menu
├── mods.json                   a ordem e ativação dos seus mods
├── language.txt                o idioma escolhido no menu
├── user/                       SEUS SAVES: faça backup
├── mods/, modcache/            seus mods, ZIPs extraídos e tabela de tamanhos mesclada
├── amiibo/                     o catálogo de amiibo, se baixado
├── fsr4/lite/                  arquivos opcionais do FSR 4
├── cache/, radv-shader-cache/  shaders criados durante o jogo (podem ser apagados)
└── logs/, bug-reports/         logs, relatórios de memória e de travamentos
```

---

## Atualização e saves

1. Faça backup de `user/`, `longshot_options.ini` e `mods.json` do console por FTP.
2. Monte de novo com o builder novo (na mesma pasta, para que `longshot-ps5-work` deixe o build mais curto).
3. Copie a nova `PPSA99198` por cima da que está no console. Saves e configurações são mantidos.

Depois de uma atualização que muda o renderizador, apagar `cache/` e `radv-shader-cache/` evita shaders antigos.

---

## Problemas conhecidos

- **Monster Coliseum**: um compute shader (`53fcaee4dc45c6ee`) pode travar a GPU. O builder deixa de fora os shaders
  conhecidos por travar (o que eles desenham fica faltando). Com **Debug → GPU freeze shader** ligado (o padrão),
  um shader em que a GPU trava fica de fora dali em diante e entra na lista do `longshot_options.ini` no próprio
  travamento, então a próxima inicialização passa por ali. Só um shader novo naquela sessão (desenhado pela primeira vez
  nos últimos 600 frames) fica de fora: um que já rodava há muito tempo sem travar pode ser um que a imagem toda precisa,
  e pulá-lo deixa a tela preta.
- **Memória no PS5 base**: em sessões longas com muitas trocas de área, o título pode fechar de propósito quando a
  memória livre fica baixa, para proteger seu save. Inicie de novo pela tela inicial. Salvar antes de trocar de área e
  usar 1280x720 ajuda.
- **Áreas jogadas** incluem Kokiri Forest, Hyrule Field, Lon Lon Ranch, Kakariko, Zora's Domain, Gerudo Valley e o
  Forest Temple. As demais foram menos testadas.
- Os shaders engasgam na primeira visita a cada lugar.

---

## Solução de problemas

- **O build para ao traduzir ou compilar, sem erro claro:** faltou memória. Feche outros programas, reduza **Memory to
  use** (mínimo de 2 GB) e monte de novo; ele continua de onde parou.
- **"the game file gave no program":** não é a versão suportada do jogo, ou não é um `.nup`.
- **O Send to PS5 falha:** o console precisa estar ligado, com o servidor FTP na porta 2121 ou 1337, naquele endereço.
- **O Longshot não aparece na tela inicial:** a pasta precisa ser exatamente `/data/homebrew/PPSA99198`, com
  `eboot.bin` direto dentro dela.
- **Um travamento ou congelamento:** veja `bug-reports/` e `logs/` no console e inclua esses arquivos (nunca arquivos
  do jogo) no relato.

---

## Para desenvolvedores

- Guia de desenvolvimento: [docs/dev/README.md](docs/dev/README.md). Port para PS5: [docs/PS5.md](docs/PS5.md) e
  [ps5/README.md](ps5/README.md).
- O kit (tudo do título que não é o jogo) é montado por `ps5/builder/build_kit.sh`; os pacotes por
  `ps5/builder/package.py`. O workflow **Builder release** monta e anexa os pacotes quando uma release é publicada.
- Os testes rodam sem o jogo: `python -I -B tests/run_all.py`.
- As branches seguem o git flow: features para `develop`, releases para `LongShot-Plus-Stable`, com tags
  `vX.Y.Z-plus`.
- Como contribuir: [CONTRIBUTING.md](CONTRIBUTING.md). Releases: [RELEASING.md](RELEASING.md).

---

## Licença e créditos

Software livre sob a [GNU General Public License, versão 3 ou posterior](LICENSE). O Longshot é uma versão modificada
do [Hookshot](https://github.com/NotRexed/Hookshot) de NotRexed, sob a mesma licença, e inclui código do Eden e do
suyu. Partes de terceiros sob outras licenças compatíveis com a GPL (Sirit, Vulkan Memory Allocator, SDL, Opus,
Dear ImGui, zstd, zlib, OffsetAllocator, as fontes Libertinus, zbic e as ferramentas a64-kit) mantêm seus avisos nas
próprias pastas.

- **MagicBeanDev e os colaboradores do Longshot**: [Longshot](https://git.magicbean.dev/MagicBeanDev/Longshot), a
  recompilação e o renderizador Vulkan.
- **NotRexed e os colaboradores do Hookshot**: o Hookshot e as ferramentas a64-kit.
- **HeydeMoura**: o port para PS5 (`PS5_Vulkan`, RADV no PS5) e o builder multiplataforma.
- **groovy2312**: o PS5 Longshot Plus, do qual este repositório é um fork.
- **[renan-marcel](https://github.com/renan-marcel)**: mantenedor deste fork: mods em `.zip` e a aba Mods, o microfone do
  DualSense, os amiibo virtuais, a gestão de memória no PS5 e a release v0.3.40-plus.
- **Eden** e **Eglantine** (recompilador de shaders), **suyu** (decodificadores gráficos, tradutor AArch64), **Mesa**
  (RADV, NAK), **[EvilBoyce](https://github.com/evilmfkr/Hookshot)**, **[Lichii](https://github.com/zortos293/Lichii)**,
  **[nxnative](https://github.com/seedds/nxnative)**, **[llvm-mingw](https://github.com/mstorsjo/llvm-mingw)**,
  **[zbic](https://github.com/kinnay/zbic)**, **[AmiiboAPI](https://www.amiiboapi.com)**, e todos que testaram no PS5,
  PS5 Slim e PS5 Pro.
- AMD FSR 3.1 e FSR 4 são tecnologias da AMD; AMD, Radeon e FidelityFX são marcas da Advanced Micro Devices, Inc.

O Longshot é um projeto não oficial de fãs, sem vínculo com a Nintendo ou a Sony nem endosso delas. The Legend of Zelda
e Ocarina of Time são marcas da Nintendo. PlayStation e PS5 são marcas da Sony Interactive Entertainment.
