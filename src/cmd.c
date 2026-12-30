#include "cmd.h"
#include <string.h>
#include "sys_table.h"
#include "__stdlib.h"

const char TEMP[] = "TEMP";
const char _mc_con[] = ".mc.con";
const char _cmd_history[] = ".cmd_history";

static cmd_ctx_t ctx = { 
    0,
    .umask = 022
};

extern uint32_t butter_psram_size;
size_t __in_hfa() get_heap_total() {
    return configTOTAL_HEAP_SIZE + butter_psram_size;
}
char* __in_hfa() copy_str(const char* s) {
    if (!s) return NULL;
    char* res = (char*)pvPortMalloc(strlen(s) + 1);
    if (!res) return NULL;
    strcpy(res, s);
    return res;
}

cmd_ctx_t* __in_hfa() clone_ctx(cmd_ctx_t* src) {
    cmd_ctx_t* res = __new_ctx();
    if (src->argc && src->argv) {
        res->argc = src->argc;
        res->argv = (char**)pvPortCalloc(res->argc + 1, sizeof(char*));
        for(int i = 0; i < src->argc; ++i) {
            res->argv[i] = copy_str(src->argv[i]);
        }
    }
    if (src->orig_cmd) {
        res->orig_cmd = copy_str(src->orig_cmd);
    }
    // change owner
    if (src->std_in) {
        res->std_in = src->std_in;
        src->std_in = 0;
    }
    if (src->std_out) {
        res->std_out = src->std_out;
        src->std_out = 0;
    }
    if (src->std_err) {
        res->std_err = src->std_err;
        src->std_err = 0;
    }
    if (src->vars_num && src->vars) {
        res->vars = (vars_t*)pvPortMalloc( sizeof(vars_t) * src->vars_num );
        res->vars_num = src->vars_num;
        for (size_t i = 0; i < src->vars_num; ++i) {
            if (src->vars[i].value) {
                res->vars[i].value = copy_str(src->vars[i].value);
            }
            res->vars[i].key = copy_str(src->vars[i].key);
        }
    }
    res->pboot_ctx = src->pboot_ctx; src->pboot_ctx = 0;
    res->prev = src->prev; src->prev = 0;
    res->next = src->next; src->next = 0;
    res->stage = src->stage;
    res->ret_code = src->ret_code;
    res->user_data = 0;
    res->force_flash = src->force_flash;
    res->umask = src->umask;
    return res;
}

// std_in, std_out and std_err may be shared with the child processes (see __posix_spawn), so the last one closes the file
void __in_hfa() share_std(FIL* f) {
    vTaskSuspendAll();
    ++f->pending_descriptors;
    xTaskResumeAll();
}
static void __in_hfa() close_std(FIL* f) {
    vTaskSuspendAll();
    const bool shared = f->pending_descriptors > 0;
    if (shared) --f->pending_descriptors;
    xTaskResumeAll();
    if (!shared) {
        f_close(f);
        vPortFree(f);
    }
}

void cleanup_pfiles(cmd_ctx_t* ctx);
void __in_hfa() cleanup_ctx(cmd_ctx_t* src) {
    // goutf("cleanup_ctx: [%p]\n", src);
    if (src->argv) {
        for(int i = 0; i < src->argc; ++i) {
            vPortFree(src->argv[i]);
        }
        vPortFree(src->argv);
    }
    src->argv = 0;
    src->argc = 0;
    if (src->orig_cmd) {
        vPortFree(src->orig_cmd);
        src->orig_cmd = 0;
    }
    if (src->std_in) {
        close_std(src->std_in);
        src->std_in = 0;
    }
    if (src->std_out) {
        if (src->std_err == src->std_out) {
            src->std_err = 0;
        }
        close_std(src->std_out);
        src->std_out = 0;
    }
    if (src->std_err) {
        close_std(src->std_err);
        src->std_err = 0;
    }
    src->detached = false;
    src->ret_code = 0;
    src->prev = 0; // TODO: ensure old style PIPE is not broken in this case
    src->next = 0;
    src->stage = INITIAL;
    if (src->user_data) {
        vPortFree(src->user_data);
        src->user_data = 0;
    }
    src->force_flash = false;
    src->sig_pending = 0; // the next application should not get the signals and use the handlers of this one
    src->sig_blocked = 0;
    memset(src->sig_handler, 0, sizeof(src->sig_handler));
    cleanup_pfiles(src);
    __free_ctx(src);
    // gouta("cleanup_ctx <<\n");
}
void cleanup_bootb_ctx(cmd_ctx_t* ctx); // app
void __in_hfa() remove_ctx(cmd_ctx_t* src) {
    if (!src) return;
    // goutf("remove_ctx: [%p]\n", src);
    if (src->argv) {
        for(int i = 0; i < src->argc; ++i) {
            vPortFree(src->argv[i]);
        }
        vPortFree(src->argv);
    }
    if (src->orig_cmd) {
        vPortFree(src->orig_cmd);
    }
    if (src->std_in) close_std(src->std_in);
    if (src->std_out && src->std_out != src->std_err) close_std(src->std_out);
    if (src->std_err) close_std(src->std_err);
    if (src->vars) {
        for (size_t i = 0; i < src->vars_num; ++i) {
            if (src->vars[i].key) {
                vPortFree((void*)src->vars[i].key);
            }
            if (src->vars[i].value) {
                vPortFree(src->vars[i].value);
            }
        }
        vPortFree(src->vars);
        src->vars = 0;
    }
    cleanup_bootb_ctx(src);
    cleanup_pfiles(src);
    src->next = 0; // each pipe should remove it by self
    if (src->user_data) {
        vPortFree(src->user_data);
    }
    __free_ctx(src);
    vPortFree(src);
    // gouta("remove_ctx <<\n");
}
void __in_hfa() remove_pipe(cmd_ctx_t* src) {
    cmd_ctx_t* ctxi = src->next;
    src->next = 0;
    while(ctxi) {
        cmd_ctx_t* next = ctxi->next;
        remove_ctx(ctxi);
        ctxi = next;
    }
}
cmd_ctx_t* __in_hfa() get_cmd_startup_ctx() {
    return &ctx;
}
cmd_ctx_t* __in_hfa() get_cmd_ctx() {
    const TaskHandle_t th = xTaskGetCurrentTaskHandle();
    return th ? (cmd_ctx_t*) pvTaskGetThreadLocalStoragePointer(th, 0) : &ctx;
}
void __in_hfa() set_cmd_ctx(cmd_ctx_t* ctx) {
    const TaskHandle_t th = xTaskGetCurrentTaskHandle();
    if (th) vTaskSetThreadLocalStoragePointer(th, 0, ctx);
}

FIL* __in_hfa() get_stdout() {
    cmd_ctx_t* pctx = get_cmd_ctx();
    FIL* res = pctx ? pctx->std_out : ctx.std_out;
    return res;
}
FIL* __in_hfa() get_stderr() {
    cmd_ctx_t* pctx = get_cmd_ctx();
    return pctx ? pctx->std_err : ctx.std_err;
}
char* __in_hfa() get_curr_dir() {
    cmd_ctx_t* pctx = get_cmd_ctx();
    return get_ctx_var(pctx ? pctx : &ctx, "CD");
}
char* __in_hfa() next_token(char* t) {
    char *t1 = t + strlen(t);
    while(!*t1++);
    return t1 - 1;
}
char* __in_hfa() concat(const char* s1, const char* s2) {
    size_t s = strlen(s1);
    char* res = (char*)pvPortMalloc(s + strlen(s2) + 2);
    if (!res) return res;
    strcpy(res, s1);
    res[s] = '/';
    strcpy(res + s + 1, s2);
    return res;
}
char* __in_hfa() concat2(const char* s1, size_t s, const char* s2) {
    char* res = (char*)pvPortMalloc(s + strlen(s2) + 2);
    if (!res) return res;
    memcpy(res, s1, s);
    res[s] = '/';
    strcpy(res + s + 1, s2);
    return res;
}

// full name without "." and "..", it is counted from the directory (first s characters of the dir), if it is not started by a separator
static char* __in_hfa() full_path(const char* dir, size_t s, const char* path) {
    if (!path) return 0;
    if (path[0] == '0' && path[1] == ':') { // drive
        path += 2;
        s = 0;
    }
    if (*path == '/' || *path == '\\') s = 0;
    char* res = (char*)pvPortMalloc(s + strlen(path) + 3);
    if (!res) return 0;
    res[0] = '/';
    memcpy(res + 1, dir, s);
    res[s + 1] = '/';
    strcpy(res + s + 2, path);
    char* d = res; // end of the result, it is always before the next name
    const char* p = res;
    while (*p) {
        const char* n = ++p;
        while (*p && *p != '/' && *p != '\\') ++p;
        const size_t len = p - n;
        if (!len || (len == 1 && n[0] == '.')) continue;
        if (len == 2 && n[0] == '.' && n[1] == '.') {
            while (d > res && *--d != '/');
            continue;
        }
        *d++ = '/';
        memmove(d, n, len);
        d += len;
    }
    if (d == res) *d++ = '/';
    *d = 0;
    return res;
}

static char* __in_hfa() cd_path(const char* cd, const char* path) {
    if (!cd) cd = "";
    return full_path(cd, strlen(cd), path);
}

// FatFs has no current directory (and it is the only one for all of tasks there), so CD of the current context is applied here
FRESULT __in_hfa() cd_open(FIL* fp, const TCHAR* path, BYTE mode) {
    char* p = cd_path(get_curr_dir(), path);
    FRESULT res = f_open(fp, p, mode);
    vPortFree(p);
    return res;
}
FRESULT __in_hfa() cd_stat(const TCHAR* path, FILINFO* fno) {
    char* p = cd_path(get_curr_dir(), path);
    FRESULT res = f_stat(p, fno);
    vPortFree(p);
    return res;
}
FRESULT __in_hfa() cd_opendir(DIR* dp, const TCHAR* path) {
    char* p = cd_path(get_curr_dir(), path);
    FRESULT res = f_opendir(dp, p);
    vPortFree(p);
    return res;
}
FRESULT __in_hfa() cd_mkdir(const TCHAR* path) {
    char* p = cd_path(get_curr_dir(), path);
    FRESULT res = f_mkdir(p);
    vPortFree(p);
    return res;
}
FRESULT __in_hfa() cd_unlink(const TCHAR* path) {
    const char* cd = get_curr_dir();
    char* p = cd_path(cd, path);
    FRESULT res = p && cd && strcmp(p, cd) == 0 ? FR_DENIED : f_unlink(p); // the current directory is in use
    vPortFree(p);
    return res;
}
FRESULT __in_hfa() cd_rename(const TCHAR* path_old, const TCHAR* path_new) {
    char* p1 = cd_path(get_curr_dir(), path_old);
    char* p2 = cd_path(get_curr_dir(), path_new);
    FRESULT res = f_rename(p1, p2);
    vPortFree(p2);
    vPortFree(p1);
    return res;
}

void __in_hfa() set_ctx_var(cmd_ctx_t* ctx, const char* key, const char* val) {
    if (!ctx || !key || !val) return;
    char* v;
    if (strcmp(key, "CD") == 0 || strcmp(key, "BASE") == 0 || strcmp(key, TEMP) == 0) {
        v = cd_path(get_ctx_var(ctx, "CD"), val);
    } else {
        v = copy_str(val);
    }
  //  taskENTER_CRITICAL();
    for (size_t i = 0; i < ctx->vars_num; ++i) {
        if (0 == strcmp(key, ctx->vars[i].key)) {
            if( ctx->vars[i].value ) {
                vPortFree(ctx->vars[i].value);
            }
            ctx->vars[i].value = v;
            // goutf("%d/%d %s=%s\n", i+1, ctx->vars_num, key, ctx->vars[i].value);
   //         taskEXIT_CRITICAL();
            return;
        }
    }
    // not found
    if (ctx->vars == NULL) {
        // initial state
        ctx->vars = (vars_t*)pvPortMalloc(sizeof(vars_t));
    } else {
        vars_t* old = ctx->vars;
        ctx->vars = (vars_t*)pvPortMalloc( sizeof(vars_t) * (ctx->vars_num + 1) );
        memcpy(ctx->vars, old, sizeof(vars_t) * ctx->vars_num);
        vPortFree(old);
    }
    ctx->vars[ctx->vars_num].key = copy_str(key);
    ctx->vars[ctx->vars_num].value = v;
    ctx->vars_num++;
    // goutf("%d/%d %s=%s\n", ctx->vars_num, ctx->vars_num, key, ctx->vars[ctx->vars_num - 1].value);
   // taskEXIT_CRITICAL();
}

char* __in_hfa() get_ctx_var(cmd_ctx_t* ctx, const char* key) {
    taskENTER_CRITICAL();
    char* res = NULL;
    for (size_t i = 0; i < ctx->vars_num; ++i) {
        if (0 == strcmp(key, ctx->vars[i].key)) {
            res = ctx->vars[i].value;
            break;
        }
    }
    taskEXIT_CRITICAL();
    return res;
}

static char* __in_hfa() create_and_test(const char* dir, size_t s, const char* cmd, FILINFO* pfileinfo) {
    char* res = full_path(dir, s, cmd);
    if (res && (f_stat(res, pfileinfo) != FR_OK || (pfileinfo->fattrib & AM_DIR))) {
        vPortFree(res);
        res = 0;
    }
    return res;
}

bool __in_hfa() exists(cmd_ctx_t* ctx) {
    if (ctx->argc == 0) {
        return false;
    }
    char* res = 0;
    const char* cmd = ctx->argv[0];
    // goutf("[%p] cmd: %s\n", ctx, cmd);
    FILINFO* pfileinfo = (FILINFO*)pvPortMalloc(sizeof(FILINFO));
    const bool path_in_cmd = strchr(cmd, '/') || strchr(cmd, '\\');
    for (int i = 0; !res && i < 2; ++i) { // BASE, CD (or CD, BASE for a command with a path)
        const char* dir = get_ctx_var(ctx, i == path_in_cmd ? "BASE" : "CD");
        if (dir) res = create_and_test(dir, strlen(dir), cmd, pfileinfo);
    }
    const char* path = get_ctx_var(ctx, "PATH");
    while (!res && path && *path) {
        const char* e = path;
        while (*e && *e != ';' && *e != ':' && *e != ',') ++e;
        res = create_and_test(path, e - path, cmd, pfileinfo);
        path = *e ? e + 1 : e;
    }
    if (!res) res = create_and_test("", 0, cmd, pfileinfo); // the root
    vPortFree(pfileinfo);
    if (res) {
        // goutf("Found: %s\n", res);
        if(ctx->orig_cmd) vPortFree(ctx->orig_cmd);
        ctx->orig_cmd = res;
        ctx->stage = FOUND;
    }
    if (ctx->next) {
        if(!exists(ctx->next)) {
            return false;
        }
    }
    return res != 0;
}

#include "sound.h"
#include "graphics.h"

inline static void type_char(string_t* s_cmd, char c) {
    __putc(c);
    string_push_back_c(s_cmd, c);
}

// rest of the name, if it starts with l; 0 - it does not
static const char* __in_hfa() next_on(const char* l, const char* name, bool in_quotas) {
    if (!in_quotas && strchr(name, ' ')) return 0;
    for (; *l; ++l, ++name) {
        if (*l != *name && ((*l ^ *name) != 0x20 || (*l | 0x20) < 'a' || (*l | 0x20) > 'z')) return 0;
    }
    return name;
}

void __in_hfa() cmd_tab(cmd_ctx_t* ctx, string_t* s_cmd) {
    const char* w = s_cmd->p; // the last word
    const char* n = w; // the last name in the path
    bool in_quotas = false;
    bool command = true; // the word is a name of an application
    for (const char* p = w; *p; ++p) {
        if (*p == '/') {
            n = p + 1;
            continue;
        }
        if (*p == '"') {
            in_quotas = !in_quotas;
            if (!in_quotas) command = false;
        }
        else if (in_quotas) continue;
        else if (*p == ' ') command = command && p == w;
        else if (*p == '|' || *p == '&') command = true;
        else if (*p == '>') command = false;
        else continue;
        w = n = p + 1;
    }
    DIR* pdir = (DIR*)pvPortMalloc(sizeof(DIR));
    FILINFO* pfileInfo = (FILINFO*)pvPortMalloc(sizeof(FILINFO));
    string_t* s_b = new_string_cl(w, n - w); // folder
    string_t* res = new_string_v();
    int cnt = 0;
    for (int i = 0; !cnt && i < (n == w && command ? 2 : 1); ++i) {
        if (cd_opendir(pdir, n != w ? s_b->p : get_ctx_var(ctx, command && !i ? "BASE" : "CD")) != FR_OK) continue;
        while (f_readdir(pdir, pfileInfo) == FR_OK && pfileInfo->fname[0]) {
            const char* rest = *n ? next_on(n, pfileInfo->fname, in_quotas) : 0;
            if (!rest) continue;
            if (!cnt++) {
                string_replace_cs(res, rest);
                if (pfileInfo->fattrib & AM_DIR) string_push_back_c(res, '/');
                else if (in_quotas) string_push_back_c(res, '"');
            } else { // common part only
                size_t k = 0;
                while (res->p[k] && res->p[k] == rest[k]) ++k;
                string_resize(res, k);
            }
        }
        f_closedir(pdir);
    }
    for (const char* p = res->p; *p; ++p) {
        type_char(s_cmd, *p);
    }
    if (cnt != 1) {
        blimp(10, 5);
    }
    delete_string(res);
    delete_string(s_b);
    vPortFree(pfileInfo);
    vPortFree(pdir);
}

int __in_hfa() history_steps(cmd_ctx_t* ctx, int cmd_history_idx, string_t* s_cmd) {
    char* tmp = get_ctx_var(ctx, TEMP);
    if(!tmp) tmp = "";
    size_t cdl = strlen(tmp);
    char * cmd_history_file = concat(tmp, _cmd_history);
    FIL* pfh = (FIL*)pvPortMalloc(sizeof(FIL));
    int idx = 0;
    UINT br;
    string_resize(s_cmd, 0);
    if (f_open(pfh, cmd_history_file, FA_READ) != FR_OK) {
        vPortFree(pfh);
        vPortFree(cmd_history_file);
        return idx;
    }
    char* b = (char*)pvPortMalloc(512);
    bool found = false;
    while(!found && f_read(pfh, b, 512, &br) == FR_OK && br) {
        for(size_t i = 0; i < br; ++i) {
            char t = b[i];
            if(t == '\n') { // next line
                if(cmd_history_idx == idx) {
                    found = true; // stop reading, otherwise next block tail will be appended
                    break;
                }
                string_resize(s_cmd, 0);
                idx++;
            } else if (t != '\r') {
                string_push_back_c(s_cmd, t);
            }
        }
    }
    vPortFree(b);
    f_close(pfh);
    vPortFree(pfh);
    vPortFree(cmd_history_file);
    return idx;
}


inline static char replace_spaces0(char t) {
    return (t == ' ') ? 0 : t;
}

inline static size_t __in_hfa() in_quotas(size_t i, string_t* pcmd, string_t* t) {
    for (; i < pcmd->size; ++i) {
        char c = pcmd->p[i];
        if (c == '"') {
            return i;
        }
        string_push_back_c(t, c);
    }
    return i;
}

#include "../../api/m-os-api-c-list.h"

inline static void __in_hfa() tokenize_cmd(list_t* lst, string_t* pcmd, cmd_ctx_t* ctx) {
    while (pcmd->size && pcmd->p[0] == ' ') { // remove trailing spaces
        string_clip(pcmd, 0);
    }
    if (!pcmd->size) {
        return;
    }
    bool in_space = false;
    int inTokenN = 0;
    string_t* t = new_string_v();
    for (size_t i = 0; i < pcmd->size; ++i) {
        char c = pcmd->p[i];
        if (c == '"') {
            if(t->size) {
                list_push_back(lst, t);
                t = new_string_v();
            }
            i = in_quotas(++i, pcmd, t);
            in_space = false;
            continue;
        }
        c = replace_spaces0(c);
        if (in_space) {
            if(c) { // token started
                in_space = false;
                list_push_back(lst, t);
                t = new_string_v();
            }
        } else if(!c) { // not in space, after the token
            in_space = true;
        }
        string_push_back_c(t, c);
    }
    if (t->size) list_push_back(lst, t);
    else delete_string(t);
}

inline static void __in_hfa() cmd_write_history(cmd_ctx_t* ctx, string_t* s_cmd) {
    char* tmp = get_ctx_var(ctx, TEMP);
    if(!tmp) tmp = "";
    size_t cdl = strlen(tmp);
    char * cmd_history_file = concat(tmp, _cmd_history);
    FIL* pfh = (FIL*)pvPortMalloc(sizeof(FIL));
    f_open(pfh, cmd_history_file, FA_OPEN_ALWAYS | FA_WRITE | FA_OPEN_APPEND);
    UINT br;
    f_write(pfh, s_cmd->p, s_cmd->size, &br);
    f_write(pfh, "\n", 1, &br);
    f_close(pfh);
    vPortFree(pfh);
    vPortFree(cmd_history_file);
}

inline static string_t* __in_hfa() get_std_out1(bool* p_append, string_t* pcmd, size_t i0, size_t sz) {
    string_t* std_out_file = new_string_v();
    for (size_t i = i0; i < sz; ++i) {
        char c = pcmd->p[i];
        if (i == i0 && c == '>') {
            *p_append = true;
            continue;
        }
        if (c == '"') {
            in_quotas(++i, pcmd, std_out_file);
            break;
        }
        if (c != ' ') {
            string_push_back_c(std_out_file, c);
        }
    }
    return std_out_file;
}

inline static string_t* __in_hfa() get_std_out0(bool* p_append, string_t* pcmd) {
    bool in_quotas = false;
    size_t sz = pcmd->size;
    for (size_t i = 0; i < sz; ++i) {
        char c = pcmd->p[i];
        if (c == '"') {
            in_quotas = !in_quotas;
        }
        if (!in_quotas && c == '>') {
            string_t* t = get_std_out1(p_append, pcmd, i + 1, sz);
            string_resize(pcmd, i); // use only left side of the string
            return t;
        }
    }
    return NULL;
}

inline static bool __in_hfa() prepare_ctx(string_t* pcmd, cmd_ctx_t* ctx) {
    bool in_quotas = false;
    bool append = false;
    string_t* std_out_file = get_std_out0(&append, pcmd);
    if (std_out_file) {
        ctx->std_out = (FIL*)pvPortCalloc(1, sizeof(FIL));
        if (FR_OK != cd_open(ctx->std_out, std_out_file->p, FA_WRITE | (append ? FA_OPEN_APPEND : FA_CREATE_ALWAYS))) {
            goutf("Unable to open file: '%s'\n", std_out_file->p);
            delete_string(std_out_file);
            return false;
        }
        delete_string(std_out_file);
    }

    list_t* lst = new_list_v((alloc_fn_ptr_t)new_string_v, (dealloc_fn_ptr_t)delete_string, NULL);
    tokenize_cmd(lst, pcmd, ctx);
    if (!lst->size) {
        delete_list(lst);
        return false;
    }

    ctx->argc = lst->size;
    // +1, because of ISO C std (C99 §5.1.2.2.1) said: "The value of argv[argc] shall be a null pointer"
    ctx->argv = (char**)pvPortCalloc(lst->size + 1, sizeof(char*));
    node_t* n = lst->first;
    for(size_t i = 0; i < lst->size && n != NULL; ++i, n = n->next) {
        ctx->argv[i] = copy_str(c_str(n->data));
    }
    delete_list(lst);
    if (ctx->orig_cmd) vPortFree(ctx->orig_cmd);
    ctx->orig_cmd = copy_str(ctx->argv[0]);
    ctx->stage = PREPARED;
    return true;
}

inline static cmd_ctx_t* __in_hfa() new_ctx(cmd_ctx_t* src) {
    cmd_ctx_t* res = __new_ctx();
    if (src->vars_num && src->vars) {
        res->vars = (vars_t*)pvPortMalloc( sizeof(vars_t) * src->vars_num );
        res->vars_num = src->vars_num;
        for (size_t i = 0; i < src->vars_num; ++i) {
            if (src->vars[i].value) {
                res->vars[i].value = copy_str(src->vars[i].value);
            }
            res->vars[i].key = copy_str(src->vars[i].key);
        }
    }
    res->stage = src->stage;
    return res;
}

bool __in_hfa() cmd_enter_helper(cmd_ctx_t* ctx, string_t* s_cmd) {
    if (s_cmd->size) {
        cmd_write_history(ctx, s_cmd);
    } else {
        goto r2;
    }
    bool exit = false;
    bool in_qutas = false;
    cmd_ctx_t* ctxi = ctx;
    string_t* t = new_string_v();
    for (size_t i = 0; i <= s_cmd->size; ++i) {
        char c = s_cmd->p[i];
        if (!c) {
            exit = prepare_ctx(t, ctxi);
            break;
        }
        if (c == '"') {
            in_qutas = !in_qutas;
        }
        if (!in_qutas && c == '|') {
            cmd_ctx_t* curr = ctxi;
            exit = prepare_ctx(t, curr);
            if (!exit) break; // nothing to run before '|'
            cmd_ctx_t* next = new_ctx(ctxi);
            curr->std_out = (FIL*)pvPortCalloc(1, sizeof(FIL));
            curr->std_err = curr->std_out;
            next->std_in = (FIL*)pvPortCalloc(1, sizeof(FIL));
            f_open_pipe(curr->std_out, next->std_in);
            curr->detached = true;
            next->prev = curr;
            curr->next = next;
            next->detached = false;
            ctxi = next;
            string_resize(t, 0);
            continue;
        }
        if (!in_qutas && c == '&') {
            exit = prepare_ctx(t, ctxi);
            ctxi->detached = true;
            string_resize(t, 0);
            break;
        }
        string_push_back_c(t, c);
    }
    delete_string(t);
    if (exit) { // prepared ctx
        return true;
    }
    remove_pipe(ctx);
    cleanup_ctx(ctx); // base ctx to be there
r2:
    return false;
}

void __in_hfa() op_console(cmd_ctx_t* ctx, FRFpvUpU_ptr_t fn, BYTE mode) {
    char* tmp = get_ctx_var(ctx, TEMP);
    if(!tmp) tmp = "";
    size_t cdl = strlen(tmp);
    char * mc_con_file = concat(tmp, _mc_con);
    FIL* pfh = (FIL*)pvPortMalloc(sizeof(FIL));
    if (FR_OK != f_open(pfh, mc_con_file, mode)) {
        goto r;
    }
    size_t sz = (get_screen_width() * get_screen_height() * get_screen_bitness()) >> 3;
    UINT rb;
    fn(pfh, get_buffer(), sz, &rb);
    f_close(pfh);
r:
    vPortFree(pfh);
    vPortFree(mc_con_file);
}

bool __in_hfa() f_read_str(FIL* f, char* buf, size_t lim) {
    UINT br;
    if (f_read(f, buf, lim, &br) != FR_OK || br == 0) {
        return false;
    }
    if (buf[0] == '\r') {
        for (size_t i = 1; i < br; ++i) {
            buf[i - 1] = buf[i];
            if(buf[i] == '\n') {
               if (i != 1 && buf[i - 2] == '\r') buf[i - 2] = 0;
                buf[i - 1] = 0;
                f_lseek(f, f_tell(f) + i - br);
                return true;
            }
        }
    }
    for (size_t i = 0; i < br; ++i) {
        if(buf[i] == '\n') {
            if (i != 0 && buf[i - 1] == '\r') buf[i - 1] = 0;
            buf[i] = 0;
            f_lseek(f, f_tell(f) + i + 1 - br);
            return true;
        }
    }
    buf[br - 1] = 0;
    f_lseek(f, f_tell(f) - 1);
    return true;
}
