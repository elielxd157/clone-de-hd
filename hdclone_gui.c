/*
 * hdclone-gui - interface grafica do hdclone (Windows XP ate Windows 11).
 *
 * Reaproveita todo o nucleo de hdclone.c. A operacao roda numa thread
 * separada; mensagens, progresso e erros chegam a janela via PostMessage.
 */

#define UNICODE
#define _UNICODE
#define HDCLONE_GUI
#include "hdclone.c"
#include <setjmp.h>
#include <stdarg.h>
#include <wchar.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>
#include <shlobj.h>

#define APP_TITLE L"hdclone - Clone de HD"

enum {
    ID_MODE_BACKUP = 100, ID_MODE_RESTORE, ID_MODE_VERIFY, ID_MODE_EXPLORE, ID_KEEPSYS,
    ID_MODE_CLONE, ID_TARGET, ID_VERIFY, ID_HWFIX, ID_SKIPRP, ID_SELFTEST,
    ID_LBL_DISK, ID_REFRESH, ID_LIST,
    ID_LBL_IMG, ID_PATH, ID_BROWSE, ID_IMGINFO,
    ID_GRP_OPT, ID_LBL_COMP, ID_COMP, ID_SPLIT, ID_RAW, ID_ZEROFREE, ID_VSS,
    ID_START, ID_CANCEL, ID_PROGRESS, ID_STATUS, ID_LOG, ID_GRP_MODE, ID_INCR, ID_BASE, ID_BASEBR, ID_ALIGN, ID_EXPAND, ID_SCHED, ID_LBL_PART, ID_PART, ID_MERGE
};

#define WM_APP_LOG (WM_APP + 1)
#define WM_APP_PROG (WM_APP + 2)
#define WM_APP_DONE (WM_APP + 3)

#define MODE_BACKUP 0
#define MODE_RESTORE 1
#define MODE_VERIFY 2
#define MODE_EXPLORE 3
#define MODE_CLONE 4
#define MODE_SELFTEST 5 /* nao e um modo da tela: so o trabalho do botao Autoteste */
#define MODE_MERGE 6    /* botao "Juntar incrementais" (modo Verificar) */

typedef struct {
    int mode;
    char disk[16];
    char path[MAX_PATH * 2];
    char base[MAX_PATH * 2]; /* backup incremental: imagem base; juntar: imagem nova */
    int delete_old;          /* juntar: apagar a cadeia antiga depois de conferir */
    Opts o;
} Job;

typedef struct {
    u64 done, total;
    double speed;
    unsigned long eta;
} Prog;

static HWND g_hwnd, g_list, g_log, g_prog, g_status, g_path, g_imginfo, g_comp, g_target, g_base, g_part;
static HFONT g_font, g_bold;
static int g_mode = MODE_BACKUP;
static int g_running, g_close_after, g_job_sysdisk;
static DiskInfo g_disks[32];
static int g_ndisks;
static Job g_job;
static jmp_buf g_jmp;
static char g_errmsg[600];
static double g_scale = 1.0;
static HWND g_notify;            /* janela que recebe o progresso */
static HWND g_xw;                /* janela "Recuperar arquivos" */
static VolInfo g_vols[32];       /* particoes NTFS da imagem aberta para explorar */
static int g_nvols;
static void open_explorer(void);

/* ------------------------------------------------------------------ */
/* ganchos chamados pelo nucleo (na thread de trabalho)                */
/* ------------------------------------------------------------------ */

static void ui_log(const char *fmt, ...)
{
    char a[4096], b[8192];
    int i, j = 0, n;
    wchar_t *w;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(a, sizeof(a), fmt, ap);
    va_end(ap);
    for (i = 0; a[i] && j < (int)sizeof(b) - 2; i++) { /* \n -> \r\n para o controle EDIT */
        if (a[i] == '\r') continue;
        if (a[i] == '\n') b[j++] = '\r';
        b[j++] = a[i];
    }
    b[j] = 0;
    n = MultiByteToWideChar(CP_ACP, 0, b, -1, NULL, 0);
    w = malloc(n * sizeof(wchar_t));
    if (!w) return;
    MultiByteToWideChar(CP_ACP, 0, b, -1, w, n);
    PostMessageW(g_hwnd, WM_APP_LOG, 0, (LPARAM)w);
}

static void ui_progress(u64 done, u64 total, double speed, unsigned long eta)
{
    Prog *p = malloc(sizeof(Prog));
    if (!p) return;
    p->done = done;
    p->total = total;
    p->speed = speed;
    p->eta = eta;
    PostMessageW(g_notify ? g_notify : g_hwnd, WM_APP_PROG, 0, (LPARAM)p);
}

static void ui_fatal(const char *msg)
{
    strncpy(g_errmsg, msg, sizeof(g_errmsg) - 1);
    ui_log("\nERRO: %s\n", msg);
    cleanup_all();
    longjmp(g_jmp, 1);
}

static DWORD WINAPI worker(LPVOID arg)
{
    Job *j = arg;
    int ok = 0;
    g_errmsg[0] = 0;
    if (setjmp(g_jmp) == 0) {
        if (j->mode == MODE_BACKUP) cmd_backup(j->disk, j->path, &j->o);
        else if (j->mode == MODE_RESTORE) cmd_restore(j->path, j->disk, &j->o);
        else if (j->mode == MODE_CLONE) cmd_clone(j->disk, j->path, &j->o);
        else if (j->mode == MODE_SELFTEST) cmd_selftest();
        else if (j->mode == MODE_MERGE) cmd_merge(j->path, j->base, &j->o, j->delete_old);
        else if (j->mode == MODE_EXPLORE) {
            printf("Abrindo a imagem para recuperar arquivos...\n");
            open_virtual(j->path);
            g_nvols = image_volumes(&g_vdev, g_vols, 32);
            if (!g_nvols) die("a imagem nao tem particoes NTFS (a recuperacao de arquivos funciona com NTFS)");
            printf("\n%d particao(oes) NTFS encontrada(s).\n", g_nvols);
        } else cmd_verify(j->path);
        ok = 1;
    }
    PostMessageW(g_hwnd, WM_APP_DONE, ok, 0);
    return 0;
}

/* ------------------------------------------------------------------ */
/* utilitarios da interface                                            */
/* ------------------------------------------------------------------ */

static int S(int v) { return (int)(v * g_scale + 0.5); }

static HWND ctl(const wchar_t *cls, const wchar_t *txt, DWORD style, int x, int y, int w, int h, int id)
{
    return CreateWindowExW(!wcscmp(cls, L"EDIT") || !wcscmp(cls, WC_LISTVIEWW) ? WS_EX_CLIENTEDGE : 0,
                           cls, txt, WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | style, S(x), S(y), S(w), S(h),
                           g_hwnd, (HMENU)(INT_PTR)id, GetModuleHandleW(NULL), NULL);
}

static void fmt_sizew(u64 b, wchar_t *out)
{
    char t[32];
    fmt_size(b, t);
    MultiByteToWideChar(CP_ACP, 0, t, -1, out, 32);
}

static void msgbox(const wchar_t *txt, UINT icon)
{
    MessageBoxW(g_hwnd, txt, APP_TITLE, MB_OK | icon);
}

/* caminho da caixa de texto convertido para ANSI (o nucleo usa APIs "A") */
static int get_path(char *out, int n)
{
    wchar_t w[MAX_PATH * 2];
    BOOL bad = FALSE;
    GetWindowTextW(g_path, w, MAX_PATH * 2);
    /* tira espacos e aspas das pontas */
    {
        wchar_t *p = w, *e;
        while (*p == L' ' || *p == L'"') p++;
        e = p + wcslen(p);
        while (e > p && (e[-1] == L' ' || e[-1] == L'"')) *--e = 0;
        memmove(w, p, (wcslen(p) + 1) * sizeof(wchar_t));
    }
    if (!w[0]) return 0;
    WideCharToMultiByte(CP_ACP, 0, w, -1, out, n, NULL, &bad);
    if (bad) {
        msgbox(L"O caminho do arquivo contém caracteres não suportados.\n"
               L"Use uma pasta/nome de arquivo sem caracteres especiais.", MB_ICONERROR);
        return 0;
    }
    return 1;
}

/* le o cabecalho da imagem sem abortar (para mostrar informacoes) */
static int peek_header(const char *path, Hdr *h)
{
    HANDLE f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    u8 b[HDR_SIZE];
    DWORD r = 0;
    if (f == INVALID_HANDLE_VALUE) return -1;
    ReadFile(f, b, HDR_SIZE, &r, NULL);
    CloseHandle(f);
    if (r != HDR_SIZE) return -2;
    if (hdr_parse(b, h) == NULL) return 0;
    return memcmp(b, "HDCLONE", 8) == 0 && le32(b + 508) == (u32)crc32(0, b, 508) && le32(b + 8) > 3 ? -3 : -2;
}

/* modo Restaurar: lista "disco inteiro" + cada particao da imagem (so se a imagem tem indice) */
static char g_part_path[MAX_PATH * 2] = "\1";
static void fill_parts(const char *path)
{
    static ImgSrc is;
    PTable *t;
    jmp_buf jb;
    Hdr h;
    if (!strcmp(path, g_part_path)) return;
    snprintf(g_part_path, sizeof(g_part_path), "%s", path);
    SendMessageW(g_part, CB_RESETCONTENT, 0, 0);
    SendMessageW(g_part, CB_ADDSTRING, 0, (LPARAM)L"Disco inteiro (todas as partições)");
    SendMessageW(g_part, CB_SETCURSEL, 0, 0);
    if (g_running || peek_header(path, &h) != 0 || !(t = malloc(sizeof(PTable)))) return;
    {
        Img m;
        u8 *raw = NULL;
        int ok = img_open(&m, path, 0, 0) == 0;
        if (ok) { ok = idx_read(&m, path, h.nchunks, &raw, NULL) == 0; img_close_part(&m); }
        free(raw);
        if (!ok) { free(t); return; } /* sem indice: abrir levaria muito tempo */
    }
    g_quiet = 1;
    g_die_jmp = &jb;
    if (setjmp(jb) == 0) {
        Dev v;
        int i;
        imgsrc_init(&is, path, 0);
        memset(&v, 0, sizeof(v));
        v.src = &is;
        v.size = is.h.size;
        v.sector = is.h.sector;
        v.disknum = -1;
        if (list_parts(&v, t) == 0)
            for (i = 0; i < t->n; i++) {
                wchar_t w[200], sz[32], fs[16];
                fmt_sizew(t->p[i].len, sz);
                MultiByteToWideChar(CP_ACP, 0, fs_name_at(&v, t->p[i].start), -1, fs, 16);
                swprintf(w, 200, L"Só a partição %d:  %ls  %ls  (em %llu MB)", i + 1, fs, sz,
                         (unsigned long long)(t->p[i].start >> 20));
                SendMessageW(g_part, CB_ADDSTRING, 0, (LPARAM)w);
            }
        imgsrc_close_s(&is);
    }
    g_die_jmp = NULL;
    g_quiet = 0;
    free(t);
}

static void update_imginfo(void)
{
    char path[MAX_PATH * 2];
    wchar_t t[400], sz[32], dt[64] = L"?";
    Hdr h;
    int r;
    if (g_mode == MODE_BACKUP) { SetWindowTextW(g_imginfo, L""); return; }
    if (g_mode == MODE_CLONE) {
        SetWindowTextW(g_imginfo, L"O destino pode ser maior ou menor que a origem (se os dados couberem).");
        return;
    }
    {   /* sem caixas de erro aqui: le o texto direto */
        wchar_t w[MAX_PATH * 2];
        GetWindowTextW(g_path, w, MAX_PATH * 2);
        if (!w[0]) { SetWindowTextW(g_imginfo, L""); return; }
        WideCharToMultiByte(CP_ACP, 0, w, -1, path, sizeof(path), NULL, NULL);
    }
    if (g_mode == MODE_RESTORE) fill_parts(path);
    r = peek_header(path, &h);
    if (r == -1) { SetWindowTextW(g_imginfo, L"Arquivo não encontrado."); return; }
    if (r == -2) { SetWindowTextW(g_imginfo, L"Este arquivo não é uma imagem do hdclone válida."); return; }
    if (r == -3) { SetWindowTextW(g_imginfo, L"Imagem criada por uma versão mais nova do hdclone: atualize o programa."); return; }
    fmt_sizew(h.size, sz);
    {
        time_t tt = (time_t)h.created;
        struct tm *tm = localtime(&tt);
        if (tm) wcsftime(dt, 64, L"%d/%m/%Y %H:%M", tm);
    }
    if (h.flags & HF_INCR) {
        wchar_t pn[260];
        MultiByteToWideChar(CP_ACP, 0, h.pname, -1, pn, 260);
        swprintf(t, 400, L"Incremental de %ls (disco de %ls, criada em %ls). Precisa de \"%ls\" na mesma pasta.",
                 pn, sz, dt, pn);
    } else
        swprintf(t, 400, L"Imagem de um disco de %ls, criada em %ls (%ls, %ls).", sz, dt,
                 (h.flags & 1) ? L"somente dados usados" : L"setor a setor",
                 h.version >= 2 ? L"zstd" : L"zlib");
    SetWindowTextW(g_imginfo, t);
}

static void refresh_disks(void)
{
    int n, sysd = system_disk(), sel = -1, i;
    LVITEMW it;
    HCURSOR old = SetCursor(LoadCursor(NULL, IDC_WAIT));
    ListView_DeleteAllItems(g_list);
    SendMessageW(g_target, CB_RESETCONTENT, 0, 0);
    g_ndisks = 0;
    for (n = 0; n < 32; n++) {
        DiskInfo *d = &g_disks[g_ndisks];
        wchar_t t[160];
        if (disk_info(n, sysd, d) != 0) continue;
        memset(&it, 0, sizeof(it));
        it.mask = LVIF_TEXT | LVIF_PARAM;
        it.iItem = g_ndisks;
        it.lParam = g_ndisks;
        swprintf(t, 160, L"Disco %d", n);
        it.pszText = t;
        i = (int)SendMessageW(g_list, LVM_INSERTITEMW, 0, (LPARAM)&it);
        fmt_sizew(d->size, t);
        ListView_SetItemText(g_list, i, 1, t);
        MultiByteToWideChar(CP_ACP, 0, d->model[0] ? d->model : "(desconhecido)", -1, t, 160);
        ListView_SetItemText(g_list, i, 2, t);
        MultiByteToWideChar(CP_ACP, 0, d->letters[0] ? d->letters : "-", -1, t, 160);
        ListView_SetItemText(g_list, i, 3, t);
        ListView_SetItemText(g_list, i, 4, d->is_system ? L"Windows em uso" : L"");
        {
            wchar_t c[300], sz[32], md[160], lt[160];
            int k;
            fmt_sizew(d->size, sz);
            MultiByteToWideChar(CP_ACP, 0, d->model[0] ? d->model : "(desconhecido)", -1, md, 160);
            MultiByteToWideChar(CP_ACP, 0, d->letters[0] ? d->letters : "-", -1, lt, 160);
            swprintf(c, 300, L"Disco %d  -  %ls  -  %ls  (%ls)%ls", n, sz, md, lt, d->is_system ? L"  [Windows em uso]" : L"");
            k = (int)SendMessageW(g_target, CB_ADDSTRING, 0, (LPARAM)c);
            SendMessageW(g_target, CB_SETITEMDATA, k, g_ndisks);
        }
        g_ndisks++;
    }
    SetCursor(old);
    (void)sel;
    if (!g_ndisks)
        ui_log("Nenhum disco encontrado. Execute o programa como Administrador.\n");
}

static DiskInfo *selected_disk(void)
{
    int i = ListView_GetNextItem(g_list, -1, LVNI_SELECTED);
    LVITEMW it;
    if (i < 0) return NULL;
    memset(&it, 0, sizeof(it));
    it.mask = LVIF_PARAM;
    it.iItem = i;
    SendMessageW(g_list, LVM_GETITEMW, 0, (LPARAM)&it);
    return &g_disks[it.lParam];
}

static void set_mode(int m)
{
    static const wchar_t *lbl_disk[] = {
        L"1.  Escolha o disco de ORIGEM (o que será copiado):",
        L"2.  Escolha o disco de DESTINO (será totalmente apagado!):",
        L"(não é necessário escolher disco para verificar)",
        L"(não é necessário escolher disco para recuperar arquivos)",
        L"1.  Escolha o disco de ORIGEM (o que será copiado):"};
    static const wchar_t *lbl_img[] = {
        L"2.  Onde salvar a imagem:",
        L"1.  Arquivo de imagem a restaurar (.hdc):",
        L"Arquivo de imagem a verificar (.hdc):",
        L"Imagem (.hdc) de onde recuperar arquivos:",
        L"2.  Disco de DESTINO (será totalmente apagado!):"};
    int bk = m == MODE_BACKUP, rs = m == MODE_RESTORE, cl = m == MODE_CLONE;
    g_mode = m;
    SetDlgItemTextW(g_hwnd, ID_LBL_DISK, lbl_disk[m]);
    SetDlgItemTextW(g_hwnd, ID_LBL_IMG, lbl_img[m]);
    EnableWindow(g_list, bk || rs || cl);
    EnableWindow(GetDlgItem(g_hwnd, ID_REFRESH), bk || rs || cl);
    ShowWindow(g_path, cl ? SW_HIDE : SW_SHOW);
    ShowWindow(GetDlgItem(g_hwnd, ID_BROWSE), cl ? SW_HIDE : SW_SHOW);
    ShowWindow(g_target, cl ? SW_SHOW : SW_HIDE);
    EnableWindow(g_target, cl);
    EnableWindow(g_comp, bk);
    EnableWindow(GetDlgItem(g_hwnd, ID_LBL_COMP), bk);
    EnableWindow(GetDlgItem(g_hwnd, ID_SPLIT), bk);
    EnableWindow(GetDlgItem(g_hwnd, ID_RAW), bk || cl);
    EnableWindow(GetDlgItem(g_hwnd, ID_ZEROFREE), rs || cl);
    EnableWindow(GetDlgItem(g_hwnd, ID_VSS), bk || cl);
    EnableWindow(GetDlgItem(g_hwnd, ID_KEEPSYS), bk || cl);
    EnableWindow(GetDlgItem(g_hwnd, ID_VERIFY), bk || cl || rs);
    SetDlgItemTextW(g_hwnd, ID_VERIFY, rs ? L"Verificar a imagem antes de apagar o disco"
                                          : L"Verificar ao terminar (lê tudo de volta)");
    EnableWindow(GetDlgItem(g_hwnd, ID_HWFIX), rs || cl);
    EnableWindow(GetDlgItem(g_hwnd, ID_SKIPRP), bk || cl);
    EnableWindow(GetDlgItem(g_hwnd, ID_INCR), bk);
    /* mesma linha: "Incremental" no backup, "Alinhar" na restauracao e no clone */
    ShowWindow(GetDlgItem(g_hwnd, ID_INCR), bk ? SW_SHOW : SW_HIDE);
    ShowWindow(g_base, bk ? SW_SHOW : SW_HIDE);
    ShowWindow(GetDlgItem(g_hwnd, ID_BASEBR), bk ? SW_SHOW : SW_HIDE);
    ShowWindow(GetDlgItem(g_hwnd, ID_ALIGN), bk ? SW_HIDE : SW_SHOW);
    EnableWindow(GetDlgItem(g_hwnd, ID_ALIGN), rs || cl);
    ShowWindow(GetDlgItem(g_hwnd, ID_EXPAND), bk ? SW_HIDE : SW_SHOW);
    EnableWindow(GetDlgItem(g_hwnd, ID_EXPAND), rs || cl);
    /* ultima linha: agendar (backup), particao (restaurar), juntar (verificar) */
    ShowWindow(GetDlgItem(g_hwnd, ID_SCHED), bk ? SW_SHOW : SW_HIDE);
    EnableWindow(GetDlgItem(g_hwnd, ID_SCHED), bk);
    ShowWindow(GetDlgItem(g_hwnd, ID_LBL_PART), rs ? SW_SHOW : SW_HIDE);
    ShowWindow(g_part, rs ? SW_SHOW : SW_HIDE);
    EnableWindow(g_part, rs);
    ShowWindow(GetDlgItem(g_hwnd, ID_MERGE), m == MODE_VERIFY ? SW_SHOW : SW_HIDE);
    EnableWindow(GetDlgItem(g_hwnd, ID_MERGE), m == MODE_VERIFY);
    EnableWindow(g_base, bk && IsDlgButtonChecked(g_hwnd, ID_INCR) == BST_CHECKED);
    EnableWindow(GetDlgItem(g_hwnd, ID_BASEBR), bk && IsDlgButtonChecked(g_hwnd, ID_INCR) == BST_CHECKED);
    SetDlgItemTextW(g_hwnd, ID_START, bk   ? L"Iniciar backup"
                                      : rs ? L"Iniciar restauração"
                                      : cl ? L"Iniciar clone"
                                      : m == MODE_VERIFY ? L"Verificar"
                                                         : L"Abrir imagem");
    update_imginfo();
}

static void set_running(int r)
{
    int ids[] = {ID_MODE_BACKUP, ID_MODE_RESTORE, ID_MODE_VERIFY, ID_MODE_EXPLORE, ID_MODE_CLONE, ID_PATH, ID_BROWSE, ID_START,
                 ID_SELFTEST};
    int i;
    g_running = r;
    for (i = 0; i < (int)(sizeof(ids) / sizeof(ids[0])); i++) EnableWindow(GetDlgItem(g_hwnd, ids[i]), !r);
    EnableWindow(GetDlgItem(g_hwnd, ID_CANCEL), r);
    if (r) {
        EnableWindow(g_list, FALSE);
        EnableWindow(GetDlgItem(g_hwnd, ID_REFRESH), FALSE);
        EnableWindow(g_comp, FALSE);
        EnableWindow(GetDlgItem(g_hwnd, ID_SPLIT), FALSE);
        EnableWindow(GetDlgItem(g_hwnd, ID_RAW), FALSE);
        EnableWindow(GetDlgItem(g_hwnd, ID_ZEROFREE), FALSE);
        EnableWindow(GetDlgItem(g_hwnd, ID_VSS), FALSE);
        EnableWindow(GetDlgItem(g_hwnd, ID_KEEPSYS), FALSE);
        EnableWindow(GetDlgItem(g_hwnd, ID_VERIFY), FALSE);
        EnableWindow(GetDlgItem(g_hwnd, ID_HWFIX), FALSE);
        EnableWindow(GetDlgItem(g_hwnd, ID_SKIPRP), FALSE);
        EnableWindow(GetDlgItem(g_hwnd, ID_INCR), FALSE);
        EnableWindow(g_base, FALSE);
        EnableWindow(GetDlgItem(g_hwnd, ID_BASEBR), FALSE);
        EnableWindow(GetDlgItem(g_hwnd, ID_ALIGN), FALSE);
        EnableWindow(GetDlgItem(g_hwnd, ID_EXPAND), FALSE);
        EnableWindow(GetDlgItem(g_hwnd, ID_SCHED), FALSE);
        EnableWindow(g_part, FALSE);
        EnableWindow(GetDlgItem(g_hwnd, ID_MERGE), FALSE);
        EnableWindow(g_target, FALSE);
    } else {
        set_mode(g_mode);
        SetWindowTextW(g_hwnd, APP_TITLE);
    }
}

static void browse(void)
{
    wchar_t file[MAX_PATH * 2] = L"";
    OPENFILENAMEW of;
    BOOL ok;
    GetWindowTextW(g_path, file, MAX_PATH * 2);
    memset(&of, 0, sizeof(of));
    of.lStructSize = OPENFILENAME_SIZE_VERSION_400W; /* tamanho compativel com XP */
    of.hwndOwner = g_hwnd;
    of.lpstrFilter = L"Imagens do hdclone (*.hdc)\0*.hdc\0Todos os arquivos (*.*)\0*.*\0";
    of.lpstrFile = file;
    of.nMaxFile = MAX_PATH * 2;
    of.lpstrDefExt = L"hdc";
    if (g_mode == MODE_BACKUP) {
        of.lpstrTitle = L"Salvar imagem do disco como";
        of.Flags = OFN_PATHMUSTEXIST | OFN_HIDEREADONLY | OFN_NOCHANGEDIR;
        ok = GetSaveFileNameW(&of);
    } else {
        of.lpstrTitle = L"Abrir imagem do disco";
        of.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY | OFN_NOCHANGEDIR;
        ok = GetOpenFileNameW(&of);
    }
    if (ok) SetWindowTextW(g_path, file);
}

/* backup incremental: escolhe a imagem base e sugere o nome da nova imagem na mesma pasta */
static void browse_base(void)
{
    wchar_t file[MAX_PATH * 2] = L"", cur[MAX_PATH * 2];
    OPENFILENAMEW of;
    GetWindowTextW(g_base, file, MAX_PATH * 2);
    memset(&of, 0, sizeof(of));
    of.lStructSize = OPENFILENAME_SIZE_VERSION_400W;
    of.hwndOwner = g_hwnd;
    of.lpstrFilter = L"Imagens do hdclone (*.hdc)\0*.hdc\0";
    of.lpstrFile = file;
    of.nMaxFile = MAX_PATH * 2;
    of.lpstrTitle = L"Imagem base (o backup anterior deste disco)";
    of.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&of)) return;
    SetWindowTextW(g_base, file);
    GetWindowTextW(g_path, cur, MAX_PATH * 2);
    if (!cur[0] || !_wcsicmp(cur, file)) { /* sugere "<base>-AAAA-MM-DD.hdc" na mesma pasta */
        wchar_t sug[MAX_PATH * 2], *dot;
        SYSTEMTIME st;
        GetLocalTime(&st);
        wcscpy(sug, file);
        dot = wcsrchr(sug, L'.');
        if (dot && dot > wcsrchr(sug, L'\\')) *dot = 0;
        if (wcslen(sug) < MAX_PATH * 2 - 24)
            swprintf(sug + wcslen(sug), 24, L"-%04d-%02d-%02d_%02d%02d.hdc", st.wYear, st.wMonth, st.wDay, st.wHour,
                     st.wMinute);
        SetWindowTextW(g_path, sug);
    }
}

/* backup interrompido? (cabecalho valido, mas sem indice nem rodape no fim) */
static int image_incomplete(const char *path)
{
    Hdr h;
    int k, last = 0;
    i64 sz;
    char nm[620];
    HANDLE f;
    u8 t[64];
    DWORD r = 0;
    LARGE_INTEGER li;
    if (peek_header(path, &h) != 0) return 0;
    for (k = 1; k < 1000 && part_size(path, k) >= 0; k++) last = k;
    if (!last || (sz = part_size(path, last)) < 64) return 1;
    part_name(path, last, nm);
    f = CreateFileA(nm, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return 0;
    li.QuadPart = sz - 64;
    SetFilePointerEx(f, li, NULL, FILE_BEGIN);
    ReadFile(f, t, 64, &r, NULL);
    CloseHandle(f);
    if (r == 64 && (!memcmp(t, "HDCIDX\0\1", 8) || !memcmp(t + 16, "HDCEND", 6))) return 0;
    return 1;
}

static void start(void)
{
    DiskInfo *d = NULL;
    wchar_t t[1200], sz[32], model[160], letters[160];
    int r;

    memset(&g_job, 0, sizeof(g_job));
    g_job.mode = g_mode;
    g_job.o.yes = 1;
    g_job.o.level = 6;
    g_job.o.split = 0;

    if (g_mode == MODE_BACKUP || g_mode == MODE_RESTORE || g_mode == MODE_CLONE) {
        d = selected_disk();
        if (!d) {
            msgbox(g_mode == MODE_RESTORE ? L"Selecione na lista o disco de destino."
                                          : L"Selecione na lista o disco que será copiado.", MB_ICONINFORMATION);
            return;
        }
        sprintf(g_job.disk, "%d", d->num);
        fmt_sizew(d->size, sz);
        MultiByteToWideChar(CP_ACP, 0, d->model[0] ? d->model : "(desconhecido)", -1, model, 160);
        MultiByteToWideChar(CP_ACP, 0, d->letters[0] ? d->letters : "nenhuma", -1, letters, 160);
    }
    if (g_mode != MODE_CLONE && !get_path(g_job.path, sizeof(g_job.path))) {
        if (GetWindowTextLengthW(g_path) == 0)
            msgbox(g_mode == MODE_BACKUP ? L"Informe onde salvar a imagem (botão Procurar...)."
                                         : L"Escolha o arquivo de imagem (botão Procurar...).", MB_ICONINFORMATION);
        return;
    }

    if (g_mode == MODE_BACKUP) {
        /* Rapida/Normal/Maxima = zstd 1/3/9; Compativel = zlib 6 (lido por versoes antigas) */
        static const int lv[] = {1, 3, 9, 6};
        int ci = (int)SendMessageW(g_comp, CB_GETCURSEL, 0, 0);
        if (ci < 0 || ci > 3) ci = 1;
        g_job.o.level = lv[ci];
        g_job.o.compat = ci == 3;
        g_job.o.split = IsDlgButtonChecked(g_hwnd, ID_SPLIT) ? 4000ull * 1024 * 1024 : 0;
        g_job.o.raw = IsDlgButtonChecked(g_hwnd, ID_RAW) == BST_CHECKED;
        g_job.o.no_vss = IsDlgButtonChecked(g_hwnd, ID_VSS) != BST_CHECKED;
        g_job.o.keep_sys = IsDlgButtonChecked(g_hwnd, ID_KEEPSYS) != BST_CHECKED;
        g_job.o.verify = IsDlgButtonChecked(g_hwnd, ID_VERIFY) == BST_CHECKED;
        g_job.o.align = g_mode == MODE_BACKUP ? 0 : IsDlgButtonChecked(g_hwnd, ID_ALIGN) == BST_CHECKED ? 1 : -1;
        g_job.o.skip_restore = IsDlgButtonChecked(g_hwnd, ID_SKIPRP) == BST_CHECKED;
        if (!strchr(g_job.path, '.') || strrchr(g_job.path, '.') < strrchr(g_job.path, '\\')) {
            strcat(g_job.path, ".hdc");
        }
        if (IsDlgButtonChecked(g_hwnd, ID_INCR) == BST_CHECKED) {
            wchar_t w[MAX_PATH * 2];
            Hdr bh;
            BOOL bad = FALSE;
            GetWindowTextW(g_base, w, MAX_PATH * 2);
            if (!w[0]) { msgbox(L"Escolha a imagem base (o backup anterior deste disco): botão \"...\".", MB_ICONINFORMATION); return; }
            WideCharToMultiByte(CP_ACP, 0, w, -1, g_job.base, sizeof(g_job.base), NULL, &bad);
            if (bad || peek_header(g_job.base, &bh) != 0) { msgbox(L"A imagem base não foi encontrada ou não é uma imagem do hdclone.", MB_ICONERROR); return; }
            if (g_job.o.compat) { msgbox(L"O backup incremental não funciona com a compressão \"Compatível com versões antigas\". Escolha outra.", MB_ICONINFORMATION); return; }
            if (bh.size != d->size) { msgbox(L"A imagem base é de outro disco (tamanho diferente). Escolha o backup anterior DESTE disco.", MB_ICONERROR); return; }
            g_job.o.base = g_job.base;
        }
        if (GetFileAttributesA(g_job.path) != INVALID_FILE_ATTRIBUTES) {
            if (image_incomplete(g_job.path) && !d->is_system && !g_job.o.base) {
                int a = MessageBoxW(g_hwnd,
                                    L"Já existe um backup INCOMPLETO neste arquivo (foi interrompido).\n\n"
                                    L"Sim: continuar de onde parou (use só se o disco de origem não foi usado "
                                    L"desde a interrupção).\nNão: apagar e começar do zero.",
                                    APP_TITLE, MB_YESNOCANCEL | MB_ICONQUESTION);
                if (a == IDCANCEL) return;
                g_job.o.resume = a == IDYES;
            } else if (MessageBoxW(g_hwnd, L"O arquivo de imagem já existe. Deseja substituí-lo?", APP_TITLE,
                                   MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES)
                return;
        }
        g_job_sysdisk = d->is_system;
        if (d->is_system && g_job.o.no_vss) {
            if (MessageBoxW(g_hwnd,
                            L"Este é o disco do Windows que está em uso e o VSS está desligado.\n\n"
                            L"A cópia vai funcionar, mas arquivos abertos durante o backup podem "
                            L"ficar inconsistentes na imagem. Recomendado: marque a opção "
                            L"\"Usar VSS\".\n\nContinuar mesmo assim?",
                            APP_TITLE, MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES)
                return;
        }
    } else if (g_mode == MODE_RESTORE) {
        Hdr h;
        wchar_t isz[32];
        r = peek_header(g_job.path, &h);
        if (r != 0) {
            msgbox(r == -1 ? L"Arquivo de imagem não encontrado."
                   : r == -3 ? L"Esta imagem foi criada por uma versão mais nova do hdclone. Atualize o programa."
                             : L"Este arquivo não é uma imagem do hdclone válida.",
                   MB_ICONERROR);
            return;
        }
        fmt_sizew(h.size, isz);
        g_job.o.part = (int)SendMessageW(g_part, CB_GETCURSEL, 0, 0);
        if (g_job.o.part < 0) g_job.o.part = 0;
        g_job.o.no_expand = IsDlgButtonChecked(g_hwnd, ID_EXPAND) != BST_CHECKED;
        if (d->is_system && !g_job.o.part) {
            msgbox(L"Não é possível restaurar sobre o disco do Windows que está em uso.\n\n"
                   L"Para restaurar o disco do sistema, inicie o computador por um pendrive "
                   L"WinPE / Hiren's BootCD PE e execute o hdclone a partir dele.", MB_ICONERROR);
            return;
        }
        g_job.o.zero_free = IsDlgButtonChecked(g_hwnd, ID_ZEROFREE) == BST_CHECKED;
        g_job.o.hwfix = IsDlgButtonChecked(g_hwnd, ID_HWFIX) == BST_CHECKED;
        g_job.o.verify = IsDlgButtonChecked(g_hwnd, ID_VERIFY) == BST_CHECKED;
        g_job.o.align = g_mode == MODE_BACKUP ? 0 : IsDlgButtonChecked(g_hwnd, ID_ALIGN) == BST_CHECKED ? 1 : -1;
        if (g_job.o.part) {
            wchar_t pl[200];
            SendMessageW(g_part, CB_GETLBTEXT, g_job.o.part, (LPARAM)pl);
            swprintf(t, 1200,
                     L"ATENÇÃO: a partição abaixo do disco %d será APAGADA e substituída pela da imagem:\n\n"
                     L"    %ls\n\n    Disco %d  -  %ls\n    %ls\n\n"
                     L"O resto do disco não é alterado. O disco precisa ter uma partição na mesma posição "
                     L"(o hdclone confere antes de gravar).\n\nTem certeza que deseja continuar?",
                     d->num, pl, d->num, sz, model);
            if (MessageBoxW(g_hwnd, t, APP_TITLE, MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES) return;
            goto go;
        }
        swprintf(t, 1200,
                 L"ATENÇÃO: TODOS OS DADOS DO DISCO ABAIXO SERÃO APAGADOS!\n\n"
                 L"    Disco %d  -  %ls\n    %ls\n    Unidades: %ls\n\n"
                 L"Ele será substituído pela imagem (disco original de %ls).\n%ls"
                 L"Esta operação não pode ser desfeita.\n\nTem certeza que deseja continuar?",
                 d->num, sz, model, letters, isz,
                 d->size < h.size
                     ? L"\nO disco de destino é MENOR que o original: a última partição será reduzida, "
                       L"se os dados couberem. O hdclone confere isso antes de gravar; se não couber, "
                       L"ele avisa o tamanho mínimo e o disco não é alterado.\n\n"
                     : d->size > h.size + 16 * MIB && !g_job.o.no_expand
                     ? L"\nO disco de destino é MAIOR: a última partição (NTFS) será aumentada para usar o "
                       L"disco todo.\n\n"
                     : L"");
        if (MessageBoxW(g_hwnd, t, APP_TITLE, MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES) return;
    } else if (g_mode == MODE_CLONE) {
        int ti = (int)SendMessageW(g_target, CB_GETCURSEL, 0, 0);
        DiskInfo *tg;
        wchar_t tsz[32], tmodel[160], tlet[160];
        if (ti < 0) { msgbox(L"Escolha o disco de DESTINO na lista abaixo da lista de discos.", MB_ICONINFORMATION); return; }
        tg = &g_disks[SendMessageW(g_target, CB_GETITEMDATA, ti, 0)];
        if (tg->num == d->num) { msgbox(L"Origem e destino são o mesmo disco.", MB_ICONERROR); return; }
        if (tg->is_system) {
            msgbox(L"O disco de destino é o disco do Windows que está em uso: não é possível gravar nele.",
                   MB_ICONERROR);
            return;
        }
        sprintf(g_job.path, "%d", tg->num);
        g_job.o.raw = IsDlgButtonChecked(g_hwnd, ID_RAW) == BST_CHECKED;
        g_job.o.no_vss = IsDlgButtonChecked(g_hwnd, ID_VSS) != BST_CHECKED;
        g_job.o.keep_sys = IsDlgButtonChecked(g_hwnd, ID_KEEPSYS) != BST_CHECKED;
        g_job.o.verify = IsDlgButtonChecked(g_hwnd, ID_VERIFY) == BST_CHECKED;
        g_job.o.align = g_mode == MODE_BACKUP ? 0 : IsDlgButtonChecked(g_hwnd, ID_ALIGN) == BST_CHECKED ? 1 : -1;
        g_job.o.zero_free = IsDlgButtonChecked(g_hwnd, ID_ZEROFREE) == BST_CHECKED;
        g_job.o.hwfix = IsDlgButtonChecked(g_hwnd, ID_HWFIX) == BST_CHECKED;
        g_job.o.skip_restore = IsDlgButtonChecked(g_hwnd, ID_SKIPRP) == BST_CHECKED;
        g_job.o.no_expand = IsDlgButtonChecked(g_hwnd, ID_EXPAND) != BST_CHECKED;
        g_job_sysdisk = d->is_system;
        fmt_sizew(tg->size, tsz);
        MultiByteToWideChar(CP_ACP, 0, tg->model[0] ? tg->model : "(desconhecido)", -1, tmodel, 160);
        MultiByteToWideChar(CP_ACP, 0, tg->letters[0] ? tg->letters : "nenhuma", -1, tlet, 160);
        swprintf(t, 1200,
                 L"ATENÇÃO: TODOS OS DADOS DO DISCO DE DESTINO SERÃO APAGADOS!\n\n"
                 L"Origem:   Disco %d  -  %ls  -  %ls\n"
                 L"Destino:  Disco %d  -  %ls  -  %ls\n               Unidades: %ls\n\n%ls"
                 L"Esta operação não pode ser desfeita.\n\nTem certeza que deseja continuar?",
                 d->num, sz, model, tg->num, tsz, tmodel, tlet,
                 tg->size < d->size
                     ? L"O destino é MENOR que a origem: a última partição será reduzida, se os dados "
                       L"couberem. O hdclone confere isso antes de gravar; se não couber, ele avisa o "
                       L"tamanho mínimo e o disco não é alterado.\n\n"
                     : L"");
        if (MessageBoxW(g_hwnd, t, APP_TITLE, MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES) return;
    } else if (g_mode == MODE_EXPLORE) {
        Hdr h;
        r = peek_header(g_job.path, &h);
        if (r != 0) {
            msgbox(r == -1 ? L"Arquivo de imagem não encontrado."
                   : r == -3 ? L"Esta imagem foi criada por uma versão mais nova do hdclone. Atualize o programa."
                             : L"Este arquivo não é uma imagem do hdclone válida.",
                   MB_ICONERROR);
            return;
        }
    }

go:
    SetWindowTextW(g_log, L"");
    SendMessageW(g_prog, PBM_SETPOS, 0, 0);
    SetWindowTextW(g_status, L"Iniciando...");
    g_cancel = 0;
    set_running(1);
    {
        DWORD tid;
        HANDLE th = CreateThread(NULL, 0, worker, &g_job, 0, &tid);
        if (!th) { set_running(0); msgbox(L"Não foi possível iniciar a operação.", MB_ICONERROR); return; }
        CloseHandle(th);
    }
}

/* modo Verificar: juntar a cadeia de incrementais numa imagem completa */
static void start_merge(void)
{
    Hdr h;
    wchar_t file[MAX_PATH * 2], *dot;
    OPENFILENAMEW of;
    BOOL bad = FALSE;
    int a;
    if (g_running) return;
    if (!get_path(g_job.path, sizeof(g_job.path))) { msgbox(L"Escolha a imagem (a última incremental da série).", MB_ICONINFORMATION); return; }
    if (peek_header(g_job.path, &h) != 0) { msgbox(L"Este arquivo não é uma imagem do hdclone válida.", MB_ICONERROR); return; }
    if (!(h.flags & HF_INCR)) { msgbox(L"Esta imagem não é incremental: ela já é uma imagem completa.", MB_ICONINFORMATION); return; }
    GetWindowTextW(g_path, file, MAX_PATH * 2);
    dot = wcsrchr(file, L'.');
    if (dot && dot > wcsrchr(file, L'\\')) *dot = 0;
    if (wcslen(file) < MAX_PATH * 2 - 16) wcscat(file, L"-completa.hdc");
    memset(&of, 0, sizeof(of));
    of.lStructSize = OPENFILENAME_SIZE_VERSION_400W;
    of.hwndOwner = g_hwnd;
    of.lpstrFilter = L"Imagens do hdclone (*.hdc)\0*.hdc\0";
    of.lpstrFile = file;
    of.nMaxFile = MAX_PATH * 2;
    of.lpstrDefExt = L"hdc";
    of.lpstrTitle = L"Salvar a imagem completa como";
    of.Flags = OFN_PATHMUSTEXIST | OFN_HIDEREADONLY | OFN_NOCHANGEDIR | OFN_OVERWRITEPROMPT;
    if (!GetSaveFileNameW(&of)) return;
    {
        char p0[MAX_PATH * 2];
        int jmode = g_mode;
        snprintf(p0, sizeof(p0), "%s", g_job.path);
        memset(&g_job, 0, sizeof(g_job));
        g_job.mode = MODE_MERGE;
        (void)jmode;
        snprintf(g_job.path, sizeof(g_job.path), "%s", p0);
    }
    WideCharToMultiByte(CP_ACP, 0, file, -1, g_job.base, sizeof(g_job.base), NULL, &bad);
    if (bad) { msgbox(L"O nome do arquivo contém caracteres não suportados.", MB_ICONERROR); return; }
    a = MessageBoxW(g_hwnd,
                    L"A imagem completa nova não depende das antigas.\n\n"
                    L"Apagar a série antiga (completa + incrementais) depois que a nova for conferida?\n\n"
                    L"Sim: apaga depois de conferir.   Não: mantém as antigas.",
                    APP_TITLE, MB_YESNOCANCEL | MB_ICONQUESTION | MB_DEFBUTTON2);
    if (a == IDCANCEL) return;
    g_job.delete_old = a == IDYES;
    g_job.o.verify = 1;
    g_job.o.split = IsDlgButtonChecked(g_hwnd, ID_SPLIT) ? 4000ull * 1024 * 1024 : 0;
    g_job.o.yes = 1;
    SetWindowTextW(g_log, L"");
    SendMessageW(g_prog, PBM_SETPOS, 0, 0);
    SetWindowTextW(g_status, L"Juntando imagens...");
    g_cancel = 0;
    set_running(1);
    {
        DWORD tid;
        HANDLE th = CreateThread(NULL, 0, worker, &g_job, 0, &tid);
        if (!th) { set_running(0); return; }
        CloseHandle(th);
    }
}

/* ---- janela "Agendar backup automatico" ---- */
static BOOL CALLBACK set_font_cb(HWND h, LPARAM f);
enum { IDS_FREQ = 900, IDS_DAY, IDS_TIME, IDS_FULL, IDS_KEEP, IDS_VERIFY, IDS_OK, IDS_DEL, IDS_CLOSE };
static HWND g_sw;
static int g_sw_done;
static char g_sw_disk[16], g_sw_prefix[MAX_PATH * 2];

static HWND sctl(const wchar_t *cls, const wchar_t *txt, DWORD style, int x, int y, int w, int h, int id)
{
    return CreateWindowExW(!wcscmp(cls, L"EDIT") ? WS_EX_CLIENTEDGE : 0, cls, txt, WS_CHILD | WS_VISIBLE | style, S(x),
                           S(y), S(w), S(h), g_sw, (HMENU)(INT_PTR)id, GetModuleHandleW(NULL), NULL);
}

static void sched_apply(int remove_it)
{
    static const int fulls[] = {7, 15, 30, 60}, keeps[] = {1, 2, 3, 5}, lv[] = {1, 3, 9, 3};
    Sched sc;
    Opts o;
    wchar_t tw[16];
    char ta[16];
    int h = -1, mi = -1, ci, r;
    memset(&o, 0, sizeof(o));
    memset(&sc, 0, sizeof(sc));
    SetWindowTextW(g_log, L"");
    if (remove_it) {
        schedule_task(g_sw_disk, g_sw_prefix, NULL, &o);
        msgbox(L"Agendamento removido (veja o registro na janela principal).", MB_ICONINFORMATION);
        return;
    }
    GetDlgItemTextW(g_sw, IDS_TIME, tw, 16);
    WideCharToMultiByte(CP_ACP, 0, tw, -1, ta, sizeof(ta), NULL, NULL);
    if (sscanf(ta, "%d:%d", &h, &mi) != 2 || h < 0 || h > 23 || mi < 0 || mi > 59) {
        MessageBoxW(g_sw, L"Hora inválida. Use o formato HH:MM, por exemplo 22:00.", APP_TITLE, MB_ICONERROR);
        return;
    }
    snprintf(sc.at, sizeof(sc.at), "%02d:%02d", h, mi);
    sc.weekday = SendDlgItemMessageW(g_sw, IDS_FREQ, CB_GETCURSEL, 0, 0) == 1
                     ? (int)SendDlgItemMessageW(g_sw, IDS_DAY, CB_GETCURSEL, 0, 0) : -1;
    sc.full_every = fulls[SendDlgItemMessageW(g_sw, IDS_FULL, CB_GETCURSEL, 0, 0) & 3];
    sc.keep = keeps[SendDlgItemMessageW(g_sw, IDS_KEEP, CB_GETCURSEL, 0, 0) & 3];
    ci = (int)SendMessageW(g_comp, CB_GETCURSEL, 0, 0);
    o.level = lv[ci < 0 || ci > 3 ? 1 : ci];
    o.verify = IsDlgButtonChecked(g_sw, IDS_VERIFY) == BST_CHECKED;
    o.skip_restore = IsDlgButtonChecked(g_hwnd, ID_SKIPRP) == BST_CHECKED;
    o.no_vss = IsDlgButtonChecked(g_hwnd, ID_VSS) != BST_CHECKED;
    r = schedule_task(g_sw_disk, g_sw_prefix, &sc, &o);
    if (r == 0) {
        MessageBoxW(g_sw, L"Backup automático agendado!\n\nO primeiro backup será completo; os seguintes, "
                          L"incrementais (só o que mudou). Um completo novo é feito no intervalo escolhido e as "
                          L"séries antigas são apagadas sozinhas.\n\nO disco de destino precisa estar ligado no "
                          L"horário. O histórico fica em hdclone-auto.log, na pasta das imagens.",
                    APP_TITLE, MB_ICONINFORMATION);
        DestroyWindow(g_sw);
    } else {
        MessageBoxW(g_sw, L"Não foi possível agendar. Veja os detalhes no registro da janela principal.", APP_TITLE,
                    MB_ICONERROR);
    }
}

static LRESULT CALLBACK sched_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case IDS_FREQ:
            if (HIWORD(wp) == CBN_SELCHANGE)
                EnableWindow(GetDlgItem(h, IDS_DAY), SendDlgItemMessageW(h, IDS_FREQ, CB_GETCURSEL, 0, 0) == 1);
            return 0;
        case IDS_OK: sched_apply(0); return 0;
        case IDS_DEL: sched_apply(1); return 0;
        case IDS_CLOSE: case IDCANCEL: DestroyWindow(h); return 0;
        }
        break;
    case WM_CLOSE: DestroyWindow(h); return 0;
    case WM_DESTROY: g_sw_done = 1; return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

static void open_schedule(void)
{
    static int registered;
    static const wchar_t *days[] = {L"domingo", L"segunda", L"terça", L"quarta", L"quinta", L"sexta", L"sábado"};
    DiskInfo *d = selected_disk();
    RECT r, mr;
    MSG m;
    wchar_t t[900], wp[MAX_PATH * 2];
    char *dot;
    int i;
    if (g_running) return;
    if (!d) { msgbox(L"Selecione na lista o disco que será copiado.", MB_ICONINFORMATION); return; }
    if (!get_path(g_sw_prefix, sizeof(g_sw_prefix))) {
        msgbox(L"Informe a pasta e o nome das imagens (botão Procurar...), por exemplo E:\\backup\\pc.hdc.", MB_ICONINFORMATION);
        return;
    }
    dot = strrchr(g_sw_prefix, '.');
    if (dot && dot > strrchr(g_sw_prefix, '\\') && !_stricmp(dot, ".hdc")) *dot = 0;
    if (d->is_system) strcpy(g_sw_disk, "sistema");
    else sprintf(g_sw_disk, "%d", d->num);
    if (!registered) {
        WNDCLASSW wc;
        memset(&wc, 0, sizeof(wc));
        wc.lpfnWndProc = sched_proc;
        wc.hInstance = GetModuleHandleW(NULL);
        wc.hIcon = LoadIconW(wc.hInstance, MAKEINTRESOURCEW(1));
        wc.hCursor = LoadCursor(NULL, IDC_ARROW);
        wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
        wc.lpszClassName = L"hdcloneSched";
        RegisterClassW(&wc);
        registered = 1;
    }
    r.left = 0; r.top = 0; r.right = S(470); r.bottom = S(300);
    AdjustWindowRect(&r, WS_CAPTION | WS_SYSMENU, FALSE);
    GetWindowRect(g_hwnd, &mr);
    g_sw_done = 0;
    g_sw = CreateWindowExW(WS_EX_DLGMODALFRAME, L"hdcloneSched", L"Agendar backup automático", WS_POPUP | WS_CAPTION | WS_SYSMENU,
                           mr.left + ((mr.right - mr.left) - (r.right - r.left)) / 2, mr.top + S(120), r.right - r.left,
                           r.bottom - r.top, g_hwnd, NULL, GetModuleHandleW(NULL), NULL);
    if (!g_sw) return;
    MultiByteToWideChar(CP_ACP, 0, g_sw_prefix, -1, wp, MAX_PATH * 2);
    swprintf(t, 900, L"Disco %d%ls  →  %ls-AAAA-MM-DD_HHMM.hdc", d->num, d->is_system ? L" (o do Windows)" : L"", wp);
    sctl(L"STATIC", t, SS_LEFT | SS_PATHELLIPSIS, 12, 10, 446, 18, -1);
    sctl(L"STATIC", L"Quando:", SS_LEFT, 12, 42, 110, 18, -1);
    sctl(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP | WS_VSCROLL, 126, 38, 120, 120, IDS_FREQ);
    SendDlgItemMessageW(g_sw, IDS_FREQ, CB_ADDSTRING, 0, (LPARAM)L"Todo dia");
    SendDlgItemMessageW(g_sw, IDS_FREQ, CB_ADDSTRING, 0, (LPARAM)L"Toda semana");
    SendDlgItemMessageW(g_sw, IDS_FREQ, CB_SETCURSEL, 0, 0);
    sctl(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP | WS_VSCROLL | WS_DISABLED, 254, 38, 100, 200, IDS_DAY);
    for (i = 0; i < 7; i++) SendDlgItemMessageW(g_sw, IDS_DAY, CB_ADDSTRING, 0, (LPARAM)days[i]);
    SendDlgItemMessageW(g_sw, IDS_DAY, CB_SETCURSEL, 5, 0);
    sctl(L"STATIC", L"às", SS_CENTER, 358, 42, 24, 18, -1);
    sctl(L"EDIT", L"22:00", ES_CENTER | WS_TABSTOP, 386, 38, 70, 22, IDS_TIME);
    sctl(L"STATIC", L"Completo novo a cada:", SS_LEFT, 12, 78, 140, 18, -1);
    sctl(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP | WS_VSCROLL, 156, 74, 150, 120, IDS_FULL);
    SendDlgItemMessageW(g_sw, IDS_FULL, CB_ADDSTRING, 0, (LPARAM)L"7 dias");
    SendDlgItemMessageW(g_sw, IDS_FULL, CB_ADDSTRING, 0, (LPARAM)L"15 dias");
    SendDlgItemMessageW(g_sw, IDS_FULL, CB_ADDSTRING, 0, (LPARAM)L"30 dias");
    SendDlgItemMessageW(g_sw, IDS_FULL, CB_ADDSTRING, 0, (LPARAM)L"60 dias");
    SendDlgItemMessageW(g_sw, IDS_FULL, CB_SETCURSEL, 2, 0);
    sctl(L"STATIC", L"(nos outros dias: incremental)", SS_LEFT, 312, 78, 150, 18, -1);
    sctl(L"STATIC", L"Guardar as últimas:", SS_LEFT, 12, 112, 140, 18, -1);
    sctl(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP | WS_VSCROLL, 156, 108, 150, 120, IDS_KEEP);
    SendDlgItemMessageW(g_sw, IDS_KEEP, CB_ADDSTRING, 0, (LPARAM)L"1 série");
    SendDlgItemMessageW(g_sw, IDS_KEEP, CB_ADDSTRING, 0, (LPARAM)L"2 séries");
    SendDlgItemMessageW(g_sw, IDS_KEEP, CB_ADDSTRING, 0, (LPARAM)L"3 séries");
    SendDlgItemMessageW(g_sw, IDS_KEEP, CB_ADDSTRING, 0, (LPARAM)L"5 séries");
    SendDlgItemMessageW(g_sw, IDS_KEEP, CB_SETCURSEL, 1, 0);
    sctl(L"STATIC", L"(completa + incrementais; as mais antigas são apagadas)", SS_LEFT, 312, 104, 150, 34, -1);
    sctl(L"BUTTON", L"Verificar cada backup ao terminar", BS_AUTOCHECKBOX | WS_TABSTOP, 12, 144, 300, 20, IDS_VERIFY);
    sctl(L"STATIC",
         L"Roda mesmo sem ninguém conectado (conta do sistema), com VSS. Usa a compressão e as opções da janela "
         L"principal. O disco de destino precisa estar ligado no horário; se o PC estiver desligado, o backup "
         L"fica para o próximo horário.",
         SS_LEFT, 12, 172, 446, 66, -1);
    sctl(L"BUTTON", L"Agendar", BS_DEFPUSHBUTTON | WS_TABSTOP, 12, 252, 120, 30, IDS_OK);
    sctl(L"BUTTON", L"Remover agendamento", BS_PUSHBUTTON | WS_TABSTOP, 140, 252, 170, 30, IDS_DEL);
    sctl(L"BUTTON", L"Fechar", BS_PUSHBUTTON | WS_TABSTOP, 358, 252, 100, 30, IDS_CLOSE);
    EnumChildWindows(g_sw, set_font_cb, (LPARAM)g_font);
    EnableWindow(g_hwnd, FALSE);
    ShowWindow(g_sw, SW_SHOW);
    while (!g_sw_done && GetMessageW(&m, NULL, 0, 0) > 0) {
        if (!IsDialogMessageW(g_sw, &m)) {
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
    }
    EnableWindow(g_hwnd, TRUE);
    SetForegroundWindow(g_hwnd);
    g_sw = NULL;
}

static void start_selftest(void)
{
    if (g_running) return;
    if (MessageBoxW(g_hwnd,
                    L"O autoteste confere se o hdclone funciona corretamente neste computador.\n\n"
                    L"NENHUM disco é alterado: ele só LÊ os discos (e cria um snapshot VSS temporário), "
                    L"e os testes de gravação usam arquivos temporários (~700 MB livres na pasta TEMP), "
                    L"apagados no final.\n\nLeva de 1 a 3 minutos. Iniciar?",
                    APP_TITLE, MB_YESNO | MB_ICONQUESTION) != IDYES)
        return;
    memset(&g_job, 0, sizeof(g_job));
    g_job.mode = MODE_SELFTEST;
    SetWindowTextW(g_log, L"");
    SendMessageW(g_prog, PBM_SETPOS, 0, 0);
    SetWindowTextW(g_status, L"Autoteste em andamento...");
    g_cancel = 0;
    set_running(1);
    {
        DWORD tid;
        HANDLE th = CreateThread(NULL, 0, worker, &g_job, 0, &tid);
        if (!th) { set_running(0); return; }
        CloseHandle(th);
    }
}

static void cancel(int ask)
{
    if (!g_running) return;
    if (ask) {
        const wchar_t *m = g_job.mode == MODE_RESTORE || g_job.mode == MODE_CLONE
            ? L"Cancelar?\n\nO disco de destino ficará incompleto e não vai funcionar "
              L"até ser restaurado novamente."
            : L"Cancelar a operação?";
        if (MessageBoxW(g_hwnd, m, APP_TITLE, MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES) return;
    }
    g_cancel = 1;
    SetWindowTextW(g_status, L"Cancelando...");
}

/* ------------------------------------------------------------------ */
/* janela                                                              */
/* ------------------------------------------------------------------ */

static BOOL CALLBACK set_font_cb(HWND h, LPARAM f)
{
    SendMessageW(h, WM_SETFONT, (WPARAM)f, TRUE);
    return TRUE;
}

static void create_controls(void)
{
    LVCOLUMNW c;
    int i;
    static const wchar_t *cols[] = {L"Disco", L"Tamanho", L"Modelo", L"Unidades", L"Observação"};
    static const int widths[] = {70, 80, 230, 90, 110};

    ctl(L"BUTTON", L"O que deseja fazer?", BS_GROUPBOX, 10, 6, 620, 48, ID_GRP_MODE);
    ctl(L"BUTTON", L"Backup", BS_AUTORADIOBUTTON | WS_GROUP | WS_TABSTOP, 20, 26, 90, 20, ID_MODE_BACKUP);
    ctl(L"BUTTON", L"Restaurar", BS_AUTORADIOBUTTON, 114, 26, 100, 20, ID_MODE_RESTORE);
    ctl(L"BUTTON", L"Clonar disco", BS_AUTORADIOBUTTON, 218, 26, 110, 20, ID_MODE_CLONE);
    ctl(L"BUTTON", L"Verificar imagem", BS_AUTORADIOBUTTON, 332, 26, 130, 20, ID_MODE_VERIFY);
    ctl(L"BUTTON", L"Recuperar arquivos", BS_AUTORADIOBUTTON, 466, 26, 158, 20, ID_MODE_EXPLORE);
    CheckDlgButton(g_hwnd, ID_MODE_BACKUP, BST_CHECKED);

    ctl(L"STATIC", L"", SS_LEFT | WS_GROUP, 12, 66, 396, 18, ID_LBL_DISK);
    ctl(L"BUTTON", L"Autoteste", BS_PUSHBUTTON | WS_TABSTOP, 412, 61, 100, 24, ID_SELFTEST);
    ctl(L"BUTTON", L"Atualizar lista", BS_PUSHBUTTON | WS_TABSTOP, 520, 61, 110, 24, ID_REFRESH);
    g_list = ctl(WC_LISTVIEWW, L"", LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | WS_TABSTOP, 10, 88, 620, 120, ID_LIST);
    SendMessageW(g_list, LVM_SETEXTENDEDLISTVIEWSTYLE, 0, LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES);
    for (i = 0; i < 5; i++) {
        memset(&c, 0, sizeof(c));
        c.mask = LVCF_TEXT | LVCF_WIDTH;
        c.pszText = (wchar_t *)cols[i];
        c.cx = S(widths[i]);
        SendMessageW(g_list, LVM_INSERTCOLUMNW, i, (LPARAM)&c);
    }

    ctl(L"STATIC", L"", SS_LEFT, 12, 220, 500, 18, ID_LBL_IMG);
    g_path = ctl(L"EDIT", L"", ES_AUTOHSCROLL | WS_TABSTOP, 10, 240, 510, 24, ID_PATH);
    ctl(L"BUTTON", L"Procurar...", BS_PUSHBUTTON | WS_TABSTOP, 530, 240, 100, 24, ID_BROWSE);
    g_target = ctl(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP | WS_VSCROLL, 10, 240, 620, 200, ID_TARGET);
    ShowWindow(g_target, SW_HIDE);
    g_imginfo = ctl(L"STATIC", L"", SS_LEFT, 12, 268, 618, 18, ID_IMGINFO);

    ctl(L"BUTTON", L"Opções", BS_GROUPBOX, 10, 290, 620, 204, ID_GRP_OPT);
    ctl(L"STATIC", L"Compressão:", SS_LEFT, 24, 312, 80, 18, ID_LBL_COMP);
    g_comp = ctl(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP | WS_VSCROLL, 104, 308, 180, 140, ID_COMP);
    SendMessageW(g_comp, CB_ADDSTRING, 0, (LPARAM)L"Rápida (arquivo maior)");
    SendMessageW(g_comp, CB_ADDSTRING, 0, (LPARAM)L"Normal (recomendado)");
    SendMessageW(g_comp, CB_ADDSTRING, 0, (LPARAM)L"Máxima (mais lento)");
    SendMessageW(g_comp, CB_ADDSTRING, 0, (LPARAM)L"Compatível com versões antigas (zlib, mais lento)");
    SendMessageW(g_comp, CB_SETDROPPEDWIDTH, S(300), 0);
    SendMessageW(g_comp, CB_SETCURSEL, 1, 0);
    ctl(L"BUTTON", L"Dividir em partes de 4 GB (para pendrive FAT32)", BS_AUTOCHECKBOX | WS_TABSTOP, 290, 310, 330, 20, ID_SPLIT);
    CheckDlgButton(g_hwnd, ID_SPLIT, BST_CHECKED);
    ctl(L"BUTTON", L"Copiar setor a setor (inclui espaço livre)", BS_AUTOCHECKBOX | WS_TABSTOP, 24, 336, 300, 20, ID_RAW);
    ctl(L"BUTTON", L"Zerar espaço livre no destino", BS_AUTOCHECKBOX | WS_TABSTOP, 336, 336, 284, 20, ID_ZEROFREE);
    ctl(L"BUTTON", L"Usar VSS (copiar com o Windows ligado)", BS_AUTOCHECKBOX | WS_TABSTOP, 24, 362, 300, 20, ID_VSS);
    ctl(L"BUTTON", L"Verificar ao terminar (lê tudo de volta)", BS_AUTOCHECKBOX | WS_TABSTOP, 336, 362, 284, 20, ID_VERIFY);
    ctl(L"BUTTON", L"Deixar de fora pagefile.sys e hiberfil.sys", BS_AUTOCHECKBOX | WS_TABSTOP, 24, 388, 300, 20, ID_KEEPSYS);
    ctl(L"BUTTON", L"Preparar p/ outro PC (evita tela azul 0x7B)", BS_AUTOCHECKBOX | WS_TABSTOP, 336, 388, 284, 20, ID_HWFIX);
    ctl(L"BUTTON", L"Deixar de fora pontos de restauração e despejos de memória (MEMORY.DMP) - imagem menor",
        BS_AUTOCHECKBOX | WS_TABSTOP, 24, 414, 596, 20, ID_SKIPRP);
    ctl(L"BUTTON", L"Incremental: só o que mudou desde", BS_AUTOCHECKBOX | WS_TABSTOP, 24, 440, 232, 20, ID_INCR);
    g_base = ctl(L"EDIT", L"", ES_AUTOHSCROLL | WS_TABSTOP, 258, 438, 322, 22, ID_BASE);
    ctl(L"BUTTON", L"...", BS_PUSHBUTTON | WS_TABSTOP, 586, 437, 34, 24, ID_BASEBR);
    ctl(L"BUTTON", L"Alinhar partições do XP em 1 MB (para SSD)", BS_AUTOCHECKBOX | WS_TABSTOP, 24, 440, 300, 20,
        ID_ALIGN);
    CheckDlgButton(g_hwnd, ID_ALIGN, BST_CHECKED);
    ctl(L"BUTTON", L"Disco maior: aumentar a última partição", BS_AUTOCHECKBOX | WS_TABSTOP, 336, 440, 284, 20,
        ID_EXPAND);
    CheckDlgButton(g_hwnd, ID_EXPAND, BST_CHECKED);
    ctl(L"BUTTON", L"Agendar backup automático...", BS_PUSHBUTTON | WS_TABSTOP, 24, 465, 260, 24, ID_SCHED);
    ctl(L"STATIC", L"Restaurar:", SS_LEFT, 24, 470, 76, 18, ID_LBL_PART);
    g_part = ctl(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP | WS_VSCROLL, 104, 466, 516, 200, ID_PART);
    SendMessageW(g_part, CB_ADDSTRING, 0, (LPARAM)L"Disco inteiro (todas as partições)");
    SendMessageW(g_part, CB_SETCURSEL, 0, 0);
    ctl(L"BUTTON", L"Juntar incrementais numa imagem completa...", BS_PUSHBUTTON | WS_TABSTOP, 24, 465, 330, 24, ID_MERGE);
    CheckDlgButton(g_hwnd, ID_KEEPSYS, BST_CHECKED);
    CheckDlgButton(g_hwnd, ID_VSS, BST_CHECKED);

    ctl(L"BUTTON", L"Iniciar backup", BS_DEFPUSHBUTTON | WS_TABSTOP, 10, 504, 160, 30, ID_START);
    ctl(L"BUTTON", L"Cancelar", BS_PUSHBUTTON | WS_TABSTOP | WS_DISABLED, 180, 504, 100, 30, ID_CANCEL);
    g_status = ctl(L"STATIC", L"Pronto.", SS_LEFT | SS_ENDELLIPSIS, 292, 511, 338, 20, ID_STATUS);
    g_prog = ctl(PROGRESS_CLASSW, L"", PBS_SMOOTH, 10, 542, 620, 20, ID_PROGRESS);
    SendMessageW(g_prog, PBM_SETRANGE32, 0, 1000);
    g_log = ctl(L"EDIT", L"", ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_VSCROLL, 10, 570, 620, 150, ID_LOG);
    SendMessageW(g_log, EM_SETLIMITTEXT, 4 * 1024 * 1024, 0);

    /* As molduras (group box) foram criadas antes do que fica dentro delas e por isso
       estavam "por cima" na ordem das janelas; com WS_CLIPSIBLINGS, as opcoes cediam a
       area para a moldura e nao apareciam. Manda as molduras para tras de tudo. */
    SetWindowPos(GetDlgItem(g_hwnd, ID_GRP_MODE), HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    SetWindowPos(GetDlgItem(g_hwnd, ID_GRP_OPT), HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    EnumChildWindows(g_hwnd, set_font_cb, (LPARAM)g_font);
    SendMessageW(GetDlgItem(g_hwnd, ID_START), WM_SETFONT, (WPARAM)g_bold, TRUE);
    set_mode(MODE_BACKUP);
    refresh_disks();
}

static LRESULT CALLBACK wndproc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_CREATE:
        g_hwnd = h;
        create_controls();
        return 0;
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case ID_MODE_BACKUP: set_mode(MODE_BACKUP); break;
        case ID_MODE_RESTORE: set_mode(MODE_RESTORE); break;
        case ID_MODE_VERIFY: set_mode(MODE_VERIFY); break;
        case ID_MODE_EXPLORE: set_mode(MODE_EXPLORE); break;
        case ID_MODE_CLONE: set_mode(MODE_CLONE); break;
        case ID_REFRESH: refresh_disks(); break;
        case ID_BROWSE: browse(); break;
        case ID_BASEBR: browse_base(); break;
        case ID_SCHED: open_schedule(); break;
        case ID_MERGE: start_merge(); break;
        case ID_INCR:
            set_mode(g_mode);
            if (IsDlgButtonChecked(g_hwnd, ID_INCR) == BST_CHECKED && GetWindowTextLengthW(g_base) == 0) browse_base();
            break;
        case ID_START: start(); break;
        case ID_SELFTEST: start_selftest(); break;
        case ID_CANCEL: cancel(1); break;
        case ID_PATH:
            if (HIWORD(wp) == EN_CHANGE) update_imginfo();
            break;
        }
        return 0;
    case WM_CTLCOLORSTATIC:
        if ((HWND)lp == g_imginfo) {
            SetTextColor((HDC)wp, RGB(0, 70, 150));
            SetBkMode((HDC)wp, TRANSPARENT);
            return (LRESULT)GetSysColorBrush(COLOR_BTNFACE);
        }
        break;
    case WM_APP_LOG: {
        wchar_t *w = (wchar_t *)lp;
        int n = GetWindowTextLengthW(g_log);
        SendMessageW(g_log, EM_SETSEL, n, n);
        SendMessageW(g_log, EM_REPLACESEL, FALSE, (LPARAM)w);
        free(w);
        return 0;
    }
    case WM_APP_PROG: {
        Prog *p = (Prog *)lp;
        wchar_t t[200];
        int pm = p->total ? (int)((double)p->done * 1000.0 / (double)p->total) : 0;
        SendMessageW(g_prog, PBM_SETPOS, pm, 0);
        swprintf(t, 200, L"%.1f%%   %llu de %llu MB   %.1f MB/s   restante %02lu:%02lu:%02lu",
                 pm / 10.0, (unsigned long long)(p->done >> 20), (unsigned long long)(p->total >> 20),
                 p->speed, p->eta / 3600, (p->eta / 60) % 60, p->eta % 60);
        SetWindowTextW(g_status, t);
        swprintf(t, 200, L"%d%% - hdclone", pm / 10);
        SetWindowTextW(g_hwnd, t);
        free(p);
        return 0;
    }
    case WM_APP_DONE: {
        int ok = (int)wp;
        int mode = g_job.mode;
        set_running(0);
        if (mode == MODE_SELFTEST) {
            wchar_t t[1500], lp[700];
            MultiByteToWideChar(CP_ACP, 0, g_st_logpath, -1, lp, 700);
            SendMessageW(g_prog, PBM_SETPOS, 1000, 0);
            SetWindowTextW(g_status, g_st.fail ? L"Autoteste: há falhas." : L"Autoteste concluído sem falhas.");
            swprintf(t, 1500, L"Autoteste %ls\n\n%d ok,  %d falha(s),  %d pulado(s),  %d aviso(s)%ls\n\n"
                              L"Os detalhes estão na janela e no relatório:\n%ls\n\n"
                              L"Se houver falha ou aviso, envie esse relatório para análise.",
                     g_cancel ? L"cancelado." : g_st.fail ? L"encontrou problemas." : L"concluído.", g_st.pass,
                     g_st.fail, g_st.skip, g_st.warn,
                     g_st_bitlocker ? L"\n\nATENÇÃO: o disco do Windows usa BitLocker (veja o relatório)." : L"", lp);
            if (!g_close_after) msgbox(t, g_st.fail || g_st_bitlocker ? MB_ICONWARNING : MB_ICONINFORMATION);
            if (g_close_after) DestroyWindow(h);
            return 0;
        }
        if (ok && mode == MODE_EXPLORE) {
            SendMessageW(g_prog, PBM_SETPOS, 1000, 0);
            SetWindowTextW(g_status, L"Imagem aberta.");
            if (!g_close_after) open_explorer();
            if (g_close_after) DestroyWindow(h);
            return 0;
        }
        if (ok && mode == MODE_MERGE) {
            SendMessageW(g_prog, PBM_SETPOS, 1000, 0);
            SetWindowTextW(g_status, L"Concluído com sucesso.");
            if (!g_close_after)
                msgbox(g_job.delete_old ? L"Imagem completa criada e conferida.\n\nA série antiga foi apagada."
                                        : L"Imagem completa criada e conferida.\n\nEla não depende das imagens antigas; "
                                          L"a lista delas está no registro abaixo, se quiser apagá-las.",
                       MB_ICONINFORMATION);
        } else if (ok && (mode == MODE_CLONE || (mode == MODE_RESTORE && (g_job.o.hwfix || g_aligned || g_expanded)))) {
            wchar_t t[1200];
            SendMessageW(g_prog, PBM_SETPOS, 1000, 0);
            SetWindowTextW(g_status, L"Concluído com sucesso.");
            swprintf(t, 1200, L"%ls concluído com sucesso!%ls%ls%ls%ls%ls%ls%ls",
                     mode == MODE_CLONE ? L"Clone" : L"Restauração",
                     mode == MODE_CLONE && g_vss_used ? L"\n\nCópia consistente feita com VSS." : L"",
                     g_job.o.verify ? L"\n\nO disco de destino foi lido de volta e conferido." : L"",
                     g_shrunk ? L"\n\nA última partição foi reduzida para caber no disco; no primeiro boot o "
                                L"Windows pode fazer uma verificação (chkdsk): deixe terminar." : L"",
                     g_job.o.hwfix ? L"\n\nO Windows foi preparado para funcionar em outro hardware "
                                     L"(veja os detalhes no registro abaixo)." : L"",
                     g_aligned ? L"\n\nAs partições do Windows XP foram alinhadas em 1 MB (melhor desempenho no "
                                 L"SSD). No primeiro boot o Windows faz uma verificação de disco: deixe terminar."
                               : L"",
                     g_expanded ? L"\n\nO disco de destino é maior: a última partição foi aumentada para usar o disco "
                                  L"todo. No primeiro boot o Windows faz uma verificação de disco: deixe terminar."
                                : L"",
                     mode == MODE_CLONE ? L"\n\nIMPORTANTE: antes de dar boot pelo disco novo, desligue o PC e "
                                          L"remova (ou desconecte) o disco antigo. Com os dois ligados, o Windows "
                                          L"pode confundir os discos, que são idênticos." : L"");
            if (!g_close_after) msgbox(t, MB_ICONINFORMATION);
        } else if (ok) {
            SendMessageW(g_prog, PBM_SETPOS, 1000, 0);
            SetWindowTextW(g_status, L"Concluído com sucesso.");
            if (!g_close_after && mode == MODE_BACKUP && !g_vss_used && g_job_sysdisk) {
                wchar_t t[900], note[300];
                MultiByteToWideChar(CP_ACP, 0, g_vss_note[0] ? g_vss_note : "VSS desligado", -1, note, 300);
                swprintf(t, 900, L"Backup concluído, mas SEM VSS:\n%ls\n\n"
                                 L"Como este é o disco do Windows em uso, arquivos abertos durante a "
                                 L"cópia podem estar inconsistentes na imagem.", note);
                msgbox(t, MB_ICONWARNING);
            } else if (!g_close_after)
                msgbox(mode == MODE_BACKUP
                           ? (g_job.o.verify
                                  ? (g_vss_used ? L"Backup concluído e imagem verificada!\n\nA cópia foi feita com "
                                                  L"VSS (consistente com o Windows ligado) e a imagem foi lida de "
                                                  L"volta e conferida.\n\nUm relatório (.log) foi salvo junto da imagem."
                                                : L"Backup concluído e imagem verificada!\n\nUm relatório (.log) "
                                                  L"foi salvo junto da imagem.")
                                  : (g_vss_used ? L"Backup concluído com sucesso!\n\nA cópia foi feita com VSS: a "
                                                  L"imagem é consistente mesmo com o Windows ligado.\n\nUm relatório "
                                                  L"(.log) foi salvo junto da imagem."
                                                : L"Backup concluído com sucesso!\n\nUm relatório (.log) foi salvo "
                                                  L"junto da imagem. Dica: marque \"Verificar ao terminar\" para "
                                                  L"conferir a imagem logo após o backup."))
                       : mode == MODE_RESTORE
                           ? (g_shrunk ? L"Restauração concluída com sucesso!\n\nA última partição foi reduzida "
                                         L"para caber no disco. No primeiro boot o Windows pode fazer uma "
                                         L"verificação de disco (chkdsk): deixe terminar, é normal."
                                       : L"Restauração concluída com sucesso!")
                                              : L"Imagem verificada: está íntegra.",
                       MB_ICONINFORMATION);
        } else {
            wchar_t t[800], e[600];
            MultiByteToWideChar(CP_ACP, 0, g_errmsg, -1, e, 600);
            SetWindowTextW(g_status, g_cancel ? L"Cancelado." : L"Falhou.");
            if (!g_close_after) {
                swprintf(t, 800, L"A operação não foi concluída:\n\n%ls", e);
                msgbox(t, g_cancel ? MB_ICONINFORMATION : MB_ICONERROR);
            }
        }
        if (mode == MODE_RESTORE || mode == MODE_CLONE) refresh_disks();
        if (g_close_after) DestroyWindow(h);
        return 0;
    }
    case WM_CLOSE:
        if (g_running) {
            if (MessageBoxW(h, L"Uma operação está em andamento. Deseja cancelá-la e sair?", APP_TITLE,
                            MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) == IDYES) {
                g_close_after = 1;
                cancel(0);
            }
            return 0;
        }
        DestroyWindow(h);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

/* ------------------------------------------------------------------ */
/* janela "Recuperar arquivos"                                         */
/* ------------------------------------------------------------------ */

enum { IDX_LBLVOL = 300, IDX_VOL, IDX_UP, IDX_WHERE, IDX_LIST, IDX_EXTRACT, IDX_XCANCEL, IDX_CLOSE, IDX_XPROG, IDX_XSTATUS,
       IDX_SEARCH, IDX_FIND };
#define WM_APP_XDONE (WM_APP + 4)
#define WM_APP_XFOUND (WM_APP + 5)
#define X_TITLE L"hdclone - Recuperar arquivos"

static HWND g_xlist, g_xvol, g_xwhere, g_xprog, g_xstatus, g_xsearch;
static Fs g_fs;                /* particao aberta (NTFS ou FAT32) */
static int g_fs_ok, g_xrunning, g_xclose_after;
static int g_xres;             /* 1 = mostrando resultados de busca */
static FoundList g_found;
static u16 g_xq[300];
static int g_xqn;
static DirList g_cur;
static u64 g_xrec[256];      /* pilha de pastas abertas */
static int g_xlen[256];      /* tamanho do texto do caminho em cada nivel */
static int g_xdepth;
static wchar_t g_xpath[4096];
static DirEnt *g_xsel;
static int g_nxsel;
static wchar_t g_xdest[MAX_PATH * 2];

static HWND xctl(const wchar_t *cls, const wchar_t *txt, DWORD style, int id)
{
    return CreateWindowExW(!wcscmp(cls, WC_LISTVIEWW) ? WS_EX_CLIENTEDGE : 0, cls, txt,
                           WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | style, 0, 0, 10, 10, g_xw,
                           (HMENU)(INT_PTR)id, GetModuleHandleW(NULL), NULL);
}

static void x_layout(void)
{
    RECT r;
    int W, H;
    GetClientRect(g_xw, &r);
    W = r.right;
    H = r.bottom;
    MoveWindow(GetDlgItem(g_xw, IDX_LBLVOL), S(10), S(14), S(60), S(18), TRUE);
    MoveWindow(g_xvol, S(72), S(10), W - S(82), S(200), TRUE);
    MoveWindow(GetDlgItem(g_xw, IDX_UP), S(10), S(40), S(100), S(26), TRUE);
    MoveWindow(g_xwhere, S(118), S(45), W - S(118) - S(330), S(18), TRUE);
    MoveWindow(g_xsearch, W - S(320), S(41), S(210), S(24), TRUE);
    MoveWindow(GetDlgItem(g_xw, IDX_FIND), W - S(104), S(40), S(94), S(26), TRUE);
    MoveWindow(g_xlist, S(10), S(72), W - S(20), H - S(72) - S(92), TRUE);
    MoveWindow(GetDlgItem(g_xw, IDX_EXTRACT), S(10), H - S(84), S(190), S(30), TRUE);
    MoveWindow(GetDlgItem(g_xw, IDX_XCANCEL), S(208), H - S(84), S(100), S(30), TRUE);
    MoveWindow(GetDlgItem(g_xw, IDX_CLOSE), W - S(110), H - S(84), S(100), S(30), TRUE);
    MoveWindow(g_xprog, S(10), H - S(46), W - S(20), S(16), TRUE);
    MoveWindow(g_xstatus, S(10), H - S(26), W - S(20), S(18), TRUE);
}

static int sys_icon(const DirEnt *e)
{
    SHFILEINFOW fi;
    wchar_t nm[260];
    int n = e->nlen < 259 ? e->nlen : 259;
    memcpy(nm, e->name, n * sizeof(wchar_t));
    nm[n] = 0;
    memset(&fi, 0, sizeof(fi));
    SHGetFileInfoW(nm, e->is_dir ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL, &fi, sizeof(fi),
                   SHGFI_SYSICONINDEX | SHGFI_SMALLICON | SHGFI_USEFILEATTRIBUTES);
    return fi.iIcon;
}

static void x_fill(void)
{
    int i, cnt = g_xres ? g_found.n : g_cur.n;
    wchar_t t[1100];
    SendMessageW(g_xlist, WM_SETREDRAW, FALSE, 0);
    ListView_DeleteAllItems(g_xlist);
    for (i = 0; i < cnt; i++) {
        DirEnt *e = g_xres ? &g_found.f[i].e : &g_cur.e[i];
        LVITEMW it;
        char dt[24];
        int n, k;
        if (g_xres) { /* resultado de busca: mostra o caminho completo */
            n = g_found.f[i].plen < 1000 ? g_found.f[i].plen : 1000;
            memcpy(t, g_found.f[i].path, n * sizeof(wchar_t));
        } else {
            n = e->nlen < 255 ? e->nlen : 255;
            memcpy(t, e->name, n * sizeof(wchar_t));
        }
        t[n] = 0;
        memset(&it, 0, sizeof(it));
        it.mask = LVIF_TEXT | LVIF_PARAM | LVIF_IMAGE;
        it.iItem = i;
        it.lParam = i;
        it.pszText = t;
        it.iImage = sys_icon(e);
        k = (int)SendMessageW(g_xlist, LVM_INSERTITEMW, 0, (LPARAM)&it);
        if (e->is_dir) wcscpy(t, (e->attr & FA_REPARSE) ? L"atalho" : L"pasta");
        else fmt_sizew(e->size, t);
        ListView_SetItemText(g_xlist, k, 1, t);
        ft_to_str(e->mtime, dt);
        MultiByteToWideChar(CP_ACP, 0, dt, -1, t, 300);
        ListView_SetItemText(g_xlist, k, 2, t);
    }
    SendMessageW(g_xlist, WM_SETREDRAW, TRUE, 0);
    if (g_xres) {
        wchar_t q[300];
        int n = g_xqn < 299 ? g_xqn : 299;
        memcpy(q, g_xq, n * sizeof(wchar_t));
        q[n] = 0;
        swprintf(t, 1100, L"Resultados de \u201C%ls\u201D em %ls", q, g_xpath);
        SetWindowTextW(g_xwhere, t);
        SetDlgItemTextW(g_xw, IDX_UP, L"Voltar");
        EnableWindow(GetDlgItem(g_xw, IDX_UP), TRUE);
        swprintf(t, 1100, L"%d encontrado(s) em %llu pastas%ls. Selecione e clique em Extrair; dois cliques numa "
                          L"pasta a abre.", g_found.n, (unsigned long long)g_found.dirs,
                 g_found.truncated ? L" (lista cortada: refine a busca)" : L"");
    } else {
        SetWindowTextW(g_xwhere, g_xpath);
        SetDlgItemTextW(g_xw, IDX_UP, L"Pasta acima");
        EnableWindow(GetDlgItem(g_xw, IDX_UP), g_xdepth > 0);
        swprintf(t, 1100, L"%d itens. Dois cliques numa pasta a abrem; selecione itens e clique em Extrair. "
                          L"Para procurar, digite o nome acima.", g_cur.n);
    }
    SetWindowTextW(g_xstatus, t);
}

static int x_load(u64 rec)
{
    DirList dl;
    HCURSOR old = SetCursor(LoadCursor(NULL, IDC_WAIT));
    int r = fs_list(&g_fs, rec, &dl);
    SetCursor(old);
    if (r != 0) {
        MessageBoxW(g_xw, L"Não foi possível ler esta pasta (imagem danificada?).", X_TITLE, MB_ICONERROR);
        return -1;
    }
    dl_free(&g_cur);
    g_cur = dl;
    g_xres = 0;
    return 0;
}

static void x_open_volume(int k)
{
    if (g_fs_ok) fs_close(&g_fs);
    g_fs_ok = 0;
    g_xres = 0;
    dl_free(&g_cur);
    found_free(&g_found);
    ListView_DeleteAllItems(g_xlist);
    if (k < 0 || k >= g_nvols || fs_open(&g_fs, &g_vdev, g_vols[k].start, g_vols[k].len) != 0) {
        MessageBoxW(g_xw, L"Não foi possível abrir esta partição.", X_TITLE, MB_ICONERROR);
        return;
    }
    g_fs_ok = 1;
    g_xdepth = 0;
    g_xrec[0] = fs_root(&g_fs); /* pasta raiz */
    wcscpy(g_xpath, L"\\");
    g_xlen[0] = 1;
    if (x_load(g_xrec[0]) == 0) x_fill();
}

/* abre uma pasta pelo caminho completo (resultado de busca) */
static void x_goto(const u16 *path, int plen)
{
    int i = 0;
    u64 rec = fs_root(&g_fs);
    g_xdepth = 0;
    g_xrec[0] = rec;
    wcscpy(g_xpath, L"\\");
    g_xlen[0] = 1;
    while (i < plen && g_xdepth < 254) {
        DirList dl;
        int s0, k, found = -1, n;
        while (i < plen && path[i] == '\\') i++;
        s0 = i;
        while (i < plen && path[i] != '\\') i++;
        if (i == s0) break;
        if (fs_list(&g_fs, rec, &dl) != 0) break;
        for (k = 0; k < dl.n; k++)
            if (dl.e[k].is_dir && name_cmp(dl.e[k].name, dl.e[k].nlen, path + s0, i - s0) == 0) { found = k; break; }
        if (found < 0) { dl_free(&dl); break; }
        rec = dl.e[found].rec;
        dl_free(&dl);
        n = (int)wcslen(g_xpath);
        if (n + (i - s0) + 2 >= 4096) break;
        memcpy(g_xpath + n, path + s0, (i - s0) * sizeof(wchar_t));
        g_xpath[n + (i - s0)] = L'\\';
        g_xpath[n + (i - s0) + 1] = 0;
        g_xdepth++;
        g_xrec[g_xdepth] = rec;
        g_xlen[g_xdepth] = n + (i - s0) + 1;
    }
    if (x_load(g_xrec[g_xdepth]) == 0) x_fill();
}

static void x_enter(int idx)
{
    DirEnt *e;
    int n;
    if (g_xres) {
        if (idx < 0 || idx >= g_found.n || !g_found.f[idx].e.is_dir) return;
        if (g_found.f[idx].e.attr & FA_REPARSE) return;
        x_goto(g_found.f[idx].path, g_found.f[idx].plen);
        return;
    }
    if (idx < 0 || idx >= g_cur.n) return;
    e = &g_cur.e[idx];
    if (!e->is_dir) return;
    if (e->attr & FA_REPARSE) {
        MessageBoxW(g_xw, L"Este item é um atalho de pasta (junction) do Windows e aponta para outro lugar.",
                    X_TITLE, MB_ICONINFORMATION);
        return;
    }
    if (g_xdepth >= 254) return;
    n = (int)wcslen(g_xpath);
    if (n + e->nlen + 2 >= 4096) return;
    {
        u64 rec = e->rec;
        u16 nm[256];
        int nl = e->nlen;
        memcpy(nm, e->name, sizeof(nm));
        if (x_load(rec) != 0) return;
        g_xdepth++;
        g_xrec[g_xdepth] = rec;
        memcpy(g_xpath + n, nm, nl * sizeof(wchar_t));
        g_xpath[n + nl] = L'\\';
        g_xpath[n + nl + 1] = 0;
        g_xlen[g_xdepth] = n + nl + 1;
    }
    x_fill();
}

static void x_up(void)
{
    if (g_xres) { /* sai dos resultados e volta para a pasta */
        g_xres = 0;
        x_fill();
        return;
    }
    if (g_xdepth == 0) return;
    if (x_load(g_xrec[g_xdepth - 1]) != 0) return;
    g_xdepth--;
    g_xpath[g_xlen[g_xdepth]] = 0;
    x_fill();
}

static void x_set_running(int r)
{
    g_xrunning = r;
    EnableWindow(GetDlgItem(g_xw, IDX_EXTRACT), !r);
    EnableWindow(GetDlgItem(g_xw, IDX_XCANCEL), r);
    EnableWindow(GetDlgItem(g_xw, IDX_UP), !r && (g_xdepth > 0 || g_xres));
    EnableWindow(g_xvol, !r);
    EnableWindow(g_xlist, !r);
    EnableWindow(g_xsearch, !r);
    EnableWindow(GetDlgItem(g_xw, IDX_FIND), !r);
}

static DWORD WINAPI xworker(LPVOID a)
{
    (void)a;
    if (setjmp(g_jmp) == 0) extract_entries(&g_fs, g_xsel, g_nxsel, g_xdest);
    else g_xs.errors++; /* erro grave (ex.: memoria): a imagem foi fechada */
    PostMessageW(g_xw, WM_APP_XDONE, 0, 0);
    return 0;
}

static DWORD WINAPI xfworker(LPVOID a)
{
    FoundList fl;
    (void)a;
    memset(&fl, 0, sizeof(fl));
    if (setjmp(g_jmp) == 0) find_files(&g_fs, g_xrec[g_xdepth], g_xq, g_xqn, &fl);
    found_free(&g_found);
    g_found = fl;
    PostMessageW(g_xw, WM_APP_XFOUND, 0, 0);
    return 0;
}

static void x_find(void)
{
    wchar_t q[300];
    int i, n;
    if (!g_fs_ok || g_xrunning) return;
    n = GetWindowTextW(g_xsearch, q, 300);
    while (n && q[n - 1] == L' ') n--;
    for (i = 0; i < n && q[i] == L' '; i++)
        ;
    if (i >= n) {
        MessageBoxW(g_xw, L"Digite o nome (ou parte do nome) a procurar.\n\nAceita curingas: *.doc, foto?.jpg",
                    X_TITLE, MB_ICONINFORMATION);
        return;
    }
    g_xqn = n - i;
    memcpy(g_xq, q + i, g_xqn * sizeof(wchar_t));
    g_cancel = 0;
    x_set_running(1);
    SetWindowTextW(g_xstatus, L"Procurando... (Cancelar interrompe)");
    {
        DWORD tid;
        HANDLE th = CreateThread(NULL, 0, xfworker, NULL, 0, &tid);
        if (!th) { x_set_running(0); return; }
        CloseHandle(th);
    }
}

static int CALLBACK browse_cb(HWND h, UINT msg, LPARAM lp, LPARAM data)
{
    (void)lp;
    if (msg == BFFM_INITIALIZED && ((wchar_t *)data)[0]) SendMessageW(h, BFFM_SETSELECTIONW, TRUE, data);
    return 0;
}

static void x_extract(void)
{
    int i, n = ListView_GetSelectedCount(g_xlist);
    BROWSEINFOW bi;
    LPITEMIDLIST pidl;
    if (!g_fs_ok) return;
    free(g_xsel);
    g_xsel = NULL;
    g_nxsel = 0;
    if (n == 0 && g_xres) {
        MessageBoxW(g_xw, L"Selecione na lista os itens encontrados que deseja extrair.", X_TITLE, MB_ICONINFORMATION);
        return;
    }
    if (n == 0) {
        if (MessageBoxW(g_xw, L"Nenhum item selecionado.\n\nExtrair a pasta atual inteira?", X_TITLE,
                        MB_YESNO | MB_ICONQUESTION) != IDYES)
            return;
        g_xsel = calloc(1, sizeof(DirEnt));
        if (!g_xsel) return;
        g_xsel[0].rec = g_xrec[g_xdepth];
        g_xsel[0].is_dir = 1;
        if (g_xdepth == 0) {
            const wchar_t *nm = L"Particao";
            for (i = 0; nm[i]; i++) g_xsel[0].name[i] = nm[i];
            g_xsel[0].nlen = i;
        } else { /* nome da pasta atual = ultimo componente do caminho */
            int end = g_xlen[g_xdepth] - 1, beg = g_xlen[g_xdepth - 1];
            for (i = beg; i < end && i - beg < 255; i++) g_xsel[0].name[i - beg] = g_xpath[i];
            g_xsel[0].nlen = i - beg;
        }
        g_nxsel = 1;
    } else {
        int k = -1;
        g_xsel = malloc(sizeof(DirEnt) * n);
        if (!g_xsel) return;
        while ((k = ListView_GetNextItem(g_xlist, k, LVNI_SELECTED)) >= 0 && g_nxsel < n) {
            LVITEMW it;
            memset(&it, 0, sizeof(it));
            it.mask = LVIF_PARAM;
            it.iItem = k;
            SendMessageW(g_xlist, LVM_GETITEMW, 0, (LPARAM)&it);
            g_xsel[g_nxsel++] = g_xres ? g_found.f[it.lParam].e : g_cur.e[it.lParam];
        }
    }
    memset(&bi, 0, sizeof(bi));
    bi.hwndOwner = g_xw;
    bi.lpszTitle = L"Escolha a pasta onde salvar os arquivos recuperados:";
    bi.ulFlags = BIF_RETURNONLYFSDIRS | 0x0040 /* BIF_NEWDIALOGSTYLE: botao "Nova pasta" */;
    bi.lpfn = browse_cb;
    bi.lParam = (LPARAM)g_xdest;
    pidl = SHBrowseForFolderW(&bi);
    if (!pidl) return;
    if (!SHGetPathFromIDListW(pidl, g_xdest)) { CoTaskMemFree(pidl); return; }
    CoTaskMemFree(pidl);

    g_cancel = 0;
    g_notify = g_xw;
    SendMessageW(g_xprog, PBM_SETPOS, 0, 0);
    SetWindowTextW(g_xstatus, L"Calculando o tamanho...");
    SetWindowTextW(g_log, L"");
    x_set_running(1);
    {
        DWORD tid;
        HANDLE th = CreateThread(NULL, 0, xworker, NULL, 0, &tid);
        if (!th) { x_set_running(0); g_notify = NULL; return; }
        CloseHandle(th);
    }
}

static LRESULT CALLBACK xproc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_CREATE: {
        LVCOLUMNW c;
        SHFILEINFOW fi;
        HIMAGELIST il;
        int i;
        static const wchar_t *cols[] = {L"Nome", L"Tamanho", L"Modificado"};
        static const int widths[] = {360, 100, 130};
        g_xw = h;
        xctl(L"STATIC", L"Partição:", SS_LEFT, IDX_LBLVOL);
        g_xvol = xctl(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP | WS_VSCROLL, IDX_VOL);
        xctl(L"BUTTON", L"Pasta acima", BS_PUSHBUTTON | WS_TABSTOP, IDX_UP);
        g_xwhere = xctl(L"STATIC", L"\\", SS_LEFT | SS_PATHELLIPSIS, IDX_WHERE);
        g_xsearch = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
                                    0, 0, 10, 10, h, (HMENU)(INT_PTR)IDX_SEARCH, GetModuleHandleW(NULL), NULL);
        xctl(L"BUTTON", L"Buscar", BS_PUSHBUTTON | WS_TABSTOP, IDX_FIND);
        g_xlist = xctl(WC_LISTVIEWW, L"", LVS_REPORT | LVS_SHOWSELALWAYS | LVS_SHAREIMAGELISTS | WS_TABSTOP, IDX_LIST);
        xctl(L"BUTTON", L"Extrair selecionados...", BS_DEFPUSHBUTTON | WS_TABSTOP, IDX_EXTRACT);
        xctl(L"BUTTON", L"Cancelar", BS_PUSHBUTTON | WS_TABSTOP | WS_DISABLED, IDX_XCANCEL);
        xctl(L"BUTTON", L"Fechar", BS_PUSHBUTTON | WS_TABSTOP, IDX_CLOSE);
        g_xprog = xctl(PROGRESS_CLASSW, L"", PBS_SMOOTH, IDX_XPROG);
        g_xstatus = xctl(L"STATIC", L"", SS_LEFT | SS_ENDELLIPSIS, IDX_XSTATUS);
        SendMessageW(g_xprog, PBM_SETRANGE32, 0, 1000);
        SendMessageW(g_xlist, LVM_SETEXTENDEDLISTVIEWSTYLE, 0, LVS_EX_FULLROWSELECT);
        for (i = 0; i < 3; i++) {
            memset(&c, 0, sizeof(c));
            c.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_FMT;
            c.fmt = i == 1 ? LVCFMT_RIGHT : LVCFMT_LEFT;
            c.pszText = (wchar_t *)cols[i];
            c.cx = S(widths[i]);
            SendMessageW(g_xlist, LVM_INSERTCOLUMNW, i, (LPARAM)&c);
        }
        memset(&fi, 0, sizeof(fi));
        il = (HIMAGELIST)SHGetFileInfoW(L"x.txt", FILE_ATTRIBUTE_NORMAL, &fi, sizeof(fi),
                                        SHGFI_SYSICONINDEX | SHGFI_SMALLICON | SHGFI_USEFILEATTRIBUTES);
        if (il) ListView_SetImageList(g_xlist, il, LVSIL_SMALL);
        for (i = 0; i < g_nvols; i++) {
            wchar_t t[200], sz[32], lb[100];
            fmt_sizew(g_vols[i].len, sz);
            MultiByteToWideChar(CP_OEMCP, 0, g_vols[i].label, -1, lb, 100);
            swprintf(t, 200, L"%d:  %ls  %ls   %ls%ls%ls", i + 1, strcmp(g_vols[i].fs, "NTFS") ? L"FAT32" : L"NTFS", sz, lb[0] ? L"“" : L"", lb,
                     lb[0] ? L"”" : L"");
            SendMessageW(g_xvol, CB_ADDSTRING, 0, (LPARAM)t);
        }
        EnumChildWindows(h, set_font_cb, (LPARAM)g_font);
        SendMessageW(GetDlgItem(h, IDX_EXTRACT), WM_SETFONT, (WPARAM)g_bold, TRUE);
        x_layout();
        /* abre a maior particao (normalmente a do Windows) */
        {
            int best = 0;
            for (i = 1; i < g_nvols; i++)
                if (g_vols[i].len > g_vols[best].len) best = i;
            SendMessageW(g_xvol, CB_SETCURSEL, best, 0);
            x_open_volume(best);
        }
        SetFocus(g_xlist);
        return 0;
    }
    case WM_SIZE:
        x_layout();
        return 0;
    case WM_GETMINMAXINFO:
        ((MINMAXINFO *)lp)->ptMinTrackSize.x = S(480);
        ((MINMAXINFO *)lp)->ptMinTrackSize.y = S(360);
        return 0;
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case IDX_VOL:
            if (HIWORD(wp) == CBN_SELCHANGE) x_open_volume((int)SendMessageW(g_xvol, CB_GETCURSEL, 0, 0));
            break;
        case IDX_UP: x_up(); break;
        case IDX_FIND: x_find(); break;
        case IDOK: /* Enter: na busca procura; na lista abre a pasta */
            if (GetFocus() == g_xsearch) x_find();
            else if (GetFocus() == g_xlist && !g_xrunning) {
                int k = ListView_GetNextItem(g_xlist, -1, LVNI_FOCUSED);
                if (k >= 0) {
                    LVITEMW it;
                    memset(&it, 0, sizeof(it));
                    it.mask = LVIF_PARAM;
                    it.iItem = k;
                    SendMessageW(g_xlist, LVM_GETITEMW, 0, (LPARAM)&it);
                    x_enter((int)it.lParam);
                }
            }
            break;
        case IDX_EXTRACT: x_extract(); break;
        case IDX_XCANCEL:
            g_cancel = 1;
            SetWindowTextW(g_xstatus, L"Cancelando...");
            break;
        case IDX_CLOSE: SendMessageW(h, WM_CLOSE, 0, 0); break;
        }
        return 0;
    case WM_NOTIFY: {
        NMHDR *nh = (NMHDR *)lp;
        if (nh->idFrom == IDX_LIST && nh->code == NM_DBLCLK) {
            NMITEMACTIVATE *ia = (NMITEMACTIVATE *)lp;
            if (ia->iItem >= 0) {
                LVITEMW it;
                memset(&it, 0, sizeof(it));
                it.mask = LVIF_PARAM;
                it.iItem = ia->iItem;
                SendMessageW(g_xlist, LVM_GETITEMW, 0, (LPARAM)&it);
                x_enter((int)it.lParam);
            }
        } else if (nh->idFrom == IDX_LIST && nh->code == LVN_KEYDOWN && !g_xrunning) {
            NMLVKEYDOWN *kd = (NMLVKEYDOWN *)lp;
            if (kd->wVKey == VK_BACK) x_up();
            else if (kd->wVKey == VK_RETURN) {
                int k = ListView_GetNextItem(g_xlist, -1, LVNI_FOCUSED);
                if (k >= 0) {
                    LVITEMW it;
                    memset(&it, 0, sizeof(it));
                    it.mask = LVIF_PARAM;
                    it.iItem = k;
                    SendMessageW(g_xlist, LVM_GETITEMW, 0, (LPARAM)&it);
                    x_enter((int)it.lParam);
                }
            }
        }
        return 0;
    }
    case WM_APP_PROG: {
        Prog *p = (Prog *)lp;
        wchar_t t[200];
        int pm = p->total ? (int)((double)p->done * 1000.0 / (double)p->total) : 0;
        SendMessageW(g_xprog, PBM_SETPOS, pm, 0);
        swprintf(t, 200, L"Extraindo...  %.1f%%   %llu de %llu MB   %.1f MB/s   restante %02lu:%02lu:%02lu",
                 pm / 10.0, (unsigned long long)(p->done >> 20), (unsigned long long)(p->total >> 20), p->speed,
                 p->eta / 3600, (p->eta / 60) % 60, p->eta % 60);
        SetWindowTextW(g_xstatus, t);
        free(p);
        return 0;
    }
    case WM_APP_XFOUND:
        x_set_running(0);
        SendMessageW(g_xprog, PBM_SETPOS, 0, 0);
        if (g_xclose_after) { EnableWindow(g_hwnd, TRUE); DestroyWindow(h); return 0; }
        if (g_cancel && !g_found.n) { SetWindowTextW(g_xstatus, L"Busca cancelada."); return 0; }
        g_xres = 1;
        x_fill();
        return 0;
    case WM_APP_XDONE: {
        wchar_t t[700], sz[32];
        g_notify = NULL;
        x_set_running(0);
        SendMessageW(g_xprog, PBM_SETPOS, g_xs.cancelled ? 0 : 1000, 0);
        fmt_sizew(g_xs.bytes, sz);
        swprintf(t, 700, L"%ls\n\n%llu arquivo(s) e %llu pasta(s), %ls, salvos em:\n%ls%ls%ls",
                 g_xs.cancelled ? L"Extração cancelada." : L"Extração concluída!",
                 (unsigned long long)g_xs.files, (unsigned long long)g_xs.dirs, sz, g_xdest,
                 g_xs.skipped ? L"\n\nAlguns itens foram ignorados (arquivos comprimidos/criptografados pelo NTFS ou "
                                L"atalhos de pasta). Veja a lista no registro da janela principal."
                              : L"",
                 g_xs.errors ? L"\n\nATENÇÃO: alguns arquivos não puderam ser extraídos. Veja o registro da "
                               L"janela principal."
                             : L"");
        SetWindowTextW(g_xstatus, g_xs.cancelled ? L"Cancelado." : L"Concluído.");
        if (!g_xclose_after)
            MessageBoxW(h, t, X_TITLE, (g_xs.errors ? MB_ICONWARNING : MB_ICONINFORMATION) | MB_OK);
        else {
            EnableWindow(g_hwnd, TRUE);
            DestroyWindow(h);
        }
        return 0;
    }
    case WM_CLOSE:
        if (g_xrunning) {
            if (MessageBoxW(h, L"Uma extração está em andamento. Cancelar e fechar?", X_TITLE,
                            MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) == IDYES) {
                g_xclose_after = 1;
                g_cancel = 1;
            }
            return 0;
        }
        EnableWindow(g_hwnd, TRUE); /* antes de destruir: o foco volta para a janela principal */
        DestroyWindow(h);
        return 0;
    case WM_DESTROY:
        if (g_fs_ok) fs_close(&g_fs);
        g_fs_ok = 0;
        g_xres = 0;
        found_free(&g_found);
        dl_free(&g_cur);
        free(g_xsel);
        g_xsel = NULL;
        imgsrc_close();
        g_xw = NULL;
        g_xclose_after = 0;
        EnableWindow(g_hwnd, TRUE);
        SetForegroundWindow(g_hwnd);
        SetWindowTextW(g_status, L"Pronto.");
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

static void open_explorer(void)
{
    static int registered;
    RECT r;
    if (!registered) {
        WNDCLASSW wc;
        memset(&wc, 0, sizeof(wc));
        wc.lpfnWndProc = xproc;
        wc.hInstance = GetModuleHandleW(NULL);
        wc.hIcon = LoadIconW(wc.hInstance, MAKEINTRESOURCEW(1));
        wc.hCursor = LoadCursor(NULL, IDC_ARROW);
        wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
        wc.lpszClassName = L"hdcloneExplorer";
        RegisterClassW(&wc);
        registered = 1;
    }
    r.left = 0; r.top = 0; r.right = S(680); r.bottom = S(520);
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    EnableWindow(g_hwnd, FALSE);
    CreateWindowW(L"hdcloneExplorer", X_TITLE, WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                  r.right - r.left, r.bottom - r.top, g_hwnd, NULL, GetModuleHandleW(NULL), NULL);
    if (!g_xw) { EnableWindow(g_hwnd, TRUE); imgsrc_close(); return; }
    ShowWindow(g_xw, SW_SHOW);
    UpdateWindow(g_xw);
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show)
{
    INITCOMMONCONTROLSEX icc;
    NONCLIENTMETRICSW ncm;
    WNDCLASSW wc;
    RECT r;
    MSG m;
    HDC dc;
    (void)prev; (void)cmd;

    icc.dwSize = sizeof(icc);
    icc.dwICC = ICC_LISTVIEW_CLASSES | ICC_PROGRESS_CLASS | ICC_STANDARD_CLASSES;
    InitCommonControlsEx(&icc);

    /* Windows 64 bits: abre a versao 64 bits (necessaria para o VSS), se existir */
    if (relaunch_64("hdclone-gui64.exe", 0, NULL) == 0) return 0;
    /* COM na thread da janela + seguranca COM exigida pelo VSS (antes de qualquer dialogo) */
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    vss_security();

    dc = GetDC(NULL);
    g_scale = GetDeviceCaps(dc, LOGPIXELSY) / 96.0;
    ReleaseDC(NULL, dc);
    if (g_scale < 1.0) g_scale = 1.0;

    memset(&ncm, 0, sizeof(ncm));
    ncm.cbSize = sizeof(ncm); /* compilado com _WIN32_WINNT=0x0501: tamanho aceito pelo XP */
    SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0);
    g_font = CreateFontIndirectW(&ncm.lfMessageFont);
    ncm.lfMessageFont.lfWeight = FW_BOLD;
    g_bold = CreateFontIndirectW(&ncm.lfMessageFont);

    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = wndproc;
    wc.hInstance = inst;
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = L"hdcloneGui";
    RegisterClassW(&wc);

    r.left = 0; r.top = 0; r.right = S(640); r.bottom = S(730);
    AdjustWindowRect(&r, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX, FALSE);
    CreateWindowW(L"hdcloneGui", APP_TITLE, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
                  CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left, r.bottom - r.top, NULL, NULL, inst, NULL);
    ShowWindow(g_hwnd, show);
    UpdateWindow(g_hwnd);

    while (GetMessageW(&m, NULL, 0, 0) > 0) {
        if (!(g_xw && IsDialogMessageW(g_xw, &m)) && !IsDialogMessageW(g_hwnd, &m)) {
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
    }
    return 0;
}
