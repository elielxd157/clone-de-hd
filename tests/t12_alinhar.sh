#!/bin/bash
# realinhamento em 1 MB de um disco do XP (particoes no setor 63) e dicas de SSD
. "$(dirname "$0")/lib.sh"; echo "== alinhar particoes (SSD)"
has hivexsh || { skip "hivex ausente"; finish; exit; }
SIG=78563412; P2=307263   # assinatura do disco; inicio da logica (setores)
hexoff(){ python3 -c "import struct,sys; print(','.join('%02x'%b for b in struct.pack('<IQ',0x12345678,int(sys.argv[1])*512)))" $1; }
mkhive(){ python3 "$ROOT/tests/hive.py" minimal $1
  { echo "add Select"; echo "cd Select"; printf 'setval 1\nCurrent\ndword:00000001\n'; echo "cd \\"; echo "add ControlSet001"; echo "cd ControlSet001"
    echo "add Services"; echo "cd Services"; echo "add atapi"; echo "cd \\"; echo "add MountedDevices"; echo "cd MountedDevices"
    printf 'setval 3\n\\DosDevices\\C:\nhex:3:%s\n\\DosDevices\\D:\nhex:3:%s\n\\DosDevices\\E:\nhex:3:%s\n' "$(hexoff 63)" "$(hexoff $P2)" "$(hexoff 999999)"
    echo commit; } | hivexsh -w $1 >/dev/null 2>&1; }
mkxp(){ # $1 disco  $2 = bcd para simular Vista+
  mkhive sys.hiv
  head -c $((307137*512)) /dev/zero > p1.img; mkfs.vfat -F 32 -s 1 -h 63 p1.img >/dev/null
  mmd -i p1.img ::/WINDOWS ::/WINDOWS/system32 ::/WINDOWS/system32/config; mcopy -i p1.img sys.hiv ::/WINDOWS/system32/config/system
  seq 1 300000 > c.txt; mcopy -i p1.img c.txt ::/c.txt
  [ "${2:-}" = bcd ] && { mmd -i p1.img ::/Boot; echo x > bcd; mcopy -i p1.img bcd ::/Boot/BCD; }
  head -c $((307137*512)) /dev/urandom > p2.img; mkntfs -q -F -f -p $P2 p2.img >/dev/null 2>&1
  head -c 20M /dev/urandom > d.bin; ntfscp -q -f p2.img d.bin d.bin
  python3 - "$1" <<'PY'
import struct, sys
d = open(sys.argv[1], 'wb'); d.truncate(614400 * 512)
def ent(t, s, n): return bytes([0, 0xFE, 0xFF, 0xFF, t, 0xFE, 0xFF, 0xFF]) + struct.pack('<II', s, n)
mbr = bytearray(512); mbr[0x1B8:0x1BC] = struct.pack('<I', 0x12345678)
mbr[446:462] = ent(0x0C, 63, 307137); mbr[462:478] = ent(0x0F, 307200, 307200); mbr[510:512] = b'\x55\xAA'
ebr = bytearray(512); ebr[446:462] = ent(0x07, 63, 307137); ebr[510:512] = b'\x55\xAA'
d.seek(0); d.write(mbr); d.seek(307200 * 512); d.write(ebr)
PY
  dd if=p1.img of=$1 bs=512 seek=63 conv=notrunc status=none; dd if=p2.img of=$1 bs=512 seek=$P2 conv=notrunc status=none; }
sect(){ python3 -c "import struct,sys; f=open(sys.argv[1],'rb'); f.seek(int(sys.argv[2])); print(struct.unpack('<I',f.read(4))[0])" "$@"; }
parts(){ sfdisk -d "$1" 2>/dev/null | grep -o 'start= *[0-9]*' | tr -d ' ' | cut -d= -f2 | tr '\n' ' '; }
ext(){ dd if="$1" of="$2" bs=512 skip=$3 count=$4 status=none; }
mounted(){ ext "$1" rp1.img 2048 $(( 307200 - 2048 )); mcopy -o -i rp1.img ::/WINDOWS/system32/config/system got.hiv; printf 'cd MountedDevices\nlsval\n' | hivexsh got.hiv; }
export -f sect ext parts hexoff
mkxp d.img
check "disco de teste no estilo XP (setor 63)" bash -c "[ \"$(parts d.img)\" = '63 307200 307263 ' ]"
$HD backup d.img x.hdc -s 0 >/dev/null 2>&1
rm -f r.img; $HD restore x.hdc r.img -y --align > o.txt 2>&1; sed -n '/Particoes que/,/^$/p;/Realinhando/,/realinhada/p' o.txt | sed 's/^/        /'
check "restore --align: particoes em 1 MB (2048 e 309248)" bash -c "[ \"$(parts r.img)\" = '2048 307200 309248 ' ]"
check "setores ocultos no boot da FAT32 e do NTFS" bash -c "[ \$(sect r.img $((2048*512+28))) = 2048 ] && [ \$(sect r.img $((309248*512+28))) = 309248 ]"
check "C: (FAT32) com arquivos intactos" bash -c "ext r.img rp1.img 2048 $((307200-2048)); fsck.vfat -n rp1.img >/dev/null 2>&1; mcopy -o -i rp1.img ::/c.txt got.txt && cmp got.txt c.txt"
check "D: (NTFS logica) com arquivos intactos" bash -c "ext r.img rp2.img 309248 $((614400-309248)); ntfsfix -d rp2.img >/dev/null 2>&1; ntfscat rp2.img d.bin | cmp - d.bin"
mounted r.img > mv.txt 2>/dev/null
check "registro: C: e D: com a nova posicao" bash -c "grep -q 'C:\"=hex(3):78,56,34,12,00,00,10,00,00,00,00,00' mv.txt && grep -q 'D:\"=hex(3):$(hexoff 309248)' mv.txt"
check "registro: entrada de outro disco nao foi alterada" grep -q "E:\"=hex(3):$(hexoff 999999)" mv.txt
check "sem --align (destino nao e SSD): nada muda" bash -c "rm -f r2.img; $HD restore x.hdc r2.img -y >/dev/null 2>&1; [ \"\$(parts r2.img)\" = '63 307200 307263 ' ]"
HDCLONE_TEST_SSD=1 $HD restore x.hdc r3.img -y > o3.txt 2>&1
check "destino SSD: alinha automaticamente" bash -c "[ \"$(parts r3.img 2>/dev/null)\" = '2048 307200 309248 ' ] || [ \"\$(sfdisk -d r3.img 2>/dev/null | grep -o 'start= *[0-9]*' | tr -d ' ' | cut -d= -f2 | tr '\n' ' ')\" = '2048 307200 309248 ' ]"
check "SSD: dica do XP (TRIM)" grep -q "XP: funciona" o3.txt
check "SSD NVMe + XP: aviso de que nao vai iniciar" bash -c "rm -f r4.img; HDCLONE_TEST_SSD=nvme $HD restore x.hdc r4.img -y --no-align 2>&1 | grep -q 'nao tem driver para SSD NVMe'"
check "--no-align no SSD: avisa que ficou desalinhada" bash -c "rm -f r4.img; HDCLONE_TEST_SSD=1 $HD restore x.hdc r4.img -y --no-align 2>&1 | grep -q 'nao esta alinhada'"
rm -f c.img; $HD clone d.img c.img -y --align --verify > oc.txt 2>&1
check "clone --align --verify" bash -c "grep -q 'conferido' oc.txt && [ \"\$(sfdisk -d c.img 2>/dev/null | grep -o 'start= *[0-9]*' | tr -d ' ' | cut -d= -f2 | tr '\n' ' ')\" = '2048 307200 309248 ' ]"
check "clone: arquivos intactos" bash -c "ext c.img rp2.img 309248 $((614400-309248)); ntfsfix -d rp2.img >/dev/null 2>&1; ntfscat rp2.img d.bin | cmp - d.bin && ext c.img rp1.img 2048 $((307200-2048)) && mcopy -o -i rp1.img ::/c.txt got.txt && cmp got.txt c.txt"
head -c $((290*1048576)) /dev/zero > m.img; $HD restore x.hdc m.img -y --align > om.txt 2>&1
check "disco menor + alinhar: logica reduzida e alinhada" bash -c "grep -q 'sera reduzida' om.txt && [ \"\$(sfdisk -d m.img 2>/dev/null | grep -o 'start= *[0-9]*' | tr -d ' ' | cut -d= -f2 | tr '\n' ' ')\" = '2048 307200 309248 ' ]"
check "disco menor + alinhar: arquivos intactos" bash -c "ext m.img rp2.img 309248 $((290*2048-309248)); ntfsfix -d rp2.img >/dev/null 2>&1; ntfscat rp2.img d.bin | cmp - d.bin"
head -c 400M /dev/zero > g4.img; $HD restore x.hdc g4.img -y --align > og4.txt 2>&1
check "disco maior + alinhar: logica realinhada e aumentada ate o fim" bash -c "grep -q 'aumentada' og4.txt && [ \"\$(sfdisk -d g4.img 2>/dev/null | grep -o 'size= *[0-9]*' | tr -d ' ' | cut -d= -f2 | tr '\n' ' ')\" = '305152 512000 509952 ' ]"
check "disco maior + alinhar: NTFS da logica integro, arquivos intactos" bash -c "ext g4.img rp2.img 309248 509952; ntfsfix -d rp2.img >/dev/null 2>&1 && ntfscat rp2.img d.bin | cmp - d.bin"
mkxp v.img bcd; $HD backup v.img v.hdc -s 0 >/dev/null 2>&1
check "Vista+ (BCD no disco): nao realinha" bash -c "rm -f rv.img; $HD restore v.hdc rv.img -y --align 2>&1 | grep -q 'Nao serao realinhadas' && [ \"\$(sfdisk -d rv.img 2>/dev/null | grep -o 'start= *[0-9]*' | tr -d ' ' | cut -d= -f2 | tr '\n' ' ')\" = '63 307200 307263 ' ]"
finish
