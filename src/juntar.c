/* hdclone - juntar uma cadeia de imagens incrementais numa imagem completa */

/* apaga uma imagem (todas as partes e o .log) */
static void image_delete(const char *path)
{
    char nm[760];
    int k;
    for (k = 1; k < 1000; k++) {
        if (part_size(path, k) < 0) break;
        part_name(path, k, nm);
        remove(nm);
    }
    snprintf(nm, sizeof(nm), "%.700s.log", path);
    remove(nm);
}

/* caminhos de todas as imagens da cadeia (a ultima primeiro). Devolve quantas */
static int chain_paths(const char *path, char (*out)[700], int max)
{
    Hdr h;
    int n = 0;
    snprintf(out[0], 700, "%s", path);
    while (n < max && hdr_peek(out[n], &h) == 0) {
        n++;
        if (!(h.flags & HF_INCR) || n >= max) break;
        sibling_path(out[n - 1], h.pname, out[n], 700);
    }
    return n;
}

/* hdclone merge <ultima.hdc> <nova.hdc>: gera uma imagem completa igual a ultima da
   cadeia. Os blocos comprimidos sao copiados como estao (sem comprimir de novo), cada
   um conferido pelo CRC. */
static void cmd_merge(const char *src, const char *dst, Opts *o, int delete_old)
{
    ImgSrc *s = calloc(1, sizeof(ImgSrc));
    Img out;
    Hdr x;
    u8 hdr[HDR_SIZE], ch[9], ftr[FTR_SIZE], *ixraw, *cb, *buf;
    u64 i, used = 0, bad = 0, est = 0, *hashes = NULL, t0;
    u8 *rawix = NULL;
    char s1[32], s2[32], msg[900];
    ImgSrc *q;
    if (!s) die("memoria insuficiente");
    if (delete_old) o->verify = 1; /* so apaga as antigas depois de conferir a nova */
    {
        char lp[700];
        snprintf(lp, sizeof(lp), "%s.log", dst);
        log_open(lp, "JUNTAR IMAGENS", 0);
    }
    printf("\nAbrindo a cadeia de imagens...\n");
    imgsrc_init(s, src, 0);
    if (!(s->h.flags & HF_INCR)) die("esta imagem nao e incremental: ela ja e uma imagem completa");
    for (q = s; q; q = q->parent) /* o destino nao pode ser uma das imagens da cadeia */
        if (hdr_peek(dst, &x) == 0 && x.hcrc == q->h.hcrc && x.created == q->h.created)
            die("o destino e uma das imagens da cadeia; escolha outro nome");
    {
        static char cp[65][700];
        int n = chain_paths(src, cp, 65), k;
        for (k = n - 1; k >= 0; k--) printf("  %s%s\n", cp[k], k == n - 1 ? "  (completa)" : "");
    }

    /* tamanho estimado = soma dos blocos que vao para a nova imagem */
    for (i = 0; i < s->h.nchunks; i++) {
        for (q = s; q->ix[i].type == CH_SAME && q->parent; q = q->parent)
            ;
        est += q->ix[i].stored + 9;
    }
    {
        u64 avail = 0;
        int fat = 0;
        if (dest_info(dst, &avail, &fat) == 0) {
            fmt_size(est, s1);
            fmt_size(avail, s2);
            printf("\nTamanho da imagem completa: %s   Espaco livre no destino: %s\n", s1, s2);
            if (fat && (!o->split || o->split > 4000ull * 1024 * 1024)) o->split = 4000ull * 1024 * 1024;
            if (avail < est + 64 * MIB) die("espaco insuficiente no destino para a imagem completa");
        }
    }
    idx_read(&s->m, src, s->h.nchunks, &rawix, &hashes); /* tabela XXH64 da ultima imagem */
    free(rawix);
    {
        u8 f[FTR_SIZE];
        if (img_seek(&s->m, s->ftr_part, s->ftr_off) == 0 && img_read(&s->m, f, FTR_SIZE) == 0 &&
            !memcmp(f, "HDCEND", 6))
            bad = le64(f + 32);
    }
    /* cabecalho: o da ultima imagem, sem a marca de incremental */
    if (img_seek(&s->m, 1, 0) != 0 || img_read(&s->m, hdr, HDR_SIZE) != 0) die("falha ao ler a imagem");
    put32(hdr + 8, 2);
    put32(hdr + 20, le32(hdr + 20) & ~(u32)HF_INCR);
    memset(hdr + 208, 0, 508 - 208);
    put32(hdr + 508, (u32)crc32(0, hdr, 508));

    if (img_open(&out, dst, 1, o->split) != 0) die("nao foi possivel criar a imagem completa");
    img_write(&out, hdr, HDR_SIZE);
    ixraw = xalloc((size_t)s->h.nchunks * 9);
    cb = xalloc(CBUF_SIZE);
    buf = xalloc(CHUNK_SIZE);
    printf("\nJuntando...\n");
    g_t0 = g_tlast = t0 = now_ms();
    for (i = 0; i < s->h.nchunks; i++) {
        ChunkIdx *c;
        u64 off = i * CHUNK_SIZE;
        u32 len = (u32)((s->h.size - off) < CHUNK_SIZE ? (s->h.size - off) : CHUNK_SIZE);
        if (g_cancel) die("Operacao cancelada pelo usuario.");
        for (q = s; q->ix[i].type == CH_SAME; q = q->parent)
            if (!q->parent) die("cadeia de imagens incompleta");
        c = &q->ix[i];
        ch[0] = c->type;
        put32(ch + 1, c->stored);
        put32(ch + 5, c->crc);
        if (c->type == CH_DEFLATE || c->type == CH_RAW || c->type == CH_ZSTD) {
            int ok = img_seek(&q->m, c->part, c->pos) == 0 && img_read(&q->m, cb, c->stored) == 0;
            if (ok) {
                if (c->type == CH_ZSTD) ok = ZSTD_decompress(buf, CHUNK_SIZE, cb, c->stored) == len;
                else if (c->type == CH_DEFLATE) { uLongf ul = CHUNK_SIZE; ok = uncompress(buf, &ul, cb, c->stored) == Z_OK && ul == len; }
                else memcpy(buf, cb, len);
                ok = ok && (u32)crc32(0, buf, len) == c->crc && c->crc == s->ix[i].crc;
            }
            if (!ok) {
                snprintf(msg, sizeof(msg), "bloco %llu corrompido numa das imagens da cadeia (%s); nada foi apagado",
                         (unsigned long long)i, q == s ? "a ultima" : "uma imagem base");
                die(msg);
            }
            if (img_write_nd(&out, ch, 9) != 0 || img_write_nd(&out, cb, c->stored) != 0) die(out.err);
            used += len;
        } else if (img_write_nd(&out, ch, 9) != 0) {
            die(out.err);
        }
        memcpy(ixraw + i * 9, ch, 9);
        progress(off + len, s->h.size, i + 1 == s->h.nchunks);
    }
    memset(ftr, 0, sizeof(ftr));
    memcpy(ftr, "HDCEND", 6);
    put64(ftr + 8, s->h.nchunks);
    put64(ftr + 16, used);
    put64(ftr + 24, out.total + FTR_SIZE);
    put64(ftr + 32, bad);
    put32(ftr + 44, (u32)crc32(0, ftr, 44));
    img_write(&out, ftr, FTR_SIZE);
    img_write_index(&out, ixraw, s->h.nchunks, hashes);
    img_finish(&out);
    xfree(ixraw);
    xfree(cb);
    xfree(buf);
    free(hashes);
    fmt_size(out.total, s1);
    printf("\n\nImagem completa criada: %s (%s, %d parte(s)) em %.0f s\n", dst, s1, out.part,
           (double)(now_ms() - t0) / 1000.0);
    {
        char paths[65][700];
        int n = chain_paths(src, paths, 65), k;
        imgsrc_close_s(s);
        free(s);
        if (o->verify) {
            printf("\nVerificando a imagem nova...\n");
            cmd_verify(dst);
        }
        if (delete_old) {
            printf("\nApagando as imagens antigas da cadeia:\n");
            for (k = 0; k < n; k++) {
                printf("  %s\n", paths[k]);
                image_delete(paths[k]);
            }
        } else {
            printf("\nA imagem nova nao depende das antigas. Depois de conferir, estas podem ser apagadas:\n");
            for (k = 0; k < n; k++) printf("  %s\n", paths[k]);
        }
    }
    log_close(o->verify ? "OK (imagem completa criada e verificada)" : "OK");
}
