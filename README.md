# hdclone — clone de HD para imagem compactada

Ferramenta de linha de comando para fazer **backup de um disco inteiro** (todas as
partições, MBR/GPT, setor de boot) em um arquivo de imagem compactado `.hdc` e
**restaurar** essa imagem em outro HD.

- Roda do **Windows XP ao Windows 11**, sem instalar nada e sem DLLs.
- **Copia o disco com o Windows ligado** de forma consistente, usando **VSS**
  (cópias de sombra), sem precisar dar boot por pendrive.
- **Modo inteligente:** lê o bitmap do NTFS e a FAT do FAT32 e copia só os
  clusters em uso. O resto (outras partições, áreas desconhecidas) é copiado setor
  a setor, então qualquer sistema é preservado.
- Compressão **zstd** em blocos de 1 MB com **CRC32 por bloco**, usando todos os
  núcleos do processador, com leitura, compressão e gravação acontecendo ao mesmo tempo.
- Divide a imagem em partes de 4000 MB por padrão (cabe em pendrive FAT32).
- Setores defeituosos na origem são pulados (preenchidos com zero) e contados.
- **Clona disco para disco** direto, sem imagem intermediária (inclusive para disco menor).
- **Recupera arquivos soltos** da imagem (NTFS e FAT32), com **busca por nome**.
- **Prepara o Windows para outro hardware** (evita a tela azul 0x7B), do XP ao 11.
- **Verificação ao terminar** e relatório **.log** salvo junto da imagem.
- Copia só o espaço usado em **NTFS, FAT32, exFAT e ext2/3/4** (Linux).
- **Continua um backup interrompido** e lida rápido com **setores defeituosos**.
- Deixa de fora `pagefile.sys` e `hiberfil.sys` (o Windows recria): imagem bem menor.
- Restaura em disco **maior** ou **menor** que o original (em disco menor, a última
  partição é reduzida automaticamente quando os dados cabem).

## Autoteste (recomendado antes do primeiro uso)

Clique em **Autoteste** na janela (ou `hdclone selftest`). Em 1–3 minutos ele confere
se o hdclone funciona direito **neste** computador, **sem alterar nenhum disco**:

1. versão do Windows, 32/64 bits, núcleos;
2. lista os discos e lê o início e o fim do disco do Windows (só leitura);
3. lê o mapa de espaço usado do **C:** e compara com o que o próprio NTFS informa. O
   "usado" do Explorer pode ser alguns GB maior no Windows 10/11: inclui o
   "armazenamento reservado" ainda vazio, que está livre no disco (o autoteste mostra
   quanto);
   detecta se o C: usa **BitLocker**;
4. cria um **snapshot VSS** temporário, lê por ele e descarta. Com BitLocker, mostra se o
   snapshot entrega os dados descriptografados (nesse caso a imagem ficaria sem
   criptografia). Pelo snapshot, mede também a lista **"não fazer backup"** do Windows
   (veja abaixo), sem excluir nada;
5. a 7. num **disco virtual** (arquivo temporário com FAT32 gerado pelo próprio teste):
   backup, verificação, restauração (inclusive em disco menor), recuperar arquivos, busca,
   clone, setor a setor, backup incremental, juntar incrementais, formato compatível,
   backup interrompido e
   imagem corrompida,
   tudo conferido byte a byte;
8. velocidade de compressão.

Precisa de ~700 MB livres na pasta TEMP; os arquivos são apagados no final. O
relatório fica em `%TEMP%\hdclone-autoteste.log`. Se houver falha ou aviso, envie esse
arquivo para análise.

## Arquivos — mantenha os quatro na mesma pasta

| Arquivo | Para quê |
|---|---|
| `hdclone-gui.exe` | interface gráfica (abra este) |
| `hdclone.exe` | linha de comando |
| `hdclone-gui64.exe`, `hdclone64.exe` | versões 64 bits |

No Windows de 64 bits, o VSS só funciona em programas de 64 bits. Por isso o
`hdclone-gui.exe`/`hdclone.exe` abrem sozinhos a versão 64 bits se ela estiver na
mesma pasta. Basta sempre abrir o `hdclone-gui.exe`.

## VSS: backup com o Windows ligado

Ao fazer backup, o hdclone cria um *snapshot* (foto instantânea) de cada volume
do disco e copia a partir dele. A imagem fica exatamente como o disco estava naquele
instante, mesmo com programas abertos e arquivos mudando durante a cópia. Os
snapshots são temporários e apagados ao terminar (ou ao cancelar).

- Funciona no XP, Vista, 7, 8, 10 e 11, e no Server 2008 em diante.
  Não funciona no Server 2003 nem no XP 64 bits; nesses, a cópia é feita sem VSS.
- Só volumes **NTFS** têm snapshot. Partições FAT32 ou Linux no mesmo disco são
  lidas direto (o log avisa).
- Precisa do serviço "Cópias de Sombra de Volume" ativo (padrão do Windows) e de
  algum espaço livre no volume (uns 10% é seguro).
- Usa o tipo de backup "cópia", que não mexe no histórico de backups de SQL Server
  ou Exchange.
- Se o VSS falhar, o backup continua sem ele e o motivo aparece no log. Na
  interface, a mensagem final avisa quando o disco do Windows foi copiado sem VSS.
- Para desligar: desmarque "Usar VSS" ou use `--no-vss`.

## Velocidade e compressão

- **zstd** no lugar do zlib: no mesmo processador, comprime ~6–8× mais rápido e
  descomprime ~4× mais rápido, com imagem do mesmo tamanho ou menor.
- **Ler, comprimir e gravar ao mesmo tempo.** Mesmo num PC de 1 núcleo, o disco
  lê o próximo bloco enquanto o processador comprime. Com HD lento, o backup
  passa a andar na velocidade do disco.
- **Usa todos os núcleos** (até 8) para comprimir.
- **Gravação direta**: a imagem é gravada sem passar pelo cache do Windows, o que
  evita que um XP com pouca memória fique lento ao gravar arquivos enormes.

Níveis na interface: **Rápida** (zstd 1), **Normal** (zstd 3, padrão), **Máxima**
(zstd 9) e **Compatível com versões antigas** (zlib 6).

**Compatibilidade:** esta versão lê imagens de todas as versões anteriores. Imagens
novas (zstd) **não abrem em versões antigas do hdclone**; a versão antiga mostra
"versão de imagem não suportada". Se precisar restaurar com uma versão antiga
(por exemplo, num pendrive de boot antigo), escolha **Compatível com versões
antigas** ou use `--compat`. Nesse modo, blocos que não comprimem (fotos, vídeos,
zip) são detectados rapidamente e gravados direto.

## Backup incremental (só o que mudou)

Depois do primeiro backup completo, os próximos podem gravar **só os blocos que
mudaram**. Na interface: marque **"Incremental: só o que mudou desde"** e escolha a
imagem anterior (o nome da nova imagem é sugerido com a data). Na linha de comando:

```
hdclone backup 0 E:\backup\pc.hdc                                 completo (a base)
hdclone backup 0 E:\backup\pc-2026-11-28.hdc --base E:\backup\pc.hdc
hdclone backup 0 E:\backup\pc-2026-11-29.hdc --base E:\backup\pc-2026-11-28.hdc
```

- O disco ainda é lido inteiro (o espaço usado), mas os blocos iguais aos da imagem
  anterior não são comprimidos nem gravados: a imagem fica com o tamanho do que mudou
  e o backup termina bem mais rápido.
- Cada bloco é comparado pelo CRC32 **e** por uma soma XXH64 (96 bits no total).
- Pode encadear: um incremental pode ser a base do próximo. Restaurar, verificar e
  recuperar arquivos funcionam com a **última** imagem da cadeia; o hdclone busca o
  restante nas anteriores.
- **Todas as imagens da cadeia precisam ficar juntas na mesma pasta**, com os nomes
  originais. Se faltar uma, ou se uma for substituída por outro backup com o mesmo
  nome, o hdclone avisa qual é e não grava nada.
- A base precisa ter sido criada por esta versão (a tabela de blocos que o incremental
  usa é gravada desde a versão com incremental). Um backup interrompido e continuado
  (`--resume`) não serve de base.
- Não funciona com o formato "Compatível com versões antigas".
- Dica: de tempos em tempos faça um completo novo, para a cadeia não ficar longa
  (se uma imagem antiga estragar, as seguintes dependem dela).

## Backup automático agendado

Botão **"Agendar backup automático..."** (modo Backup): escolha o disco, a pasta e o
nome das imagens (ex.: `E:\backup\pc.hdc`), e na janela que abre:

- **quando**: todo dia ou toda semana (dia), e a hora;
- **completo novo a cada** 7, 15, 30 ou 60 dias. Nos outros dias o backup é
  **incremental** (só o que mudou);
- **guardar as últimas** 1, 2, 3 ou 5 séries (completo + incrementais). As mais
  antigas são apagadas sozinhas, depois que o backup do dia termina bem.

Usa o Agendador de Tarefas do Windows (XP em diante). Roda pela conta do sistema,
mesmo sem ninguém conectado, com VSS. As imagens se chamam
`pc-AAAA-MM-DD_HHMM.hdc`, e o histórico fica em `hdclone-auto.log` na mesma pasta.
Um backup interrompido (PC desligado no meio) é apagado na vez seguinte. O disco de
destino precisa estar ligado no horário. O disco do Windows é guardado como "sistema",
para não depender do número do disco, que pode mudar.

```
hdclone schedule sistema E:\backup\pc --at 22:00 [--weekly sab] [--full-every 30] [--keep 2]
hdclone schedule sistema E:\backup\pc --remove
hdclone auto sistema E:\backup\pc      (o que a tarefa executa: faz o backup da vez)
```

## Juntar incrementais

Modo **Verificar imagem** → **"Juntar incrementais numa imagem completa..."** (ou
`hdclone merge ultima.hdc nova.hdc [--delete-old]`). Cria uma imagem completa igual à
última da série, **sem ler o disco de novo**: os blocos já comprimidos são copiados das
imagens da cadeia, cada um conferido pelo CRC, e a imagem nova é verificada no fim. Ela
não depende das antigas, que podem ser apagadas (a interface pergunta; com
`--delete-old` só apaga depois de conferir). A imagem nova também serve de base para
novos incrementais.

## Disco maior: usar o disco todo

Ao restaurar ou clonar para um disco **maior**, a última partição (NTFS) é aumentada
até o fim do disco (opção "Disco maior: aumentar a última partição", marcada por
padrão; `--no-expand` desliga). No primeiro boot o Windows faz uma verificação de
disco: deixe terminar.

- Windows 10/11 em GPT com a **partição de recuperação** depois do C:: ela é movida
  para o fim do disco e o C: cresce no lugar. Se depois o Windows disser que a
  recuperação (WinRE) está desativada, rode como Administrador `reagentc /disable` e
  depois `reagentc /enable`.
- Disco MBR com partição de recuperação no fim, ou última partição que não é NTFS: o
  espaço extra fica não alocado (como antes).
- Em disco MBR o limite é 2 TB.

## Restaurar só uma partição

No modo **Restaurar**, a lista **"Restaurar:"** mostra "Disco inteiro" e cada partição
da imagem (ex.: "Só a partição 2: NTFS 100 GB"). Com uma partição escolhida, só ela é
gravada, por cima da partição que está **na mesma posição** do disco de destino; o
resto do disco (as outras partições e a tabela) não é tocado. Se a partição de destino
for maior, o NTFS é aumentado até o tamanho dela.

- Serve, por exemplo, para voltar só o D: (dados) com o Windows ligado. Só o volume de
  destino é desmontado.
- A partição do Windows em uso não pode ser restaurada assim (use um pendrive WinPE),
  nem a partição onde está a própria imagem.
- Linha de comando: `hdclone info imagem.hdc` lista as partições;
  `hdclone restore imagem.hdc 1 --part 2`.

## Passar para SSD (clone ou restauração)

Clonar um HD para um SSD, ou restaurar num SSD a imagem de um HD, funciona como em
qualquer disco (inclusive em SSD **menor**, se os dados couberem).

- **Alinhamento em 1 MB** (opção "Alinhar partições do Windows XP em 1 MB", marcada
  por padrão; na linha de comando é automático quando o destino é SSD, `--align`
  força e `--no-align` desliga). Partições criadas pelo XP começam no setor 63 e ficam
  desalinhadas no SSD (mais lentas e com mais desgaste). O hdclone grava cada uma
  começando no MB seguinte, com o mesmo fim (fica até 1 MB menor; esse trecho precisa
  estar livre, e ele confere antes). Ajusta a tabela de partições (inclusive partições
  lógicas), o setor de boot e as **letras de unidade no registro do Windows**
  (`MountedDevices`), para o C: continuar sendo C:. No primeiro boot o Windows faz uma
  verificação de disco (chkdsk): deixe terminar.
  - Só NTFS e FAT32 em disco MBR. Discos com Windows Vista ou mais novo não são
    mexidos (o BCD guarda a posição das partições), e eles já costumam estar alinhados.
- **No fim, se o destino for SSD**, o hdclone avisa:
  - Windows XP em SSD **NVMe**: não inicia (o XP não tem driver NVMe). Use SSD SATA.
  - Windows 7 em SSD NVMe sem a atualização **KB2990941**: não inicia.
  - Windows 8/10/11: rodar `defrag C: /L` como Administrador depois do primeiro boot
    (avisa o SSD do espaço livre, TRIM).
- Não marque "Zerar espaço livre" num SSD: só gasta gravações.
- O autoteste mostra se cada disco é HD, SSD ou SSD NVMe (no XP o Windows não informa).

## Clonar disco para disco

Modo **Clonar disco** na interface (ou `hdclone clone <origem> <destino>`). Copia
direto de um disco para outro, sem arquivo de imagem. Tem as mesmas proteções e
recursos do backup + restauração:

- VSS na origem (clona o disco do Windows ligado);
- só copia o espaço usado e deixa `pagefile`/`hiberfil` de fora;
- destino **menor** (reduz a última partição, se couber) ou **maior** (GPT ajustada);
- opção de verificar (lê o destino de volta e confere bloco a bloco);
- opção de preparar para outro hardware.

**Depois de clonar:** antes de dar boot pelo disco novo, desligue o PC e
desconecte o disco antigo. Os dois discos ficam idênticos e o Windows pode se
confundir com os dois ligados.

## Verificação e relatório (.log)

- **Verificar ao terminar** (`--verify`): ao fim do backup a imagem é lida de volta
  do disco e cada bloco é conferido. No clone, o disco de destino é relido e
  comparado.
- Todo backup grava um **relatório** `imagem.hdc.log` ao lado da imagem: data,
  origem, partições, opções, tamanho, erros e resultado final.

## Preparar para outro hardware (tela azul 0x7B)

Ao restaurar ou clonar para **outro computador**, o Windows pode dar tela azul
`0x0000007B INACCESSIBLE_BOOT_DEVICE`: o driver da controladora de disco do PC novo
não está ativado no boot. A opção **"Preparar p/ outro PC"** (`--hwfix`, ou
`hdclone hwfix <disco>` para um disco já restaurado) ativa no boot os drivers de
disco **que já vêm no Windows**, editando o registro do disco de destino:

| Windows | Drivers ativados |
|---|---|
| XP / 2000 / 2003 | atapi, intelide, pciide (mesma ideia do MergeIDE) |
| Vista / 7 | + msahci, iaStorV (recomendação da Microsoft, KB922976) |
| 8 / 8.1 / 10 / 11 | + storahci, stornvme, e zera o `StartOverride` |

Só são alterados valores que já existem, no próprio lugar. Nenhuma chave é criada,
e o relatório lista cada alteração. Limites:

- **XP em PC com SATA no modo AHCI:** o XP não tem driver AHCI. Mude no BIOS para
  **IDE/Compatível**.
- **Windows 7 com SSD NVMe:** o 7 não tem driver NVMe. Instale a atualização
  KB2990941 antes do backup, ou use SATA.
- Drivers de fabricante (RAID, controladoras especiais) não vêm no Windows e
  continuam precisando ser instalados.
- A ativação do Windows/Office pode pedir reativação num hardware diferente.

## Robustez

- **Setores defeituosos:** num HD com defeito cada leitura que falha pode levar vários
  segundos. O hdclone isola as áreas ruins em pedaços de 64 KB e setores, com um limite
  de tentativas por bloco, e pula rápido as zonas totalmente ilegíveis. Num teste com
  uma zona ruim de 20 MB, foram **164 leituras com falha em vez de 40.981** (~8 min em
  vez de ~34 h). Em troca, alguns setores bons nas bordas das áreas ruins podem não ser
  lidos. Para tentar ler absolutamente tudo, setor por setor (muito mais lento):
  `--rescue-all`.
- **Continuar backup interrompido** (cabo USB solto, falta de energia): escolha o mesmo
  arquivo de imagem; a interface oferece "continuar de onde parou" (ou use `--resume`).
  Os blocos já gravados são aproveitados e os últimos são conferidos. **Não é permitido
  continuar o backup do disco do Windows em uso**, porque os dados mudaram desde a
  interrupção. Também só use se o disco de origem não foi usado nesse meio tempo.
- **Espaço no destino:** antes de copiar, o hdclone compara os dados com o espaço livre.
  Se claramente não cabe, para na hora. Com destino **FAT32**, divide a imagem em partes
  de 4 GB automaticamente.
- **Verificar antes de restaurar** (opção "Verificar" no modo Restaurar, ou `--verify`):
  a imagem inteira é conferida **antes** de apagar o disco de destino. Sem isso, uma
  imagem danificada no meio deixa o disco meio gravado.
- **Índice no fim da imagem:** abrir uma imagem grande em "Recuperar arquivos" (ou
  restaurar em disco menor) lê alguns KB em vez de percorrer a imagem toda. Num teste
  de 8,4 GB, foram **44 leituras de disco em vez de 15.360**.

## Imagem menor

- `pagefile.sys`, `hiberfil.sys` e `swapfile.sys` ficam de fora (padrão).
- **Pontos de restauração e despejos de memória** (opção, desligada por padrão; ou
  `--skip-restore-points`): as cópias de sombra do Windows Vista+ (System Volume
  Information) e `MEMORY.DMP`/minidumps entram na imagem como **zeros**. Os arquivos
  continuam existindo e o NTFS fica íntegro, mas **o sistema restaurado perde os pontos
  de restauração antigos**. No XP os pontos de restauração não são tocados.
- **Lista "não fazer backup" do Windows** (`FilesNotToBackup` no registro: pastas
  temporárias, caches, logs etc.): por enquanto o hdclone só **mede** quanto ela
  economizaria (`hdclone nobackup 0` ou no autoteste), sem deixar nada de fora. Cada
  item aparece com o tamanho e o número de arquivos.
- **exFAT e ext2/3/4** (Linux): só o espaço usado é copiado. Antes, essas partições eram
  copiadas inteiras.

## Recuperar arquivos da imagem

Para pegar só alguns arquivos ou pastas (ex.: os Documentos de alguém) sem
restaurar o disco:

- **Interface:** escolha **Recuperar arquivos**, selecione a imagem e clique em
  **Abrir imagem**. Abre uma janela parecida com o Windows Explorer: escolha a
  partição, navegue nas pastas (dois cliques; Backspace volta), selecione os
  itens (Ctrl/Shift para vários) e clique em **Extrair selecionados...**.
- **Linha de comando:**
  ```
  hdclone ls pc.hdc                          lista as partições NTFS
  hdclone ls pc.hdc 1 "Users\Ana"            lista uma pasta
  hdclone extract pc.hdc 1 "Users\Ana\Documents" D:\recuperado
  ```

**Busca:** digite parte do nome (ou use curingas: `*.docx`, `foto?.jpg`) e clique em
**Buscar**. A busca procura na pasta atual e em todas as subpastas; dois cliques num
resultado de pasta a abrem, e os resultados podem ser extraídos direto. Na linha de
comando: `hdclone find pc.hdc 1 "*.docx" "Users\Ana"`.

As datas de modificação são preservadas. Funciona com partições **NTFS e FAT32**
(nomes longos e acentos), inclusive arquivos grandes e fragmentados. Ficam de fora, com aviso:
arquivos **comprimidos pelo NTFS** (pastas com "Compactar conteúdo"), arquivos
**criptografados com EFS** e atalhos de pasta (*junctions*, como "Documents and
Settings" no Vista+, que apontam para outro lugar).

## pagefile.sys e hiberfil.sys

Por padrão o backup **não copia** o conteúdo de `pagefile.sys`, `hiberfil.sys` e
`swapfile.sys`. São arquivos temporários do Windows, recriados a cada boot, e
costumam somar de 4 a 32 GB. Os arquivos continuam existindo no disco
restaurado, com o mesmo tamanho; só o conteúdo antigo é descartado. O início
de cada um é gravado como zeros, para o Windows não tentar "voltar da
hibernação" (inclusive a Inicialização Rápida do Windows 8+) e fazer um boot
normal. Para copiar mesmo assim: desmarque a opção na interface ou use
`--keep-sys`.

## Restaurar em disco menor

- **Partições depois do C:** (recuperação do Windows, "D:" de fábrica...): se elas
  ficariam fora do disco menor, o hdclone reduz o C: e traz as seguintes para logo
  depois dele (em 1 MB), ajustando a tabela (GPT ou MBR) e, em MBR, as letras de unidade
  no registro do Windows. Se depois o Windows disser que a recuperação (WinRE) está
  desativada: `reagentc /disable` e `reagentc /enable` como Administrador.

Exemplo: HD de 500 GB com 60 GB usados, restaurado num SSD de 120 GB.

1. Antes de gravar qualquer coisa, o hdclone lê a tabela de partições e o mapa de
   espaço usado de dentro da imagem e confere se tudo cabe.
2. Se couber, restaura e **reduz a última partição** (NTFS ou FAT32), ajustando a
   tabela de partições (MBR, partição lógica/estendida ou GPT).
3. Se não couber, avisa o **tamanho mínimo de disco necessário** e não altera o
   destino.

Detalhes:
- Os dados **não são movidos** dentro da partição. Só dá para reduzir até o último
  cluster em uso. O Windows (principalmente o XP) costuma deixar arquivos de
  sistema no meio do volume, então o mínimo pode ser maior que o espaço usado.
  Se o mínimo ficar grande demais: no Windows de origem (Vista ou mais novo), use
  *Gerenciamento de Disco > Diminuir volume*, que junta os dados no início, e
  faça o backup de novo.
- Só a **última** partição é reduzida; as anteriores precisam caber inteiras.
- No NTFS, o volume é marcado para verificação: no primeiro boot o Windows roda o
  chkdsk uma vez. É normal, deixe terminar.
- NTFS com clusters defeituosos registrados não é reduzido (rode chkdsk e refaça o backup).

## Interface gráfica — `hdclone-gui.exe`

Dê dois cliques no `hdclone-gui.exe` (ele pede permissão de Administrador sozinho).

1. Escolha **Backup**, **Restaurar** ou **Verificar imagem**.
2. Selecione o disco na lista (mostra tamanho, modelo, letras das unidades e qual é o
   disco do Windows em uso).
3. Escolha o arquivo de imagem em **Procurar...**.
4. Clique em **Iniciar**. Barra de progresso, velocidade, tempo restante e um
   registro detalhado aparecem na janela; dá para **Cancelar** a qualquer momento.

Proteções: pede confirmação mostrando modelo/tamanho/unidades antes de apagar um
disco, recusa restaurar sobre o disco do Windows em uso ou em disco menor que o
original, e avisa ao copiar o disco do sistema ligado.

## Linha de comando — `hdclone.exe` (Prompt de Comando como Administrador)

```
hdclone list                          lista os discos (número, tamanho, modelo, letras)
hdclone backup 1 E:\backup\pc.hdc     disco 1 -> imagem
hdclone verify E:\backup\pc.hdc       confere a imagem (recomendado antes de restaurar)
hdclone restore E:\backup\pc.hdc 2    imagem -> disco 2 (APAGA o disco 2)
hdclone clone 1 2 --verify             disco 1 -> disco 2 direto (APAGA o disco 2)
hdclone hwfix 2                        prepara o Windows do disco 2 para outro PC
hdclone restore E:\backup\pc.hdc 1 --part 2   só a partição 2 da imagem
hdclone merge E:\backup\pc-3.hdc E:\backup\pc-completa.hdc   junta incrementais
hdclone schedule sistema E:\backup\pc --at 22:00            backup automático
hdclone nobackup 0                     mede a lista "não fazer backup" do Windows (só leitura)
hdclone info E:\backup\pc.hdc
```

Dar dois cliques no `hdclone.exe` abre um **menu interativo**.

Opções: `-c N` (compressão zstd 1–19, padrão 3), `--compat` (formato antigo zlib), `-s MB` (tamanho das partes, `-s 0` = arquivo
único), `--raw` (copia tudo, inclusive espaço livre), `-y` (sem confirmação),
`--zero-free` (zera o espaço livre no destino), `--no-vss`, `--keep-sys`, `--verify`, `--hwfix`, `--resume`, `--skip-restore-points`, `--rescue-all`, `--force`, `--base IMG` (incremental), `--part N`, `--no-expand`, `--align`/`--no-align`.

## Importante

- **Restaurar** o disco do Windows em uso não é possível (ninguém consegue
  sobrescrever o sistema que está rodando). Para isso, inicie por um pendrive
  WinPE / Hiren's BootCD PE e rode o hdclone dele, ou ligue o HD em outro PC.
- Depois de restaurar em disco maior, use o Gerenciamento de Disco
  ("Estender volume") ou `diskpart` para usar o espaço extra.
- Windows XP clonado para hardware **diferente** pode dar tela azul
  (0x7B, driver de controladora SATA/IDE) — isso é do XP, não da imagem.

## Código e testes

- O código fica em `src/`, dividido por assunto (base, imagem, VSS, leitores de sistema
  de arquivos, backup, restauração, clone, recuperar arquivos, preparar hardware). O
  `hdclone.c` inclui os arquivos em ordem, numa única unidade de compilação.
- `make test` roda a bateria de testes em `tests/`: backup e restauração, disco menor,
  recuperar arquivos, preparar hardware, clone, setores defeituosos, retomada, ext4/exFAT
  e o caminho da interface. Alguns testes precisam de root (FUSE e loop): `sudo make test`.
- `.github/workflows/build.yml`: no GitHub, compila os quatro `.exe`, confere que nenhuma
  função exclusiva do Vista+ entrou na versão do XP, roda os testes e disponibiliza os
  executáveis para download.

## Compilar

Em Linux (Debian/Ubuntu): `apt install gcc-mingw-w64-i686 gcc-mingw-w64-x86-64 libz-mingw-w64-dev`,
depois `make` → os quatro `.exe`. O zstd vem embutido em `zstd/` (licença BSD,
gerado como arquivo único e compilado **sem** `ZSTD_MULTITHREAD`, que exigiria Windows Vista+). `make linux` gera uma versão Linux (usada nos testes).
