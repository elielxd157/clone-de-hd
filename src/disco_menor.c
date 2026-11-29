/* hdclone - restaurar em disco menor (reducao de particao) */

/* ------------------------------------------------------------------ */
/* restauracao em disco menor: reducao da ultima particao              */
/* ------------------------------------------------------------------ */

typedef struct {
    u64 start, len;
    u8 type;
    int idx;         /* entrada na tabela (MBR/EBR: 0..3; GPT: indice) */
    u64 tbl_off;     /* MBR/EBR: posicao do setor da tabela */
    int logical;     /* particao logica (dentro da estendida) */
    u64 prev_ebr;    /* logica: EBR anterior (cuja entrada 1 aponta para esta), 0 = nenhuma */
} PEnt;

typedef struct {
    int gpt;
    int n;
    PEnt p[128];
    int ext_idx;     /* entrada da particao estendida no MBR, -1 se nao ha */
    u64 ext_start, ext_len;
    u64 gpt_elba;
    u32 gpt_esz;
} PTable;

static int list_parts(Dev *d, PTable *t)
{
    u8 mbr[512];
    u64 ss = d->sector;
    int i;
    memset(t, 0, sizeof(*t));
    t->ext_idx = -1;
    if (dev_read_any(d, 0, 512, mbr) != 0 || mbr[510] != 0x55 || mbr[511] != 0xAA) return -1;
    for (i = 0; i < 4; i++)
        if (mbr[446 + 16 * i + 4] == 0xEE) t->gpt = 1;
    if (t->gpt) {
        u8 *h = xalloc(ss), *e;
        u32 n, k;
        if (dev_read_any(d, ss, ss, h) != 0 || memcmp(h, "EFI PART", 8) != 0) { xfree(h); return -1; }
        t->gpt_elba = le64(h + 72);
        n = le32(h + 80);
        t->gpt_esz = le32(h + 84);
        xfree(h);
        if (n > 1024 || t->gpt_esz < 128 || t->gpt_esz > 1024) return -1;
        e = malloc((size_t)n * t->gpt_esz);
        if (!e || dev_read_any(d, t->gpt_elba * ss, (u64)n * t->gpt_esz, e) != 0) { free(e); return -1; }
        for (k = 0; k < n && t->n < 128; k++) {
            u8 *p = e + (size_t)k * t->gpt_esz;
            static const u8 zero[16];
            u64 first = le64(p + 32), last = le64(p + 40);
            if (memcmp(p, zero, 16) == 0 || last < first) continue;
            t->p[t->n].start = first * ss;
            t->p[t->n].len = (last - first + 1) * ss;
            t->p[t->n].idx = (int)k;
            t->n++;
        }
        free(e);
        return 0;
    }
    for (i = 0; i < 4; i++) {
        u8 *e = mbr + 446 + 16 * i;
        u8 ty = e[4];
        u64 lba = le32(e + 8), cnt = le32(e + 12);
        if (!ty || !cnt) continue;
        if (is_ext(ty)) {
            u64 cur = lba, prev = 0;
            int guard = 0;
            t->ext_idx = i;
            t->ext_start = lba * ss;
            t->ext_len = cnt * ss;
            while (guard++ < 256 && t->n < 128) {
                u8 ebr[512];
                u8 *l0 = ebr + 446, *l1 = ebr + 462;
                if (dev_read_any(d, cur * ss, 512, ebr) != 0 || ebr[510] != 0x55 || ebr[511] != 0xAA) break;
                if (l0[4] && le32(l0 + 12)) {
                    PEnt *pe = &t->p[t->n++];
                    pe->start = (cur + le32(l0 + 8)) * ss;
                    pe->len = (u64)le32(l0 + 12) * ss;
                    pe->type = l0[4];
                    pe->idx = 0;
                    pe->tbl_off = cur * ss;
                    pe->logical = 1;
                    pe->prev_ebr = prev;
                }
                if (!is_ext(l1[4]) || !le32(l1 + 8)) break;
                prev = cur * ss;
                cur = lba + le32(l1 + 8);
            }
        } else if (t->n < 128) {
            PEnt *pe = &t->p[t->n++];
            pe->start = lba * ss;
            pe->len = cnt * ss;
            pe->type = ty;
            pe->idx = i;
            pe->tbl_off = 0;
        }
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* realinhamento das particoes em 1 MB (SSD / HD de setor 4K)          */
/* ------------------------------------------------------------------ */

/* Particoes criadas pelo XP comecam no setor 63: num SSD cada bloco de 4 KB do NTFS
   cai sobre dois blocos fisicos. Ao gravar o destino, cada particao desalinhada passa
   a comecar no proximo MB e termina no mesmo lugar (perde ate 1 MB no fim, que precisa
   estar livre). Os dados da particao sao gravados deslocados; o resto, no lugar. */
#define AL_MAX 32
typedef struct {
    int n;
    struct {
        PEnt p;          /* posicao original */
        int fs;          /* 1 = NTFS, 2 = FAT32 */
        u64 new_start, new_len, old_end;
        int by_shrink;   /* o tamanho final e ajustado pela reducao (disco menor) */
        int move;        /* 1 = so mudar de lugar (inteira); 2 = so descartar o fim (particao reduzida) */
        u64 t_elba;      /* move: onde ficam as entradas da GPT */
        u32 t_esz;
    } m[AL_MAX];
    u64 win_lo, win_hi;  /* restaurar uma particao: so grava neste trecho */
} Align;

typedef struct {
    int active;      /* destino menor: precisa reduzir */
    int has_part;    /* ha uma particao a reduzir */
    int fs;          /* 1 = NTFS, 2 = FAT32 */
    PEnt p;
    u64 new_len;
    u64 new_end;
    int ext_shrink;
    u64 ext_new_len;
    PTable t;
    Align mv;        /* particoes que vem depois da reduzida, trazidas para tras */
} Plan;

static u64 round_up(u64 v, u64 a) { return (v + a - 1) / a * a; }

#define MIB (1024ull * 1024ull)

/* tamanho minimo que a particao pode ter (bytes); 0 = nao pode ser reduzida
   (why recebe o motivo) */
static u64 fs_min_len(Dev *img, PEnt *pe, int *fs, char *why)
{
    u8 b[512];
    *fs = 0;
    strcpy(why, "sistema de arquivos nao suportado para reducao (so NTFS e FAT32)");
    if (dev_read_any(img, pe->start, 512, b) != 0 || b[510] != 0x55 || b[511] != 0xAA) return 0;
    if (memcmp(b + 3, "NTFS    ", 8) == 0) {
        NtfsGeo g;
        u8 *bm, *rec;
        u64 lu;
        int a;
        Run runs[64];
        int n, i;
        *fs = 1;
        if (ntfs_geo(b, pe->len, &g) != 0 || !(bm = ntfs_load_bitmap(img, pe->start, &g))) {
            strcpy(why, "nao foi possivel ler o NTFS da imagem");
            return 0;
        }
        for (lu = g.ncl; lu > 0 && !bm_get(bm, lu - 1); lu--)
            ;
        free(bm);
        /* $Bitmap precisa ser nao residente; $BadClus nao pode ter clusters defeituosos */
        rec = malloc(g.recsz);
        if (!rec || ntfs_read_rec(img, pe->start, &g, 6, rec) != 0 ||
            (a = ntfs_find_attr(rec, g.recsz, 0x80, NULL)) < 0 || rec[a + 8] == 0) {
            free(rec);
            strcpy(why, "estrutura do NTFS nao suportada para reducao ($Bitmap)");
            return 0;
        }
        if (ntfs_read_rec(img, pe->start, &g, 8, rec) != 0 ||
            (a = ntfs_find_attr(rec, g.recsz, 0x80, "$Bad")) < 0 || rec[a + 8] == 0 ||
            (n = ntfs_runs(rec, (u32)a, runs, 64)) < 0) {
            free(rec);
            strcpy(why, "estrutura do NTFS nao suportada para reducao ($BadClus)");
            return 0;
        }
        for (i = 0; i < n; i++)
            if (runs[i].lcn >= 0) {
                free(rec);
                strcpy(why, "o NTFS registra clusters defeituosos; rode chkdsk e faca o backup de novo");
                return 0;
            }
        free(rec);
        /* clusters usados + setor do boot de reserva no fim */
        return round_up(lu * g.cs + g.bps, g.bps);
    }
    if (memcmp(b + 82, "FAT32   ", 8) == 0) {
        FatGeo g;
        u8 *bm;
        u64 lu, need;
        *fs = 2;
        if (fat_geo(b, pe->len, &g) != 0 || !(bm = fat_load_bitmap(img, pe->start, &g))) {
            strcpy(why, "nao foi possivel ler a FAT32 da imagem");
            return 0;
        }
        for (lu = g.ncl; lu > 0 && !bm_get(bm, lu - 1); lu--)
            ;
        free(bm);
        need = lu > 65525 ? lu : 65525; /* menos que isso deixaria de ser FAT32 */
        return g.data_sec * g.bps + need * g.cs;
    }
    return 0;
}

/* destino menor com particoes depois do C: (recuperacao, D: de fabrica...): reduz uma
   particao NTFS/FAT32 do meio e traz as seguintes para logo depois dela. 0 = plano feito */
static int plan_compact(Dev *img, u64 new_end, Plan *pl, char *why, size_t wn)
{
    PTable *t = &pl->t;
    int ord[128], n = t->n, i, j, k, best = -1, bfs = 0;
    u64 bmin = 0, bne = 0;
    char w[200], s1[32], s2[32];
    for (i = 0; i < n; i++) ord[i] = i;
    for (i = 0; i < n; i++) /* por posicao no disco */
        for (j = i + 1; j < n; j++)
            if (t->p[ord[j]].start < t->p[ord[i]].start) { k = ord[i]; ord[i] = ord[j]; ord[j] = k; }
    for (i = n - 1; i >= 0; i--) {
        PEnt *c = &t->p[ord[i]];
        u64 after = 0, ne, min;
        int fs, bad = 0;
        if (i == n - 1) continue; /* a ultima sozinha e o plano normal */
        for (j = i + 1; j < n; j++) {
            if (t->p[ord[j]].logical) bad = 1;
            after += round_up(t->p[ord[j]].len, MIB);
        }
        if (bad || c->logical || after + MIB > new_end) continue;
        ne = (new_end - after) / MIB * MIB;
        if (ne <= c->start + MIB) continue;
        if (!(min = fs_min_len(img, c, &fs, w)) || c->start + min > ne) continue;
        if (best < 0 || c->len > t->p[best].len) { best = ord[i]; bfs = fs; bmin = min; bne = ne; }
    }
    if (best < 0) {
        snprintf(why, wn, "nenhuma particao antes das ultimas pode ser reduzida o bastante (os dados nao cabem, "
                 "ha particoes logicas, ou o sistema de arquivos nao e NTFS/FAT32)");
        return -1;
    }
    (void)bmin;
    pl->has_part = 1;
    pl->fs = bfs;
    pl->p = t->p[best];
    pl->new_len = bne - pl->p.start;
    memset(&pl->mv, 0, sizeof(pl->mv));
    /* o fim da particao reduzida nao e gravado (esta livre e as seguintes vao para la) */
    pl->mv.m[0].p = pl->p;
    pl->mv.m[0].new_start = pl->p.start;
    pl->mv.m[0].new_len = pl->new_len;
    pl->mv.m[0].old_end = pl->p.start + pl->p.len;
    pl->mv.m[0].move = 2;
    pl->mv.n = 1;
    fmt_size(pl->p.len, s1);
    fmt_size(pl->new_len, s2);
    printf("\nO disco de destino e menor que o original. Plano:\n");
    printf("  Particao em %llu MB (%s) sera reduzida de %s para %s.\n", (unsigned long long)(pl->p.start >> 20),
           bfs == 1 ? "NTFS" : "FAT32", s1, s2);
    {
        u64 pos = bne;
        for (i = 0; i < n; i++) {
            PEnt *q = &t->p[ord[i]];
            if (q->start <= pl->p.start || pl->mv.n >= AL_MAX) continue;
            pl->mv.m[pl->mv.n].p = *q;
            pl->mv.m[pl->mv.n].new_start = pos;
            pl->mv.m[pl->mv.n].new_len = q->len;
            pl->mv.m[pl->mv.n].old_end = q->start + q->len;
            pl->mv.m[pl->mv.n].move = 1;
            pl->mv.m[pl->mv.n].t_elba = t->gpt ? t->gpt_elba : 0;
            pl->mv.m[pl->mv.n].t_esz = t->gpt ? t->gpt_esz : 0;
            fmt_size(q->len, s1);
            printf("  Particao de %s (em %llu MB) vai para %llu MB, logo depois dela.\n", s1,
                   (unsigned long long)(q->start >> 20), (unsigned long long)(pos >> 20));
            pos += round_up(q->len, MIB);
            pl->mv.n++;
        }
    }
    printf("  Todos os dados usados cabem.\n");
    printf("  Obs.: se depois o Windows disser que a recuperacao (WinRE) esta desativada, rode como\n"
           "  Administrador:  reagentc /disable  e depois  reagentc /enable\n");
    return 0;
}

/* analisa se a imagem cabe num disco de T bytes; morre com explicacao se nao */
static void plan_shrink(Dev *img, u64 T, Plan *pl)
{
    u64 ss = img->sector, reserve, usable, need_disk = 0;
    int i, cross = -1, ncross = 0, bad = 0;
    char msg[900], why[300] = "", s1[32], s2[32];

    memset(pl, 0, sizeof(*pl));
    pl->active = 1;
    if (list_parts(img, &pl->t) != 0)
        die("a imagem nao tem tabela de particoes reconhecida; nao e possivel restaurar em disco menor");
    reserve = pl->t.gpt ? 33 * ss : 0; /* GPT de reserva no fim do disco */
    usable = T - reserve;
    pl->new_end = usable - usable % MIB;

    for (i = 0; i < pl->t.n; i++) {
        PEnt *pe = &pl->t.p[i];
        u64 minlen, req;
        int fs;
        char w[200];
        if (pe->start + pe->len <= usable) continue;
        ncross++;
        minlen = fs_min_len(img, pe, &fs, w);
        if (!minlen) {
            bad = 1;
            req = pe->start + pe->len + reserve;
            snprintf(why, sizeof(why), "particao em %llu MB: %s", (unsigned long long)(pe->start >> 20), w);
        } else {
            req = round_up(pe->start + minlen, MIB) + reserve;
        }
        if (req > need_disk) need_disk = req;
        cross = i;
        pl->fs = fs;
    }
    need_disk = round_up(need_disk, MIB);

    if (ncross == 0) { /* todas as particoes cabem; so a estendida (container) pode precisar ajuste */
        if (pl->t.ext_idx >= 0 && pl->t.ext_start + pl->t.ext_len > usable) {
            u64 maxend = pl->t.ext_start + MIB;
            for (i = 0; i < pl->t.n; i++)
                if (pl->t.p[i].logical && pl->t.p[i].start + pl->t.p[i].len > maxend)
                    maxend = pl->t.p[i].start + pl->t.p[i].len;
            pl->ext_shrink = 1;
            pl->ext_new_len = (maxend > pl->new_end ? maxend : pl->new_end) - pl->t.ext_start;
        }
        printf("\nO disco de destino e menor, mas todas as particoes cabem nele.\n");
        return;
    }
    if (ncross > 1 || bad || need_disk > T || pl->t.p[cross].start >= pl->new_end ||
        pl->t.p[cross].start + MIB > pl->new_end) {
        char w2[300];
        if (plan_compact(img, pl->new_end, pl, w2, sizeof(w2)) == 0) return;
        fmt_size(T, s1);
        fmt_size(need_disk, s2);
        if (bad)
            snprintf(msg, sizeof(msg), "a imagem nao cabe no disco de destino (%s): %s", s1, why);
        else if (ncross > 1)
            snprintf(msg, sizeof(msg),
                     "a imagem nao cabe no disco de destino (%s): mais de uma particao ficaria fora do disco. "
                     "Disco minimo necessario: %s", s1, s2);
        else
            snprintf(msg, sizeof(msg),
                     "os dados nao cabem no disco de destino (%s). Disco minimo necessario: %s. "
                     "Dica: no Windows de origem, use 'Gerenciamento de Disco > Diminuir volume' e "
                     "repita a operacao; isso junta os dados no inicio da particao.", s1, s2);
        die(msg);
    }

    pl->has_part = 1;
    pl->p = pl->t.p[cross];
    pl->new_len = pl->new_end - pl->p.start;
    if (pl->p.logical || (pl->t.ext_idx >= 0 && pl->t.ext_start + pl->t.ext_len > usable)) {
        u64 maxend = pl->new_end;
        for (i = 0; i < pl->t.n; i++)
            if (pl->t.p[i].logical && i != cross && pl->t.p[i].start + pl->t.p[i].len > maxend)
                maxend = pl->t.p[i].start + pl->t.p[i].len;
        pl->ext_shrink = 1;
        pl->ext_new_len = maxend - pl->t.ext_start;
    }
    fmt_size(pl->p.len, s1);
    fmt_size(pl->new_len, s2);
    printf("\nO disco de destino e menor que o original. Plano:\n");
    printf("  Particao em %llu MB (%s) sera reduzida de %s para %s.\n",
           (unsigned long long)(pl->p.start >> 20), pl->fs == 1 ? "NTFS" : "FAT32", s1, s2);
    printf("  Todos os dados usados cabem; nenhum dado precisa ser movido.\n");
}

/* aplica a reducao do NTFS no disco de destino ja restaurado */
static void ntfs_shrink(Dev *d, u64 off, u64 new_len)
{
    u8 *boot = xalloc(4096), *rec = NULL, *orig = NULL, *mir = NULL;
    NtfsGeo g;
    u64 new_tot, ncl_new, bm_size, i;
    int a, nr, k;
    Run runs[64];
    static const u32 recs[3] = {6, 8, 3};

    if (dev_read_any(d, off, 512, boot) != 0 || ntfs_geo(boot, ~0ull, &g) != 0) die("falha ao ler o NTFS restaurado");
    if (g.bps > 512 && dev_read_any(d, off, g.bps, boot) != 0) die("falha ao ler o NTFS restaurado");
    new_tot = new_len / g.bps - 1; /* ultimo setor fica para a copia do boot */
    ncl_new = new_tot * g.bps / g.cs;
    bm_size = round_up((ncl_new + 7) / 8, 8);
    rec = xalloc(g.recsz);
    orig = xalloc(g.recsz);
    mir = xalloc(g.recsz);

    for (k = 0; k < 3; k++) {
        u32 n = recs[k];
        if (ntfs_read_rec(d, off, &g, n, rec) != 0) die("falha ao ler a MFT restaurada");
        memcpy(orig, rec, g.recsz);
        if (n == 6) { /* $Bitmap: novo tamanho; bits alem do fim do volume = 1 */
            Run br[1024];
            int nb;
            u64 pos = 0, bit;
            a = ntfs_find_attr(rec, g.recsz, 0x80, NULL);
            if (a < 0 || rec[a + 8] == 0) die("$Bitmap inesperado");
            if (bm_size > le64(rec + a + 0x28)) die("$Bitmap inesperado (tamanho)");
            put64(rec + a + 0x30, bm_size);
            if (le64(rec + a + 0x38) > bm_size) put64(rec + a + 0x38, bm_size);
            nb = ntfs_runs(rec, (u32)a, br, 1024);
            if (nb < 0) die("$Bitmap inesperado (runlist)");
            /* marca os bits [ncl_new, bm_size*8) como usados, como o formatador faz */
            for (i = 0; i < (u64)nb; i++) {
                u64 rbytes = br[i].len * g.cs;
                u64 lo = ncl_new / 8, hi = bm_size; /* bytes afetados */
                u64 s0 = pos > lo ? pos : lo, e0 = pos + rbytes < hi ? pos + rbytes : hi;
                if (br[i].lcn >= 0 && s0 < e0) {
                    u64 len = e0 - s0;
                    u8 *tmp = malloc((size_t)len);
                    if (!tmp || dev_read_any(d, off + (u64)br[i].lcn * g.cs + (s0 - pos), len, tmp) != 0)
                        die("falha ao ler o $Bitmap restaurado");
                    for (bit = s0 * 8; bit < e0 * 8; bit++)
                        if (bit >= ncl_new) tmp[bit / 8 - s0] |= (u8)(1 << (bit & 7));
                    if (dev_write_any(d, off + (u64)br[i].lcn * g.cs + (s0 - pos), len, tmp) != 0)
                        die("falha ao gravar o $Bitmap");
                    free(tmp);
                }
                pos += rbytes;
            }
        } else if (n == 8) { /* $BadClus:$Bad = uma faixa esparsa do tamanho do volume */
            u32 alen, ro, p, L;
            a = ntfs_find_attr(rec, g.recsz, 0x80, "$Bad");
            if (a < 0 || rec[a + 8] == 0) die("$BadClus inesperado");
            nr = ntfs_runs(rec, (u32)a, runs, 64);
            if (nr < 0) die("$BadClus inesperado (runlist)");
            alen = le32(rec + a + 4);
            ro = le16(rec + a + 0x20);
            for (L = 1; L < 8 && (ncl_new >> (8 * L)) != 0; L++)
                ;
            if (ncl_new >> (8 * L - 1) & 1) L++; /* evita bit de sinal */
            if (ro + 1 + L + 1 > alen) die("$BadClus sem espaco para a runlist");
            p = a + ro;
            memset(rec + p, 0, alen - ro);
            rec[p] = (u8)L; /* tamanho do offset 0 = esparso */
            for (i = 0; i < L; i++) rec[p + 1 + i] = (u8)(ncl_new >> (8 * i));
            put64(rec + a + 0x18, ncl_new - 1);       /* ultimo VCN */
            put64(rec + a + 0x28, ncl_new * g.cs);    /* tamanho alocado */
            put64(rec + a + 0x30, ncl_new * g.cs);    /* tamanho dos dados */
            if (le64(rec + a + 0x38) > ncl_new * g.cs) put64(rec + a + 0x38, ncl_new * g.cs);
        } else { /* $Volume: marca "sujo" para o Windows rodar chkdsk no proximo boot */
            u32 vo;
            a = ntfs_find_attr(rec, g.recsz, 0x70, NULL);
            if (a < 0 || rec[a + 8] != 0) die("$Volume inesperado");
            vo = a + le16(rec + a + 0x14);
            rec[vo + 0x0A] |= 0x01;
        }
        ntfs_protect(rec, g.recsz);
        ntfs_protect(orig, g.recsz);
        if (dev_write_any(d, off + g.mft_lcn * g.cs + (u64)n * g.recsz, g.recsz, rec) != 0)
            die("falha ao gravar a MFT");
        /* atualiza o espelho ($MFTMirr) se ele contem este registro */
        if (dev_read_any(d, off + g.mirr_lcn * g.cs + (u64)n * g.recsz, g.recsz, mir) == 0 &&
            memcmp(mir, orig, g.recsz) == 0 &&
            dev_write_any(d, off + g.mirr_lcn * g.cs + (u64)n * g.recsz, g.recsz, rec) != 0)
            die("falha ao gravar o $MFTMirr");
    }
    /* setor de boot e sua copia no ultimo setor da particao */
    put64(boot + 0x28, new_tot);
    if (dev_write_any(d, off, g.bps, boot) != 0 || dev_write_any(d, off + new_tot * g.bps, g.bps, boot) != 0)
        die("falha ao gravar o setor de boot do NTFS");
    xfree(boot);
    xfree(rec);
    xfree(orig);
    xfree(mir);
    printf("  NTFS reduzido (o Windows vai rodar o chkdsk uma vez no primeiro boot).\n");
}

static void fat32_shrink(Dev *d, u64 off, u64 new_len)
{
    u8 *b = xalloc(4096), *fi = xalloc(4096);
    FatGeo g;
    u32 bk, fsi;
    if (dev_read_any(d, off, 512, b) != 0 || fat_geo(b, ~0ull, &g) != 0) die("falha ao ler a FAT32 restaurada");
    if (dev_read_any(d, off, g.bps, b) != 0) die("falha ao ler a FAT32 restaurada");
    put32(b + 32, (u32)(new_len / g.bps));
    b[19] = b[20] = 0;
    bk = le16(b + 50);
    fsi = le16(b + 48);
    if (dev_write_any(d, off, g.bps, b) != 0) die("falha ao gravar o boot da FAT32");
    if (bk && bk < g.rsv && dev_write_any(d, off + (u64)bk * g.bps, g.bps, b) != 0)
        die("falha ao gravar a copia do boot da FAT32");
    if (fsi && fsi < g.rsv && dev_read_any(d, off + (u64)fsi * g.bps, g.bps, fi) == 0 &&
        le32(fi) == 0x41615252) {
        put32(fi + 488, 0xFFFFFFFFu); /* espaco livre: "desconhecido" (o Windows recalcula) */
        dev_write_any(d, off + (u64)fsi * g.bps, g.bps, fi);
    }
    xfree(b);
    xfree(fi);
    printf("  FAT32 reduzida.\n");
}

/* grava um registro da MFT (e o espelho, se o registro estiver nele) */
static int ntfs_put_rec(Dev *d, u64 off, const NtfsGeo *g, u32 n, u8 *rec, u8 *orig)
{
    u8 *mir = xalloc(g->recsz);
    int r = 0;
    ntfs_protect(rec, g->recsz);
    ntfs_protect(orig, g->recsz);
    if (dev_write_any(d, off + g->mft_lcn * g->cs + (u64)n * g->recsz, g->recsz, rec) != 0) r = -1;
    else if (dev_read_any(d, off + g->mirr_lcn * g->cs + (u64)n * g->recsz, g->recsz, mir) == 0 &&
             memcmp(mir, orig, g->recsz) == 0 &&
             dev_write_any(d, off + g->mirr_lcn * g->cs + (u64)n * g->recsz, g->recsz, rec) != 0)
        r = -1;
    xfree(mir);
    return r;
}

/* aumenta o NTFS em "off" para new_len bytes. 0 = ok; -1 = nao foi possivel (nada alterado
   ou so o mapa de clusters, que ainda descreve o volume antigo) */
static int ntfs_grow(Dev *d, u64 off, u64 new_len, char *why)
{
    u8 *boot = xalloc(4096), *rec = NULL, *orig = NULL, *bm = NULL;
    NtfsGeo g;
    u64 new_tot, ncl_old, ncl_new, bm_new, alloc, i, pos, bufsz, need = 0, L = 0;
    int a, nb, ret = -1, reloc;
    Run br[1024];
    strcpy(why, "NTFS nao reconhecido");
    if (dev_read_any(d, off, 512, boot) != 0 || ntfs_geo(boot, ~0ull, &g) != 0) goto out;
    if (g.bps > 512 && dev_read_any(d, off, g.bps, boot) != 0) goto out;
    new_tot = new_len / g.bps - 1; /* ultimo setor: copia do setor de boot */
    if (new_tot <= g.tot_sec) { ret = 0; goto out; }
    ncl_old = g.ncl;
    ncl_new = new_tot * g.bps / g.cs;
    rec = xalloc(g.recsz);
    orig = xalloc(g.recsz);
    strcpy(why, "estrutura do NTFS nao suportada ($Bitmap)");
    if (ntfs_read_rec(d, off, &g, 6, rec) != 0) goto out;
    memcpy(orig, rec, g.recsz);
    a = ntfs_find_attr(rec, g.recsz, 0x80, NULL);
    if (a < 0 || rec[a + 8] == 0 || (nb = ntfs_runs(rec, (u32)a, br, 1024)) <= 0) goto out;
    alloc = le64(rec + a + 0x28);
    bm_new = round_up((ncl_new + 7) / 8, 8);
    reloc = bm_new > alloc;
    if (reloc) need = round_up(bm_new, g.cs) / g.cs;
    bufsz = reloc ? need * g.cs : alloc;
    if (bufsz < alloc) bufsz = alloc;
    if (!(bm = calloc(1, (size_t)bufsz))) goto out;
    for (i = 0, pos = 0; i < (u64)nb && pos < alloc; i++) { /* mapa atual */
        u64 n = br[i].len * g.cs;
        if (pos + n > alloc) n = alloc - pos;
        if (br[i].lcn >= 0 && dev_read_any(d, off + (u64)br[i].lcn * g.cs, n, bm + pos) != 0) goto out;
        pos += n;
    }
    for (i = ncl_old; i < ncl_new; i++) bm[i / 8] &= (u8)~(1 << (i & 7)); /* area nova: livre */
    for (i = ncl_new; i < bm_new * 8; i++) bm[i / 8] |= (u8)(1 << (i & 7)); /* alem do fim: "usado" */
    if (reloc) { /* o mapa nao cabe no lugar atual: vai para o inicio da area nova */
        u8 rl[24];
        u32 ro = le16(rec + a + 0x20), alen = le32(rec + a + 4), p = 0, lb = 1, ob = 1, k;
        L = ncl_old;
        strcpy(why, "pouco espaco a mais para aumentar o NTFS");
        if (L + need > ncl_new) goto out;
        for (i = 0; i < (u64)nb; i++) /* clusters do mapa antigo ficam livres */
            for (pos = 0; br[i].lcn >= 0 && pos < br[i].len; pos++) {
                u64 c = (u64)br[i].lcn + pos;
                bm[c / 8] &= (u8)~(1 << (c & 7));
            }
        for (i = L; i < L + need; i++) bm[i / 8] |= (u8)(1 << (i & 7));
        while (lb < 8 && (need >> (8 * lb)) != 0) lb++;
        while (ob < 8 && (L >> (8 * ob - 1)) != 0) ob++;
        rl[p++] = (u8)(lb | (ob << 4));
        for (k = 0; k < lb; k++) rl[p++] = (u8)(need >> (8 * k));
        for (k = 0; k < ob; k++) rl[p++] = (u8)(L >> (8 * k));
        rl[p++] = 0;
        strcpy(why, "estrutura do NTFS nao suportada ($Bitmap sem espaco no registro)");
        if (ro + p > alen) goto out;
        if (dev_write_any(d, off + L * g.cs, need * g.cs, bm) != 0) goto out;
        memset(rec + a + ro, 0, alen - ro);
        memcpy(rec + a + ro, rl, p);
        put64(rec + a + 0x10, 0);
        put64(rec + a + 0x18, need - 1);
        put64(rec + a + 0x28, need * g.cs);
    } else {
        for (i = 0, pos = 0; i < (u64)nb && pos < alloc; i++) {
            u64 n = br[i].len * g.cs;
            if (pos + n > alloc) n = alloc - pos;
            if (br[i].lcn >= 0 && dev_write_any(d, off + (u64)br[i].lcn * g.cs, n, bm + pos) != 0) goto out;
            pos += n;
        }
    }
    put64(rec + a + 0x30, bm_new);
    put64(rec + a + 0x38, bm_new);
    strcpy(why, "falha ao gravar a MFT");
    if (ntfs_put_rec(d, off, &g, 6, rec, orig) != 0) goto out;
    { /* $BadClus:$Bad: faixa esparsa do tamanho novo */
        u32 alen, ro, p, Lb, k;
        if (ntfs_read_rec(d, off, &g, 8, rec) != 0) goto out;
        memcpy(orig, rec, g.recsz);
        a = ntfs_find_attr(rec, g.recsz, 0x80, "$Bad");
        if (a < 0 || rec[a + 8] == 0) goto out;
        alen = le32(rec + a + 4);
        ro = le16(rec + a + 0x20);
        for (Lb = 1; Lb < 8 && (ncl_new >> (8 * Lb)) != 0; Lb++)
            ;
        if (ncl_new >> (8 * Lb - 1) & 1) Lb++;
        if (ro + 1 + Lb + 1 > alen) goto out;
        p = a + ro;
        memset(rec + p, 0, alen - ro);
        rec[p] = (u8)Lb;
        for (k = 0; k < Lb; k++) rec[p + 1 + k] = (u8)(ncl_new >> (8 * k));
        put64(rec + a + 0x18, ncl_new - 1);
        put64(rec + a + 0x28, ncl_new * g.cs);
        put64(rec + a + 0x30, ncl_new * g.cs);
        if (ntfs_put_rec(d, off, &g, 8, rec, orig) != 0) goto out;
    }
    if (ntfs_read_rec(d, off, &g, 3, rec) == 0) { /* $Volume "sujo": chkdsk no primeiro boot */
        memcpy(orig, rec, g.recsz);
        a = ntfs_find_attr(rec, g.recsz, 0x70, NULL);
        if (a >= 0 && rec[a + 8] == 0) {
            rec[a + le16(rec + a + 0x14) + 0x0A] |= 0x01;
            ntfs_put_rec(d, off, &g, 3, rec, orig);
        }
    }
    put64(boot + 0x28, new_tot);
    strcpy(why, "falha ao gravar o setor de boot");
    if (dev_write_any(d, off, g.bps, boot) != 0 || dev_write_any(d, off + new_tot * g.bps, g.bps, boot) != 0) goto out;
    ret = 0;
out:
    free(bm);
    xfree(boot);
    xfree(rec);
    xfree(orig);
    return ret;
}

/* altera sistema de arquivos e tabela de particoes no destino ja restaurado */
static void apply_shrink(Dev *d, Plan *pl)
{
    u64 ss = d->sector;
    u8 sec[512];
    if (pl->has_part) {
        if (pl->fs == 1) ntfs_shrink(d, pl->p.start, pl->new_len);
        else fat32_shrink(d, pl->p.start, pl->new_len);
    }

    if (!pl->has_part) {
        /* nada a fazer na particao */
    } else if (pl->t.gpt) {
        u64 at = pl->t.gpt_elba * ss + (u64)pl->p.idx * pl->t.gpt_esz;
        u8 e[128];
        if (dev_read_any(d, at, 128, e) != 0) die("falha ao ler a GPT");
        put64(e + 40, (pl->p.start + pl->new_len) / ss - 1);
        if (dev_write_any(d, at, 128, e) != 0) die("falha ao gravar a GPT");
        /* CRCs e copia de reserva: fix_gpt */
    } else {
        u8 *e;
        if (dev_read_any(d, pl->p.tbl_off, 512, sec) != 0) die("falha ao ler a tabela de particoes");
        e = sec + 446 + 16 * pl->p.idx;
        put32(e + 12, (u32)(pl->new_len / ss));
        e[5] = 0xFE; e[6] = 0xFF; e[7] = 0xFF; /* CHS final: "use LBA" */
        if (dev_write_any(d, pl->p.tbl_off, 512, sec) != 0) die("falha ao gravar a tabela de particoes");
    }
    if (pl->has_part && !pl->t.gpt) {
        u8 *e;
        if (pl->p.logical && pl->p.prev_ebr) { /* EBR anterior descreve a extensao desta logica */
            if (dev_read_any(d, pl->p.prev_ebr, 512, sec) != 0) die("falha ao ler EBR");
            e = sec + 462;
            put32(e + 12, (u32)((pl->p.start + pl->new_len - pl->p.tbl_off) / ss));
            e[5] = 0xFE; e[6] = 0xFF; e[7] = 0xFF;
            if (dev_write_any(d, pl->p.prev_ebr, 512, sec) != 0) die("falha ao gravar EBR");
        }
    }
    if (pl->ext_shrink && !pl->t.gpt) {
        u8 *e;
        {
            if (dev_read_any(d, 0, 512, sec) != 0) die("falha ao ler o MBR");
            e = sec + 446 + 16 * pl->t.ext_idx;
            put32(e + 12, (u32)(pl->ext_new_len / ss));
            e[5] = 0xFE; e[6] = 0xFF; e[7] = 0xFF;
            if (dev_write_any(d, 0, 512, sec) != 0) die("falha ao gravar o MBR");
        }
    }
    printf("  Tabela de particoes ajustada.\n");
}


/* trecho [pos, retorno) da origem: *dst = onde gravar no destino, ou ~0 = descartado */
static u64 al_seg(const Align *al, u64 pos, u64 end, u64 *dst)
{
    u64 seg = end;
    int i;
    *dst = pos;
    for (i = 0; al && i < al->n; i++) {
        u64 s = al->m[i].p.start, keep = s + al->m[i].new_len, oe = al->m[i].old_end;
        if (pos >= s && pos < oe) {
            if (pos < keep) {
                *dst = pos + (al->m[i].new_start - s);
                return keep < end ? keep : end;
            }
            *dst = ~0ull;
            return oe < end ? oe : end;
        }
        if (s > pos && s < seg) seg = s;
    }
    return seg;
}

/* grava dados da posicao "off" da origem no destino (ate "limit" bytes) */
static int al_write(Dev *d, const Align *al, const u8 *buf, u32 len, u64 off, u64 limit)
{
    u64 pos = off, end = off + len, dst, q, n;
    if (al && al->win_hi) { /* so uma particao */
        if (pos < al->win_lo) pos = al->win_lo;
        if (end > al->win_hi) end = al->win_hi;
    }
    for (; pos < end; pos = q) {
        q = al_seg(al, pos, end, &dst);
        if (dst == ~0ull || dst >= limit) continue;
        n = q - pos;
        if (dst + n > limit) n = limit - dst;
        if (dev_pwrite(d, buf + (pos - off), (u32)n, dst) != 0) return -1;
    }
    return 0;
}

/* le de volta do destino o que veio da posicao "off" da origem; 1 = tem trecho descartado */
static int al_read(Dev *d, const Align *al, u8 *buf, u32 len, u64 off, u64 limit, int *dropped)
{
    u64 pos = off, end = off + len, dst, q;
    *dropped = 0;
    for (; pos < end; pos = q) {
        q = al_seg(al, pos, end, &dst);
        if (dst == ~0ull || dst + (q - pos) > limit) { *dropped = 1; continue; }
        if (dev_pread(d, buf + (pos - off), (u32)(q - pos), dst) != 0) return -1;
    }
    return 0;
}

/* disco maior: aumentar a ultima particao (NTFS) */
typedef struct {
    int grow;
    PEnt p;          /* particao a aumentar (inicio ja realinhado, se for o caso) */
    u64 new_len;
    int moved;       /* a particao de recuperacao foi para o fim do disco */
    int ext;         /* logica: aumentar tambem a estendida */
    u64 ext_new_len;
    PTable t;
} Expand;

static int g_expanded; /* ultima restauracao/clone aumentou uma particao */
static void plan_expand(Dev *src, u64 T, Align *al, Expand *ex);
static void apply_expand(Dev *d, Expand *ex);

/* definidas em alinhar.c (usa o leitor de arquivos e o registro, que vem depois) */
static int g_aligned;
static void plan_align(Dev *src, Plan *sh, Align *al);
static void apply_align(Dev *d, Align *al);
static int want_align(Opts *o, Dev *dst);
static void ssd_advice(Dev *d, int zero_free);
static void al_merge(Align *al, const Plan *pl);
