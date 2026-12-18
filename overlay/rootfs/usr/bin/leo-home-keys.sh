#!/bin/sh
set -eu
dir="$HOME/.config/bananarchy"
mkdir -p "$dir"
slot="$(printf 'Esquerdo\nCentral\nDireito\n' | dmenu -i -p Botão)" || exit 0
case "$slot" in Esquerdo) id=0;; Central) id=1;; Direito) id=2;; *) exit 1;; esac
action="$(printf 'Notificações\nMenu\nWeb\nConfigurações\nContatos\nSMS\nCâmera\nAtalhos\n' | dmenu -i -p "$slot")" || exit 0
case "$action" in
 Notificações) key=notifications;; Menu) key=sys;; Web) key=webarchy;;
 Configurações) key=config;; Contatos) key=contacts;; SMS) key=sms;;
 Câmera) key=camera;; Atalhos) key=quick;; *) exit 1;;
esac
printf '%s\n' "$key" > "$dir/home-$id"
notify-send "Botão $slot" "$action"
