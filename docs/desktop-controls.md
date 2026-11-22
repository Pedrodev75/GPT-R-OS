# Ferramentas do desktop

Abra o menu com `F1` e use as setas e `Enter` para escolher uma ferramenta.

## Gerenciador de tarefas

A coluna **CPU %** usa as amostras do timer PIT no último intervalo de
medição. Cada tick conta para o aplicativo que estava em modo usuário.
Trabalhos muito curtos podem terminar entre amostras. **KiB** soma as
páginas de imagem, pilha, heap e buffers de arquivo do processo.
**Tempo s** conta os segundos entre o início e o encerramento, incluindo
o tempo em espera. Após encerrar, a janela continua na lista com o tempo
final e a memória liberada.

Selecione um aplicativo e clique em **Trazer** ou pressione `Enter` para
focar sua janela. Um traço ao lado do nome indica uma janela minimizada.
O botão **Encerrar** e a tecla `Delete` encerram o processo.

## Relógio e Configurações

O relógio na barra lê a hora do RTC. Para mostrar a hora local do host
no QEMU, acrescente `-rtc base=localtime` ao comando da máquina virtual.

Em **Configurações**, clique no tema ou pressione `1` para alternar entre
Claro e Escuro. Clique no relógio ou pressione `2` para alternar entre 12h
e 24h. Cada alteração bem-sucedida é salva em `/CONFIG/DESKTOP.DAT`.
O formato GTD1 permanece compatível. O valor que selecionava Azul passa a
selecionar Claro, e o de Verde passa a selecionar Escuro. O padrão continua
sendo o valor zero para o tema e o relógio de 24h.

O tema cobre o desktop, o menu Iniciar, a barra de tarefas, as molduras e
as ferramentas do sistema. O Terminal usa o tema até que o comando
`color` escolha uma combinação de cores. Aplicativos GTRA que desenham
na própria área de conteúdo controlam suas próprias cores e recebem
cliques nas mesmas coordenadas.

O Iniciar organiza as sete ferramentas em mosaicos. As setas acima e abaixo
percorrem as opções e Enter abre a seleção. Na barra de tarefas, cada
janela tem um ícone. O nome aparece quando há espaço disponível. O
Explorador reúne Voltar, Subir, Colar e Novo na barra lateral.

A paisagem original tem paletas diurna e noturna. Para regenerar a
ilustração e os ícones a partir de suas formas, execute
`python tools/bake-desktop-art.py` no host com Pillow instalado.

O sistema usa máscaras de glifos integradas ao kernel para **Inter** nos
controles e **IBM Plex Mono** no texto de console e no Editor, mantendo a
grade 1024×768 e as dimensões das células. Para regenerar as máscaras no
host, use `tools/rasterize-ui-fonts.py` com as fontes e Pillow. A build
normal usa os dados já gerados. As duas fontes seguem a SIL OFL 1.1.
[Licença da Inter](../kernel/desktop/Inter-OFL.txt) ·
[Licença da IBM Plex Mono](../kernel/drivers/Console-Font-OFL.txt)

## Editor

O Editor abre e salva arquivos UTF-8 de até 32 KiB. Em arquivos `.KST`,
realça palavras reservadas, tipos, números, strings e comentários, inclusive
comentários de bloco que atravessam várias linhas.

Pressione **Ctrl+F**, digite um trecho e pressione **Enter** para procurar.
**F3** encontra a próxima ocorrência e volta ao início ao chegar ao fim do
arquivo. A busca distingue maiúsculas de minúsculas. **Esc** fecha o campo
de busca. **Ctrl+Z** e **Ctrl+Y** percorrem até 16 edições, dentro do limite
de 32 KiB de bytes alterados no histórico.

## Calculadora e Jogo da Velha

A Calculadora e o Jogo da Velha redesenham seu conteúdo ao trocar de tema
em Configurações, preservando a operação ou a partida em andamento.

## Explorador 2.0

Clique na barra de endereço ou pressione **Ctrl+L**. Digite um caminho
absoluto como `/HOME/DOCS` ou um caminho relativo à pasta atual e confirme
com **Enter**. Para editar o caminho preexistente, use **Home**, **End** ou
as setas antes de digitar.

**Ctrl+F** pesquisa um trecho do nome a partir da pasta atual. Ative
**Subpastas** para pesquisar recursivamente. Os resultados podem ser
abertos como os demais itens. Para limpar a pesquisa, apague o termo e
pressione **Enter**. A pesquisa usa os nomes curtos FAT16 e ignora
diferenças entre maiúsculas e minúsculas ASCII.

**Ctrl+clique** adiciona ou remove um item da seleção. **Shift+clique**
seleciona um intervalo da página atual. É possível selecionar até 32 itens.
Use o menu de contexto ou **Ctrl+C**, **Ctrl+X** e **Ctrl+V** para copiar,
recortar e colar. **Renomear** e **Propriedades** atuam em um item por vez.
O tamanho total de uma pasta soma os bytes dos arquivos acessíveis.

As operações em lote concluem um item por vez e param no primeiro erro.
Copiar ou mover uma pasta usa espaço para uma segunda cópia dos dados.
Em um movimento, a origem só começa a ser removida após a publicação da
cópia completa. Uma falha durante a remoção pode deixar uma origem parcial
e o destino completo. Falhas graves de disco ou alterações externas durante
a cópia podem deixar uma pasta temporária `GTRTMPxx` no destino.

O Explorador respeita nomes FAT16 8.3 e até 16 níveis de pastas. Protege
SYS64, os dados de configuração e as instalações administradas pela Central.
Pastas selecionadas para exclusão são removidas permanentemente após
confirmação. Arquivos selecionados separadamente vão para a Lixeira.

## Lixeira

No Explorador, selecione um arquivo e pressione `Delete` ou escolha
**Enviar Lixeira** no menu de contexto. Cada arquivo é guardado com seu
caminho original em `/CONFIG/LIXEIRA`.

Abra **Lixeira** pelo menu, selecione o arquivo e pressione `Enter` ou
clique em **Restaurar**. Se o caminho original estiver indisponível, o nome
já existir ou faltar espaço para a cópia FAT16, a Lixeira guarda o arquivo
para uma nova tentativa. O comando `rm` do Terminal faz remoção direta.
