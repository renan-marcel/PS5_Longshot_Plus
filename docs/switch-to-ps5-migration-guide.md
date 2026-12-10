# Guia de migração de um jogo de Switch para PS5

Este guia organiza o trabalho para levar um jogo originalmente executado no Nintendo Switch a um título nativo para PS5, usando uma camada de compatibilidade ou recompilação estática e um runtime gráfico Vulkan quando aplicável. Ele descreve dependências e uma sequência de implementação; não pressupõe um jogo, motor ou repositório específico.

## 1. Escolha a estratégia antes de portar

Registre qual destas situações se aplica:

1. **Código-fonte disponível:** portar o motor e o jogo diretamente para a plataforma de destino costuma dar mais controle sobre CPU, memória, renderização e serviços.
2. **Recompilação estática disponível:** traduzir o executável ARM64 para código nativo e fornecer uma camada que implemente as APIs e serviços do sistema Switch usados pelo jogo. É necessário reconstruir também o renderer e os caminhos de sistema operacional que o binário espera.
3. **Emulação:** executar o jogo por meio de um emulador não equivale a um port nativo. Confirme que esta opção atende aos requisitos de distribuição, desempenho e plataforma antes de investir nela.

Antes de avançar, faça uma prova de viabilidade: inicializar o título, apresentar um frame, ler um controle, carregar uma cena representativa e gravar logs no console. Mantenha a prova isolada do produto final.

## 2. Dependências e responsabilidades

Faça um inventário com versão ou commit fixado para cada dependência. Não use branches móveis em builds reproduzíveis.

| Camada | Dependências típicas | Responsabilidade | Decisão necessária |
|---|---|---|---|
| Toolchain e SDK de destino | SDK/homebrew toolchain do PS5, clang/LLVM compatível, headers e bibliotecas de importação | Compilar para x86-64 Prospero, resolver símbolos do sistema e empacotar o executável | Origem, revisão, licença, instalação e ferramentas de assinatura/empacotamento |
| Runtime e ligação | CRT de aplicação, linker script, resolvedor ELF→SELF, bibliotecas de runtime e receita de link | Entrada do processo, imports, módulos e formato executável | O que vem do SDK, do template e do projeto; quais funções exigem substituição |
| API gráfica | Driver Vulkan compatível com PS5 (por exemplo, RADV portado), headers Vulkan e SPIR-V, VMA opcional | Criar dispositivo, filas, recursos, sincronização e apresentar frames | Recursos Vulkan realmente usados pelo renderer e limitações do driver |
| Camada de compatibilidade Switch | Tradutor/recompiler, HLE de serviços e APIs usados pelo jogo, runtime de arquivos | Implementar as chamadas que o programa espera do ambiente Switch | Cobertura por serviço; chamadas ausentes; diferenças de semântica |
| Plataforma do jogo | Adaptadores de memória, threads, arquivos, relógio, áudio, entrada, idioma, saída e encerramento | Ligar a camada do jogo às APIs do PS5 | Reaproveitar uma abstração existente ou criar implementações próprias |
| Renderização e shaders | Renderer existente, tradutor de shaders Switch→SPIR-V, compilador/validador SPIR-V, caches | Converter comandos e shaders para a GPU do PS5 | Formatos, extensões, sincronização, compilação em tempo de execução |
| Áudio e mídia | APIs de áudio do SDK; codecs necessários (por exemplo, FFmpeg/dav1d) | Som, voz, vídeo e microfone opcional | Codecs usados, latência, licenças e uso de memória |
| Dados do jogo | Extrator/loader autorizado, formato de pacotes ou diretório de dados | Disponibilizar arquivos do jogo no runtime | Proveniência local dos dados, integridade, estrutura e método de atualização |
| Ferramentas de desenvolvimento | Python, CMake/Ninja ou Make, Git/submodules, scripts de build, transferência e logs | Reproduzir builds e diagnosticar no hardware | Versões mínimas, cache, espaço em disco e dependências por sistema operacional |
| Aprimoramentos opcionais | Upscaler temporal, geração de quadros, perfil de pré-carregamento | Melhorar resolução percebida, fluidez ou carregamento | Compatibilidade com o renderer, custo de memória, latência e qualidade visual |

### 2.1 Fixação, proveniência e licenças

- Registre URL de origem, commit/tag, licença, alterações locais e consumidor de cada dependência.
- Separe dependências obrigatórias para iniciar o jogo das opções adicionadas depois.
- Preserve avisos de copyright e distribua os avisos exigidos. Verifique em particular licenças copyleft e os termos de modelos de redes neurais.
- Gere um manifesto do kit com versões, hashes dos artefatos baixados e comandos de build.
- Nunca coloque chaves, dumps ou dados derivados do jogo em repositórios, logs compartilhados ou serviços externos. Use somente cópias e ferramentas cujo uso você esteja autorizado a realizar.

## 3. Sequência recomendada

### Fase 0 — Inventário e linha de base

1. Identifique arquitetura, formato e versão do executável e os requisitos mínimos do título.
2. Liste APIs gráficas, serviços do Switch, syscalls, codecs, formatos de shader, mecanismos de threading e acessos diretos a arquivos.
3. Separe o que é código do jogo, runtime de compatibilidade, renderer, dados, builder e ferramentas de distribuição.
4. Registre uma linha de base no ambiente original: cenas de referência, tempos de inicialização/carregamento, resolução, taxa de quadros, memória e entradas necessárias.
5. Preencha a [ficha de inventário](switch-to-ps5-migration-checklist.md) e marque riscos que bloqueiam a prova de viabilidade.

### Fase 1 — Toolchain e título mínimo

1. Fixe SDK, compilador, linker, CRT, script de link e ferramenta ELF→SELF.
2. Construa um executável vazio que inicia, grava no log do console, espera um evento e encerra corretamente.
3. Configure os metadados do título (identificador, modo de memória/CPU e parâmetros de inicialização exigidos pelo ambiente).
4. Automatize a montagem da pasta do título e valide imports e módulos antes de integrar o jogo.

**Saída da fase:** um título mínimo reproduzível, com log e empacotamento automatizados.

### Fase 2 — Runtime e serviço de sistema

1. Implemente inicialização, relógio, threads, afinidade quando disponível, sincronização e encerramento.
2. Implemente alocação alinhada e memória visível à GPU. Defina regiões, limites de endereço e política de reserva para driver, jogo e shaders.
3. Faça o caminho de arquivos funcionar com diretórios e dados empacotados; identifique todos os acessos que contornam a abstração (como `fopen`, `stat` ou leituras próprias do renderer).
4. Adicione idioma, saída de áudio, entrada e logs do sistema somente conforme o inventário de uso do jogo.
5. Faça falhas explícitas: logue serviço indisponível, arquivo inválido, falta de memória e versão incompatível.

**Saída da fase:** serviços mínimos testáveis sem depender de uma cena completa.

### Fase 3 — Gráficos e primeira cena

1. Construa o driver e o renderer com as versões e extensões requeridas pelo jogo.
2. Implemente apresentação, filas, sincronização, alocação de recursos e conversão dos formatos de textura.
3. Integre a tradução dos shaders e valide cada família com cenas pequenas. Armazene shaders traduzidos num cache versionado pelo jogo, tradutor, driver e opções relevantes.
4. Trate compilação de pipelines: registre tempos, erros e picos de memória; considere compilar previamente pipelines conhecidos em uma execução de preparação.
5. Compare imagem, profundidade, blending, precisão e comportamento de sincronização com a linha de base.

**Saída da fase:** uma cena reproduzível no console, mesmo que ainda haja limitações gráficas documentadas.

### Fase 4 — Controles e experiência de uso

1. Inicialize o serviço de usuário e o serviço de controle; trate tentativas de conexão, desconexão e troca de usuário.
2. Normalize botões, eixos e gatilhos para uma interface estável do jogo. Mapeie pela posição física dos botões, permitindo presets Nintendo, PlayStation e genérico.
3. Calibre dead zones, direção dos eixos, faixa dos gatilhos e repetição de navegação.
4. Encaminhe vibração com limites seguros e permita desligá-la ou ajustar sua intensidade.
5. Escolha uma combinação livre para abrir o menu de configurações. Não capture o botão PS reservado ao sistema.
6. Teste retorno ao menu do sistema, foco, suspensão/retomada e controles interceptados pelo shell.

**Saída da fase:** o jogo pode ser navegado e retomado sem teclado ou ferramentas de desenvolvimento.

### Fase 5 — Dados, empacotamento e integridade

1. Escolha entre arquivos soltos e pacotes. Arquivos soltos simplificam mods e diagnóstico; pacotes reduzem a contagem de arquivos e o custo de transferência.
2. Gere um índice no PC de desenvolvimento. Evite reconstruir árvores e tabelas grandes na inicialização do console.
3. Use cabeçalhos versionados, offsets alinhados, limites de tamanho, identificador de build e hashes para detectar mistura de pacotes ou cópias incompletas.
4. Escreva primeiro em arquivo temporário e publique o manifesto por último; assim uma interrupção não deixa um conjunto parcial parecendo completo.
5. Mantenha uma ferramenta de leitura de referência no PC e compare bytes e caminhos com os arquivos de origem autorizados.
6. Teste caminhos longos, nomes repetidos, arquivos grandes, leituras concorrentes, listagem de diretórios e todos os leitores diretos do renderer.

**Saída da fase:** dados identificados por build, verificáveis e lidos sem varreduras caras na inicialização.

### Fase 6 — Configurações persistentes

1. Defina uma estrutura de opções com valores padrão válidos e uma tabela de metadados para cada opção.
2. Salve por nomes estáveis, não por posição de linha; preserve compatibilidade ao renomear ou mover itens.
3. Separe opções aplicadas imediatamente das que exigem reinício. Valide intervalo e versão do arquivo de preferências.
4. Organize opções por vídeo, áudio, controles, idioma e ferramentas de diagnóstico conforme o jogo exigir.
5. Exiba a ação dos botões de confirmar/voltar de acordo com o layout ativo.

**Saída da fase:** menu navegável por controle e preferências recuperáveis após reinício.

### Fase 7 — Upscaling e geração de quadros (opcional)

1. Primeiro estabilize renderização nativa, pacing, vetores de movimento, exposição e histórico temporal.
2. Integre um upscaler temporal compatível com as entradas do renderer (cor, profundidade, motion vectors, jitter e exposição). Atualize a matriz de projeção e a amostragem conforme o jitter pedido.
3. Aloque imagens intermediárias e históricos com formato e layout corretos; meça memória em todas as resoluções-alvo.
4. Adicione geração de quadros apenas depois: escolha uma implementação suportada, forneça vetores/profundidade e defina como duplicar ou encaminhar áudio e entrada.
5. Separe taxa de renderização da taxa apresentada. Meça latência de entrada, pacing e estabilidade de apresentação, não apenas FPS exibido.
6. Compare qualidade em movimento, HUD, transparências, partículas, câmera rápida e cenas com cortes. Mantenha um caminho simples para desativar cada opção.

**Saída da fase:** recursos opcionais com controles, limites de memória e critérios visuais documentados.

### Fase 8 — Pré-carregamento e ajuste de desempenho (opcional)

1. Meça separadamente leitura de armazenamento, descompressão, criação de objetos e compilação de shaders.
2. Registre perfis de arquivos abertos por cena durante execuções representativas e ordene os arquivos por probabilidade de uso.
3. Leia em blocos com prioridade baixa, limite explícito de memória e pausa quando o jogo ou o renderer estiverem sob pressão.
4. Não mantenha cópias de arquivos já consumidos pelo jogo sem necessidade. Libere entradas quando cena e vizinhanças mudarem.
5. Ignore arquivos acima de um limite configurável e mantenha o jogo funcional quando a leitura antecipada não couber na memória.
6. Compare tempos com e sem pré-carregamento; se o tempo estiver em CPU, shaders ou construção da cena, leitura antecipada não resolverá o gargalo.

**Saída da fase:** melhoria medida em cenas específicas sem aumentar falhas por pressão de memória.

### Fase 9 — Validação no console e distribuição

1. Teste áreas com maior carga gráfica, de CPU, áudio e streaming, além de inicialização e encerramento repetidos.
2. Teste controle desconectado, segundo usuário, retorno do sistema, saves, mudança de idioma, espaço insuficiente e cache inválido.
3. Acompanhe logs e métricas de frame time, memória, leitura, compilação de shaders e apresentação.
4. Verifique integridade de todos os pacotes e compatibilidade entre título e dados antes de iniciar.
5. Gere pacote limpo a partir do kit fixado e valide licenças, avisos, configurações e arquivos incluídos.
6. Documente limitações conhecidas por recurso e hardware/ambiente em que cada teste foi executado.

## 4. Regras práticas de memória e cache

- Reserve memória para o jogo antes de definir o tamanho de caches. O driver, texturas, buffers, shaders e pré-carregamento competem pelo mesmo orçamento.
- Aplique limites separados a cache de shaders, dados antecipados e imagens temporais; ofereça um modo de memória reduzida.
- Não faça trabalho pesado de indexação, descompressão global ou compilação de todos os pipelines no primeiro frame.
- Grave dados de cache de forma atômica e invalide-os com identificadores de versão. Recuse cache incompatível em vez de tentar interpretá-lo.
- Registre o motivo de cada falha de alocação com o subsistema e o tamanho solicitado.

## 5. Critérios mínimos para considerar o port utilizável

- O título inicia, carrega e encerra sem intervenção de ferramentas de desenvolvimento.
- Uma sequência de jogo representativa pode ser concluída com controle e áudio funcionais.
- Não há corrupção visual ou de dados conhecida sem uma limitação descrita.
- Preferências e dados são validados; erros de cópia ou versão resultam em mensagem/log acionável.
- Performance, frame pacing e uso de memória foram medidos em cenas representativas.
- Dependências, licenças, versões, comandos e limitações estão registrados.

## 6. Índice de referências de apoio

Use estas categorias ao montar a documentação específica do projeto:

- **Catálogo de plataforma:** toolchain, SDK, driver, ligação, runtime e referências de implementação.
- **Entrada:** layout de amostra, mapeamento de botões, usuários, rumble e limites do controle.
- **Configurações:** navegação, persistência, opções imediatas e opções que exigem reinício.
- **Renderização:** upscaler, geração de quadros, memória intermediária, pacing e logs.
- **Pré-carregamento:** coleta de perfis, índice de dependências, fila, limites e métricas.
- **Dados:** formato de pacotes, índice, integridade, builder, leitores e atualização.

Esses documentos devem descrever comportamento e contratos reutilizáveis, deixando paths, nomes de executáveis e decisões próprias do jogo em anexos específicos do projeto.
