# M1 - Renderer DS isolado - Design

Data: 2026-11-29. Pai: `2026-11-29-oot-dsi-port-design.md` (marco M1). Não depende da ROM.

## Intenção

Ter o tradutor de display lists F3DEX2 para o geometry engine (GE) do DS pronto e testado antes de existir
qualquer asset do jogo, com a mesma interface que o fork 3DS usa (`gfx_init`, `gfx_start_frame`, `gfx_run`,
`gfx_end_frame` em `port/src/gfx/gfx_pc.h`), para que no M3/M4 ele substitua o renderer do 3DS sem mudar o jogo.

## Metas

- Decodificar F3DEX2 como o jogo emite (`include/ultra64/gbi.h` do fork 3DS, `F3DEX_GBI_2`).
- Transformação e projeção no GE: matrizes N64 (s15.16) convertidas para o formato do DS (20.12).
- Iluminação por vértice na CPU em ponto fixo (até 7 luzes direcionais + ambiente, como `gfx_pc.c`),
  porque o GE tem só 4 luzes e outro modelo.
- Texturas N64 convertidas para formatos do DS, com cache e envio à VRAM no VBlank.
- Combiner: mapear os modos usados pelo jogo para os modos de polígono do DS (modulate, decal, shade, prim).
- Retângulos 2D (`G_FILLRECT`, `G_TEXRECT`) desenhados como quads em projeção ortográfica.
- Testes no host (macOS, cc) para tudo que não toca hardware.
- Demo `.nds` com cenas sintéticas para inspeção no melonDS e no DSi.

## Fora do escopo

- Assets reais, endianness de dados da ROM, mapa de memória do jogo (M3).
- Fog, mip, z-fighting de decals, frame skip: entram quando houver cenas reais para medir (M4/M5).

## Decisões

- **Separação decoder/backend.** `rsp_decode.c` (C puro, sem libnds) mantém o estado do RSP/RDP e chama um
  backend por ponteiros de função (`GeBackend`). Backend de gravação no host para testes; backend NDS no DS.
- **Resolução de endereços plugável.** O fork 3DS distingue ponteiro nativo de endereço segmentado por faixas
  de endereço do 3DS (`seg_addr` em `gfx_pc.c`). No DSi a RAM fica em 0x02000000-0x02FFFFFF, que colide com o
  segmento 2. A regra do DSi é decisão do M3; no M1 o decoder recebe `void *(*resolve)(uint32_t w1, const
  uintptr_t seg[16])` e os testes usam uma regra simples.
- **Escala de vértices.** O GE usa vértices v16 (4.12, ±8). Vértices N64 são inteiros s16. Os s16 são
  enviados crus e a escala 1/4096 entra na matriz de modelo, como no port de Mario 64 DSi.
- **Cache de vértices** de 64 entradas (igual a `MAX_VERTICES` do `gfx_pc.c`).
- **Pilha de matrizes** do modelo mantida pelo decoder (10 níveis, como o RSP), e a matriz final carregada
  no GE por draw, não a pilha do GE.
- Código próprio; agonisingbasher e Hydr8gon apenas como referência.

## Divisão

- **M1a**: decoder (fluxo de DL, segmentos, vértices, matrizes, triângulos, geometry mode, viewport, luzes),
  backend de gravação, backend NDS sem textura, demo com cubo sintético via display list.
- **M1b**: texturas (TMEM, formatos, cache, VBlank), combiner, retângulos 2D, demo texturizada.

## Aceite

- Testes no host passam para cada comando suportado.
- Demo roda no melonDS (modo DS) e mostra as cenas esperadas; DSi físico no lote final de hardware.
- Comando não suportado: aviso uma vez, sem travar (como `SUPPORT_CHECK` do 3DS).

## Dependências para o M3

- O decoder espera matrizes no empacotamento de `guMtxF2L` (palavras de 32 bits). O `Matrix_MtxFToMtx` original
  (`src/code/sys_matrix.c`) grava meias-palavras u16, que em little-endian ficam trocadas aos pares. O fork 3DS
  contorna com `#ifdef __3DS__` delegando a `guMtxF2L`; o build do DSi precisa da mesma guarda.
- Ponteiros nativos do DSi (0x02xxxxxx) colidem com o segmento 2: a regra de `RspResolve` do DSi é do M3.

## Riscos

- Overflow na conversão de matriz com escala 4096: testar com os extremos de s16.
- Colisão ponteiro/segmento no DSi: tratada no M3, mas o decoder já não assume nenhuma faixa.
