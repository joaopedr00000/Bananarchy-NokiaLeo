# Nokia 6300 4G — Nelson v3

Esta variante aplica `visual.patch` ao código oficial `68529f72fa73dda19f6df5f81aa6704e05b37872`.
Usa o ZIP oficial a1220 como base. Os arquivos do fork na raiz continuam servindo
ao fluxo anterior. Para gerar a v3, execute em Linux ou WSL2 com Docker, Git, Bash,
binutils, e2fsprogs e Python 3.11 ou superior:

```sh
bash leo-a1220/rebuild.sh "/caminho/bananarchy-nokia-leo-a1220-nelson-experimental.zip"
```

A compilação baixa dependências para ARMv7 e exige acesso à internet. A saída é
`bananarchy-leo-a1220-visual-teclas-CPU-v3.zip` e o arquivo `.sha256` ao lado do
original. O script confere o SHA-256 da entrada, compara componentes oficiais,
testa a criação de perfil com SIM simulado e verifica as duas partições com `e2fsck`.
Não grava o telefone. Os três códigos do teclado mudam no DTB do boot; use as imagens
do mesmo ZIP e faça backup completo antes de gravar.

## Controles

- **Menu**: ícone de nove quadrados na barra inferior. A grade principal tem 3 × 4
  posições. Redes ocupa o lugar da loja. Em Configurações, escolha os três botões
  da tela inicial e os atalhos direcionais. A seta para cima é reservada.
- **↑ na tela inicial**: painel rápido com brilho, volume, rádios, lanterna,
  configurações e controles de mídia durante a reprodução. Wi-Fi abre a tela
  oficial de redes. Segure ↑ por 2 segundos para alternar a lanterna, se disponível.
- **Três listras**: Configurações. Segure por 2 segundos para o gerenciador de
  tarefas. Também disponível em Sistema, junto com htop e os perfis de CPU.
- **Voltar físico**: apaga nos editores compatíveis ou volta. Aplicativos externos
  enviados para segundo plano podem receber solicitação de saída depois de 120 s.
  **Vermelho** prioriza desligar a chamada. **Power** bloqueia ou desperta;
  segure por 2 segundos com a tela ativa para o menu de energia.
- **CPU**: `auto` usa `schedutil`; `performance` pode aumentar o consumo e a
  temperatura. Os perfis são manuais e temporários. O sistema volta à política
  oficial ao despertar ou reiniciar. A v3 conserva `sxmo_wm.sh` e
  `bananarchy-display-power-sync` originais e remove o serviço de CPU da v2.
- **Idioma**: o padrão de fábrica permanece em inglês. Para português brasileiro,
  selecione Settings → Language and keyboard → Language → Português (Brasil).

## Redes e APN

Os plugins `networks.so` e `modem.so`, o controle do rádio Wi-Fi, a configuração
do NetworkManager e os scripts de provisionamento do SIM vêm do ZIP oficial.
O Wi-Fi precisa de validação no telefone: teste primeiro uma conexão, a navegação
e a reconexão após reiniciar.

Para configurar dados móveis sem digitar o APN, use Configurações → Conectividade
→ **APN automático (SIM)**. Se houver um único SIM ativo e nenhum perfil GSM,
o assistente procura o APN de internet da operadora de origem no catálogo local.
Confira o nome e confirme **Criar perfil**. Depois, abra Redes → Cell/APN e ative
os dados. O assistente não conecta automaticamente nem substitui perfis.
Para o SIM TIM Brasil `72402`, o perfil `tim.br` usa os dados do catálogo,
`ipv4.method auto` e `ipv6.method ignore`, como no teste de LTE realizado
via USB na v2. A criação pelo menu da v3 ainda requer teste físico.
Se o perfil não corresponder ao plano, use o editor manual da operadora.
