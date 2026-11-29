# M0 - Resultados

## melonDS 1.1, modo DS (2026-11-29)

Build: commit 7b06ce7, devkitARM r68-1, libnds 2.0.2.

| Campo | Valor |
|---|---|
| DSI | NO |
| CPU | 67MHZ |
| SD | FAIL (sem SD/DLDI configurado no emulador; esperado) |
| load 0: min / avg / max (período) | 14.013 / 16.669 / 16.715 ms (min 14.013 era um quadro parcial após o print; corrigido depois deste registro) |
| over 50 ms | 0 |

Cubo renderizado corretamente na tela de cima. Números de emulador não contam como aceite de desempenho.

## DSi físico (TWiLight Menu++)

Pendente: será feito pelo autor ao final, junto com os demais testes de hardware.

## Como ler

- `period`: vblank a vblank, sempre em degraus de ~16,7 ms.
- `work`: carga + desenho + envio ao GE, sem a espera do vblank. É este que se compara com 50 ms.
- Para o teste no DSi: subir `load` até `work avg` passar de 50 ms e registrar o último valor abaixo.
