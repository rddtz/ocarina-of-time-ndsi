# Port de Ocarina of Time para Nintendo DSi - Visão geral

Data: 2026-11-29. Estado: rascunho para aprovação.

## Intenção

Jogar Ocarina of Time completo, do início ao fim, no DSi físico do autor, sem falhas causadas pelo port.
"Sem falhas" significa: o estado do jogo se comporta como no N64 com as mesmas entradas, nenhuma cena trava ou
fica inacessível, e o jogo roda na velocidade original.

## Metas

- Campanha completa jogável, criança e adulto, em DSi físico (TWiLight Menu++).
- Lógica do jogo a 20 atualizações por segundo em tempo real, como no N64. Se uma cena grande não couber
  mesmo após otimizar, lentidão pontual é aceita desde que o jogo continue jogável (decisão do autor).
- Estado do jogo igual ao do N64 nas mesmas entradas: flags, inventário, eventos, IA e sequência de estados
  idênticos; posições, ângulos e outros floats dentro de uma tolerância numérica pequena (decisão do autor).
- Saves persistentes no cartão SD.
- Jogo adaptado às duas telas: jogo na tela de cima, interface na de baixo (itens C, ocarina, mapa, botas),
  no modelo do OoT3D e do fork 3DS (decisão do autor).
- Controles com duas opções configuráveis (decisão do autor): D-pad em 8 direções com botão modificador para
  andar devagar, e analógico virtual na tela de toque com magnitude contínua.
- Áudio com a melhor fidelidade alcançável (decisão do autor).

## Fora do escopo

- DS original (4 MB). Só DSi.
- 60 fps, widescreen, 3D estereoscópico, melhorias de jogo.
- Master Quest e outras versões da ROM.
- Distribuir ROM, assets ou builds com assets.

## Anti-metas (falha mesmo que "funcione")

- Mudar a lógica do jogo para ganhar desempenho (pular atualizações de lógica, simplificar IA, física ou colisão).
- Reimplementar sistemas do jogo em vez de usar o código da decomp.
- Fidelidade visual sacrificada a ponto de esconder informação de jogo (inimigos, alvos, puzzles, texto).

## Restrições

- Hardware: ARM946E-S a 134 MHz sem FPU, 16 MB de RAM, geometry engine fixo (~2.048 triângulos por quadro,
  512 KB de VRAM de textura), ARM7 para áudio e E/S, 2 telas 256x192.
- ROM: NTSC-U 1.0, extraída pelo autor do próprio cartucho. Ainda não disponível; marcos que dependem dela
  ficam bloqueados até lá.
- Legal: o repositório contém só código. Assets são gerados localmente a partir da ROM do usuário.
- Desenvolvimento em macOS (Apple Silicon); teste em melonDS e no DSi físico.
- Regras do autor: branch por trabalho, commits pequenos, nada de dados brutos modificados.

## Abordagens consideradas

| Abordagem | Troca | Decisão |
|---|---|---|
| A. Fork do port de 3DS (Andresac90/OOT-64-3DS-Port) + backend novo para o DS | Jogo inteiro já roda em ARM little-endian, com ferramentas de comparação contra o N64. Falta renderer, áudio e caber em 16 MB. | **Escolhida** pelo autor |
| B. Estender agonisingbasher/ocarina-of-time-dsi | Já roda no hardware do DS, mas reimplementa o jogo (usa ~15 arquivos da decomp). Cada sistema recriado é fonte de falhas. | Descartada: contraria "sem falhas" |
| C. Partir direto de zeldaret/oot com camada própria | Mesmo resultado de A, refazendo shims que o 3DS já resolveu. | Descartada: custo sem ganho |

Peças reaproveitadas de outros projetos:
- jnmartin84/oot-dc (Dreamcast, 16 MB): referência de como o jogo inteiro cabe em 16 MB e de áudio em vozes de
  hardware (AICA). Sem licença declarada: só referência.
- agonisingbasher: decodificador F3DEX2 e emissão no geometry engine em ponto fixo (`source/gfx/f3dex2.c`,
  `source/gfx/ge_draw.c`), cadeia de mip, medições de custo. Licença não declarada: só referência; código
  escrito por nós. Copiar trechos só se o autor pedir e obtiver permissão. Decisão do Claude.
- Hydr8gon/sm64 (DSi): renderer no geometry engine (`src/nds/nds_renderer.c`), truques de Z para 2D e decals,
  fila de texturas no VBlank, áudio convertido na compilação e tocado no ARM7.
- 3DS: interface da tela de baixo (minimapa, corações, itens C, ocarina, botas), ferramentas `tools/statediff`.

## Arquitetura

```
zeldaret/oot (via fork 3DS)   lógica, atores, cenas, sem mudanças de comportamento
        |
camada de port (shims 3DS)    memória, DMA, scheduler, threads, saves -> adaptados para libnds
        |
   +----+------------+-------------+--------------+
 gfx DS            áudio DS      entrada/UI      dados
 F3DEX2 -> GE      seq. no ARM9  botões, toque   assets do SD sob demanda
 matrizes no GE    vozes no ARM7 tela de baixo   formatos nativos do DS
```

Decisões de arquitetura:
- **Renderer**: interpretar a display list F3DEX2 e emitir no geometry engine, com transformação e projeção
  feitas pelo hardware (matrizes carregadas no GE), não na CPU. O `gfx_pc.c` do 3DS transforma vértices em
  float na CPU, o que é caro sem FPU; ele serve de referência de semântica, não de base.
- **Ponto flutuante**: a lógica do jogo compila como está, com float emulado. Conversões para ponto fixo só
  em código do port (renderer, matrizes enviadas ao GE) ou em funções puramente matemáticas cuja saída seja
  provadamente igual dentro da tolerância medida pelo statediff.
- **Memória**: código e dados quentes na RAM; assets das cenas lidos do SD sob demanda (como o 3DS já faz com a
  ROM), com cache. O 3DS liga parte dos assets ao binário; no DSi isso precisa ser revisto.
- **Áudio**: base com sequências processadas no ARM9, amostras convertidas na compilação e tocadas pelos 16
  canais de hardware via ARM7. Para buscar a melhor fidelidade (pedido do autor), o que o hardware não faz
  (vozes acima de 16, reverb, filtros) entra depois, medido, só com o orçamento de CPU que sobrar da lógica.
  Decisão do Claude: a lógica tem prioridade sobre o áudio.
- **Pools de memória**: ZeldaArena, heap de atores e banco de objetos nunca menores que os do N64 (que roda em
  4 MB), para não mudar spawns de atores. Decisão do Claude.
- **Desempenho**: se o quadro não couber em 50 ms, pular o desenho, nunca a lógica. M2 não é portão de
  parada: os números orientam onde otimizar.
- **Toolchain**: devkitARM + libnds (devkitPro), a mesma das referências DS e 3DS. Decisão do Claude;
  trocar para BlocksDS é possível depois se houver motivo.

## Marcos

Cada marco tem spec própria, plano, branch e critério de aceite verificável.

| # | Marco | Depende da ROM | Aceite |
|---|---|---|---|
| M0 | Ambiente: devkitPro, melonDS, homebrew mínimo rodando no melonDS e no DSi físico, com medidor de tempo por quadro | não | .nds de teste roda nos dois e reporta ms por quadro |
| M1 | Renderer DS isolado: F3DEX2 -> GE com display lists sintéticas, testes no host para o decodificador | não | cenas sintéticas desenham igual à referência; testes passam |
| M2 | Bancada de desempenho no DSi físico: custo de float emulado, matrizes, triângulos, leitura do SD | não | números medidos em hardware a 134 MHz registrados |
| M3 | Fork 3DS compila e linka para ARM9 (stubs de gfx/áudio) | sim | binário gerado, cabe em 16 MB com assets fora |
| M4 | Boot até tela de título no melonDS | sim | logo N64 e título aparecem |
| M5 | Gameplay: arquivo novo, Floresta Kokiri, controle do Link | sim | lógica a 20 Hz no DSi físico em Kokiri |
| M6 | Áudio no ARM7 | sim | música e efeitos tocam sem atrasar a lógica |
| M7 | Duas telas, controles configuráveis, menus, saves no SD | sim | interface da tela de baixo usável; as duas opções de controle funcionam; salvar e carregar funciona |
| M8 | Validação completa: tour de todas as cenas nas duas idades, statediff contra N64, campanha no DSi | sim | nenhuma cena trava; statediff dentro da tolerância; campanha concluída |

## Verificação

- Estado do jogo: `tools/statediff` do fork 3DS adaptado para ler o estado do DSi (via melonDS) e comparar com a
  referência N64.
- Gráficos: comparação de framebuffer (fbdiff) com tolerância definida por marco.
- Hardware: toda entrega relevante roda no DSi físico; números de emulador não contam como aceite de
  desempenho.

## Riscos

- **CPU**: a lógica com float emulado pode não caber em 50 ms em cenas grandes. Mitigação: M2 mede cedo;
  otimizar matemática de libultra/sys_math sem mudar resultado.
- **Polígonos**: Hyrule Field e chefes podem passar do teto do GE. Mitigação: descarte e LOD no renderer,
  nunca no jogo.
- **Memória**: cenas grandes mais atores podem não caber em 16 MB junto com o código.
- **Licenças**: o upstream (zeldaret, 3DS) não declara licença; uso pessoal, sem distribuir binários.

## Deixado ao implementador

- Valor exato da tolerância de floats e lista de campos comparados (definidos no marco de verificação).
- Mapeamento exato de botões (Z, L, R, C) e layout da tela de baixo.

- Estrutura interna do renderer, formato de cache de texturas, formato dos assets convertidos.
- Ordem das tarefas dentro de cada marco.
- Ferramentas de medição.
