# Roteiro de testes físicos — Nokia 6300 4G, build 26

Imagem experimental compilada em 18/12/2026, commit `72a3650e619530078eea3e327a796324d25a3b6a`. [Baixar pacote Windows](https://github.com/joaopedr00000/Bananarchy-NokiaLeo/actions/runs/50230149664/artifacts/17197262588) · [Build e logs](https://github.com/joaopedr00000/Bananarchy-NokiaLeo/actions/runs/50230149664).

A compilação automatizada passou. Os testes abaixo são para a unidade física. Marque ✓ (funcionou), ✗ (falhou) ou N/T (não testado). Anote a tela exibida, a ação anterior e se o erro ocorre sempre ou às vezes. Não formate o microSD nem apague os dados do aparelho apenas para executar os testes.

## Preparação

- [ ] Confirmar que o aparelho é o Nokia 6300 4G (LEO) e preservar o backup do KaiOS e dos arquivos pessoais.
- [ ] Usar as imagens da build 26, seguindo o [guia do instalador](installer/README.md). Atualizar userdata apaga os dados dessa partição.
- [ ] Deixar o governor em Automático, usar o debounce atual como referência e conferir as configurações de tela (15 s para apagar e bloqueio imediato).
- [ ] Registrar se a instalação foi limpa ou atualização, modelo TA, operadora, carga da bateria e eventuais configurações restauradas.

## P0 — Conectividade, data e hora

| Teste | Resultado esperado |
| --- | --- |
| W1 — Desativar dados móveis, ligar Wi-Fi e listar redes | Redes aparecem sem demora excessiva. |
| W2 — Digitar senha errada e depois correta em uma rede WPA2 conhecida | Erro de autenticação na primeira tentativa. Na segunda, conecta. Ver senha alterna a exibição e Back apaga um caractere. |
| W3 — Abrir site HTTPS com Wi-Fi somente | Endereço IP, rota e DNS funcionam. A rede salva não basta para passar. |
| W4 — Desligar e ligar Wi-Fi, apagar/acender a tela e reiniciar | O estado ligado/desligado escolhido por último é restaurado; se ligado, reconecta à rede salva. Registrar falha de rota ou DNS, se aparecer. |
| M1 — Desligar Wi-Fi, ativar 4G e dados móveis | SIM reconhecido e perfil de APN automático selecionado, se disponível. |
| M2 — Testar APN manual conforme a operadora | Salva usuário, senha e APN, ativa o perfil e navega. Usar apenas os dados oficiais da operadora. |
| M3 — Desativar e reativar dados móveis, depois reiniciar | A rede móvel volta e permite acesso HTTPS sem Wi-Fi. |
| H1 — Reiniciar com Wi-Fi disponível | Relógio e data corrigidos automaticamente, com fuso local correto. Cronometrar o tempo. |
| H2 — Reiniciar apenas com 4G disponível | Sincronização também funciona pela rede móvel. |
| H3 — Selecionar um servidor NTP inacessível e reiniciar com rede | Verificar tentativa dos servidores alternativos. Restaurar o servidor padrão depois. |
| H4 — Modo avião e ajuste manual offline | A data e hora podem ser ajustadas sem internet, gravadas no RTC UTC e restauradas no boot. Confirmar após reboot e desativar o modo avião depois. |
| H5 — Selecionar um fuso horário e reiniciar | `/etc/timezone` e `/etc/localtime` devem manter exatamente o fuso selecionado após sincronização NTP e reboot. |

Se W3 ou M2 falhar, anote qual deles e recolha os diagnósticos de rede ao final. Teste separadamente cada conexão, pois o ícone de 4G sozinho não prova tráfego de dados.

## P0 — Chamadas, SMS, áudio e tela

- [ ] Fazer e receber uma chamada para um número de teste conhecido. Verificar reconhecimento do SIM, discagem, atendimento e encerramento pelo botão vermelho.
- [ ] Durante a chamada, testar o áudio frontal (auricular), viva-voz e microfone. Conferir se a outra pessoa ouve claramente. Não usar números de emergência para teste.
- [ ] Enviar e receber um SMS curto e um com acentos, conferir mensagens duplicadas e abrir uma conversa.
- [ ] Reproduzir uma música local e testar alto-falante e fone, se disponível.
- [ ] Bloquear com toque curto de Power e acender com um único toque. Repetir pelo menos 20 vezes, incluindo após uma espera de alguns minutos. Registrar qualquer piscada, tela preta ou necessidade de apertar novamente.
- [ ] Deixar a tela inicial sem teclas. Cronometrar redução de brilho perto de 10 s e apagamento perto de 15 s.
- [ ] Despertar após apagamento por inatividade. A tela deve voltar bloqueada. Sem apertar teclas na tela de bloqueio, ela deve apagar perto de 10 s.
- [ ] Segurar Power por 2 s com a tela ativa e verificar o menu de energia. O toque curto não deve abrir o menu.

## P0 — Cartão SD e câmera

- [ ] Abrir Arquivos e verificar o acesso rápido ao cartão SD em `/media/sdcard`.
- [ ] Com um cartão que já funciona e arquivos de teste, inserir durante o uso e reiniciar com o cartão inserido. Confirmar montagem automática em ambos os casos.
- [ ] Abrir um arquivo, copiar um arquivo pequeno para o SD e de volta para a memória interna. Conferir conteúdo, nome e tamanho e ejetar com segurança.
- [ ] Abrir a câmera com boa iluminação, verificar prévia e orientação, tirar uma foto e abrir o arquivo salvo. Repetir três vezes. Conferir cores, brilho, ausência de linhas ou tela preta.
- [ ] Fechar a câmera, reabrir e verificar se o sensor continua disponível. Informar se aparece erro de `/dev/video0`. O sensor real é VGA (640 × 480), mesmo quando a interface utiliza 800 × 600 por compatibilidade.

## P1 — Teclado, menus e aplicativos

- [ ] Abrir o menu principal e navegar a grade 3 × 4 usando as quatro setas. Testar todas as categorias e a área Mais. Anotar categorias e aplicativos duplicados.
- [ ] Mudar um atalho da tela inicial em Configurações → Botões da tela inicial. Confirmar que abre o destino escolhido e que a legenda acompanha a mudança.
- [ ] Abrir Configurações diretamente pelas três listras e voltar com Back. Deve retornar à tela inicial se não houve navegação intermediária. Repetir abrindo configurações pelo menu principal e conferir se a hierarquia se mantém.
- [ ] Abrir um app pelo menu, depois apertar vermelho. Deve voltar à tela inicial, sem reabrir menus antigos. Confirmar que o app realmente foi encerrado no monitor de tarefas.
- [ ] Abrir um app e apertar Back fora de um campo de texto. Conferir o retorno/segundo plano, reabertura e encerramento por inatividade quando aplicável.
- [ ] Em SMS, senha Wi-Fi/APN, discador, busca, contatos e tela de bloqueio com senha, dar um toque curto em Back: deve apagar apenas um caractere, inclusive acentos, sem sair do campo. Manter Back pressionado por 2 s: deve limpar todo o campo, sem navegar ao soltar. O superior direito (um risco) deve voltar.
- [ ] Criar um SMS com destinatário e texto. Pressionar superior direito. Esperar pergunta de salvar rascunho e sair. Testar Sim (preserva e sai) e Não (volta à edição). Sem destinatário, conferir confirmação de descarte.
- [ ] Conferir a barra inferior em telas com textos longos. Não pode haver sobreposição. Quando esquerda e centro tiverem a mesma ação, a legenda esperada é apenas à esquerda, com ambas as teclas executando a ação.
- [ ] Conferir ícone do menu e textos longos com rolagem, sem impedir a seleção.
- [ ] Testar Debounce após reiniciar. Comparar o valor do kernel antes e depois de selecionar um intervalo diferente e reiniciar. Restaurar o valor inicial. Verificar repetição acidental e capacidade de digitar rapidamente.

## P1 — Atalhos rápidos, energia e tarefas

- [ ] Na tela inicial, apertar seta para cima e conferir painel em grade, navegação por setas e funcionamento dos atalhos. Dentro de um app, a seta deve manter sua função normal.
- [ ] Segurar seta para cima por 2 s na Home. Se houver lanterna compatível, deve alternar uma única vez e não abrir o painel curto.
- [ ] Ajustar brilho e volume e verificar porcentagem exibida após cada ajuste. Reduzir volume a 0% e conferir ícone silenciado na barra superior. Subir para valores de aproximadamente 20%, 50% e 80%, observando as ondas do ícone.
- [ ] Com duas músicas locais na fila, retornar à Home e abrir atalhos rápidos. Testar pausa, reprodução, próxima, anterior e Fechar player. Verificar que o som e os processos de reprodução param. Confirmar que a opção some quando fechado.
- [ ] Se houver app de rádio disponível, repetir os controles com ele. Anotar se o rádio não aparece no painel.
- [ ] Carregar até 100% e verificar notificação de carga completa, sem repetição contínua.
- [ ] Descarregar até 15% e verificar economia automática. Para teste rápido, escolher temporariamente 30% em Configurações → Sistema → Economia automática. Testar persistência, ativação ao cruzar o limite, retorno ao normal ao carregar e restaurar 15%.
- [ ] Abrir dois ou três apps, segurar três listras e verificar Monitor de tarefas. Conferir RAM, zram/swap, CPU0 a CPU3 e temperatura (se sensor disponível). Usar Atualizar e verificar mudança dos números.
- [ ] Fechar individualmente um app de teste. Testar Forçar encerramento em um app sem dados não salvos e Fechar tudo com confirmação. Apps reconhecidos devem sair, preservando a interface, o modem e o sistema.
- [ ] Em app em processamento lento, verificar se ainda é possível retornar e acessar o monitor para fechar o app. Anotar congelamento total se ocorrer.

## P1 — Jogos, fotos e vídeo

- [ ] Executar um jogo nativo ou J2ME e aguardar 15 s. A tela deve reduzir brilho sem apagar. Ao interagir deve recuperar o brilho.
- [ ] Deixar o jogo sem interação por 5 min. A tela deve apagar e bloquear.
- [ ] Abrir uma foto no visualizador e aguardar 10 s e 1 min. Verificar redução de brilho e desligamento, respectivamente.
- [ ] Reproduzir um vídeo local em primeiro plano por mais de 1 min (idealmente 2 min), sem tocar no aparelho. Não deve escurecer, apagar nem bloquear durante reprodução.
- [ ] Repetir com vídeo no Webarchy, inclusive tela cheia, quando a rede estiver disponível. A barra superior não deve cobrir o vídeo. Conferir retorno ao sair de tela cheia.

## P1 — Jogos J2ME

Use jogos que você possui legalmente, de preferência títulos simples que já funcionem em outro emulador. Comece com um JAR válido na memória interna e outro no microSD.

| Teste | Resultado esperado |
| --- | --- |
| J1 — Jogos → Jogos J2ME | Abre o navegador em grade. Setas movimentam a seleção e o OK abre pastas/jogos. |
| J2 — JAR e par JAD/JAR | ReMEdy reconhece o arquivo e inicia o MIDlet. O JAD localiza o JAR correspondente. |
| J3 — Importar pelo SD, tecla 1 | Copia para `~/Games`. Reabrir o emulador e conferir o jogo. |
| J4 — Executar pelo FreeJ2ME, tecla 3 | O emulador alternativo abre o mesmo JAR e aceita as teclas. |
| J5 — Jogo menor, 128 × 160 ou 176 × 220 | Imagem ampliada para ocupar a área disponível, sem corte. |
| J6 — Jogo 240 × 320 | Imagem em resolução nativa. |
| J7 — Jogo maior, por exemplo 320 × 480 | Imagem reduzida para caber em 240 × 320, sem sair da tela. |
| J8 — Teclas e tela cheia | Direções, OK, numéricas, softkeys e vermelho funcionam. Sem barra superior sobre o jogo em tela cheia. |
| J9 — Salvar e reabrir | Verificar persistência de partida/dados RMS, duração de jogo, áudio e retorno ao menu. |

Se o jogo falhar nos dois motores, informe nome, resolução original, arquivo JAR/JAD, motor utilizado e o erro exibido. Anote separadamente travamentos, tela preta, áudio ausente, renderização parcial e desempenho.

## P2 — Loja, navegador e regressões

- [ ] Com rede funcional, abrir Loja. Verificar categorias Internet, Arquivos e Organizador, opção Atualizar pelo menu e botão superior esquerdo. Testar atualização e instalação de um app pequeno (por exemplo, nnn), abertura e retorno ao início.
- [ ] Conferir se a loja oferece configurações próprias. Esse painel, catálogo de jogos extras e Doom ainda não estão confirmados.
- [ ] Com relógio correto, navegar em site HTTPS de confiança. Uma página de teste com certificado inválido deve falhar na conexão. Não inserir dados pessoais em sites com erro.
- [ ] Testar alarme, calendário, contatos, Bluetooth e GPS se disponíveis. Confirmar que não houve regressão nas funções já utilizadas.
- [ ] Usar o telefone por pelo menos 15 minutos, alternando apps, bloqueios e rede. Anotar travamentos, aquecimento excessivo, reinícios e comportamentos intermitentes.

## Limitações conhecidas antes do teste físico

Pontos a revisar mesmo que a compilação tenha passado.

- A legenda central ainda tem prioridade sobre a esquerda quando ambas coincidem. A intenção final é priorizar a esquerda.
- Mais ainda contém alguns apps individuais já acessíveis em categorias. O ícone do menu ainda acompanha a palavra Menu.
- Controles rápidos de música estão implementados. Não há integração de rádio confirmada.
- Ver senha foi inserido nos editores Wi-Fi e APN. Outros campos protegidos precisam de cobertura.
- A seleção de debounce salva o valor em configuração. A aplicação efetiva ao reiniciar e o valor padrão original precisam ser confirmados.
- A redução de brilho usa um terço do nível anterior. A regra de brilho mínimo absoluto em jogos ainda não está garantida.
- O tratamento de vídeo em primeiro plano reconhece mpv. Vídeos WebKit e outros players, a cobertura de tela cheia e a saída direta da Home precisam de teste.
- O monitor mostra apps reconhecidos do usuário, com atualização manual. Fechar tudo usa encerramento normal e o modo forçado é individual.
- A compatibilidade física de sensores, Java/J2ME e rede permanece experimental. Sucesso no Actions não confirma essas funções.

## Diagnósticos para enviar se algo falhar

Via SSH pela conexão USB, conforme o [README](README.md#diagn%C3%B3stico-via-usb), rode apenas os comandos relevantes, sem alterar configurações do aparelho.

```sh
date
uptime
nmcli device status
nmcli connection show --active
ip -4 route show default
ip -6 route show default
getent hosts example.org
chronyc tracking
chronyc sources
mmcli -L
lsblk
mount | grep /media/sdcard
ls -l /dev/video*
dmesg | grep -iE 'msm8905.cam|gc030a|bf20a1|vga|mmc|wcnss' | tail -80
cat /sys/module/input_core/parameters/key_debounce_ms
cat /etc/bananarchy/key-debounce.conf
cat /etc/bananarchy/saver-threshold
cat /sys/devices/system/cpu/cpufreq/policy*/scaling_governor
```

Alguns comandos podem não existir ou precisar de acesso administrativo. Envie também foto curta ou descrição da tela e o ID da build. Oculte IMEI, IMSI, ICCID, endereços de rede pessoais, senhas, números de telefone e dados privados antes de compartilhar logs.

| Área | Resultado ✓ / ✗ / N/T | Observações |
| --- | --- | --- |
| Boot e tela | | |
| Wi-Fi | | |
| Dados móveis 4G | | |
| Data e hora | | |
| Chamadas, SMS e áudio | | |
| microSD e câmera | | |
| Teclado e menus | | |
| Atalhos rápidos e player | | |
| Bateria e monitor de tarefas | | |
| Jogos, tela cheia e inatividade | | |
| ReMEdy e FreeJ2ME | | |
| Loja, Webarchy e demais apps | | |
