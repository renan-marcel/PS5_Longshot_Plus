# Ficha de inventário para migração Switch→PS5

Preencha esta ficha antes de estimar o port e atualize-a durante a implementação. Use caminhos relativos ao projeto e referências de versão; não inclua dados privados do jogo.

## Identificação e estratégia

- Projeto / versão do jogo:
- Data e responsável pelo inventário:
- Estratégia: [ ] portar código-fonte [ ] recompilação estática/HLE [ ] outra:
- Estado de direitos e autorização para desenvolvimento:
- Hardware e ambiente de teste disponíveis:
- Critério de sucesso do port:

## Dependências fixadas

| Componente | Obrigatório/opcional | Origem | Tag/commit/hash | Licença | Consumidor | Estado/observações |
|---|---|---|---|---|---|---|
| SDK e toolchain | | | | | | |
| Runtime/CRT e linker | | | | | | |
| Driver gráfico | | | | | | |
| Tradutor de shaders | | | | | | |
| Camada de compatibilidade | | | | | | |
| Áudio/codecs | | | | | | |
| Dados e empacotador | | | | | | |
| Upscaler/geração de quadros | | | | | | |
| Ferramentas de build e teste | | | | | | |

## Serviços e APIs usados pelo jogo

| Área | Chamadas/formato usado | Implementação disponível? | Diferenças ou lacunas | Teste mínimo |
|---|---|---|---|---|
| Arquivos e diretórios | | | | |
| Memória e mapeamento | | | | |
| Threads e sincronização | | | | |
| Gráficos e shaders | | | | |
| Controles e usuários | | | | |
| Áudio e microfone | | | | |
| Relógio e temporizadores | | | | |
| Idioma e configuração regional | | | | |
| Saves e estado persistente | | | | |
| Rede ou serviços externos | | | | |
| Vídeo e codecs | | | | |

## Recursos e limites

- Resoluções e modos de saída necessários:
- Formatos de textura e shader relevantes:
- Extensões Vulkan obrigatórias:
- Orçamento de memória estimado para jogo / driver / caches:
- Maiores arquivos e padrão de leitura:
- Espaço e tempo de build no PC:
- Tempo de transferência/instalação aceitável:
- Cache de shaders: local, versão e invalidação:
- Dados: [ ] pasta [ ] pacotes; motivo:
- Pré-carregamento: cenas candidatas, limite e condição de pausa:
- Recursos opcionais de imagem: dependências e caminho de fallback:

## Plano de validação

| Cenário | Métrica/resultado esperado | Como reproduzir | Executado no console? | Resultado/log |
|---|---|---|---|---|
| Inicialização e encerramento | | | | |
| Cena com maior carga de CPU | | | | |
| Cena com maior carga gráfica | | | | |
| Streaming de dados e troca de cena | | | | |
| Entrada, desconexão e reconexão | | | | |
| Áudio, voz e vídeo | | | | |
| Memória e cache frio/quente | | | | |
| Preferências e reinício | | | | |
| Suspensão/retorno ao sistema | | | | |
| Pacote incompleto ou incompatível | | | | |

## Decisões e riscos em aberto

| ID | Decisão/risco | Impacto | Opções avaliadas | Próxima ação | Responsável/estado |
|---|---|---|---|---|---|
| D-01 | | | | | |

## Marcos

- [ ] Prova de viabilidade: inicialização, log, controle, frame e cena representativa.
- [ ] Toolchain fixada e build mínimo reproduzível.
- [ ] Serviços essenciais e caminho de arquivos funcionando.
- [ ] Cena de referência renderizada e comparada.
- [ ] Controles e configurações persistentes utilizáveis.
- [ ] Dados empacotados ou instalados e verificados.
- [ ] Testes de memória, carregamento e pacing concluídos.
- [ ] Licenças, proveniência, limitações e instruções de build documentadas.
