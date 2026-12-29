# Nokia 6300 4G (LEO) — a1220 Nelson

Variante experimental para o **Nokia 6300 4G**. A base é o ZIP oficial
`bananarchy-nokia-leo-a1220-nelson-experimental.zip` e o código oficial
`68529f72fa73dda19f6df5f81aa6704e05b37872`. As adaptações vêm do fork
`7d7513bf4d05e18c7d8d99ba7002e919d511d5da`. O script usa as alterações
em `*.patch` sobre uma cópia limpa do código oficial. Não use o fluxo de
build da `main` para reproduzir este ZIP.

## Uso

- Tela inicial: **Avisos / Menu / Web**. Para trocar, use Configurações → Botões da tela inicial.
- **OK** abre a grade 3 × 4. **↑** abre o painel rápido ao soltar; segure por 2 s
  para alternar a lanterna, se o driver estiver disponível.
- **Três listras** abre Configurações; segure por 2 s para abrir Tarefas.
- **Voltar físico** apaga no editor ou retorna. Segure por 2 s para solicitar
  a limpeza do campo. O resultado depende do editor. Aplicativos externos
  enviados ao fundo podem ser fechados após 120 s. Salve o trabalho antes.
- **Superior direito** cancela; **vermelho** prioriza desligar a chamada e
  depois fechar o menu ou aplicativo. **Power** bloqueia ou desperta;
  segure por 2 s com a tela ativa para abrir o menu de energia.
- Configurações → Sistema: selecione governor da CPU, economia automática,
  monitor de tarefas ou htop. `auto` usa `schedutil`. `performance` pode
  aumentar aquecimento e consumo. A loja oferece instalação de pacotes
  da lista permitida pelo fork, usando os repositórios configurados no sistema.
- Configurações → Conectividade → Wi-Fi / 4G / APN: ative dados móveis
  para tentar o perfil da operadora do SIM. Para uma APN específica,
  use a edição manual. O sistema pode tentar o perfil automático se a conexão
  manual falhar. Desative dados em roaming se houver risco de cobrança.

## Gerar a imagem

Use Linux ou WSL2, Python 3.11+, Git, Bash, Docker Linux, binutils e e2fsprogs.
Faça o clone no sistema de arquivos Linux. Reserve cerca de 10 GB para a compilação.
Na raiz do fork:

```sh
bash leo-a1220/rebuild.sh "/caminho/bananarchy-nokia-leo-a1220-nelson-experimental.zip"
```

O SHA-256 esperado do ZIP de entrada é
`ded191b1d984c5598b169564bae22027185547120768cdb9fc910d3770b04ee8`.
O script cria `bananarchy-leo-a1220-ptBR-atalhos-4G.zip` e `.zip.sha256`
ao lado do original. A compilação requer acesso aos repositórios de pacotes;
versões de compilador, horários e metadados do ext4 podem mudar o hash final.
O diretório de trabalho fica no caminho indicado no início do processo.

O kernel e o lk2nd permanecem originais. O mapa de três teclas muda no DTB
externo e no DTB anexado ao kernel dentro da imagem de boot. A cópia de
`boot.img` na primeira partição é sincronizada. Use o par de imagens da mesma
compilação. O plugin de redes inclui as alterações de dados móveis; os scripts
de rádio, o firmware e os perfis Wi-Fi permanecem da a1220.

## Validação no telefone

**Faça backup completo e verifique o modelo antes de gravar.** O processo acima
não grava o aparelho. Teste inicialização, teclas e bloqueio; confira a rede Wi-Fi
após reiniciar e após desligar e ligar o rádio. Desligue o Wi-Fi para testar
dados móveis, resolução DNS e chamadas. Confira também a seleção de CPU após
despertar e reiniciar. Testes em computador não comprovam esses resultados.
