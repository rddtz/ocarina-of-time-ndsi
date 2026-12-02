# Ambiente de build (macOS, Apple Silicon)

Instalado em 2026-11-29.

## Versões

| Pacote | Versão | Fonte |
|---|---|---|
| devkitPro pacman | v6.0.2 | https://github.com/devkitPro/pacman/releases |
| devkitARM | r68-1 (GCC 16.1.0) | `dkp-pacman -S nds-dev` |
| libnds | 2.0.2-1 | idem |
| libfat-nds | 2.1.0-4 | idem |
| calico | 1.2.0-1 | idem |
| ndstool | 2.3.1-1 | idem |
| melonDS | 1.1 (macOS universal) | https://github.com/melonDS-emu/melonDS/releases |

## Instalação

```sh
# devkitPro (instalador sem assinatura digital; comando do release oficial)
gh release download -R devkitPro/pacman v6.0.2 -p devkitpro-pacman-installer.pkg
sudo installer -pkg devkitpro-pacman-installer.pkg -target /
sudo dkp-pacman -Sy --noconfirm nds-dev

# melonDS (o cask do Homebrew foi desativado em 2026-09-01)
gh release download -R melonDS-emu/melonDS 1.1 -p 'melonDS-1.1-macOS-universal.zip'
unzip melonDS-1.1-macOS-universal.zip && cp -R melonDS.app /Applications/
```

No `~/.zshrc`:

```sh
export DEVKITPRO=/opt/devkitpro
export DEVKITARM=$DEVKITPRO/devkitARM
export PATH=$DEVKITPRO/tools/bin:$PATH
```

Verificação: `tools/check_env.sh` (todas as linhas `OK`).

## melonDS em modo DSi

O modo DSi do melonDS exige BIOS ARM9/ARM7 do DSi, firmware e NAND, extraídos do DSi do próprio usuário
(por exemplo com dumpTool). Sem eles, só o modo DS (67 MHz, 4 MB) funciona.

## Opções (settings.txt)

Como no port de 3DS (`settings.txt`, linhas `chave=valor`), o DSi lê `sd:/oot/settings.txt` (ou
`fat:/oot/settings.txt`) no boot, ao lado de `oot_dsi.vrom`. Sem o arquivo valem os padrões.

- `frameskip=1`: pula o desenho de uma atualização quando o jogo está mais de meia atualização atrasado em relação ao
  N64 (20 atualizações/s); a lógica e o áudio continuam. Nunca dois seguidos, nunca um quadro com captura de tela
  pendente (fundo do menu de pausa). Mesma regra do Old 3DS (`game/port/src/3ds_main.c`). Padrão: `frameskip=0`.
- Build com o padrão ligado: `make -C dsi NDS_EXTRA=-DDSI_FRAMESKIP=1`
  (o `settings.txt` ainda pode desligar).
