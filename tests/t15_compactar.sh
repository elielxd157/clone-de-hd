#!/bin/bash
# disco menor com particoes depois do C: (recuperacao + D:): reduz o C: e traz as seguintes para tras
. "$(dirname "$0")/lib.sh"; echo "== disco menor com particoes depois do C:"
has sgdisk || { skip "sgdisk ausente"; finish; exit; }
gi(){ sgdisk -i $2 "$1" | awk -v k="$3" '$0 ~ k {print $3}'; }
cut_(){ dd if="$1" of="$2" bs=512 skip=$3 count=$4 status=none; }
export -f gi cut_
head -c 30M /dev/urandom > dados.bin; seq 1 99999 > texto.txt; seq 1 9999 > winre.txt
mkfs_ntfs(){ head -c $2 /dev/zero > $1; mkntfs -q -F -f $1 >/dev/null 2>&1; }
# ---- GPT (Windows 10/11): C: 200 MB, recuperacao 20 MB, D: 60 MB
head -c 300M /dev/zero > g.img
sgdisk -o -n 1:2048:+200M -t 1:0700 -n 2:0:+20M -t 2:2700 -n 3:0:+60M -t 3:0700 g.img >/dev/null 2>&1
mkfs_ntfs c.p 200M; ntfscp -q -f c.p texto.txt texto.txt
mkfs_ntfs r.p 20M; ntfscp -q -f r.p winre.txt winre.txt
mkfs_ntfs d.p 60M; ntfscp -q -f d.p dados.bin dados.bin
for k in 1 2 3; do f=$(gi g.img $k 'First sector'); p=(x c.p r.p d.p); dd if=${p[$k]} of=g.img bs=512 seek=$f conv=notrunc status=none; done
$HD backup g.img g.hdc -s 0 >/dev/null 2>&1
head -c 250M /dev/zero > s.img; $HD restore g.hdc s.img -y > o.txt 2>&1
check "GPT: plano (C: reduzido, 2 particoes trazidas para tras)" bash -c "grep -q 'sera reduzida' o.txt && [ \$(grep -c 'vai para' o.txt) = 2 ]"
check "GPT: tabela valida e tudo dentro do disco menor" bash -c "sgdisk -v s.img 2>&1 | grep -q 'No problems found'"
l1=$(gi s.img 1 'Last sector'); f2=$(gi s.img 2 'First sector'); l2=$(gi s.img 2 'Last sector'); f3=$(gi s.img 3 'First sector'); l3=$(gi s.img 3 'Last sector')
check "GPT: recuperacao e D: logo depois do C:, em 1 MB" bash -c "[ $f2 -gt $l1 ] && [ $f3 -gt $l2 ] && [ \$(( $f2 % 2048 )) = 0 ] && [ \$(( $f3 % 2048 )) = 0 ]"
cut_ s.img x1 2048 $(( l1 - 2048 + 1 )); cut_ s.img x2 $f2 $(( l2 - f2 + 1 )); cut_ s.img x3 $f3 $(( l3 - f3 + 1 ))
check "GPT: C: reduzido integro" bash -c "ntfsfix -d x1 >/dev/null 2>&1 && ntfscat x1 texto.txt | cmp - texto.txt"
check "GPT: recuperacao intacta" bash -c "ntfscat x2 winre.txt | cmp - winre.txt"
check "GPT: D: intacto" bash -c "ntfscat x3 dados.bin | cmp - dados.bin"
head -c 250M /dev/zero > sc.img
check "GPT: clone para disco menor com verificacao" bash -c "$HD clone g.img sc.img -y --verify 2>&1 | grep -q 'conferido' && cut_ sc.img y3 \$(gi sc.img 3 'First sector') 122880 && ntfscat y3 dados.bin | cmp - dados.bin"
head -c 120M /dev/zero > t.img
check "nao cabe nem assim: erro claro, destino intacto" bash -c "$HD restore g.hdc t.img -y 2>&1 | grep -q 'nao cabe' && ! grep -q . <(tr -d '\\\\0' < t.img | head -c 1)"
# ---- MBR (Windows 7/10 em BIOS): C: FAT32 com o registro, recuperacao (0x27), D: NTFS
python3 "$ROOT/tests/hive.py" minimal sys.hiv
hexoff(){ python3 -c "import struct,sys; print(','.join('%02x'%b for b in struct.pack('<IQ',0x12345678,int(sys.argv[1])*512)))" $1; }
D0=$(( 2048 + 409600 + 40960 ))
{ echo "add MountedDevices"; echo "cd MountedDevices"; printf 'setval 2\n\\DosDevices\\C:\nhex:3:%s\n\\DosDevices\\D:\nhex:3:%s\n' "$(hexoff 2048)" "$(hexoff $D0)"; echo commit; } | hivexsh -w sys.hiv >/dev/null 2>&1
head -c 200M /dev/zero > cf.p; mkfs.vfat -F 32 -s 1 -h 2048 cf.p >/dev/null; mmd -i cf.p ::/Windows ::/Windows/System32 ::/Windows/System32/config
mcopy -i cf.p sys.hiv ::/Windows/System32/config/SYSTEM; mcopy -i cf.p texto.txt ::/texto.txt
python3 - <<'PY'
import struct
d = open('m.img', 'wb'); d.truncate(300 * 1048576)
def ent(t, s, n): return bytes([0, 0xFE, 0xFF, 0xFF, t, 0xFE, 0xFF, 0xFF]) + struct.pack('<II', s, n)
mbr = bytearray(512); mbr[0x1B8:0x1BC] = struct.pack('<I', 0x12345678)
mbr[446:462] = ent(0x0C, 2048, 409600); mbr[462:478] = ent(0x27, 2048 + 409600, 40960); mbr[478:494] = ent(0x07, 2048 + 409600 + 40960, 122880)
mbr[510:512] = b'\x55\xAA'; d.seek(0); d.write(mbr)
PY
dd if=cf.p of=m.img bs=512 seek=2048 conv=notrunc status=none; dd if=r.p of=m.img bs=512 seek=$(( 2048 + 409600 )) conv=notrunc status=none; dd if=d.p of=m.img bs=512 seek=$D0 conv=notrunc status=none
$HD backup m.img m.hdc -s 0 >/dev/null 2>&1
head -c 250M /dev/zero > ms.img; $HD restore m.hdc ms.img -y > om.txt 2>&1
st=($(sfdisk -d ms.img 2>/dev/null | grep -o 'start= *[0-9]*' | tr -d ' ' | cut -d= -f2)); sz=($(sfdisk -d ms.img 2>/dev/null | grep -o 'size= *[0-9]*' | tr -d ' ' | cut -d= -f2))
check "MBR: recuperacao e D: trazidas para tras, dentro do disco" bash -c "[ ${st[1]} -lt $(( 250*2048 )) ] && [ $(( ${st[2]} + ${sz[2]} )) -le $(( 250*2048 )) ] && [ ${st[1]} -ge $(( 2048 + ${sz[0]} )) ]"
cut_ ms.img mc 2048 ${sz[0]}; cut_ ms.img md ${st[2]} ${sz[2]}; cut_ ms.img mr ${st[1]} ${sz[1]}
check "MBR: C: (FAT32) reduzido e integro" bash -c "fsck.vfat -n mc >/dev/null 2>&1; mcopy -o -i mc ::/texto.txt got.txt && cmp got.txt texto.txt"
check "MBR: D: e recuperacao intactos" bash -c "ntfscat md dados.bin | cmp - dados.bin && ntfscat mr winre.txt | cmp - winre.txt"
mcopy -o -i mc ::/Windows/System32/config/SYSTEM got.hiv; printf 'cd MountedDevices\nlsval\n' | hivexsh got.hiv > mv.txt 2>&1
check "MBR: letra D: atualizada no registro (MountedDevices)" grep -q "D:\"=hex(3):$(hexoff ${st[2]})" mv.txt
check "MBR: letra C: mantida" grep -q "C:\"=hex(3):$(hexoff 2048)" mv.txt
finish
