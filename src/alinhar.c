/* hdclone - realinhamento das particoes em 1 MB e dicas para SSD */

static int g_aligned; /* ultima restauracao/clone realinhou particoes */

/* ---- tipo do disco de destino ---- */

/* 1 = SSD, 0 = HD ou desconhecido (XP nao informa). *nvme = 1 se for NVMe */
static int disk_kind(Dev *d, int *nvme)
{
    *nvme = 0;
#ifdef _WIN32
    if (!d->is_device) return 0;
    {
        DWORD q[3], br = 0;
        u8 out[1024];
        int ssd = 0;
        memset(q, 0, sizeof(q));
        q[0] = 0; /* StorageDeviceProperty: tipo de barramento */
        if (DeviceIoControl(d->h, IOCTL_STORAGE_QUERY_PROPERTY, q, sizeof(q), out, sizeof(out), &br, NULL) && br >= 32 &&
            le32(out + 28) == 17) /* BusTypeNvme */
            *nvme = ssd = 1;
        q[0] = 7; /* StorageDeviceSeekPenaltyProperty (Windows 7+) */
        if (DeviceIoControl(d->h, IOCTL_STORAGE_QUERY_PROPERTY, q, sizeof(q), out, sizeof(out), &br, NULL) && br >= 9 &&
            out[8] == 0)
            ssd = 1;
        return ssd;
    }
#else
    {
        const char *t = getenv("HDCLONE_TEST_SSD"), *b;
        char p[700];
        FILE *f;
        int c;
        if (t) { *nvme = !strcmp(t, "nvme"); return *t != '0'; }
        if (!d->is_device) return 0;
        b = strrchr(d->name, '/');
        b = b ? b + 1 : d->name;
        snprintf(p, sizeof(p), "/sys/block/%s/queue/rotational", b);
        if (!(f = fopen(p, "r"))) return 0;
        c = fgetc(f);
        fclose(f);
        *nvme = !strncmp(b, "nvme", 4);
        return c == '0';
    }
#endif
}

/* ---- registro SYSTEM de uma particao (leitura e gravacao no lugar) ---- */

typedef struct {
    Hive h;
    FMap m;
    Dev *d;
} SysHive;

static int sys_hive_open(Fs *fs, Dev *d, SysHive *s)
{
    static const char *cands[] = {"Windows/System32/config/SYSTEM", "WINNT/system32/config/system", NULL};
    DirEnt e;
    const char *why = NULL;
    int c;
    memset(s, 0, sizeof(*s));
    s->d = d;
    for (c = 0; cands[c]; c++)
        if (fs_lookup(fs, cands[c], &e) == 0 && !e.is_dir) break;
    if (!cands[c]) return -1;
    if (fs_fmap(fs, &e, &s->m, &why) != 0 || s->m.resident || s->m.init_size < s->m.size ||
        s->m.size > 512u * 1024 * 1024 || s->m.size < 0x2000)
        goto fail;
    s->h.len = s->m.size;
    s->h.b = malloc((size_t)s->h.len + 8);
    if (!s->h.b || fm_read(d, &s->m, 0, s->h.len, s->h.b) != 0 || memcmp(s->h.b, "regf", 4) != 0) goto fail;
    return 0;
fail:
    free(s->h.b);
    fm_free(&s->m);
    memset(s, 0, sizeof(*s));
    return -1;
}

static void sys_hive_close(SysHive *s)
{
    free(s->h.b);
    fm_free(&s->m);
    memset(s, 0, sizeof(*s));
}

/* grava n bytes na posicao "off" do arquivo do registro (tem que ser um trecho continuo no disco) */
static int sys_hive_put(SysHive *s, u64 off, const u8 *v, u32 n)
{
    u64 da, db;
    u8 back[16];
    if (n > sizeof(back) || fm_locate(&s->m, off, &da) != 0 || fm_locate(&s->m, off + n - 1, &db) != 0 ||
        db != da + n - 1 || dev_write_any(s->d, da, n, v) != 0 || dev_read_any(s->d, da, n, back) != 0 ||
        memcmp(back, v, n) != 0)
        return -1;
    memcpy(s->h.b + off, v, n);
    return 0;
}

/* 3 = Windows 8/10/11, 2 = Vista/7, 1 = XP/2000/2003; *nvme_drv = tem o driver NVMe */
static int hive_os(Hive *h, int *nvme_drv)
{
    u32 root = le32(h->b + 0x24), cs = hv_current_set(h, root), svc = cs ? hv_sub(h, cs, "Services") : 0;
    *nvme_drv = svc && hv_sub(h, svc, "stornvme");
    if (!svc) return 0;
    return hv_sub(h, svc, "storahci") ? 3 : hv_sub(h, svc, "msahci") ? 2 : 1;
}

/* ---- plano ---- */

/* decide quais particoes realinhar. sh = plano de disco menor (pode ser NULL; a particao
   reduzida tambem e realinhada e o plano dela passa a usar a posicao nova) */
static void plan_align(Dev *src, Plan *sh, Align *al)
{
    PTable *t = malloc(sizeof(PTable));
    int i, mis = 0;
    memset(al, 0, sizeof(*al));
    if (!t) return;
    if (list_parts(src, t) != 0 || t->gpt || src->sector != 512) { free(t); return; }
    for (i = 0; i < t->n; i++)
        if (t->p[i].start % MIB) mis++;
    if (!mis) { free(t); return; }
    printf("\nParticoes que nao comecam em multiplo de 1 MB (criadas pelo Windows XP ou anterior):\n");
    for (i = 0; i < t->n; i++) { /* Vista+ guarda a posicao das particoes no BCD: nao mexe */
        Fs fs;
        DirEnt e;
        int bcd;
        if (fs_open(&fs, src, t->p[i].start, t->p[i].len) != 0) continue;
        bcd = fs_lookup(&fs, "Boot/BCD", &e) == 0;
        fs_close(&fs);
        if (bcd) {
            printf("  Nao serao realinhadas: ha um Windows Vista ou mais novo neste disco (o BCD guarda a\n"
                   "  posicao das particoes). Instalacoes do Vista em diante ja costumam estar alinhadas.\n");
            free(t);
            return;
        }
    }
    for (i = 0; i < t->n && al->n < AL_MAX; i++) {
        PEnt *pe = &t->p[i];
        u64 min, end, ns;
        int fs, by = 0;
        char why[200];
        if (!(pe->start % MIB)) continue;
        min = fs_min_len(src, pe, &fs, why);
        if (!min) {
            printf("  particao em %llu KB: mantida no lugar (%s)\n", (unsigned long long)(pe->start >> 10), why);
            continue;
        }
        end = pe->start + pe->len;
        if (sh && sh->has_part && sh->p.start == pe->start) { end = pe->start + sh->new_len; by = 1; }
        ns = round_up(pe->start, MIB);
        if (ns >= end || end - ns < min) {
            printf("  particao em %llu KB: mantida no lugar (o fim da particao nao esta livre)\n",
                   (unsigned long long)(pe->start >> 10));
            continue;
        }
        al->m[al->n].p = *pe;
        al->m[al->n].fs = fs;
        al->m[al->n].new_start = ns;
        al->m[al->n].new_len = end - ns;
        al->m[al->n].old_end = pe->start + pe->len;
        al->m[al->n].by_shrink = by;
        if (by) { sh->p.start = ns; sh->new_len = end - ns; }
        printf("  particao %s em %llu KB -> %llu MB (alinhada; fica %llu KB menor)\n", fs == 1 ? "NTFS" : "FAT32",
               (unsigned long long)(pe->start >> 10), (unsigned long long)(ns >> 20),
               (unsigned long long)((ns - pe->start) >> 10));
        al->n++;
    }
    free(t);
}

/* ---- aplicar no destino ja gravado ---- */

/* MountedDevices: o Windows guarda "assinatura do disco + posicao da particao" de cada
   letra de unidade. Sem atualizar, o C: mudaria de letra e o Windows nao iniciaria. */
static int fix_mounted(Dev *d, const Align *al, u32 sig)
{
    PTable *t = malloc(sizeof(PTable));
    int i, fixed = 0;
    if (!t || list_parts(d, t) != 0) { free(t); return 0; }
    for (i = 0; i < t->n; i++) {
        Fs fs;
        SysHive s;
        u32 key, idx, type, len;
        const u8 *data;
        char nm[80];
        if (fs_open(&fs, d, t->p[i].start, t->p[i].len) != 0) continue;
        if (sys_hive_open(&fs, d, &s) == 0) {
            key = hv_sub(&s.h, le32(s.h.b + 0x24), "MountedDevices");
            for (idx = 0; key && hv_value(&s.h, key, idx, nm, sizeof(nm), &type, &data, &len) == 0; idx++) {
                int k;
                if (type != 3 || len != 12 || le32(data) != sig) continue;
                for (k = 0; k < al->n; k++)
                    if (le64(data + 4) == al->m[k].p.start) {
                        u8 v[8];
                        put64(v, al->m[k].new_start);
                        if (sys_hive_put(&s, (u64)(data + 4 - s.h.b), v, 8) == 0) {
                            printf("    registro: %s -> nova posicao\n", nm);
                            fixed++;
                        } else {
                            printf("    AVISO: nao foi possivel atualizar %s no registro\n", nm);
                        }
                        break;
                    }
            }
            sys_hive_close(&s);
        }
        fs_close(&fs);
    }
    free(t);
    return fixed;
}

static void apply_align(Dev *d, Align *al)
{
    u64 ss = d->sector;
    u8 *z, sec[512], mbr[512];
    int i;
    g_aligned = 0;
    if (!al || !al->n) return;
    printf("  Realinhando particoes em 1 MB...\n");
    z = xalloc(MIB);
    memset(z, 0, MIB);
    for (i = 0; i < al->n; i++) {
        u64 ns = al->m[i].new_start, os = al->m[i].p.start, nl = al->m[i].new_len;
        u8 *e;
        /* trecho antigo (antes do novo inicio) fica zerado */
        if (dev_write_any(d, os, ns - os, z) != 0) die("falha ao gravar no destino");
        /* "setores ocultos" no setor de boot = posicao da particao (usado pelo boot do Windows) */
        if (dev_read_any(d, ns, 512, sec) != 0) die("falha ao ler a particao realinhada");
        put32(sec + 0x1C, (u32)(ns / ss));
        if (dev_write_any(d, ns, 512, sec) != 0) die("falha ao gravar o setor de boot");
        if (!al->m[i].by_shrink) { /* fim da particao: menos o trecho deslocado */
            if (al->m[i].fs == 1) ntfs_shrink(d, ns, nl);
            else fat32_shrink(d, ns, nl);
        }
        if (dev_read_any(d, al->m[i].p.tbl_off, 512, sec) != 0) die("falha ao ler a tabela de particoes");
        e = sec + 446 + 16 * al->m[i].p.idx;
        put32(e + 8, (u32)((ns - al->m[i].p.tbl_off) / ss));
        put32(e + 12, (u32)(nl / ss));
        e[1] = 0xFE; e[2] = 0xFF; e[3] = 0xFF; /* CHS: "use LBA" */
        e[5] = 0xFE; e[6] = 0xFF; e[7] = 0xFF;
        if (dev_write_any(d, al->m[i].p.tbl_off, 512, sec) != 0) die("falha ao gravar a tabela de particoes");
    }
    xfree(z);
    if (dev_read_any(d, 0, 512, mbr) == 0) {
        int n = fix_mounted(d, al, le32(mbr + 0x1B8));
        if (n) printf("    %d letra(s) de unidade atualizada(s) no registro do Windows (MountedDevices).\n", n);
    }
    g_aligned = al->n;
    printf("  %d particao(oes) realinhada(s) em 1 MB.\n", al->n);
}

/* realinhar? 1 = sim. o->align: 1 = sempre, -1 = nunca, 0 = so se o destino for SSD */
static int want_align(Opts *o, Dev *dst)
{
    int nvme;
    if (o->align) return o->align > 0;
    return disk_kind(dst, &nvme) == 1;
}

/* dicas no fim, quando o destino e um SSD */
static void ssd_advice(Dev *d, int zero_free)
{
    PTable *t;
    int nvme = 0, i;
    if (disk_kind(d, &nvme) != 1) return;
    printf("\nO destino e um SSD%s.\n", nvme ? " NVMe" : "");
    if (zero_free) printf("  Obs.: num SSD nao e preciso zerar o espaco livre (so gasta gravacoes).\n");
    if (!(t = malloc(sizeof(PTable))) || list_parts(d, t) != 0) { free(t); return; }
    for (i = 0; i < t->n; i++) {
        Fs fs;
        SysHive s;
        int os, drv;
        if (fs_open(&fs, d, t->p[i].start, t->p[i].len) != 0) continue;
        if (sys_hive_open(&fs, d, &s) == 0) {
            os = hive_os(&s.h, &drv);
            if (os == 1 && nvme)
                printf("  ATENCAO: o Windows XP nao tem driver para SSD NVMe e nao vai iniciar neste disco.\n"
                       "  Use um SSD SATA (2,5\" ou M.2 SATA).\n");
            else if (os == 1)
                printf("  Windows XP: funciona, mas o XP nao avisa o SSD sobre arquivos apagados (TRIM).\n");
            else if (os == 2 && nvme && !drv)
                printf("  ATENCAO: este Windows 7 nao tem o driver NVMe (atualizacao KB2990941) e nao vai\n"
                       "  iniciar neste SSD. Instale a KB2990941 no PC de origem e refaca a copia.\n");
            else if (os == 3)
                printf("  Depois do primeiro boot, rode como Administrador:  defrag C: /L\n"
                       "  (avisa o SSD de todo o espaco livre - TRIM).\n");
            if (g_aligned == 0 && t->p[i].start % MIB && !t->gpt)
                printf("  Obs.: a particao em %llu KB nao esta alinhada em 1 MB (mais lenta no SSD).\n",
                       (unsigned long long)(t->p[i].start >> 10));
            sys_hive_close(&s);
        }
        fs_close(&fs);
    }
    free(t);
}
