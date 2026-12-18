#!/bin/sh
# Lightweight keypad-friendly catalogue. No background downloader.
set -u
[ ! -e /tmp/bananarchy_duress_mode ] || exit 1
catalog() {
  printf '%s\n' 'lynx|Navegador de texto' 'mc|Gerenciador de arquivos' 'nnn|Explorador de arquivos' 'ncdu|Analisador de armazenamento' 'calcurse|Agenda' 'irssi|Cliente IRC'
}
rows() {
  catalog | while IFS='|' read -r pkg desc; do
    if /sbin/apk info -e "$pkg" >/dev/null 2>&1; then state='Instalado'; else state='Baixar'; fi
    printf '%s [%s] - %s\n' "$pkg" "$state" "$desc"
  done
}
while :; do
  if [ "$#" -eq 1 ]; then selection="$1"; shift; else
    selection="$(rows | dmenu -i -p 'Loja de aplicativos')" || exit 0
  fi
  pkg="${selection%% *}"
  case "$pkg" in lynx|mc|nnn|ncdu|calcurse|irssi) ;; *) exit 0;; esac
  if /sbin/apk info -e "$pkg" >/dev/null 2>&1; then
    action="$(printf 'Abrir\nVoltar\n' | dmenu -i -p "$pkg instalado")" || exit 0
    [ "$action" = Abrir ] || continue
    exec sxmo_terminal.sh "$pkg"
  fi
  action="$(printf 'Voltar\nInstalar\n' | dmenu -i -p "$pkg - requer internet")" || exit 0
  [ "$action" = Instalar ] || continue
  exec sxmo_terminal.sh sh -c '
    if doas -n /usr/bin/leo-app-install.sh "$1"; then
      printf "\nInstalação concluída.\n"
    else
      printf "\nFalha: verifique rede, espaço e disponibilidade do pacote ARMv7.\n"
    fi
    printf "Pressione OK/Enter para fechar.\n"
    read -r _ || true
  ' _ "$pkg"
done
