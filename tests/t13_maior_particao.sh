#!/bin/bash
# disco maior (aumentar a ultima particao), restaurar uma particao so, juntar incrementais
. "$(dirname "$0")/lib.sh"; echo "== disco maior, uma particao, juntar"
volsize(){ ntfsinfo -m "$1" 2>/dev/null | awk '/Volume Size in Clusters/ {c=$NF} /Cluster Size/ {s=$NF} END {print c*s}'; }
starts(){ sfdisk -d "$1" 2>/dev/null | grep -o 'start= *[0-9]*' | tr -d ' ' | cut -d= -f2 | tr '\n' ' '; }
sizes(){ sfdisk -d "$1" 2>/dev/null | grep -o 'size= *[0-9]*' | tr -d ' ' | cut -d= -f2 | tr '\n' ' '; }
export -f volsize starts sizes part_out
mk_ntfs_disk d.img 200
$HD backup d.img a.hdc -s 0 >/dev/null 2>&1
# --- disco maior (MBR): o $Bitmap precisa mudar de lugar
head -c 400M /dev/zero > big.img; $HD restore a.hdc big.img -y > o.txt 2>&1; part_out big.img bp.img; cp bp.img bp0.img
check "MBR: particao aumentada ate o fim do disco" bash -c "grep -q 'aumentada' o.txt && [ \"\$(sizes big.img)\" = '817152 ' ]"
check "MBR: NTFS integro (ntfsfix) e do tamanho novo" bash -c "ntfsfix -d bp.img >/dev/null 2>&1 && [ \$(volsize bp.img) -gt 410000000 ]"
check "MBR: arquivos intactos" bash -c "ntfscat bp.img texto.txt | cmp - texto.txt && ntfscat bp.img dados.bin | cmp - dados.bin"
head -c 280M /dev/urandom > grande.bin
check "MBR: espaco novo utilizavel (grava 280 MB, maior que o disco original)" bash -c "ntfscp -f bp.img grande.bin grande.bin >/dev/null 2>&1 && ntfscat bp.img grande.bin | cmp - grande.bin"
check "MBR: ntfsresize confere o volume" bash -c "ntfsresize -i -f bp0.img 2>&1 | grep -q 'You might resize\|Current volume size'"
# pequeno aumento: $Bitmap aumenta no lugar
head -c 220M /dev/zero > b2.img; $HD restore a.hdc b2.img -y >/dev/null 2>&1; part_out b2.img b2p.img
check "aumento pequeno (mapa de clusters no lugar)" bash -c "ntfsfix -d b2p.img >/dev/null 2>&1 && [ \$(volsize b2p.img) -gt 225000000 ] && ntfscat b2p.img dados.bin | cmp - dados.bin"
check "--no-expand: fica do tamanho original" bash -c "head -c 400M /dev/zero > b3.img; $HD restore a.hdc b3.img -y --no-expand >/dev/null 2>&1; [ \"\$(sizes b3.img)\" = '409600 ' ]"
rm -f c.img; head -c 400M /dev/zero > c.img
check "clone para disco maior com verificacao" bash -c "$HD clone d.img c.img -y --verify 2>&1 | grep -q 'conferido' && part_out c.img cp.img && ntfsfix -d cp.img >/dev/null 2>&1 && [ \$(volsize cp.img) -gt 410000000 ] && ntfscat cp.img dados.bin | cmp - dados.bin"
# --- GPT com particao de recuperacao no fim (Windows 10/11)
head -c 300M /dev/zero > g.img
sgdisk -o -n 1:2048:+200M -t 1:0700 -n 2:0:+40M -t 2:2700 g.img >/dev/null 2>&1
s1=$(sgdisk -i 1 g.img | awk '/First sector/ {print $3}'); s2=$(sgdisk -i 2 g.img | awk '/First sector/ {print $3}')
head -c 200M /dev/zero > gp1.img; mkntfs -q -F -f gp1.img >/dev/null 2>&1; ntfscp -q -f gp1.img dados.bin dados.bin
head -c 40M /dev/zero > gp2.img; mkntfs -q -F -f gp2.img >/dev/null 2>&1; seq 1 9999 > winre.txt; ntfscp -q -f gp2.img winre.txt winre.txt
dd if=gp1.img of=g.img bs=512 seek=$s1 conv=notrunc status=none; dd if=gp2.img of=g.img bs=512 seek=$s2 conv=notrunc status=none
$HD backup g.img g.hdc -s 0 >/dev/null 2>&1
head -c 600M /dev/zero > gb.img; $HD restore g.hdc gb.img -y > og.txt 2>&1
n1=$(sgdisk -i 1 gb.img | awk '/Last sector/ {print $3}'); f2=$(sgdisk -i 2 gb.img | awk '/First sector/ {print $3}'); l2=$(sgdisk -i 2 gb.img | awk '/Last sector/ {print $3}')
check "GPT: recuperacao movida para o fim do disco" bash -c "grep -q 'recuperacao movida' og.txt && [ $l2 -gt $(( 600*2048 - 2048 - 40 )) ]"
check "GPT: C: aumentado ate a recuperacao" bash -c "[ $n1 -eq $(( f2 - 1 )) ] && sgdisk -v gb.img 2>&1 | grep -q 'No problems found'"
dd if=gb.img of=x1.img bs=512 skip=2048 count=$(( n1 - 2048 + 1 )) status=none; dd if=gb.img of=x2.img bs=512 skip=$f2 count=$(( l2 - f2 + 1 )) status=none
check "GPT: C: integro e maior, arquivos intactos" bash -c "ntfsfix -d x1.img >/dev/null 2>&1 && [ \$(volsize x1.img) -gt 500000000 ] && ntfscat x1.img dados.bin | cmp - dados.bin"
check "GPT: recuperacao intacta no lugar novo" bash -c "ntfscat x2.img winre.txt | cmp - winre.txt"
# --- restaurar uma particao so
mk2(){ head -c 300M /dev/zero > $1; printf 'label: dos\nstart=2048, size=204800, type=7\nstart=206848, size=204800, type=7\n' | sfdisk -q $1 2>/dev/null
  head -c 100M /dev/zero > q.img; mkntfs -q -F -f q.img >/dev/null 2>&1; ntfscp -q -f q.img texto.txt texto.txt; dd if=q.img of=$1 bs=512 seek=2048 conv=notrunc status=none
  cp q.img q2.img; ntfscp -q -f q2.img dados.bin dados.bin; dd if=q2.img of=$1 bs=512 seek=206848 conv=notrunc status=none; }
mk2 two.img; $HD backup two.img two.hdc -s 0 >/dev/null 2>&1
check "info lista as particoes" bash -c "$HD info two.hdc | grep -q '2  NTFS'"
cp two.img alvo.img; head -c 100M /dev/zero > z.img; mkntfs -q -F -f z.img >/dev/null 2>&1; echo NOVO > novo.txt; ntfscp -q -f z.img novo.txt novo.txt
dd if=z.img of=alvo.img bs=512 seek=2048 conv=notrunc status=none; dd if=z.img of=alvo.img bs=512 seek=206848 conv=notrunc status=none
$HD restore two.hdc alvo.img -y --part 2 > op.txt 2>&1
dd if=alvo.img of=a1.img bs=512 skip=2048 count=204800 status=none; dd if=alvo.img of=a2.img bs=512 skip=206848 count=204800 status=none
check "--part 2: particao 2 voltou ao estado da imagem" bash -c "ntfscat a2.img dados.bin | cmp - dados.bin && ! ntfscat a2.img novo.txt >/dev/null 2>&1"
check "--part 2: particao 1 nao foi tocada" bash -c "ntfscat a1.img novo.txt | cmp - novo.txt"
check "--part 3: erro claro" bash -c "$HD restore two.hdc alvo.img -y --part 3 2>&1 | grep -q 'tem 2 particao'"
check "--part em disco com outra divisao: erro claro" bash -c "$HD restore two.hdc big.img -y --part 2 2>&1 | grep -q 'mesma posicao'"
# --- juntar incrementais
cp d.img e.img; part_out e.img ep.img; seq 1 70000 > mais.txt; ntfscp -q -f ep.img mais.txt mais.txt; dd if=ep.img of=e.img bs=512 seek=2048 conv=notrunc status=none
$HD backup e.img i1.hdc --base a.hdc -s 0 >/dev/null 2>&1
cp e.img e2.img; part_out e2.img ep.img; seq 5 80000 > mais2.txt; ntfscp -q -f ep.img mais2.txt mais2.txt; dd if=ep.img of=e2.img bs=512 seek=2048 conv=notrunc status=none
$HD backup e2.img i2.hdc --base i1.hdc -s 0 >/dev/null 2>&1
$HD merge i2.hdc junto.hdc -s 2 > om.txt 2>&1
check "juntar: imagem completa criada" bash -c "grep -q 'Imagem completa criada' om.txt && ! $HD info junto.hdc | grep -q Incremental"
check "juntar: restaura igual ao ultimo estado" bash -c "rm -f rj.img; $HD restore junto.hdc rj.img -y >/dev/null 2>&1; rm -f ri.img; $HD restore i2.hdc ri.img -y >/dev/null 2>&1; cmp rj.img ri.img"
check "juntar: serve de base para novo incremental" bash -c "$HD backup e2.img i3.hdc --base junto.hdc -s 0 2>&1 | grep -q '0.0 B alterados'"
check "juntar: destino nao pode ser da cadeia" bash -c "$HD merge i2.hdc i1.hdc 2>&1 | grep -q 'uma das imagens da cadeia'"
check "juntar --delete-old: confere e apaga a cadeia" bash -c "$HD merge i2.hdc j2.hdc -s 0 --delete-old >/dev/null 2>&1 && ! test -f a.hdc && ! test -f i1.hdc && ! test -f i2.hdc && $HD verify j2.hdc 2>&1 | grep -q 'Imagem OK'"
check "juntar imagem completa: recusado" bash -c "$HD merge junto.hdc x.hdc 2>&1 | grep -q 'ja e uma imagem completa'"
finish
