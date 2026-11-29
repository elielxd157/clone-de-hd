#!/bin/bash
# backup automatico (completo/incremental/limpeza) e agendamento (comandos do schtasks)
. "$(dirname "$0")/lib.sh"; echo "== backup automatico e agendamento"
head -c 64M /dev/urandom > d.img; mkdir bk
$HD auto d.img bk/pc --keep 2 > o1.txt 2>&1
check "1a execucao: backup completo" grep -q "Backup automatico: COMPLETO" o1.txt
printf 'X%.0s' {1..3000} | dd of=d.img bs=1 seek=1000000 conv=notrunc status=none
$HD auto d.img bk/pc --keep 2 > o2.txt 2>&1
check "2a execucao: incremental a partir da anterior" bash -c "grep -q 'Backup automatico: INCREMENTAL' o2.txt && grep -q '1.0 MB alterados' o2.txt"
check "nome repetido no mesmo minuto ganha sufixo" bash -c "ls bk | grep -q -- '-2.hdc\$'"
inc=$(ls bk/pc-*-2.hdc)
check "restaurar o ultimo incremental = disco atual" bash -c "rm -f r.img; $HD restore $inc r.img -y >/dev/null 2>&1 && cmp r.img d.img"
check "historico em hdclone-auto.log" bash -c "grep -q 'OK completo' bk/hdclone-auto.log && grep -q 'OK incremental' bk/hdclone-auto.log"
head -c 3000000 $(ls -S bk/pc-*.hdc | head -1) > bk/pc-2020-01-01_0000.hdc
$HD auto d.img bk/pc --keep 1 --full-every 0 > o3.txt 2>&1
check "backup interrompido e apagado" bash -c "grep -q 'backup incompleto' o3.txt && ! test -f bk/pc-2020-01-01_0000.hdc"
check "--full-every 0: completo" grep -q "Backup automatico: COMPLETO" o3.txt
check "--keep 1: serie antiga (completo + incremental) apagada" bash -c "[ \$(ls bk/*.hdc | wc -l) = 1 ] && grep -q 'serie antiga' bk/hdclone-auto.log"
check "imagem que sobrou e integra" bash -c "$HD verify bk/pc-*.hdc 2>&1 | grep -q 'Imagem OK'"
$HD schedule sistema 'E:\backup\pc' --at 22:00 --keep 3 --full-every 15 --verify > s1.txt 2>&1
check "agendar: comando do Windows 7+ (todo dia, SYSTEM, privilegios)" grep -q 'schtasks /create /tn "hdclone backup pc" /tr ".*hdclone-agenda-pc.cmd\\"" /sc daily /st 22:00 /ru SYSTEM /rl HIGHEST /f' s1.txt
check "agendar: .cmd com o backup automatico" bash -c "grep -q 'auto sistema \"E:.backup.pc\" --full-every 15 --keep 3 --verify' 'E:\\backup\\hdclone-agenda-pc.cmd' 2>/dev/null || grep -rq 'auto sistema' ./*agenda-pc.cmd"
HDCLONE_TEST_XP=1 $HD schedule 0 'E:\backup\pc' --at 7:30 --weekly sab > s2.txt 2>&1
check "agendar no XP: semanal, hora com segundos, sem /rl" bash -c "grep -q '/sc weekly /d SAT /st 07:30:00 /ru SYSTEM\$' s2.txt"
check "agendar: hora invalida recusada" bash -c "$HD schedule 0 'E:\\b\\pc' --at 25:00 2>&1 | grep -q 'informe o horario'"
check "remover agendamento" bash -c "$HD schedule 0 'E:\\backup\\pc' --remove 2>&1 | grep -q 'schtasks /delete /tn \"hdclone backup pc\" /f'"
finish
