# Bananarchy-NokiaLeo

> **Branch `leo-a1220-oficial` — Nokia 6300 4G.** Para aplicar o teclado, a grade 3 × 4,
> o painel rápido, os perfis de CPU, o idioma pt_BR e o APN ao ZIP oficial Nelson,
> siga [a receita da a1220](leo-a1220/README.md). Os downloads e o fluxo de compilação
> descritos abaixo são do fork anterior e não geram esta variante.

Port experimental do [Bananarchy Linux de Luxferre](https://code.luxferre.top/luxferre/bananarchy) dedicado ao Nokia 6300 4G (LEO). O projeto oferece um ambiente Linux nativo para teclado físico, com interface adaptada à tela de 240 × 320.

**Estado em 18/12/2026 — build experimental 26.** A compilação Linux, a suíte de regressão e o instalador Windows offline passaram no GitHub Actions. Uma versão anterior iniciou no Nokia físico e houve relatos de SIM reconhecido, áudio pelo alto-falante e leitura do microSD. Wi-Fi, 4G, câmera, áudio frontal e demais alterações da build 26 ainda precisam de validação no aparelho.

## Downloads

| Pacote | Download |
| --- | --- |
| Windows 10/11 x64 — instalador portátil com imagens, aproximadamente 569 MB | [Build 26 — Windows offline](https://github.com/joaopedr00000/Bananarchy-NokiaLeo/actions/runs/50230149664/artifacts/17197262588) |
| Imagens Linux e ferramentas de flash, aproximadamente 552 MB | [Build 26 — Flash experimental](https://github.com/joaopedr00000/Bananarchy-NokiaLeo/actions/runs/50230149664/artifacts/17197791354) |
| Logs de compilação | [Diagnósticos](https://github.com/joaopedr00000/Bananarchy-NokiaLeo/actions/runs/50230149664/artifacts/17197107357) |

[GitHub Actions — build 26](https://github.com/joaopedr00000/Bananarchy-NokiaLeo/actions/runs/50230149664) · [Verificações do código-fonte](https://github.com/joaopedr00000/Bananarchy-NokiaLeo/actions/runs/50230149603) · [Commit da compilação](https://github.com/joaopedr00000/Bananarchy-NokiaLeo/commit/72a3650e619530078eea3e327a796324d25a3b6a)

Os artefatos do Actions exigem login e têm prazo de retenção. Esta é uma compilação experimental, sem release oficial estável. Consulte o [changelog](CHANGELOG.md) e o [roteiro de testes no Nokia](TESTES-LEO.md).

## Aparelho suportado

- Nokia 6300 4G (`nokia-leo`), Qualcomm MSM8909, Cortex-A7 ARMv7, quatro núcleos, 512 MB de RAM.
- Tela GC9305 de 240 × 320 e teclado físico T9.
- Câmera VGA de 0,3 MP (640 × 480). O driver também expõe um formato de compatibilidade RGB24 de 800 × 600, sem aumentar a resolução óptica do sensor.
- Linux 6.12 / Alpine armv7 / Sxmo derivado do postmarketOS.
- Device Tree `qcom-msm8909-nokia-leo.dtb`.
- Firmware do painel `nokia,leo-gc9305-hlt-24-panel.bin`.
- Firehose `8k.mbn` (compartilhado com Sparkler e insuficiente para identificar o modelo).

## Melhorias da build 26

As mudanças abaixo estão presentes no código compilado. O [roteiro de testes](TESTES-LEO.md) diferencia os resultados esperados das limitações ainda abertas.

### Interface e navegação

- Grade principal 3 × 4, com Telefone, SMS, Contatos, Internet, Mídia, Arquivos, Agenda, Apps, Loja, Jogos, Configurações e Mais.
- Remoção de atalhos de categorias repetidos em Mais. Alguns aplicativos individuais (por exemplo, Câmera e Música) ainda aparecem ali e nas respectivas categorias.
- Atalhos esquerdo, central e direito da tela inicial configuráveis. O padrão é Avisos, Menu e Web.
- Ícone de grade ao lado da legenda Menu, textos longos com rolagem nos menus e divisão da barra inferior em três áreas para reduzir sobreposição.
- Supressão de legendas duplicadas em controles nativos, priorizando a legenda esquerda quando a mesma ação também aparece no centro; comparações ignoram diferenças de caixa.
- Histórico de navegação dos menus e retorno contextual de aplicativos. Testar aberturas diretas e por submenus.

| Tecla | Comportamento implementado ou esperado no LEO |
| --- | --- |
| OK / centro | Abre o menu na tela inicial (configurável) ou seleciona. |
| Seta para cima na tela inicial | Toque curto abre os atalhos rápidos ao soltar. Segurar 2 s alterna a lanterna, se houver LED disponível. |
| Três listras | Toque curto abre configurações. Segurar 2 s abre o monitor de tarefas. |
| Back físico | Toque curto apaga um caractere; manter por 2 s limpa todo o campo. Fora da edição, trata retorno ou segundo plano conforme o aplicativo. |
| Superior direito (um risco) | Voltar/cancelar. No editor de SMS, aciona a confirmação de saída quando houve mudanças. |
| Vermelho | Prioriza encerrar chamada, fecha menus e solicita saída de aplicativos para retornar à tela inicial. Confirmar encerramento real dos apps nativos e o comportamento com rascunhos. |
| Power | Toque curto bloqueia/apaga ou desperta. Segurar 2 s com a tela ativa abre o menu de energia. |

Português brasileiro (`pt_BR`) é o padrão das novas imagens, com catálogo adaptado da tradução upstream.

### Atalhos rápidos e multimídia

- Painel em grade acionado pela seta para cima na tela inicial, com Wi-Fi, Bluetooth, GPS, lanterna, modo avião e configurações.
- Controles de brilho e volume com porcentagem e botões +/−. O volume é ajustado em passos de 5%.
- Indicador de som silenciado e três níveis de ondas do volume na barra de status. O painel também representa o volume graficamente.
- Quando o player de música está tocando ou pausado, o painel disponibiliza Pausar/Reproduzir, Anterior, Próxima e Fechar player. A integração do rádio ainda precisa ser verificada separadamente.
- GPS abre o aplicativo de localização e a lanterna depende da interface de LED exposta no kernel.

### Conectividade, relógio e segurança

- Wi-Fi com nova tentativa de DHCP, verificação de rota e DNS, reconexão automática e recarga do resolvedor quando necessário. A escolha de rádio Wi-Fi ligado/desligado e os perfis de rede com autoconexão são preservados entre reinicializações; o modo avião não sobrescreve essa preferência.
- Dados móveis com busca do APN de internet pelo operador de origem do SIM, configuração manual, autenticação e verificação de rota IPv4/IPv6. A conexão efetiva depende da rede e do modem.
- Opção Ver senha nos editores de Wi-Fi e APN, senha mascarada por padrão. A cobertura de outros campos protegidos ainda precisa de revisão.
- Sincronização do relógio ao iniciar e quando a rede ficar disponível. O modo NTP tenta os servidores alternativos `time.google.com` e `time.nist.gov` no boot. O ajuste manual grava o relógio de hardware UTC e o serviço `hwclock` o restaura no boot; erros de gravação são informados. O fuso escolhido fica registrado em `/etc/timezone` e `/etc/localtime`; também há modo GPS.
- Preferências de brilho, volume por saída, dispositivos de áudio, debounce, limite de economia de bateria e governador de CPU já são gravadas em armazenamento persistente e reaplicadas no boot ou início da sessão.
- Webarchy (WebKit) passa a rejeitar erros de certificado TLS. O transporte TLS nativo verifica certificado e identidade do servidor, mantendo TLS 1.2 como mínimo. Não há promessa de atualização integral da engine nem de compatibilidade com todos os sites. O ReMEdy também verifica certificados HTTPS e limita downloads de arquivos a 32 MiB.

### Armazenamento e câmera

- Automontagem do microSD no boot e na inserção. O gerenciador de arquivos oferece acesso rápido a `/media/sdcard` e opção de montar o cartão.
- Driver experimental para os sensores VGA GC030A e BF20A1 do Nokia 6300 4G: captura o quadro nativo de 640×480, converte RAW10 para RGB24 e interpola para 800×600 para manter a interface legada. A interpolação não aumenta os detalhes do sensor de 0,3 MP.
- A captura física ainda precisa ser testada. A validação automatizada verificou a conversão de pixels com dados de teste.

### Energia, tela e tarefas

| Situação | Política presente no código |
| --- | --- |
| Uso comum em repouso | Reduz brilho após 10 s e apaga após 15 s por padrão, com bloqueio imediato. |
| Tela de bloqueio | Apaga após 10 s sem teclas. |
| Jogos reconhecidos | Reduz brilho após 15 s e apaga após 5 min. |
| Fotos/câmera reconhecidas | Apaga após 1 min. |
| Vídeo em primeiro plano (mpv reconhecido) | Mantém a tela ligada. Testar também vídeos no navegador. |

A redução implementada usa aproximadamente um terço do brilho anterior, com restauração após interação. O valor mínimo absoluto solicitado para jogos e a classificação de todos os leitores de mídia ainda precisam de revisão. Configurações persistidas de builds anteriores podem substituir os valores padrão.

- Ajustes na sequência de despertar para reduzir piscadas e preservar o bloqueio.
- Aviso de carga completa em 100% e economia automática em 15% durante descarga. O limite é configurável de 5% a 30%, em passos de 5%, e usa o governor `powersave` quando disponível.
- Configurações → Sistema → Governors da CPU permite escolher modos compatíveis com todas as políticas cpufreq, preservando limites térmicos.
- Configurações → Idioma e teclado → Debounce após reiniciar permite salvar 45, 55, 80, 120 ou 160 ms. O menu salva a escolha, mas o fluxo de aplicação no boot ainda precisa ser confirmado. Não há comprovação da restauração do valor original.
- Configurações → Sistema → Monitor de tarefas (ou segurar três listras) abre a lista de apps reconhecidos, RAM, swap, zram, uso dos quatro núcleos e temperatura quando o sensor é exposto. Oferece Atualizar, Fechar tudo, fechamento individual e encerramento forçado. A lista é limitada aos aplicativos reconhecidos do usuário, e o Htop original continua disponível.

### Loja de aplicativos

A loja possui categorias Internet, Arquivos e Organizador, além de Atualizar no menu e pelo botão superior esquerdo. O catálogo inicial contém aplicativos nativos de terminal.

| Categoria | Aplicativos |
| --- | --- |
| Internet | Lynx, Irssi |
| Arquivos | Midnight Commander, nnn, ncdu |
| Organizador | calcurse |

Usa os repositórios APK assinados do Alpine, exige rede, espaço e disponibilidade ARMv7. Um painel próprio de configurações da loja ainda não foi identificado no código. Jogos adicionais, incluindo Doom, não fazem parte desse catálogo confirmado da build 26.

### Jogos e emulação J2ME

- Jogos → Jogos J2ME abre o ReMEdy com navegador em grade de 3 × 4, incluindo acesso à memória interna e ao cartão SD.
- Suporte a arquivos `.jar` e `.jad` e importação para `~/Games` com a tecla 1. A tecla 3 tenta executar o jogo selecionado no FreeJ2ME.
- FreeJ2ME alternativo compilado a partir de revisão fixa, com Java 8, janela adaptada a 240 × 320 e controles físicos. A licença e as fontes correspondentes são incluídas no pacote.
- ReMEdy usa as dimensões declaradas pelo MIDlet quando disponíveis. O renderizador amplia jogos menores e reduz jogos maiores para saída de 240 × 320. A barra de comandos é configurável. Comandos de jogos e sobreposições ainda precisam de teste visual.
- O gerenciador de janelas trata o modo tela cheia e a janela do FreeJ2ME. Confirme se não há barra de status sobre jogos e vídeos.
- Compatibilidade J2ME, áudio, gráficos 3D, escalonamento e consumo de RAM só serão confirmados com jogos reais.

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

| Verificação automatizada | Build 26 |
| --- | --- |
| Verificações do código-fonte LEO, alvo, assets e debounce em host | Aprovado |
| Device Tree, Firehose, áudio e mapeamento de teclas | Aprovado |
| Testes simulados de APN, DHCP, DNS e rotas Wi-Fi/celular | Aprovado |
| Conversão RAW10 VGA para RGB24 com rotação | Aprovado |
| Compilação ARMv7, ReMEdy e FreeJ2ME/Java 8 | Aprovado |
| Suíte de regressões do host e catálogos de oito idiomas + PT-BR | Aprovado |
| Rootfs, boot, partições, cabeçalhos Android e checksums | Aprovado |
| Empacotamento experimental Linux e Windows offline | Aprovado |

O problema de tradução que interrompeu a build 25 foi corrigido. Os catálogos são regenerados e compilados antes das bibliotecas ARMv7, e os testes informam quais chaves estão ausentes ou excedentes.

**A validação física desta build ainda está pendente.** A ordem recomendada é boot, Wi-Fi, 4G, relógio, chamadas/áudio, tela, microSD/câmera, teclado, energia, monitor de tarefas, loja, navegador e jogos. Use o [roteiro completo para registrar os resultados](TESTES-LEO.md).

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

A receita reproduzível de referência está em [build-leo.yml](.github/workflows/build-leo.yml), incluindo importação seletiva verificada do upstream, compilação do Device Tree, regeneração e compilação gettext, recompilação ARMv7 e dos emuladores, regressões, catálogo pt_BR e empacotamento. Os seguintes comandos são etapas de desenvolvimento, não substituem a receita completa:

```sh
python3 scripts/test-leo-target.py
python3 scripts/test-leo-ui.py
python3 scripts/test-leo-network.py
python3 scripts/test-leo-camera.py
python3 scripts/extract-pot.py
./scripts/build-i18n.sh
./scripts/check-rebuild.sh --for-rebuild nokia-leo
./rebuild-image.sh nokia-leo --mkinitfs
```

Saídas: `images/bananarchy-nokia-leo.img` e `images/boot-bananarchy-nokia-leo.img`.

Workflows: [imagens Linux](https://github.com/joaopedr00000/Bananarchy-NokiaLeo/actions/workflows/build-leo.yml) e [Windows offline](https://github.com/joaopedr00000/Bananarchy-NokiaLeo/actions/workflows/windows.yml).

## Código-fonte e créditos

Base original: `0196610d82da2353ed048d295fff54c61f81c502`. A compilação experimental do LEO importa seletivamente as correções de SIM e kernel de Luxferre `b8e5f117550a50651837c13056666a4e54887d9d`, com verificação SHA-256 dos arquivos originais e ajuste de compatibilidade do aviso systemd. O workflow depende da disponibilidade do servidor upstream.

Créditos a Luxferre e aos projetos Linux, Alpine, postmarketOS, Sxmo, lk2nd e demais colaboradores. Consulte [README upstream](README.upstream.md), [MANUAL](MANUAL.md), [SDK](SDK.md), [MANIFESTO](MANIFESTO.md) e [port/leo.patch](port/leo.patch) para contexto histórico. A documentação upstream não substitui as instruções específicas do LEO. Licenças e créditos originais são preservados; verifique os termos de redistribuição de firmware proprietário.

IRC upstream: Abjects, `irc.abjects.net`, TLS 6697, #bananarchy.
