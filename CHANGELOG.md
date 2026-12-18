# Bananarchy Linux changelog

This file preserves the upstream **Bananarchy Linux** public release history and separately records experimental Nokia LEO builds.

Release versions follow the `<year-letter><MM><DD>` format (where `2026` is `a`, followed by the two-digit month and day).

**Current device builds (`a1205` — codename `airtrain`)** — available in the [shared download folder](https://drive.google.com/drive/folders/1jS68CQbKJPrNM7MZgV64qi6penY5g1nM?usp=sharing):
- **Nokia 8110 4G (`nokia-argon`)** — `bananarchy-nokia-argon-a1205-airtrain.zip`
- **Nokia 2720 Flip (`nokia-beatles`)** — `bananarchy-nokia-beatles-a1205-airtrain.zip`
- **Nokia 800 Tough (`nokia-coconut`)** — `bananarchy-nokia-coconut-a1205-airtrain.zip`
- **Nokia 8000 4G (`nokia-sparkler`)** — `bananarchy-nokia-sparkler-a1205-airtrain.zip`

---

## Nokia 6300 4G (LEO) — build experimental 26 (2026-12-18)

Compilação de desenvolvimento exclusiva do LEO. Incorpora as mudanças posteriores à Hardware Fix 04, incluindo o commit `8ebae2fc` de rede, tela, interface e J2ME e o commit `72a3650` de tradução. Esta entrada registra a build experimental, preservando abaixo o histórico de releases do projeto original.

### Adicionado

- Grade principal 3 × 4, ícone de grade junto ao Menu, atalhos configuráveis na tela inicial e navegação contextual.
- Painel rápido com seis atalhos, ajustes de brilho/volume com porcentagem, indicação de mute e níveis de volume. Controles de música por pausa, reprodução, faixa anterior/próxima e encerramento.
- Ver senha com checkbox nos campos de Wi-Fi e APN, mantendo máscara de senha por padrão.
- Monitor de tarefas em linguagem simples, acionado por Configurações → Sistema ou toque longo (2 s) nas três listras, com RAM, quatro núcleos de CPU, swap/zram, temperatura condicional, atualização, fechamento individual, Fechar tudo e encerramento forçado individual. Htop permanece acessível.
- Limite de economia automática configurável (5–30%, padrão 15%) e notificação de carga completa a 100%. Seleção de governors da CPU e menu para salvar debounce de 45, 55, 80, 120 ou 160 ms, anunciado para reinicialização.
- Acesso ao microSD no gerenciador de arquivos e automontagem no boot.
- Loja por categorias Internet, Arquivos e Organizador, ação Atualizar, instalação de pacote nativo via repositórios assinados e catálogo de seis ferramentas de terminal.
- Jogos → Jogos J2ME com navegador em grade, importação de JAR/JAD para `~/Games` e acesso ao SD. FreeJ2ME como motor alternativo na tecla 3, com Java 8, revisão fixa, fontes e licença.
- Suporte experimental aos sensores VGA GC030A/BF20A1 do LEO no driver de câmera.

### Corrigido e alterado

- Wi-Fi — recuperação de DHCP, reconexão, detecção de rota e DNS, atualização do resolvedor e mensagens de diagnóstico.
- Dados móveis — descoberta do APN pelo operador de origem do SIM, tratamento de autenticação e verificação de rota de dados na ativação.
- Relógio — retentativas de sincronização via rede e servidores NTP alternativos durante o boot, com ajuste manual offline e opção GPS mantidos.
- Tela — revisão do despertar, bloqueio imediato após apagar por inatividade e timeout padrão de 15 s. Redução de brilho aos 10 s em uso comum. Jogos reconhecidos passam a reduzir aos 15 s e apagar aos 5 min. Fotos/câmera reconhecidas usam 1 min. Vídeos mpv em primeiro plano não apagam por inatividade. A tela bloqueada usa 10 s.
- Botões — Back direcionado a Backspace nos campos nativos de edição, retorno pelo botão superior direito e confirmação de rascunho SMS. Botão vermelho prioriza chamadas e saída de menus/apps. Power com toque curto de bloqueio/despertar e toque longo para energia.
- Interface — três regiões delimitadas para legendas inferiores, truncamento/rolagem de textos, eliminação de algumas duplicidades visuais e remoção de atalhos de categorias repetidos em Mais.
- Câmera — sondagem experimental VGA, tratamento de imagem RAW10/RGB24, rotação e adaptação do formato de captura. O driver preserva o formato de compatibilidade 800 × 600 sem alterar a resolução física VGA.
- J2ME — reconhecimento de JAD em maiúsculas junto ao JAR e correções LCDUI/GameCanvas, com dimensões declaradas pelo MIDlet e saída redimensionada para 240 × 320. Adaptação da navegação e teclas no FreeJ2ME.
- Tela cheia — prioridade de empilhamento das janelas fullscreen, restauração das dimensões na saída e tratamento do FreeJ2ME.
- Segurança — Webarchy passa a rejeitar erros de certificado TLS. O transporte nativo OpenSSL verifica certificado e identidade do servidor, mantendo TLS 1.2 mínimo. ReMEdy também verifica certificados HTTPS, restringe redirecionamentos e limita downloads de arquivos a 32 MiB.
- Compilação — correções de empacotamento, permissões de rootfs e links de dependências. Controle de notificações com limite de comprimento de caminho. Compilação de Java/emuladores e inclusão dos testes de rede e câmera.
- Traduções — corrigida a regressão do gettext que causou a falha da build 25. Oito catálogos ficaram com 2.554 chaves, com `15 s` e `Show password` localizadas. Catálogos regenerados/compilados antes do rebuild ARMv7, erros de chaves ausentes/excedentes detalhados e catálogo PT-BR novamente gerado.

### Validação automatizada

- [LEO source checks 175](https://github.com/joaopedr00000/Bananarchy-NokiaLeo/actions/runs/50230149603), sucesso.
- [Build Nokia LEO images 26](https://github.com/joaopedr00000/Bananarchy-NokiaLeo/actions/runs/50230149664), sucesso. Device Tree, Firehose, simulação de APN/DHCP/DNS/rotas, conversão VGA RAW10, compilação ARMv7/Java, suíte completa do host, imagens rootfs/boot, verificações de partições e hashes e instalador Windows offline aprovados.
- [Pacote Windows Offline](https://github.com/joaopedr00000/Bananarchy-NokiaLeo/actions/runs/50230149664/artifacts/17197262588) e [pacote de flash experimental](https://github.com/joaopedr00000/Bananarchy-NokiaLeo/actions/runs/50230149664/artifacts/17197791354) associados ao commit da build. Os artefatos têm retenção limitada.

### Pendências e próximos testes

A build 26 ainda não foi validada fisicamente. Em especial, Wi-Fi/4G, relógio, áudio frontal, câmera, despertar, cartão SD e J2ME.

O [roteiro de testes físicos](TESTES-LEO.md) detalha as verificações e limitações. A revisão do código também identificou que prioridade visual da softkey esquerda, duplicações de apps individuais em Mais, configuração/integração universal de senha, rádio, brilho mínimo em jogos, aplicação do debounce no boot, vídeo WebKit e encerramento de apps nativos ainda precisam de teste ou ajustes. Doom e jogos extras na loja não fazem parte do catálogo confirmado.

---

## Upcoming build `a1220` — codename `nelson`

Development build targeting **Nokia 8110 4G (`nokia-argon`)**, **Nokia 2720 Flip (`nokia-beatles`)**, **Nokia 800 Tough (`nokia-coconut`)**, and **Nokia 8000 4G (`nokia-sparkler`)**, introducing **Blackbox Mode** encrypted voice calls, a 9-language UI with RTL support, the **XYab** offline Yabasic IDE, **XRPN** scientific calculator, **xqr** QR scanner, **BAuth** 2FA vault, adaptive menus, mid-text cursor editing, and audio, telephony, and flip display fixes.

- **Blackbox Mode (`xblackbox`)**: added end-to-end encrypted voice calls over cellular, VoWiFi, userspace VoLTE, and non-ZRTP SIP using `liblapse` v2.1 (default Gear 3 `1200 bps` wideband with `16 kHz` Tier-2C enhancement and `0 B` idle RAM). Supports Smart Auto passive upgrades, in-call `[4]` upgrade/rekey/downgrade with 4-word SAS + 6-digit PIN verification, zero-dropout active-speech rekeying, 2720 Flip cover badges, Duress isolation, emergency plaintext bypass, and a dedicated **Blackbox** configurator with a 3-second audio self-test.
- **Multilingual UI (9 languages), keyboard layouts & RTL support (`xlocale`, `xkbd`)**: localized NeoUI, system menus, plugins, and notifications in English, Spanish, German, French, Dutch, Portuguese, Russian, Ukrainian, and Simplified Chinese. Added right-to-left (RTL) text and layout support, 13 keypad and external XKB layouts (including Cyrillic, Chinese Pinyin, Arabic, Hebrew, and Persian), and `#`-key cycling across all enabled layouts.
- **Offline Yabasic IDE (`xyab`) & adaptive menus**: added a `0 MB`-idle Yabasic 2.91 IDE with `#YAB` keyword and NeoUI/NeoNet SDK prediction, syntax highlighting, auto-indent, starter templates, and terminal execution integrated with `xfiles`; ranked **System** and **Apps** menus (and search results) by usage frequency while pinning active alerts and menu controls.
- **XRPN programmable scientific calculator (`xrpn`)**: added a `0 MB`-idle 4-level `X-Y-Z-T` RPN calculator with `#`-cycled `[f]`/`[g]` keypad shifts, a 6-tab function palette, 20 memory registers, 2-variable statistics, and a 100-step program editor/runner with `.rpn` save/load.
- **QR code scanner (`xqr`) & BAuth 2FA authenticator (`xbauth`)**: added a `0 MB`-idle camera and image QR scanner opening links in **Webarchy**/**Kopher** and passing `otpauth://` codes straight to **BAuth**, an offline `AES-256-GCM` TOTP/HOTP vault protected by a dedicated Master PIN.
- **Mid-text editing, chat wrapping & SMS upgrades**: added UTF-8 mid-text cursor navigation across NeoUI inputs, `dmenu`, and dialogs; added word/character wrapping with scrollback in `xirc`, `xtox`, `xquagr`, and `xcalendar`; and added `#`/`*` multi-select batch thread deletion, VoLTE duplicate filtering, and unified national/international conversation threads in `xsms`.
- **Audio, telephony, flip display & networking fixes**: fixed Nokia 2720 Flip `TA-1175` wired headset detection (`0017`), closed-flip music stuttering, and lid-transition panel flicker; added `xmusic` Left-softkey output switching and `xnetworks` **Hotspot Setup**; and improved single-SIM bring-up, `auto` VoLTE carrier support (such as Free Mobile France), and LTE persistence across reboots.
- **Verified target images (`--mkinitfs`)**:
  - `nokia-argon`: `images/bananarchy-nokia-argon.img`: `432519ab53efdc8ee1186ead328e5ee680b0bbca1d1526a48965097f84329cb5`.
  - `nokia-beatles`: `images/bananarchy-nokia-beatles.img`: `0d7c767ddd5389ed2e2a0b8f705c646eb8d153498686623c0c30ee77646e70ab`, `images/boot-bananarchy-nokia-beatles.img`: `445ede21482a07b09a780ead979548c2576be195a6d99c076970de0430e9e0fd`, `images/boot-lk2nd-nokia-beatles-display.img`: `f13db705a714aaebd2d8fcc2e0f7266d0e40268c0a276208117dfdf9d8f45351`.
  - `nokia-coconut`: `images/bananarchy-nokia-coconut.img`: `7ac52c86ba4deee8a20a40edb24af83776622e313c3920b6033f76ba6e487a2a`, `images/boot-bananarchy-nokia-coconut.img`: `734e6de255fef00e0cb61a9cf7b823a9dd913d49628c3ad181e80e14d470ced7`, `images/boot-lk2nd-nokia-coconut-display.img`: `9a5bd2da6cfd95c745d9c1acb2e3bc61afa339824810e3d160bf079e17b23192`.
  - `nokia-sparkler`: `images/bananarchy-nokia-sparkler.img`: `a927c193e1aa45636af7740085c05ff9d4652b801038ef52b216a20452245ddd`, `images/boot-bananarchy-nokia-sparkler.img`: `0f8b5ffa52ec5180d7381ca554881a21afad09fda2d8dd05ee953046a7bfe546`, `images/boot-lk2nd-nokia-sparkler-display.img`: `120ade81bc5416263a1afd95a29981675358b98516e105e5ed611edf258a29f7`.

---

## Build `a1205` — codename `airtrain` (2026-12-05)

This release ships across all four hardware-verified targets — **Nokia 8110 4G (`nokia-argon`)**, **Nokia 2720 Flip (`nokia-beatles`)**, **Nokia 800 Tough (`nokia-coconut`)**, and **Nokia 8000 4G (`nokia-sparkler`)** — adding scheduled alarms and calendar organization, vCard support, True Airplane Mode, Wi-Fi Hotspot with IPv6/IPv4 handling, native VoLTE/MCFG carrier matching, and charger/display fixes.

- **Alarm Clock (`xalarm`) & Calendar (`xcalendar`)**: added a scheduled alarm clock (weekday repeats, snooze presets, and Speaker-LRA-filtered ringtones) alongside a monthly/agenda calendar with `.ics`/`.vcs` import/export, 0% idle CPU, lockscreen wake, 2720 Flip cover alerts, and live NTP step updates.
- **Contacts vCard (`.vcf`) import & export**: added pure C++20 vCard 2.1/3.0/4.0 import/export in `xcontacts` and `xfiles` (Quoted-Printable and Base64 UTF-8) with Duress Mode sandboxing.
- **True Airplane Mode & Cell-Off Mode**: added persistent **Airplane Mode** (cutting Cellular, Wi-Fi, and Bluetooth together) and **Cell-Off Mode** (cellular only) across `xnetworks`, `Config`, status bars, and the 2720 Flip cover screen.
- **Universal Wi-Fi Hotspot & USB tethering reliability**: added `hostapd` WPA2-PSK hotspot support with automatic IPv6 ULA/RA/NAT66 or IPv4-only fallback (`filter-AAAA`), fixed `usb0` hotplug coexistence and isolated NAT/DNS routing, and enabled `fq_codel` as the default packet scheduler.
- **VoLTE / IMS registration & `.mbn` carrier matching**: aligned IMS bearer discovery and `/64` IPv6 + TCP SIP fallback on `wwan1`, added automatic carrier `.mbn` matching, fixed `ModemManager` built-in plugin loading, and sped up incoming call pickup.
- **Custom NTP server, charger indicator (`0016`) & display power fixes**: added **Config -> NTP server**, fixed PM8916 charger unplug/replug state freezes, gated XLibre SPI uploads on active DPMS, batched `st` cell repaints, and tuned PipeWire idle quantum bounds.
- **Verified archives (`--mkinitfs`)**:
  - `bananarchy-nokia-argon-a1205-airtrain.zip`: SHA-256 `86cc7928b2a38cf1425948ea2463504b2a7a6afac82cd8eab6b919f1ccc0fb06` (`images/bananarchy-nokia-argon.img`: `c3b8f2d0f943fee3f582fb12df7d21eadd516456bdc4e5ffeda64f91712f4aaa`, alongside `bootloader/lk2nd-msm8909.img`).
  - `bananarchy-nokia-beatles-a1205-airtrain.zip`: SHA-256 `47c9df3c9c7d722476cd70c1dc5563c9d6c8f5e9153d378676b04b4a9a76433f` (`images/bananarchy-nokia-beatles.img`: `ce3b330fe977e4406c0328f4195632d14e7bda00b4db8c2379445da9d45ff1f2`, `images/boot-bananarchy-nokia-beatles.img`: `81abb2ec5b14ad09ca1890a756bc51e7d9d4aae5fc39b8cadc3850f72236794d`, `images/boot-lk2nd-nokia-beatles-display.img`: `f13db705a714aaebd2d8fcc2e0f7266d0e40268c0a276208117dfdf9d8f45351`).
  - `bananarchy-nokia-coconut-a1205-airtrain.zip`: SHA-256 `a3833db77f42f7717ec55eb1ed519c848437211be51ab183d9c66e2c06d3cf05` (`images/bananarchy-nokia-coconut.img`: `fb3a8ad1ddd3a4e7ddc86e056f99f9b746e8771f2957a5d4e3fc99a7a11a2ccf`, `images/boot-bananarchy-nokia-coconut.img`: `aa2815294a6710c7cb37298e4ea1557e6b817dd56a98f73aa8ab4a5bc4170fbe`, `images/boot-lk2nd-nokia-coconut-display.img`: `9a5bd2da6cfd95c745d9c1acb2e3bc61afa339824810e3d160bf079e17b23192`).
  - `bananarchy-nokia-sparkler-a1205-airtrain.zip`: SHA-256 `d340ce2c6c3bd8a65667308b14f9831e68fc7204aa20ab5da5361c52978db45f` (`images/bananarchy-nokia-sparkler.img`: `56cafcfad684736c3de9692d6d8fe5efda598913be3bbbaa5240613760d2609f`, `images/boot-bananarchy-nokia-sparkler.img`: `2e8a9989f258c4d621731657d9004511bac89df1bc6df3c0653aea0751bad6ff`, `images/boot-lk2nd-nokia-sparkler-display.img`: `120ade81bc5416263a1afd95a29981675358b98516e105e5ed611edf258a29f7`).

---

## Build `a1125` — codename `ampere` (2026-11-25)

Delivered 48 kHz WCD/PM8909 audio across all four targets, Qualcomm `.mbn` IMS profile management with 4G-only VoLTE and `SWu` VoWiFi, Dual-SIM LTE data fixes, system-core keypad debouncing, and standby improvements.

- **48 kHz WCD audio, downmix & jack autodetection (`0015`)**: fixed WCD digital/ADSP clock handling, split PM8909 `CONGA` vs `CAJON_2_0` analog codec init for stereo headphones and non-boost Class-D speaker output, added lossless mono downmixing (`<= 0 dB` gain), and restored low-power 3-pole/4-pole headset detection.
- **IMS `.mbn` profiles, VoLTE & `SWu` VoWiFi**: added Qualcomm `.mbn` management in `xmodem` (`3:IMS`) and `xfiles`, isolated IMS bearers (`wwan1`), and a native C++20 `SWu` IKEv2/EAP-AKA/SIP VoWiFi engine with cellular-first `112`/`911` routing (both `auto` at 0% idle CPU).
- **Dual-SIM LTE data & keypad debouncer (`0014`)**: bound `PRIMARY` `QMI_WDS` in `ModemManager` so secondary EFS state cannot hijack data, added zero-latency post-release keypad chatter debouncing (`45`/`55 ms`), and filtered `157 Hz` speaker playback on `nokia-sparkler`/`nokia-leo`.
- **DSDS & Wi-Fi standby refinements**: kept LTE+CSFB cells out of IMS, closed idle QRTR sockets, added a `100 MHz` dark-screen CPU OPP floor, enabled removable microSD aggressive PM, and left Bluetooth off at boot unless user-enabled.
- **Verified archives (`--mkinitfs`)**:
  - `bananarchy-nokia-argon-a1125-ampere.zip`: SHA-256 `b9c9ee5eca0c81e391dcf57aa84345d5ac3171c61bc9266c6f68b8f9940f0935` (`images/bananarchy-nokia-argon.img`: `34490465fe0f6ec89283495d0c1afc754205cfc8b6048895d8452ab4e677048e`).
  - `bananarchy-nokia-beatles-a1125-ampere.zip`: SHA-256 `a83a8ee617811917f8362dd0dc209bc6edef68b8574556200e09e99c3d5f3ad1` (`images/bananarchy-nokia-beatles.img`: `c77b1fbfff31a08ce34d28ee950ea04211074bf07a2d45c97b7d24dabad178c4`, `images/boot-bananarchy-nokia-beatles.img`: `e42f548a025a1b902995333dedd1b5807a7bf750e758c8aa0ab8843cf45a3227`, `images/boot-lk2nd-nokia-beatles-display.img`: `f13db705a714aaebd2d8fcc2e0f7266d0e40268c0a276208117dfdf9d8f45351`).
  - `bananarchy-nokia-coconut-a1125-ampere.zip`: SHA-256 `8cf1a2421094a6e67b88c3e0a52da2c86bb6c736cc9ace463e467ce83ed8bfdc` (`images/bananarchy-nokia-coconut.img`: `b2189eb9f3be83af33770abce61574047d3232a49760aac4894600f9e5d2b8cd`, `images/boot-bananarchy-nokia-coconut.img`: `379fd1ca70671505520609d4a2745b4eb1784152bbc2dca2d80b438b3d65e382`, `images/boot-lk2nd-nokia-coconut-display.img`: `9a5bd2da6cfd95c745d9c1acb2e3bc61afa339824810e3d160bf079e17b23192`).
  - `bananarchy-nokia-sparkler-a1125-ampere.zip`: SHA-256 `1876e6d6efde402b9d367fc7576e1c1d7c5fe752951c3017d57cc384eb5a6501` (`images/bananarchy-nokia-sparkler.img`: `3ebd73a99f63a849282f84f4aeba08cf499346a600b5adedb66633d1588414db`, `images/boot-bananarchy-nokia-sparkler.img`: `d00909d3b970af8cd93a7e53d3ef6a291b5ed55518ba858aae034439fa2acf02`, `images/boot-lk2nd-nokia-sparkler-display.img`: `120ade81bc5416263a1afd95a29981675358b98516e105e5ed611edf258a29f7`).

---

## Build `a1120` — codename `cocojamboo` (2026-11-20)

Expanded public release support to **Nokia 800 Tough (`nokia-coconut`)** and **Nokia 8000 4G (`nokia-sparkler`)**, bringing Bluetooth 5.x/6.x audio and OBEX prompts, Quagr paging, keypad timers, and 72-hour standby optimizations.

- **Nokia 8000 4G & Nokia 800 Tough bring-up**: added source-built `lk2nd` ports, 4-core SMP/cpufreq up to `1.267 GHz` (`0013`), `157 Hz` speaker-LRA haptics, torch/flash LEDs, upright camera captures, 4x6 Coconut keypad mapping, and EDL Firehose timeout fixes.
- **Bluetooth 5.x/6.x audio, SSP pairing & Android OBEX**: upgraded `bananarchy-bt-obex` with a persistent `KeyboardDisplay` pairing agent and `xnetworks` prompts, preferred BR/EDR for Classic headsets vs LE HOGP for HID peripherals, added AVRCP media controls, enabled bidirectional OBEX prompts, and removed `bluetoothd` CPU spin loops.
- **Quagr pager (`xquagr`) & keypad timers**: added the opt-in encrypted `ntfy` pager with closed 2720 Flip cover alerts, and replaced alarm-capability timers with keypad-cancellable timers and **Stop Timer** menu actions.
- **Standby battery (`0012`), microSD & DNS/VPN fixes**: added codec/BMS/Wi-Fi standby power gating (`0012`) and `sdhci-msm` load scaling, restored polling-free microSD boot detection, fixed NetworkManager + VPN DNS leak prevention, and added per-initramfs `depmod` hooks.
- **Verified archives (`--mkinitfs`)**:
  - `bananarchy-nokia-argon-a1120-cocojamboo.zip`: SHA-256 `09306cee5824fda8bdea0ac316554274d68395510b63a8c0dc2fe404e2646b47` (`images/bananarchy-nokia-argon.img`: `dfd5361d4c38f2a88d45693f7456f7464a89f121ad05e7f8ac0497b498788d20`).
  - `bananarchy-nokia-beatles-a1120-cocojamboo.zip`: SHA-256 `c81f19dbe83165b1b4d9b3f72988481ede716f8041bfe74b3442b4ea8c029500` (`images/bananarchy-nokia-beatles.img`: `83d7369e114b4db90ae3dfeefc88f3aa864bf3283469fe00965addd86fa8751f`, `images/boot-bananarchy-nokia-beatles.img`: `7f21313963f2868349924da0eb8e6a54131de76bd03bdd3a900f6eb68250b3e2`, `images/boot-lk2nd-nokia-beatles-display.img`: `f13db705a714aaebd2d8fcc2e0f7266d0e40268c0a276208117dfdf9d8f45351`).
  - `bananarchy-nokia-coconut-a1120-cocojamboo.zip`: SHA-256 `604ddcd61fb1fb45600adbbd370be2ab88183f1126a82ac1ff7385462977900b` (`images/bananarchy-nokia-coconut.img`: `cf0826eaf298b9161012cad38d66f979af004aeb71f29fa1818f4f7fe222db86`, `images/boot-bananarchy-nokia-coconut.img`: `310169cfb5d434c10a0af56e4185aeea8d74013c0b548ea27ec581236d9ac131`, `images/boot-lk2nd-nokia-coconut-display.img`: `9a5bd2da6cfd95c745d9c1acb2e3bc61afa339824810e3d160bf079e17b23192`).
  - `bananarchy-nokia-sparkler-a1120-cocojamboo.zip`: SHA-256 `a17d9d32657de1feddffcfb15e76f9802e6703729221d3099b6371176ae8b990` (`images/bananarchy-nokia-sparkler.img`: `01860ac705afe193cd5252f0d42907ba35fe98be1a0509097d4994d824d0cb4d`, `images/boot-bananarchy-nokia-sparkler.img`: `7f95573f8caa6b07387836feb52bac9167ad0dede9922fb3b0cbf1eb32ad9119`, `images/boot-lk2nd-nokia-sparkler-display.img`: `120ade81bc5416263a1afd95a29981675358b98516e105e5ed611edf258a29f7`).

---

## Build `a1114` — codename `carbonara` (2026-11-14)

Added MSM8909 interconnect and deep-standby power reductions (`0008`–`0011`), compiled C11 zero-CPU autostart daemons, closed-flip cover call controls on Nokia 2720 Flip, and live timezone propagation without rebooting.

- **Kernel deep-standby & boot fixes (`0008`–`0011`)**: enabled RPM interconnect bus scaling (`19.2 MHz` XO floor), WCN3620 screen-off firmware offloads, USB PHY and MIPI panel sleep, clock cleanup, disabled `ttyMSM0` serial console, and tuned `zramstart` and `ModemManager` startup.
- **Zero-CPU compiled C11 autostart daemons**: replaced all remaining Python/shell background monitors (`dsds`, `modemmonitor`, `soundmonitor`, `notifmonitor`, `run-aligned`, and session loop) with compiled ARM ELF binaries and pure event waiting with GPU `devfreq` power sync.
- **2720 Flip cover call UI, timezone sync & Power menu**: added closed-flip incoming call wakeup with side-button mute/hangup, active call preservation on flip open, live timezone refresh without reboot, and removed the unused `Logout` menu entry.
- **Verified archives (`--mkinitfs`)**:
  - `bananarchy-nokia-argon-a1114-carbonara.zip`: SHA-256 `0e45d5c892bdfdb33a696235a86993ce48bc92d0dac8f8a9a853661410a47297` (`images/bananarchy-nokia-argon.img`: `7b39e0ef4cbfc169a4fa0eeda5641ed59df7644b5e5265f8f3f5b25e7f3a8e41`).
  - `bananarchy-nokia-beatles-a1114-carbonara.zip`: SHA-256 `59810d8af4982c4bf43908d76303aa88f701721c909c7bf8207f585bcae71bd0` (`images/bananarchy-nokia-beatles.img`: `19f605dbb5a80ca073895a7ed41149a1a7692c79f12f399bff1e61d497daf069`, `images/boot-bananarchy-nokia-beatles.img`: `7920fae28fa3389602be16a02ad7311b50e61c9c205be48f160307d594f65eb6`, `images/boot-lk2nd-nokia-beatles-display.img`: `b5549698c20f4de7603fc746d32bb5baa96ec377e41e74407823c98506fc185d`).

---

## Build `a1111` — codename `lennon` (2026-11-11)

Added full **Nokia 2720 Flip (`nokia-beatles`)** hardware support — source-built display `lk2nd`, firmware loading, closed-flip `240x240` cover display, and per-target `lid-profile` isolation — plus BLE HOGP and GPS time sync fixes.

- **Nokia 2720 Flip bring-up & `lk2nd` port**: added `msm-firmware-loader` for WCNSS/modem partitions, upright 180-degree camera rotation, 25 MHz internal SPI timing, source-built display `lk2nd`, and `devinfo`-unlocking EDL flashing.
- **Closed-flip `240x240` cover display & `SW_LID` handling**: implemented closed-only outer GC9305 rendering over the shared `MPP2` backlight, 20 ms hall-sensor debouncing, main-panel lid gating, lock-on-open behavior, and per-device `lid-profile` isolation (`slider`, `flip`, `none`).
- **Connectivity, browser & power reliability**: switched BlueZ to `ControllerMode = dual` with live LE discovery for BLE HOGP peripherals, added GPS-only time sync (`bananarchy-gps-modem.sh`), fixed Webarchy `gschemas.compiled` and software fallback on `nokia-beatles`, added a 30 s idle-blank screenlock timer, and made charger icon updates instantaneous.
- **Verified images (`--mkinitfs`)**:
  - `images/bananarchy-nokia-argon.img`: SHA-256 `a93f0dc5a87d30b9084fcc8df97c78e7496ca1564e4855efe12e4696387a7d4d`.
  - `images/bananarchy-nokia-beatles.img`: SHA-256 `7e1a24270e25beedcbc92b3fc8b7f2b314e3c7a9bf7a8e2dbffae1754d1b74c7` (`images/boot-bananarchy-nokia-beatles.img`: `4b190404e8e9b53955a87ff211e0f706e51d08e4df11689cfa5586422e65763d`, `images/boot-lk2nd-nokia-beatles-display.img`: `b5549698c20f4de7603fc746d32bb5baa96ec377e41e74407823c98506fc185d`).

---

## Build `a1108` — codename `dejavu` (2026-11-08)

Opened the `#bananarchy` IRC channel on Abjects, replaced background pollers with event-driven NetworkManager and aligned-minute dispatch, and shipped module-ABI-safe kernel and runtime power tuning.

- **Official `#bananarchy` IRC default**: preconfigured `xirc` to connect to `irc.abjects.net:6697` (TLS) and auto-join `#bananarchy`.
- **Event-driven network status & NTP synchronization**: replaced `sxmo_networkmonitor` with NetworkManager dispatcher hooks, fixed `chronyd` burst syncing, and added **Config -> Sync net time**.
- **Configurable screen blanking & kernel/runtime power tuning (`0006`, `0007`)**: added **Config -> Screen blank** (`5 min` default), X11 `DPMS` + CPU/GPU governor sync, fresh unlock/minute clocks, BMS sanity clamp, configurable Wi-Fi listen interval, `lz4` zram, opt-in DSDS SIM parking, and PIN-locked SIM fallback.

---

## Build `a1105` — codename `vendetta` (2026-11-05)

Delivered the Webarchy HTML5 browser and 5-tab Privacy Center, full Bluetooth A2DP/HSP/HFP/HID support, ZRTP-encrypted SIP and J2ME upgrades, lean pure-X11 builds, and battery optimizations.

- **Webarchy & Privacy Center (`xprivacy`)**: added the `webarchy` WebKitGTK browser with Adreno 304 acceleration and dual navigation modes alongside the 5-tab Privacy Center (`Tor`, `GS-Warp`, `OpenVPN`, `GSocket`, `WireGuard`) with leak-free tunneled DNS.
- **Bluetooth audio & HID peripherals (`0005`)**: added A2DP playback, 8 kHz QDSP6 SCO HSP/HFP calls, BLE/Classic HID keyboards (`[KBD]`), mice, and `/dev/uinput` gamepads with live badges in `xnetworks`.
- **Communications & ReMEdy upgrades**: fixed Unicode SMS wrapping/accounting in `xsms`, added ZRTP/SRTP voice encryption to `xsip`, and upgraded `ReMEdy` with a 64 MB GC, Nokia `DirectGraphics`, and JSR-75/82/120/135 support.
- **Lean X11 rootfs, battery & zero-log defaults**: removed Wayland viewers, Rust packages, and unused runtimes while keeping `yabasic` FFI (`libneoui.so`/`libcurl.so.4`), added autonomous `bootstrap-rootfs.sh` + vendored `edl`, enabled PM8909 `540 mA` charging and `wcn36xx` BMPS sleep, replaced `conky` with native `dwm` clock rendering, and set logging OFF by default.

---

## Build `a1031` — codename `myers` (2026-10-31)

Introduced the NeoUI internet and navigation suite (`xsip`, `xemail`, `xirc`, `xtox`, `xkopher`, `xgps`), passcode lock screen with plausible-deniability Duress Mode, microSD automounting, Bluetooth OBEX, headphone jack autorouting, multipart SMS, and synthesized monophonic ringtones.

- **NeoUI internet & navigation suite**: shipped `xsip` (SIP VoIP), `xemail` (IMAP/POP3/SMTP), `xirc` (IRCv3), `xtox` (Tox P2P chat & ToxAV calls), `xkopher` (Gopher/Gemini/Spartan/Nex), and `xgps` (GNSS + OpenStreetMap viewer/router).
- **Passcode lock screen & Duress Mode**: added the fullscreen `xlocker` lock screen (default `147147`) and `xpasscode` configurator alongside a RAM-backed Duress Mode session hiding personal data, unmounting microSD, disabling encrypted apps/tunnels, and spoofing `*#06#` IMEI queries until reboot.
- **Hardware, storage & audio enhancements**: added `/media/sdcard` automounting across filesystems, initial Bluetooth OBEX file transfer, 3.5mm headphone autorouting + earpiece output, 8/16-bit multipart SMS reassembly, RTTTL/eMelody/iMelody monophonic ringtone synthesis and notification sound config (`xringtones`/`xfiles`), live `dunst` theme sync, and `scoundrel`.

---

## Build `a1028` — codename `ladyjava` (2026-10-28)

Enabled mainline **Adreno 304 (`FD304`)** 3D GPU acceleration and Xlibre Glamor offload alongside the native `ReMEdy` J2ME emulator.

- **Adreno 304 GPU & Glamor**: enabled OpenGL 3.1 / OpenGL ES 3.0 hardware acceleration (`drm/msm` + Mesa Freedreno `FD304`) and Xlibre Glamor/DRI3/GLX composition across supported targets.
- **ReMEdy (`remedy`) J2ME emulator & DSDS fixes**: introduced native `240x320` MIDP 2.0 / CLDC 1.1 emulation with hardware-accelerated JSR-184 M3G 3D graphics and preinstalled games, and fixed Dual-SIM PIN prompting, call-log ownership, and incoming call rejection.

---

## Build `a1027` — codename `bonkers` (2026-10-27)

Added Dual-SIM Dual Standby (DSDS), the anti-spam blocklist, **Gambatte (`gbemu`)**, the **NeoUI / NeoNet SDK** (`libneoui.so`), rear camera sensor expansion, and early idle poller cleanups.

- **Dual-SIM DSDS & spam filtering**: enabled simultaneous Dual-SIM standby (`dsds-daemon`), SIM 1/2 call/SMS/USSD prompts, Primary/Secondary 4G slot swapping in `xmodem`, and a unified call/SMS blocklist (`xcalllog`/`xsms`), plus instant USB charge icon events.
- **Games, UI SDK & editor**: added the `Gambatte` Game Boy / Color emulator, shared `libneoui.so` + Yabasic FFI (`neoui.yab`/`neonet.yab` + `SDK.md`), and a multi-tap GUI text editor in `xfiles`.
- **Camera, display & ergonomics**: added `GC2385`/`GC2365` camera support with upright frame rotation, persistent brightness, direct `dwm` evdev wake, `*` + `#` screenshots, `_BANANARCHY_DWM_CMD` IPC, and removal of `upowerd`/`sxmo-x11-status` background pollers.

---

## Build `a1025` — codename `argonaut` (2026-10-25)

Initial public release of **Bananarchy Linux** for **Nokia 8110 4G (`nokia-argon`)**, establishing the pure-X11 keypad-first system architecture.

- **Base OS & mainline kernel**: Alpine Edge / postmarketOS `armv7` hardfork (`< 95 MB` idle RAM) running Linux `6.12.1-msm8916` with QDSP6/Q6Voice audio, `GC2395` V4L2 camera, `SY7807` flashlight driver, animated boot splash, and automated USB EDL flashing (`flash-edl.sh`).
- **X11 desktop & keypad UX**: cross-compiled Xlibre (`ShadowFB`) with `240x320` `sxmo-de-dwm` vertical tiling, `< 2 ms` slider/key wake latency, `fcitx5-t9` 6-mode input, and HarfBuzz `Fira Code` `st` terminal.
- **Native keypad app suite & tools**: preloaded C/C++ plugins (`dmenu`, `xdrawer`, `xdialer`, `xcalllog`, `xcallscreen`, `xcontacts`, `xsms`, `xmodem`, `xnetworks`, `xfiles`, `xmusic`, `xcamera`, `xthemes`, `xwallpapers`, `xringtones`), `Snake`, `Tetris`, and `bantam`.
