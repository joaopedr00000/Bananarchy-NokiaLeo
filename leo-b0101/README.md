# Nokia 6300 4G — firegoat b0101

Esta variante usa o código oficial `f9fbad31c18d9b96e7c216bad550566e2513bb86`
e o ZIP `bananarchy-nokia-leo-b0101-firegoat.zip`
(`617d0277110e54183f5dc7d4568f7cec1aaa5bb4aceabcdf4251b9e7d332e8c0`).

Kernel, modem, Wi-Fi, Bluetooth, energia, rede e os plugins de hardware
permanecem os binários oficiais. Só a interface, os atalhos e os extras
abaixo são sobrepostos.

`visual.patch` aplica-se a esse commit. Altera `dwm`, `dmenu`, o desenho
comum e acrescenta Português (Brasil) à lista de idiomas. Não altera
`networks.so`, `modem.so` nem a política de energia.

## Controles

O `dwm` classifica o teclado antes dos aplicativos. Toque curto é soltar
antes de 500 ms. Se a ação longa disparar, soltar não executa a curta.

- Grade 3 × 4 no menu principal. Redes ocupa o lugar da loja.
- Ícone de nove quadrados ao lado de Menu.
- Na tela inicial, seta para cima abre o painel rápido. Para baixo abre
  avisos, para a esquerda a barra de atalhos e para a direita a câmera.
  OK abre os aplicativos. Verde abre o histórico de chamadas.
- Segurar cima por 2 s alterna a lanterna em qualquer tela.
- Três listras: Configurações. Segure por 2 s para o gerenciador de tarefas.
- Voltar curto desempilha o menu ou volta à tela anterior. Em texto, apaga
  um caractere; segurar a partir de 500 ms continua apagando.
- Vermelho curto vai para a tela inicial. Segurar por mais de 2 s encerra
  o processo em primeiro plano.
- Power curto apaga ou acende a tela. Segurar 2 s abre o menu de energia.
- `*` e `#` juntos por 500 ms salvam uma captura.
- Discagem rápida: uma linha por tecla em `~/.config/sxmo/speed-dial`.
  Segure 1,5 s. A tecla 1 sem número disca `*86`.
- Os atalhos direcionais oficiais continuam em Configurações.
- Perfis de CPU são manuais e temporários. O sistema volta à política
  oficial ao despertar ou reiniciar.
- APN automático fica em Configurações → Conectividade. Não substitui
  um perfil existente e não liga os dados sozinho.
- Idioma de fábrica continua o oficial. Português (Brasil) aparece na
  lista depois de instalado o catálogo.

O DTB do LEO muda apenas três códigos da matriz, para os atalhos
dedicados. O restante do boot, do kernel e do lk2nd é oficial.
Use as imagens do mesmo ZIP e faça backup antes de gravar.
