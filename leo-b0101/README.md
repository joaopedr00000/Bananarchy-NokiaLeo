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

- Grade 3 × 4 no menu principal. Redes ocupa o lugar da loja.
- Ícone de nove quadrados ao lado de Menu.
- Seta para cima na tela inicial: painel rápido. Segure por 2 segundos
  para a lanterna, se o hardware oficial a expuser.
- Três listras: Configurações. Segure por 2 segundos para o gerenciador
  de tarefas.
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
