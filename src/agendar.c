/* hdclone - backup automatico (completo + incrementais) e agendamento no Windows */

/* ---- imagens de uma serie automatica: <pasta>\<nome>-AAAA-MM-DD_HHMM.hdc ---- */

#define AUTO_MAX 512
typedef struct {
    char path[700];
    Hdr h;
    int valid;      /* completa (com indice no fim) */
    int hashes;     /* tem a tabela usada pelo incremental */
    int root;       /* indice da imagem completa da cadeia (-1 = cadeia quebrada) */
} AImg;

static void split_prefix(const char *prefix, char *dir, size_t dn, char *base, size_t bn)
{
    const char *b = base_name(prefix);
    snprintf(dir, dn, "%.*s", (int)(b - prefix), prefix);
    snprintf(base, bn, "%s", b);
}

/* nomes "<base>-*.hdc" (so a primeira parte) na pasta */
static int auto_list(const char *dir, const char *base, AImg *a, int max)
{
    int n = 0;
    size_t bl = strlen(base);
#ifdef _WIN32
    char pat[800];
    WIN32_FIND_DATAA fd;
    HANDLE f;
    snprintf(pat, sizeof(pat), "%s%s-*.hdc", dir, base);
    f = FindFirstFileA(pat, &fd);
    if (f == INVALID_HANDLE_VALUE) return 0;
    do {
        const char *nm = fd.cFileName;
#else
    DIR *dd = opendir(dir[0] ? dir : ".");
    struct dirent *de;
    if (!dd) return 0;
    while ((de = readdir(dd))) {
        const char *nm = de->d_name;
#endif
        size_t l = strlen(nm);
        if (n < max && l > bl + 5 && !strncmp(nm, base, bl) && nm[bl] == '-' && !strcmp(nm + l - 4, ".hdc")) {
            memset(&a[n], 0, sizeof(a[n]));
            snprintf(a[n].path, sizeof(a[n].path), "%s%s", dir, nm);
            if (hdr_peek(a[n].path, &a[n].h) == 0) n++;
        }
#ifdef _WIN32
    } while (FindNextFileA(f, &fd));
    FindClose(f);
#else
    }
    closedir(dd);
#endif
    return n;
}

/* le a lista, marca imagens completas e liga cada uma a imagem completa da sua cadeia */
static int auto_scan(const char *dir, const char *base, AImg *a)
{
    int n = auto_list(dir, base, a, AUTO_MAX), i, j, k;
    for (i = 0; i < n; i++) {
        Img m;
        u8 *raw = NULL;
        u64 *hs = NULL;
        if (img_open(&m, a[i].path, 0, 0) == 0) {
            if (idx_read(&m, a[i].path, a[i].h.nchunks, &raw, &hs) == 0) a[i].valid = 1;
            a[i].hashes = hs != NULL;
            img_close_part(&m);
        }
        free(raw);
        free(hs);
    }
    for (i = 0; i < n; i++) { /* segue a cadeia ate a completa */
        int cur = i, guard = 0;
        a[i].root = -1;
        while (cur >= 0 && guard++ < 70 && a[cur].valid) {
            if (!(a[cur].h.flags & HF_INCR)) { a[i].root = cur; break; }
            for (j = 0, k = -1; j < n; j++)
                if (name_same(base_name(a[j].path), a[cur].h.pname) && a[j].h.created == a[cur].h.pcreated &&
                    a[j].h.hcrc == a[cur].h.phcrc)
                    k = j;
            cur = k;
        }
    }
    return n;
}

/* a mais nova? (data de criacao; no mesmo segundo, o nome: data e sufixo -2, -3...) */
static int auto_newer(const AImg *x, const AImg *y)
{
    const char *a = base_name(x->path), *b = base_name(y->path);
    size_t la = strlen(a), lb = strlen(b);
    int ka = 1, kb = 1, c;
    if (x->h.created != y->h.created) return x->h.created > y->h.created;
    /* "nome-AAAA-MM-DD_HHMM[-k].hdc": compara ate o HHMM e depois o k */
    if (la > 4) la -= 4;
    if (lb > 4) lb -= 4;
    if (la > 2 && a[la - 2] == '-' ) { ka = a[la - 1] - '0'; la -= 2; }
    else if (la > 3 && a[la - 3] == '-') { ka = atoi(a + la - 2); la -= 3; }
    if (lb > 2 && b[lb - 2] == '-') { kb = b[lb - 1] - '0'; lb -= 2; }
    else if (lb > 3 && b[lb - 3] == '-') { kb = atoi(b + lb - 2); lb -= 3; }
    c = strncmp(a, b, la < lb ? la : lb);
    if (c) return c > 0;
    return ka > kb;
}

static void auto_note(const char *dir, const char *line)
{
    char p[760], t[64];
    time_t now = time(NULL);
    struct tm *tm = localtime(&now);
    FILE *f;
    snprintf(p, sizeof(p), "%shdclone-auto.log", dir);
    if (!(f = fopen(p, "a"))) return;
    if (tm) strftime(t, sizeof(t), "%d/%m/%Y %H:%M", tm); else strcpy(t, "?");
    fprintf(f, "%s  %s\n", t, line);
    fclose(f);
}

/* backup sem encerrar o programa num erro (para registrar a falha no historico) */
static int auto_backup_guarded(const char *disk, const char *name, Opts *o)
{
    jmp_buf jb;
    g_die_jmp = &jb;
    if (setjmp(jb)) { g_die_jmp = NULL; return -1; }
    cmd_backup(disk, name, o);
    g_die_jmp = NULL;
    return 0;
}

/* hdclone auto <disco> <pasta\nome>: faz o backup da vez (completo ou incremental) e
   apaga as series antigas, mantendo as "keep" mais recentes */
#ifdef HDCLONE_GUI
__attribute__((unused))
#endif
static void cmd_auto(const char *disk, const char *prefix, Opts *o, int full_every, int keep)
{
    static AImg a[AUTO_MAX];
    char dir[700], base[300], name[1100], line[1800];
#ifdef _WIN32
    char spec[32];
#endif
    int n, i, latest = -1, need_full, k;
    time_t now = time(NULL);
    struct tm *tm = localtime(&now);
    Dev d;
    u64 dsize;
    if (full_every < 0) full_every = 30; /* 0 = sempre completo */
    if (keep < 1) keep = 2;
    split_prefix(prefix, dir, sizeof(dir), base, sizeof(base));
    if (!base[0]) die("informe pasta e nome, por exemplo: E:\\backup\\pc");
    if (!strcmp(disk, "sistema")) {
#ifdef _WIN32
        int sd = system_disk();
        if (sd < 0) die("disco do Windows nao identificado");
        snprintf(spec, sizeof(spec), "%d", sd);
        disk = spec;
#else
        die("\"sistema\" so existe no Windows");
#endif
    }
    if (dev_open(&d, disk, 0) != 0) {
        snprintf(line, sizeof(line), "FALHA: disco %s nao encontrado", disk);
        auto_note(dir, line);
        die("nao foi possivel abrir o disco de origem");
    }
    dsize = d.size;
#ifndef _WIN32
    if (!d.is_device) { struct stat st; if (!fstat(d.fd, &st)) dsize = (u64)st.st_size; }
#endif
    dev_close(&d);

    n = auto_scan(dir, base, a);
    for (i = 0; i < n; i++) /* backups interrompidos: inuteis, so ocupam espaco */
        if (!a[i].valid) {
            printf("Apagando backup incompleto: %s\n", a[i].path);
            image_delete(a[i].path);
        }
    for (i = 0; i < n; i++)
        if (a[i].valid && a[i].root >= 0 && (latest < 0 || auto_newer(&a[i], &a[latest]))) latest = i;
    need_full = latest < 0 || full_every == 0 || !a[latest].hashes || a[latest].h.size != dsize ||
                (i64)now - (i64)a[a[latest].root].h.created >= (i64)full_every * 86400;
    snprintf(name, sizeof(name), "%s%s-%04d-%02d-%02d_%02d%02d.hdc", dir, base, tm ? tm->tm_year + 1900 : 0,
             tm ? tm->tm_mon + 1 : 0, tm ? tm->tm_mday : 0, tm ? tm->tm_hour : 0, tm ? tm->tm_min : 0);
    for (k = 2; part_size(name, 1) >= 0 && k < 100; k++) {
        char *dot = strrchr(name, '.');
        if (k == 2) snprintf(dot, 12, "-%d.hdc", k);
        else snprintf(strrchr(name, '-'), 12, "-%d.hdc", k);
    }
    printf("\nBackup automatico: %s\n", need_full ? "COMPLETO" : "INCREMENTAL");
    if (!need_full) printf("  base: %s\n", a[latest].path);
    o->base = need_full ? NULL : a[latest].path;
    o->yes = 1;
    if (auto_backup_guarded(disk, name, o) != 0) {
        snprintf(line, sizeof(line), "FALHA (%s): %s", need_full ? "completo" : "incremental", g_die_msg);
        auto_note(dir, line);
        die(g_die_msg);
    }
    {
        i64 ps;
        u64 tot = 0;
        char sz[32];
        for (k = 1; (ps = part_size(name, k)) >= 0; k++) tot += (u64)ps;
        fmt_size(tot, sz);
        snprintf(line, sizeof(line), "OK %s: %s (%s)", need_full ? "completo" : "incremental", base_name(name), sz);
        auto_note(dir, line);
    }

    /* mantem so as "keep" series (completa + incrementais) mais recentes; a serie do
       backup que acabou de ser feito nunca e apagada */
    n = auto_scan(dir, base, a);
    {
        int roots[AUTO_MAX], nr = 0, r, j, mine = -1;
        for (i = 0; i < n; i++) {
            if (a[i].valid && !(a[i].h.flags & HF_INCR)) roots[nr++] = i;
            if (!strcmp(a[i].path, name)) mine = a[i].root;
        }
        if (mine < 0) { /* nao achou a imagem nova: por seguranca, nao apaga nada */
            auto_note(dir, "aviso: imagem nova nao encontrada na pasta; nada foi apagado");
            return;
        }
        for (r = 0; r < nr; r++) /* a da imagem nova primeiro, depois a mais nova */
            for (j = r + 1; j < nr; j++)
                if (roots[j] == mine || (roots[r] != mine && auto_newer(&a[roots[j]], &a[roots[r]]))) {
                    int t = roots[r];
                    roots[r] = roots[j];
                    roots[j] = t;
                }
        for (r = keep; r < nr; r++)
            for (i = 0; i < n; i++)
                if (a[i].root == roots[r]) {
                    printf("Apagando serie antiga: %s\n", a[i].path);
                    snprintf(line, sizeof(line), "apagada (serie antiga): %.700s", base_name(a[i].path));
                    auto_note(dir, line);
                    image_delete(a[i].path);
                }
    }
}

/* ---- agendamento (Agendador de Tarefas do Windows, comando schtasks) ---- */

typedef struct {
    char at[8];       /* HH:MM */
    int weekday;      /* -1 = todo dia; 0 = domingo ... 6 = sabado */
    int full_every, keep;
} Sched;

static void sched_task_name(const char *base, char *out, size_t n)
{
    size_t i;
    snprintf(out, n, "hdclone backup %s", base);
    for (i = 0; out[i]; i++)
        if (strchr("\\/:*?\"<>|", out[i])) out[i] = '_';
}

#ifdef _WIN32
/* roda um comando e devolve o codigo de saida; a saida vai para o registro */
static int run_hidden(char *cmd)
{
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    SECURITY_ATTRIBUTES sa;
    HANDLE rd, wr;
    DWORD code = 1, n;
    char buf[1024];
    sa.nLength = sizeof(sa);
    sa.lpSecurityDescriptor = NULL;
    sa.bInheritHandle = TRUE;
    if (!CreatePipe(&rd, &wr, &sa, 0)) return -1;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = si.hStdError = wr;
    si.hStdInput = NULL;
    if (!CreateProcessA(NULL, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
        CloseHandle(rd);
        CloseHandle(wr);
        return -1;
    }
    CloseHandle(wr);
    while (ReadFile(rd, buf, sizeof(buf) - 1, &n, NULL) && n) {
        buf[n] = 0;
        printf("  %s", buf);
    }
    CloseHandle(rd);
    WaitForSingleObject(pi.hProcess, INFINITE);
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return (int)code;
}
#endif

/* cria (ou remove, se s == NULL) o backup automatico agendado */
static int schedule_task(const char *disk, const char *prefix, const Sched *s, const Opts *o)
{
    static const char *days[] = {"SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT"};
    char dir[700], base[300], task[400], cmdf[1100], exe[1100], cmd[3000], opts[200] = "";
    FILE *f;
    int vista = 1, r;
    split_prefix(prefix, dir, sizeof(dir), base, sizeof(base));
    if (!base[0]) { printf("Informe pasta e nome, por exemplo: E:\\backup\\pc\n"); return -1; }
    sched_task_name(base, task, sizeof(task));
    /* o comando fica num .cmd ao lado do hdclone (a linha do schtasks tem limite de tamanho) */
#ifdef _WIN32
    {
        char me[MAX_PATH], *p;
        OSVERSIONINFOA vi;
        GetModuleFileNameA(NULL, me, MAX_PATH);
        p = strrchr(me, '\\');
        if (p) p[1] = 0;
        snprintf(cmdf, sizeof(cmdf), "%shdclone-agenda-%s.cmd", me, base);
        snprintf(exe, sizeof(exe), "%s%s", me, is_wow64() || sizeof(void *) == 8 ? "hdclone64.exe" : "hdclone.exe");
        if (GetFileAttributesA(exe) == INVALID_FILE_ATTRIBUTES) snprintf(exe, sizeof(exe), "%shdclone.exe", me);
        memset(&vi, 0, sizeof(vi));
        vi.dwOSVersionInfoSize = sizeof(vi);
        if (GetVersionExA(&vi)) vista = vi.dwMajorVersion >= 6;
    }
#else
    snprintf(cmdf, sizeof(cmdf), "%shdclone-agenda-%s.cmd", dir, base);
    snprintf(exe, sizeof(exe), "hdclone");
    if (getenv("HDCLONE_TEST_XP")) vista = 0;
#endif
    snprintf(cmd, sizeof(cmd), "schtasks /delete /tn \"%s\" /f", task);
#ifdef _WIN32
    r = run_hidden(cmd);
#else
    printf("[teste] %s\n", cmd);
    r = 0;
#endif
    if (!s) {
        remove(cmdf);
        printf(r == 0 ? "Agendamento \"%s\" removido.\n" : "Nao havia agendamento \"%s\".\n", task);
        return 0;
    }
    if (o->level && o->level != 3) snprintf(opts + strlen(opts), sizeof(opts) - strlen(opts), " -c %d", o->level);
    if (o->verify) strcat(opts, " --verify");
    if (o->skip_restore) strcat(opts, " --skip-restore-points");
    if (o->no_vss) strcat(opts, " --no-vss");
    if (!(f = fopen(cmdf, "w"))) { printf("Nao foi possivel gravar %s\n", cmdf); return -1; }
    fprintf(f, "@echo off\r\nrem Backup automatico do hdclone (criado pelo botao Agendar)\r\n"
               "\"%s\" auto %s \"%s\" --full-every %d --keep %d%s\r\n",
            exe, disk, prefix, s->full_every, s->keep, opts);
    fclose(f);
    snprintf(cmd, sizeof(cmd), "schtasks /create /tn \"%s\" /tr \"\\\"%s\\\"\" /sc %s%s%s /st %s%s /ru SYSTEM%s", task, cmdf,
             s->weekday < 0 ? "daily" : "weekly", s->weekday < 0 ? "" : " /d ", s->weekday < 0 ? "" : days[s->weekday],
             s->at, vista ? "" : ":00", vista ? " /rl HIGHEST /f" : "");
#ifdef _WIN32
    r = run_hidden(cmd);
#else
    printf("[teste] %s\n", cmd);
    r = 0;
#endif
    if (r != 0) { printf("O Agendador de Tarefas recusou o agendamento (codigo %d).\n", r); return -1; }
    printf("Backup automatico agendado: \"%s\", %s as %s.\n"
           "  Completo a cada %d dias, incrementais nos outros dias; mantem as %d series mais recentes.\n"
           "  Imagens em: %s%s-AAAA-MM-DD_HHMM.hdc   Historico: %shdclone-auto.log\n"
           "  O disco de destino precisa estar conectado no horario.\n",
           task, s->weekday < 0 ? "todo dia" : "toda semana", s->at, s->full_every, s->keep, dir, base, dir);
    return 0;
}

/* hdclone schedule <disco> <pasta\nome> --at HH:MM [--weekly DIA] ... | --remove */
#ifdef HDCLONE_GUI
__attribute__((unused))
#endif
static void cmd_schedule(const char *disk, const char *prefix, const char *at, const char *weekly, int full_every,
                         int keep, int remove_it, Opts *o)
{
    static const char *pt[] = {"dom", "seg", "ter", "qua", "qui", "sex", "sab"};
    Sched s;
    int h = -1, mi = -1, i;
    if (remove_it) { schedule_task(disk, prefix, NULL, o); return; }
    memset(&s, 0, sizeof(s));
    if (!at || sscanf(at, "%d:%d", &h, &mi) != 2 || h < 0 || h > 23 || mi < 0 || mi > 59)
        die("informe o horario: --at HH:MM (ex.: --at 22:00)");
    snprintf(s.at, sizeof(s.at), "%02d:%02d", h, mi);
    s.weekday = -1;
    if (weekly) {
        for (i = 0; i < 7; i++)
            if (!strncmp(weekly, pt[i], 3)) s.weekday = i;
        if (s.weekday < 0) die("--weekly: dom, seg, ter, qua, qui, sex ou sab");
    }
    s.full_every = full_every >= 0 ? full_every : 30;
    s.keep = keep > 0 ? keep : 2;
    if (schedule_task(disk, prefix, &s, o) != 0) die("agendamento nao criado");
}
