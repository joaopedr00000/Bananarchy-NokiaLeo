# Bananarchy-NokiaLeo

Port experimental do [Bananarchy Linux de Luxferre](https://code.luxferre.top/luxferre/bananarchy) dedicado ao Nokia 6300 4G (LEO).

**Estado em 17/12/2026 — Hardware Fix 04:** compilação Linux e pacote Windows offline aprovados no GitHub Actions. Uma versão anterior iniciou no Nokia físico após instalação EDL + Fastboot; o SIM foi reconhecido. A Hardware Fix 04 ainda precisa de validação física. Não é uma release estável.

## Downloads

| Pacote | Download |
| --- | --- |
| Windows 10/11 x64 — instalador portátil com imagens, aproximadamente 520 MB | [Hardware Fix 04](https://github.com/joaopedr00000/Bananarchy-NokiaLeo/actions/runs/50172505718/artifacts/17170129580) |
| Imagens Linux e ferramentas de flash, aproximadamente 502 MB | [Flash experimental](https://github.com/joaopedr00000/Bananarchy-NokiaLeo/actions/runs/50172505718/artifacts/17172431069) |
| Logs de compilação | [Diagnósticos](https://github.com/joaopedr00000/Bananarchy-NokiaLeo/actions/runs/50172505718/artifacts/17172485848) |

Build: [50172505718](https://github.com/joaopedr00000/Bananarchy-NokiaLeo/actions/runs/50172505718), commit `d07ec9f0b6fceb917bc2ce1b41cae476fce0a0c3`. Os artefatos do Actions exigem login e têm prazo de retenção. As imagens anteriores não contêm as correções desta build. Não há release oficial estável.

## Aparelho suportado

- Nokia 6300 4G (`nokia-leo`), Qualcomm MSM8909, Cortex-A7 ARMv7, quatro núcleos, 512 MB de RAM.
- Tela GC9305 de 240 × 320 e teclado físico T9.
- Linux 6.12 / Alpine armv7 / Sxmo derivado do postmarketOS.
- Device Tree: `qcom-msm8909-nokia-leo.dtb`.
- Firmware do painel: `nokia,leo-gc9305-hlt-24-panel.bin`.
- Firehose: `8k.mbn` (compartilhado com Sparkler; não identifica o modelo por si só).

## Hardware Fix 04 — interface e controles

A interface mantém o DWM, os menus e os plugins nativos do Bananarchy. O menu principal foi agrupado em Telefone, Mensagens, Contatos, Internet, Multimídia, Arquivos, Organizador, Aplicativos, Jogos e Configurações. O menu Todos os recursos preserva o acesso às opções antigas.

| Tecla | Ação implementada na HF04 (pendente de teste físico) |
| --- | --- |
| OK / centro | Abrir menu principal na tela inicial ou selecionar |
| Seta para cima, toque curto na tela inicial | Abrir Atalhos rápidos ao soltar |
| Seta para cima, segurar 2 segundos na tela inicial | Alternar lanterna uma única vez, se o LED estiver disponível no kernel |
| Três listras / tecla de configurações | Abrir configurações |
| Voltar | Retornar/cancelar nos menus; aplicativos externos podem ter comportamento próprio |
| Vermelho | Fechar aplicativo em primeiro plano ou encerrar chamada |
| Power | Despertar a tela, preservando o bloqueio |

Debounce específico do LEO: **120 ms**. O filtro de repetição do kernel continua ativo.

### Atalhos rápidos

Menu nativo em lista com brilho +/−, volume +/−, Wi-Fi, Bluetooth, localização/GPS, lanterna, modo avião e acesso às configurações. A localização abre o aplicativo GPS; ainda não é um interruptor global. A lanterna depende de um LED exposto em `/sys/class/leds`; a existência do atalho não comprova suporte físico. Não é uma reprodução gráfica pixel a pixel do KaiOS.

### Configurações por setores

- Conectividade: Wi-Fi, dados móveis/APN, Bluetooth, modo avião, rádio celular, GPS.
- Sons e vibração: áudio e toques.
- Tela: brilho, temas, papel de parede, tempo para apagar.
- Data e hora: ajuste manual offline (`AAAA-MM-DD HH:MM`), fuso horário, sincronização por NTP/GPS e servidor NTP.
- Idioma e teclado: idioma e opções do teclado.
- Armazenamento: microSD.
- Segurança e privacidade: bloqueio e opções de privacidade.
- Energia e Sistema: opções de energia, informações da versão, monitor de tarefas, uso de armazenamento, ferramentas avançadas e diagnóstico.

Português brasileiro (`pt_BR`) é o padrão das novas imagens, com catálogo adaptado da tradução upstream. A revisão completa dos textos, do T9 e do instalador Windows ainda não foi concluída.

### Monitor de tarefas

Acesse **Configurações → Sistema → Monitor de tarefas**. A HF04 usa `htop`, exibindo CPU por núcleo, RAM, swap, carga, uptime e processos. Uso do armazenamento é uma opção separada. Não há monitor permanente em segundo plano.

**Próxima build (planejado, ainda não implementado):** toque curto no botão de três listras mantém configurações; segurar por 2 segundos abre o monitor de tarefas, inclusive a partir de outros aplicativos, sem disparar ambos os comandos.

## Próxima build — configurações de CPU e loja

Adições no código posterior à HF04 (não incluídas no artefato HF04, ainda sem compilação/validação física):

- **Configurações → Sistema → Governors da CPU:** modo automático e governors presentes em todas as políticas cpufreq do kernel. A escolha é persistida e restaurada ao ligar/reacender a tela; a política de repouso e os limites térmicos permanecem ativos. Performance exige confirmação.
- **Menu principal → Loja de aplicativos:** catálogo inicial de aplicativos nativos de terminal (Lynx, Midnight Commander, nnn, ncdu, calcurse e Irssi), instalação confirmada e abertura de apps instalados. Usa os repositórios APK assinados já configurados no sistema; exige rede, espaço e disponibilidade para ARMv7. Não instala APKs Android. Compatibilidade das teclas e pacotes ainda precisa ser testada no Nokia.
- Os testes da próxima compilação incluem sintaxe dos scripts, ligação dos menus e simulação de duas políticas de CPU, sem escrever no sysfs real.

## Instalação e atualização

Leia [installer/README.md](installer/README.md) antes de gravar. Confirme fisicamente que o aparelho é LEO e mantenha backups do KaiOS em local seguro. O instalador verifica as imagens e a geometria GPT, mas não consegue identificar inequivocamente o aparelho somente pelo USB EDL. O modo Expert não comprova desbloqueio do bootloader.

O caminho EDL + Fastboot foi usado com sucesso em uma unidade física numa versão anterior:

1. Extraia o pacote Windows completo para uma pasta local e execute `Bananarchy-LEO.exe`.
2. Faça diagnóstico ADB e backup do sistema original, quando disponíveis. Preserve as imagens originais e os manifests.
3. Para primeira instalação, siga as instruções EDL do instalador. A porta Qualcomm 9008 pode exigir driver apropriado (COM ou WinUSB).
4. No lk2nd, use **Detect Fastboot**. **Boot Linux (RAM)** permite tentar inicializar o kernel sem gravar a partição boot; o Linux iniciado ainda pode acessar/gravar userdata.
5. **Flash via Fastboot** grava o kernel na partição virtual boot, preservando a área reservada ao lk2nd quando a geometria é aceita. **Also flash userdata** grava também o sistema Linux completo. Para atualizar correções de userspace, a nova imagem userdata é necessária; backup de arquivos e configurações antes da gravação é essencial.
6. Após conclusão bem-sucedida, reinicie e selecione Continue no lk2nd, se necessário.

**Atenção:** flash de userdata apaga os dados nessa partição. A recuperação integral do KaiOS não foi implementada/testada; não há garantia de unbrick. Não use os arquivos deste projeto em outros modelos. Não interrompa uma gravação. Atualizações apenas do instalador não substituem as imagens Linux.

## Estado dos testes

| Componente | Resultado / próximo teste |
| --- | --- |
| Boot Linux, tela e teclado | Inicialização e interface confirmadas em uma build anterior. HF04 ainda não testada fisicamente. |
| SIM | Reconhecido pelo aparelho em build anterior; chamadas e SMS ainda precisam de validação. |
| Áudio — P0 | Grafo QDSP6/WCD/APR adaptado; alto-falante, fone, microfone e voz em chamada precisam de testes. |
| Wi-Fi — P0 | Configuração de associação, MAC e economia de energia revisada; testar autenticação, DHCP, DNS e acesso HTTPS. |
| Dados móveis — P0 | Ajustes IPv4/IPv6, APN e tempo de ativação; indicador LTE não significa conexão de dados. |
| MicroSD | Detecção por polling, frequência conservadora e seleção do cartão pelo controlador; testar montagem, leitura/escrita e remoção segura. |
| Câmera | Dependências experimentais de codec; sensor do LEO ainda não validado. |
| Power / despertar | Sequência de reativação e disputa entre comandos revisadas; testar primeiro toque após apagar a tela. |
| Teclas / atalhos | Testar toque curto, toque longo, Voltar, vermelho e prevenção de repetições acidentais. |
| Data e hora | Testar ajuste offline, persistência após reboot e NTP quando a rede voltar. |
| Interface PT-BR | Conferir traduções, navegação e dimensões na tela física. |
| Bluetooth / GPS / lanterna / carga | Pendente de validação física. |

### Testes automatizados — build 50172505718

- Verificações de alvo LEO, Firehose, estrutura da interface e sintaxe dos scripts: aprovadas.
- Device Tree compilado e verificações de áudio, tecla Voltar e partições: aprovadas.
- Regressões LTE, VoWiFi/SWU/IMS e Blackbox: aprovadas.
- Compilação ARMv7 das bibliotecas, daemons e Sxmo: aprovada.
- Suite completa de regressão do host e catálogo PT-BR: aprovados.
- Geração do rootfs e boot, validação da tabela de partições/cabeçalhos Android e checksums: aprovadas.
- Empacotamento Windows offline: aprovado.

Esses resultados não comprovam funcionamento dos periféricos na unidade física.

### Diagnóstico via USB

Com o Linux iniciado, conecte o USB e execute no computador:

```sh
ssh user@172.16.42.1
```

Senha padrão experimental: `147147`. Altere-a quando possível.

```sh
mmcli -m any
mmcli -i any
nmcli device status
nmcli connection show --active
ip addr
ip route
aplay -l
arecord -l
lsblk
ls -l /dev/video*
```

Para testar o microfone sem depender do alto-falante:

```sh
arecord -f S16_LE -r 48000 -c 1 -d 10 /tmp/microfone.wav
```

Depois de sair do SSH, copie o WAV com `scp user@172.16.42.1:/tmp/microfone.wav .` e reproduza no computador. Se necessário, teste formatos/dispositivos ALSA suportados pelo hardware.

Ao compartilhar logs, oculte IMEI, IMSI, ICCID, números de telefone, senhas e outros identificadores pessoais.

## Prioridades de desempenho

O objetivo é estabilidade e responsividade **sob carga pesada**, não minimizar RAM em idle. A plataforma já usa ZRAM e controle de pressão de memória do WebKit. Em revisões futuras: medir PSI, ZRAM, swap, CPU e temperaturas; testar navegação web pesada, multitarefa e chamadas simultâneas; avaliar prioridades de processos e cgroups v2 sem sacrificar serviços essenciais. Não são otimizações adicionais já validadas.

## Compilação

Requer Linux, Docker, Python 3, compilador C/C++, DTC, gettext, dependências descritas no workflow, acesso aos repositórios Alpine/postmarketOS e espaço livre.

A receita reproduzível de referência está em [build-leo.yml](.github/workflows/build-leo.yml), incluindo importação seletiva verificada do upstream, compilação do Device Tree, rebuild ARMv7, regressões, catálogo pt_BR e empacotamento. Os seguintes comandos são etapas de desenvolvimento, não substituem a receita completa:

```sh
python3 scripts/test-leo-target.py
python3 scripts/test-leo-ui.py
./scripts/check-rebuild.sh --for-rebuild nokia-leo
./rebuild-image.sh nokia-leo --mkinitfs
```

Saídas: `images/bananarchy-nokia-leo.img` e `images/boot-bananarchy-nokia-leo.img`.

Workflows: [imagens Linux](https://github.com/joaopedr00000/Bananarchy-NokiaLeo/actions/workflows/build-leo.yml) e [Windows offline](https://github.com/joaopedr00000/Bananarchy-NokiaLeo/actions/workflows/windows.yml).

## Código-fonte e créditos

Base original: `0196610d82da2353ed048d295fff54c61f81c502`. A compilação HF04 importa seletivamente as correções de SIM e kernel de Luxferre `b8e5f117550a50651837c13056666a4e54887d9d`, com verificação SHA-256 dos arquivos originais e ajuste de compatibilidade do aviso systemd. O workflow depende da disponibilidade do servidor upstream.

Créditos a Luxferre e aos projetos Linux, Alpine, postmarketOS, Sxmo, lk2nd e demais colaboradores. Consulte [README upstream](README.upstream.md), [MANUAL](MANUAL.md), [SDK](SDK.md), [MANIFESTO](MANIFESTO.md) e [port/leo.patch](port/leo.patch) para contexto histórico. A documentação upstream não substitui as instruções específicas do LEO. Licenças e créditos originais são preservados; verifique os termos de redistribuição de firmware proprietário.

IRC upstream: Abjects, `irc.abjects.net`, TLS 6697, #bananarchy.
