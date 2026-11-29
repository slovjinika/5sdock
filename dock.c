#define _POSIX_C_SOURCE 200809L

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <glib.h>
#include <glib/gstdio.h>
#include <gtk/gtk.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define SECONDS_PER_DAY 86400.0
#define MAX_APPS 64
#define MAX_ICONS 16

typedef struct {
    char *name;
    char *cmd;
    char *icon_names[MAX_ICONS];
    int icon_count;
    int clicks;
    bool has_last_used;
    double last_used;
    char abc_group;
    bool is_stale;
} AppState;

typedef struct {
    int full_height;
    int hidden_height;
    int icon_size;
    int hide_delay_ms;

    int stale_days;
    double abc_a_cutoff;
    double abc_b_cutoff;

    char *hidden_strip;
    char *menu_info_text;
    char *stale_bg;
    char *stale_border;
    char *stale_hover_bg;
    char *stale_hover_border;
    char *group_a_bg;
    char *group_a_border;
    char *group_a_hover_bg;
    char *group_a_hover_border;
    char *group_b_bg;
    char *group_b_border;
    char *group_b_hover_bg;
    char *group_b_hover_border;
    char *group_c_bg;
    char *group_c_border;
    char *group_c_hover_bg;
    char *group_c_hover_border;

    AppState apps[MAX_APPS];
    int app_count;
} DockConfig;

typedef struct {
    char *script_dir;
    char *config_path;
    char *data_path;
    char *backup_path;

    DockConfig cfg;
    int panel_width;
    bool is_hidden;
    guint hide_timer_id;

    GtkCssProvider *css_provider;
    GtkWidget *window;
    GtkWidget *box;
} DockApp;

typedef struct {
    DockApp *app;
    int app_index;
} AppActionCtx;

/* --- Minimal JSON value parser for config and stats --- */

typedef enum {
    J_NULL,
    J_BOOL,
    J_NUMBER,
    J_STRING,
    J_ARRAY,
    J_OBJECT
} JsonType;

typedef struct JsonVal JsonVal;

struct JsonPair {
    char *key;
    JsonVal *val;
};

struct JsonVal {
    JsonType type;
    bool b;
    double num;
    char *str;
    struct {
        JsonVal **items;
        size_t len;
        size_t cap;
    } arr;
    struct {
        struct JsonPair *pairs;
        size_t len;
        size_t cap;
    } obj;
};

typedef struct {
    const char *p;
} JsonParser;

static void json_free(JsonVal *v) {
    if (!v) return;
    switch (v->type) {
        case J_STRING:
            g_free(v->str);
            break;
        case J_ARRAY:
            for (size_t i = 0; i < v->arr.len; i++) {
                json_free(v->arr.items[i]);
            }
            g_free(v->arr.items);
            break;
        case J_OBJECT:
            for (size_t i = 0; i < v->obj.len; i++) {
                g_free(v->obj.pairs[i].key);
                json_free(v->obj.pairs[i].val);
            }
            g_free(v->obj.pairs);
            break;
        default:
            break;
    }
    g_free(v);
}

static void skip_ws(JsonParser *jp) {
    while (*jp->p && isspace((unsigned char)*jp->p)) {
        jp->p++;
    }
}

static int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

static JsonVal *parse_json_value(JsonParser *jp);

static char *parse_json_string_raw(JsonParser *jp) {
    if (*jp->p != '"') return NULL;
    jp->p++;
    GString *sb = g_string_new(NULL);
    while (*jp->p) {
        char c = *jp->p++;
        if (c == '"') {
            return g_string_free(sb, FALSE);
        }
        if (c == '\\') {
            char esc = *jp->p++;
            if (!esc) {
                g_string_free(sb, TRUE);
                return NULL;
            }
            switch (esc) {
                case '"':  g_string_append_c(sb, '"'); break;
                case '\\': g_string_append_c(sb, '\\'); break;
                case '/':  g_string_append_c(sb, '/'); break;
                case 'b':  g_string_append_c(sb, '\b'); break;
                case 'f':  g_string_append_c(sb, '\f'); break;
                case 'n':  g_string_append_c(sb, '\n'); break;
                case 'r':  g_string_append_c(sb, '\r'); break;
                case 't':  g_string_append_c(sb, '\t'); break;
                case 'u': {
                    int code = 0;
                    for (int i = 0; i < 4; i++) {
                        int d = hex_digit(*jp->p++);
                        if (d < 0) {
                            g_string_free(sb, TRUE);
                            return NULL;
                        }
                        code = (code << 4) | d;
                    }
                    gunichar u = (gunichar)code;
                    if (u >= 0xD800 && u <= 0xDBFF && jp->p[0] == '\\' && jp->p[1] == 'u') {
                        int low = 0;
                        jp->p += 2;
                        for (int i = 0; i < 4; i++) {
                            int d = hex_digit(*jp->p++);
                            if (d < 0) {
                                g_string_free(sb, TRUE);
                                return NULL;
                            }
                            low = (low << 4) | d;
                        }
                        if (low >= 0xDC00 && low <= 0xDFFF) {
                            u = 0x10000 + (((u - 0xD800) << 10) | (low - 0xDC00));
                        }
                    }
                    char utf8[6] = {0};
                    gint len = g_unichar_to_utf8(u, utf8);
                    g_string_append_len(sb, utf8, len);
                    break;
                }
                default:
                    g_string_append_c(sb, esc);
                    break;
            }
        } else {
            g_string_append_c(sb, c);
        }
    }
    g_string_free(sb, TRUE);
    return NULL;
}

static JsonVal *parse_json_array(JsonParser *jp) {
    if (*jp->p != '[') return NULL;
    jp->p++;
    skip_ws(jp);

    JsonVal *v = g_new0(JsonVal, 1);
    v->type = J_ARRAY;

    if (*jp->p == ']') {
        jp->p++;
        return v;
    }

    while (*jp->p) {
        skip_ws(jp);
        JsonVal *elem = parse_json_value(jp);
        if (!elem) {
            json_free(v);
            return NULL;
        }
        if (v->arr.len == v->arr.cap) {
            v->arr.cap = v->arr.cap ? v->arr.cap * 2 : 8;
            v->arr.items = g_renew(JsonVal *, v->arr.items, v->arr.cap);
        }
        v->arr.items[v->arr.len++] = elem;

        skip_ws(jp);
        if (*jp->p == ',') {
            jp->p++;
        } else if (*jp->p == ']') {
            jp->p++;
            return v;
        } else {
            json_free(v);
            return NULL;
        }
    }

    json_free(v);
    return NULL;
}

static JsonVal *parse_json_object(JsonParser *jp) {
    if (*jp->p != '{') return NULL;
    jp->p++;
    skip_ws(jp);

    JsonVal *v = g_new0(JsonVal, 1);
    v->type = J_OBJECT;

    if (*jp->p == '}') {
        jp->p++;
        return v;
    }

    while (*jp->p) {
        skip_ws(jp);
        char *key = parse_json_string_raw(jp);
        if (!key) {
            json_free(v);
            return NULL;
        }
        skip_ws(jp);
        if (*jp->p != ':') {
            g_free(key);
            json_free(v);
            return NULL;
        }
        jp->p++;
        skip_ws(jp);

        JsonVal *val = parse_json_value(jp);
        if (!val) {
            g_free(key);
            json_free(v);
            return NULL;
        }

        if (v->obj.len == v->obj.cap) {
            v->obj.cap = v->obj.cap ? v->obj.cap * 2 : 8;
            v->obj.pairs = g_renew(struct JsonPair, v->obj.pairs, v->obj.cap);
        }
        v->obj.pairs[v->obj.len].key = key;
        v->obj.pairs[v->obj.len].val = val;
        v->obj.len++;

        skip_ws(jp);
        if (*jp->p == ',') {
            jp->p++;
        } else if (*jp->p == '}') {
            jp->p++;
            return v;
        } else {
            json_free(v);
            return NULL;
        }
    }

    json_free(v);
    return NULL;
}

static JsonVal *parse_json_value(JsonParser *jp) {
    skip_ws(jp);
    if (!*jp->p) return NULL;

    if (strncmp(jp->p, "null", 4) == 0) {
        jp->p += 4;
        JsonVal *v = g_new0(JsonVal, 1);
        v->type = J_NULL;
        return v;
    }
    if (strncmp(jp->p, "true", 4) == 0) {
        jp->p += 4;
        JsonVal *v = g_new0(JsonVal, 1);
        v->type = J_BOOL;
        v->b = true;
        return v;
    }
    if (strncmp(jp->p, "false", 5) == 0) {
        jp->p += 5;
        JsonVal *v = g_new0(JsonVal, 1);
        v->type = J_BOOL;
        v->b = false;
        return v;
    }
    if (*jp->p == '"') {
        char *s = parse_json_string_raw(jp);
        if (!s) return NULL;
        JsonVal *v = g_new0(JsonVal, 1);
        v->type = J_STRING;
        v->str = s;
        return v;
    }
    if (*jp->p == '[') {
        return parse_json_array(jp);
    }
    if (*jp->p == '{') {
        return parse_json_object(jp);
    }
    if (*jp->p == '-' || isdigit((unsigned char)*jp->p)) {
        char *end = NULL;
        errno = 0;
        double d = g_ascii_strtod(jp->p, &end);
        if (end == jp->p || errno == ERANGE) return NULL;
        jp->p = end;
        JsonVal *v = g_new0(JsonVal, 1);
        v->type = J_NUMBER;
        v->num = d;
        return v;
    }

    return NULL;
}

static JsonVal *json_parse_doc(const char *text) {
    if (!text) return NULL;
    JsonParser jp = { .p = text };
    JsonVal *root = parse_json_value(&jp);
    if (!root) return NULL;
    skip_ws(&jp);
    if (*jp.p != '\0') {
        json_free(root);
        return NULL;
    }
    return root;
}

static JsonVal *json_obj_get(const JsonVal *obj, const char *key) {
    if (!obj || obj->type != J_OBJECT || !key) return NULL;
    for (size_t i = 0; i < obj->obj.len; i++) {
        if (strcmp(obj->obj.pairs[i].key, key) == 0) {
            return obj->obj.pairs[i].val;
        }
    }
    return NULL;
}

static void json_escape_append(GString *sb, const char *s) {
    g_string_append_c(sb, '"');
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        switch (*p) {
            case '"':  g_string_append(sb, "\\\""); break;
            case '\\': g_string_append(sb, "\\\\"); break;
            case '\b': g_string_append(sb, "\\b"); break;
            case '\f': g_string_append(sb, "\\f"); break;
            case '\n': g_string_append(sb, "\\n"); break;
            case '\r': g_string_append(sb, "\\r"); break;
            case '\t': g_string_append(sb, "\\t"); break;
            default:
                if (*p < 0x20) {
                    g_string_append_printf(sb, "\\u%04x", *p);
                } else {
                    g_string_append_c(sb, (char)*p);
                }
                break;
        }
    }
    g_string_append_c(sb, '"');
}

/* --- Atomic file persistence --- */

static bool write_atomic_file(const char *target_path, const char *content) {
    char *dir = g_path_get_dirname(target_path);
    char *base = g_path_get_basename(target_path);
    char *tmp_name = g_strdup_printf("%s.%ld.tmp", base, (long)getpid());
    char *tmp_path = g_build_filename(dir, tmp_name, NULL);

    g_free(dir);
    g_free(base);
    g_free(tmp_name);

    int fd = open(tmp_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) {
        g_warning("Failed to open temp file %s: %s", tmp_path, g_strerror(errno));
        g_free(tmp_path);
        return false;
    }

    size_t len = strlen(content);
    size_t written = 0;
    bool ok = true;

    while (written < len) {
        ssize_t n = write(fd, content + written, len - written);
        if (n < 0) {
            if (errno == EINTR) continue;
            ok = false;
            break;
        }
        written += (size_t)n;
    }

    if (ok && fsync(fd) != 0) {
        ok = false;
    }
    if (close(fd) != 0) {
        ok = false;
    }

    if (ok && rename(tmp_path, target_path) != 0) {
        ok = false;
    }

    if (!ok) {
        g_warning("Failed to atomically write %s", target_path);
        unlink(tmp_path);
    }

    g_free(tmp_path);
    return ok;
}

/* --- Config & analytics --- */

static void set_str_field(char **dst, const char *val) {
    g_free(*dst);
    *dst = g_strdup(val);
}

static void add_default_app(DockConfig *cfg, const char *name, const char *cmd, const char *const *icons, int icon_count) {
    if (cfg->app_count >= MAX_APPS) return;
    AppState *a = &cfg->apps[cfg->app_count++];
    memset(a, 0, sizeof(*a));
    a->name = g_strdup(name);
    a->cmd = g_strdup(cmd);
    a->abc_group = 'C';
    for (int i = 0; i < icon_count && i < MAX_ICONS; i++) {
        a->icon_names[a->icon_count++] = g_strdup(icons[i]);
    }
}

static void load_default_config(DockConfig *cfg) {
    memset(cfg, 0, sizeof(*cfg));
    cfg->full_height = 50;
    cfg->hidden_height = 4;
    cfg->icon_size = 32;
    cfg->hide_delay_ms = 4000;

    cfg->stale_days = 30;
    cfg->abc_a_cutoff = 0.80;
    cfg->abc_b_cutoff = 0.95;

    set_str_field(&cfg->hidden_strip, "#dddddd");
    set_str_field(&cfg->menu_info_text, "#1f2937");
    set_str_field(&cfg->stale_bg, "rgba(229, 57, 53, 0.42)");
    set_str_field(&cfg->stale_border, "rgba(229, 57, 53, 0.85)");
    set_str_field(&cfg->stale_hover_bg, "rgba(229, 57, 53, 0.58)");
    set_str_field(&cfg->stale_hover_border, "rgba(229, 57, 53, 1.0)");
    set_str_field(&cfg->group_a_bg, "rgba(46, 125, 50, 0.36)");
    set_str_field(&cfg->group_a_border, "rgba(46, 125, 50, 0.80)");
    set_str_field(&cfg->group_a_hover_bg, "rgba(46, 125, 50, 0.52)");
    set_str_field(&cfg->group_a_hover_border, "rgba(46, 125, 50, 1.0)");
    set_str_field(&cfg->group_b_bg, "rgba(107, 114, 128, 0.22)");
    set_str_field(&cfg->group_b_border, "rgba(107, 114, 128, 0.45)");
    set_str_field(&cfg->group_b_hover_bg, "rgba(107, 114, 128, 0.36)");
    set_str_field(&cfg->group_b_hover_border, "rgba(107, 114, 128, 0.70)");
    set_str_field(&cfg->group_c_bg, "rgba(184, 190, 198, 0.16)");
    set_str_field(&cfg->group_c_border, "rgba(184, 190, 198, 0.35)");
    set_str_field(&cfg->group_c_hover_bg, "rgba(184, 190, 198, 0.30)");
    set_str_field(&cfg->group_c_hover_border, "rgba(184, 190, 198, 0.60)");

    const char *i_ff[] = {"firefox", "browser"};
    const char *i_gimp[] = {"gimp"};
    const char *i_word[] = {"libreoffice-writer"};
    const char *i_ink[] = {"inkscape", "org.inkscape.Inkscape"};
    const char *i_subl[] = {"sublime-text", "subl"};
    const char *i_term[] = {"utilities-terminal", "terminal"};
    const char *i_fm[] = {"system-file-manager", "thunar", "org.xfce.thunar"};
    const char *i_lo[] = {"libreoffice-startcenter"};
    const char *i_draw[] = {"libreoffice-draw"};

    add_default_app(cfg, "Firefox", "firefox", i_ff, 2);
    add_default_app(cfg, "GIMP", "gimp", i_gimp, 1);
    add_default_app(cfg, "Word", "libreoffice --writer", i_word, 1);
    add_default_app(cfg, "Inkscape", "inkscape", i_ink, 2);
    add_default_app(cfg, "Sublime", "subl", i_subl, 2);
    add_default_app(cfg, "Terminal", "gnome-terminal", i_term, 2);
    add_default_app(cfg, "File Manager", "thunar ~/", i_fm, 3);
    add_default_app(cfg, "LibreOffice", "libreoffice", i_lo, 1);
    add_default_app(cfg, "Draw", "libreoffice --draw", i_draw, 1);
}

static void clear_apps(DockConfig *cfg) {
    for (int i = 0; i < cfg->app_count; i++) {
        g_free(cfg->apps[i].name);
        g_free(cfg->apps[i].cmd);
        for (int j = 0; j < cfg->apps[i].icon_count; j++) {
            g_free(cfg->apps[i].icon_names[j]);
        }
    }
    cfg->app_count = 0;
}

static char *build_config_json(const DockConfig *cfg) {
    GString *sb = g_string_new("{\n");
    g_string_append_printf(
        sb,
        "  \"panel\": {\n"
        "    \"full_height\": %d,\n"
        "    \"hidden_height\": %d,\n"
        "    \"icon_size\": %d,\n"
        "    \"hide_delay_ms\": %d\n"
        "  },\n",
        cfg->full_height,
        cfg->hidden_height,
        cfg->icon_size,
        cfg->hide_delay_ms
    );

    char cutoff_a[G_ASCII_DTOSTR_BUF_SIZE];
    char cutoff_b[G_ASCII_DTOSTR_BUF_SIZE];
    g_ascii_formatd(cutoff_a, sizeof(cutoff_a), "%.4g", cfg->abc_a_cutoff);
    g_ascii_formatd(cutoff_b, sizeof(cutoff_b), "%.4g", cfg->abc_b_cutoff);

    g_string_append_printf(
        sb,
        "  \"analytics\": {\n"
        "    \"stale_days\": %d,\n"
        "    \"abc_a_cutoff\": %s,\n"
        "    \"abc_b_cutoff\": %s\n"
        "  },\n",
        cfg->stale_days,
        cutoff_a,
        cutoff_b
    );

    g_string_append(sb, "  \"colors\": {\n");
    g_string_append(sb, "    \"hidden_strip\": "); json_escape_append(sb, cfg->hidden_strip); g_string_append(sb, ",\n");
    g_string_append(sb, "    \"menu_info_text\": "); json_escape_append(sb, cfg->menu_info_text); g_string_append(sb, ",\n");
    g_string_append(sb, "    \"stale_bg\": "); json_escape_append(sb, cfg->stale_bg); g_string_append(sb, ",\n");
    g_string_append(sb, "    \"stale_border\": "); json_escape_append(sb, cfg->stale_border); g_string_append(sb, ",\n");
    g_string_append(sb, "    \"stale_hover_bg\": "); json_escape_append(sb, cfg->stale_hover_bg); g_string_append(sb, ",\n");
    g_string_append(sb, "    \"stale_hover_border\": "); json_escape_append(sb, cfg->stale_hover_border); g_string_append(sb, ",\n");
    g_string_append(sb, "    \"group_a_bg\": "); json_escape_append(sb, cfg->group_a_bg); g_string_append(sb, ",\n");
    g_string_append(sb, "    \"group_a_border\": "); json_escape_append(sb, cfg->group_a_border); g_string_append(sb, ",\n");
    g_string_append(sb, "    \"group_a_hover_bg\": "); json_escape_append(sb, cfg->group_a_hover_bg); g_string_append(sb, ",\n");
    g_string_append(sb, "    \"group_a_hover_border\": "); json_escape_append(sb, cfg->group_a_hover_border); g_string_append(sb, ",\n");
    g_string_append(sb, "    \"group_b_bg\": "); json_escape_append(sb, cfg->group_b_bg); g_string_append(sb, ",\n");
    g_string_append(sb, "    \"group_b_border\": "); json_escape_append(sb, cfg->group_b_border); g_string_append(sb, ",\n");
    g_string_append(sb, "    \"group_b_hover_bg\": "); json_escape_append(sb, cfg->group_b_hover_bg); g_string_append(sb, ",\n");
    g_string_append(sb, "    \"group_b_hover_border\": "); json_escape_append(sb, cfg->group_b_hover_border); g_string_append(sb, ",\n");
    g_string_append(sb, "    \"group_c_bg\": "); json_escape_append(sb, cfg->group_c_bg); g_string_append(sb, ",\n");
    g_string_append(sb, "    \"group_c_border\": "); json_escape_append(sb, cfg->group_c_border); g_string_append(sb, ",\n");
    g_string_append(sb, "    \"group_c_hover_bg\": "); json_escape_append(sb, cfg->group_c_hover_bg); g_string_append(sb, ",\n");
    g_string_append(sb, "    \"group_c_hover_border\": "); json_escape_append(sb, cfg->group_c_hover_border); g_string_append(sb, "\n");
    g_string_append(sb, "  },\n");

    g_string_append(sb, "  \"apps\": [\n");
    for (int i = 0; i < cfg->app_count; i++) {
        const AppState *a = &cfg->apps[i];
        g_string_append(sb, "    {\n");
        g_string_append(sb, "      \"name\": "); json_escape_append(sb, a->name); g_string_append(sb, ",\n");
        g_string_append(sb, "      \"cmd\": "); json_escape_append(sb, a->cmd); g_string_append(sb, ",\n");
        g_string_append(sb, "      \"icon_names\": [");
        for (int j = 0; j < a->icon_count; j++) {
            if (j > 0) g_string_append(sb, ", ");
            json_escape_append(sb, a->icon_names[j]);
        }
        g_string_append(sb, "]\n");
        g_string_append_printf(sb, "    }%s\n", (i + 1 < cfg->app_count) ? "," : "");
    }
    g_string_append(sb, "  ]\n}\n");
    return g_string_free(sb, FALSE);
}

static void apply_int_field(const JsonVal *obj, const char *key, int *dst) {
    JsonVal *v = json_obj_get(obj, key);
    if (v && v->type == J_NUMBER) {
        *dst = (int)llround(v->num);
    }
}

static void apply_double_field(const JsonVal *obj, const char *key, double *dst) {
    JsonVal *v = json_obj_get(obj, key);
    if (v && v->type == J_NUMBER) {
        *dst = v->num;
    }
}

static void apply_str_field(const JsonVal *obj, const char *key, char **dst) {
    JsonVal *v = json_obj_get(obj, key);
    if (v && v->type == J_STRING && v->str[0] != '\0') {
        set_str_field(dst, v->str);
    }
}

static void load_or_create_config(const char *config_path, DockConfig *cfg) {
    load_default_config(cfg);

    if (!g_file_test(config_path, G_FILE_TEST_EXISTS)) {
        char *text = build_config_json(cfg);
        write_atomic_file(config_path, text);
        g_free(text);
        return;
    }

    char *raw_text = NULL;
    if (!g_file_get_contents(config_path, &raw_text, NULL, NULL)) {
        g_warning("Failed to read config %s, using defaults", config_path);
        return;
    }

    JsonVal *root = json_parse_doc(raw_text);
    g_free(raw_text);

    if (!root || root->type != J_OBJECT) {
        g_warning("Invalid config JSON in %s, using defaults", config_path);
        json_free(root);
        return;
    }

    JsonVal *panel = json_obj_get(root, "panel");
    if (panel && panel->type == J_OBJECT) {
        apply_int_field(panel, "full_height", &cfg->full_height);
        apply_int_field(panel, "hidden_height", &cfg->hidden_height);
        apply_int_field(panel, "icon_size", &cfg->icon_size);
        apply_int_field(panel, "hide_delay_ms", &cfg->hide_delay_ms);
    }

    JsonVal *analytics = json_obj_get(root, "analytics");
    if (analytics && analytics->type == J_OBJECT) {
        apply_int_field(analytics, "stale_days", &cfg->stale_days);
        apply_double_field(analytics, "abc_a_cutoff", &cfg->abc_a_cutoff);
        apply_double_field(analytics, "abc_b_cutoff", &cfg->abc_b_cutoff);
    }

    JsonVal *colors = json_obj_get(root, "colors");
    if (colors && colors->type == J_OBJECT) {
        apply_str_field(colors, "hidden_strip", &cfg->hidden_strip);
        apply_str_field(colors, "menu_info_text", &cfg->menu_info_text);
        apply_str_field(colors, "stale_bg", &cfg->stale_bg);
        apply_str_field(colors, "stale_border", &cfg->stale_border);
        apply_str_field(colors, "stale_hover_bg", &cfg->stale_hover_bg);
        apply_str_field(colors, "stale_hover_border", &cfg->stale_hover_border);
        apply_str_field(colors, "group_a_bg", &cfg->group_a_bg);
        apply_str_field(colors, "group_a_border", &cfg->group_a_border);
        apply_str_field(colors, "group_a_hover_bg", &cfg->group_a_hover_bg);
        apply_str_field(colors, "group_a_hover_border", &cfg->group_a_hover_border);
        apply_str_field(colors, "group_b_bg", &cfg->group_b_bg);
        apply_str_field(colors, "group_b_border", &cfg->group_b_border);
        apply_str_field(colors, "group_b_hover_bg", &cfg->group_b_hover_bg);
        apply_str_field(colors, "group_b_hover_border", &cfg->group_b_hover_border);
        apply_str_field(colors, "group_c_bg", &cfg->group_c_bg);
        apply_str_field(colors, "group_c_border", &cfg->group_c_border);
        apply_str_field(colors, "group_c_hover_bg", &cfg->group_c_hover_bg);
        apply_str_field(colors, "group_c_hover_border", &cfg->group_c_hover_border);
    }

    JsonVal *apps = json_obj_get(root, "apps");
    if (apps && apps->type == J_ARRAY && apps->arr.len > 0) {
        DockConfig parsed_apps;
        memset(&parsed_apps, 0, sizeof(parsed_apps));

        for (size_t i = 0; i < apps->arr.len && parsed_apps.app_count < MAX_APPS; i++) {
            JsonVal *item = apps->arr.items[i];
            if (!item || item->type != J_OBJECT) continue;
            JsonVal *n = json_obj_get(item, "name");
            JsonVal *c = json_obj_get(item, "cmd");
            if (!n || n->type != J_STRING || !c || c->type != J_STRING) continue;
            char *tn = g_strstrip(g_strdup(n->str));
            char *tc = g_strstrip(g_strdup(c->str));
            if (tn[0] == '\0' || tc[0] == '\0') {
                g_free(tn);
                g_free(tc);
                continue;
            }

            AppState *dst = &parsed_apps.apps[parsed_apps.app_count++];
            memset(dst, 0, sizeof(*dst));
            dst->name = tn;
            dst->cmd = tc;
            dst->abc_group = 'C';

            JsonVal *icons = json_obj_get(item, "icon_names");
            if (icons && icons->type == J_ARRAY) {
                for (size_t j = 0; j < icons->arr.len && dst->icon_count < MAX_ICONS; j++) {
                    JsonVal *iv = icons->arr.items[j];
                    if (iv && iv->type == J_STRING) {
                        char *ti = g_strstrip(g_strdup(iv->str));
                        if (ti[0] != '\0') {
                            dst->icon_names[dst->icon_count++] = ti;
                        } else {
                            g_free(ti);
                        }
                    }
                }
            }
        }

        if (parsed_apps.app_count > 0) {
            clear_apps(cfg);
            for (int i = 0; i < parsed_apps.app_count; i++) {
                cfg->apps[i] = parsed_apps.apps[i];
            }
            cfg->app_count = parsed_apps.app_count;
        }
    }

    json_free(root);
}

static void evaluate_abc_and_staleness(DockApp *app) {
    double now_ts = (double)time(NULL);
    double stale_seconds = (double)(app->cfg.stale_days > 0 ? app->cfg.stale_days : 30) * SECONDS_PER_DAY;

    long long total_clicks = 0;
    for (int i = 0; i < app->cfg.app_count; i++) {
        total_clicks += app->cfg.apps[i].clicks;
    }

    int order[MAX_APPS];
    for (int i = 0; i < app->cfg.app_count; i++) {
        order[i] = i;
        app->cfg.apps[i].abc_group = 'C';
    }

    for (int i = 0; i < app->cfg.app_count; i++) {
        for (int j = i + 1; j < app->cfg.app_count; j++) {
            const AppState *a = &app->cfg.apps[order[i]];
            const AppState *b = &app->cfg.apps[order[j]];
            if (b->clicks > a->clicks || (b->clicks == a->clicks && strcmp(b->name, a->name) < 0)) {
                int tmp = order[i];
                order[i] = order[j];
                order[j] = tmp;
            }
        }
    }

    if (total_clicks > 0) {
        long long cum_clicks = 0;
        for (int idx = 0; idx < app->cfg.app_count; idx++) {
            AppState *a = &app->cfg.apps[order[idx]];
            if (a->clicks <= 0) {
                a->abc_group = 'C';
                continue;
            }
            double prev_share = (double)cum_clicks / (double)total_clicks;
            cum_clicks += a->clicks;
            double cum_share = (double)cum_clicks / (double)total_clicks;

            if (prev_share < app->cfg.abc_a_cutoff) {
                a->abc_group = 'A';
            } else if (cum_share <= app->cfg.abc_b_cutoff) {
                a->abc_group = 'B';
            } else {
                a->abc_group = 'C';
            }
        }
    }

    for (int i = 0; i < app->cfg.app_count; i++) {
        AppState *a = &app->cfg.apps[i];
        a->is_stale = a->has_last_used && ((now_ts - a->last_used) >= stale_seconds);
    }
}

static char *format_timestamp(const AppState *a) {
    if (!a->has_last_used) {
        return g_strdup("never");
    }
    time_t t = (time_t)a->last_used;
    struct tm tm_info;
    localtime_r(&t, &tm_info);
    char buf[32];
    strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &tm_info);
    return g_strdup(buf);
}

static char *format_relative_days(const AppState *a) {
    if (!a->has_last_used) {
        return g_strdup("never");
    }
    double now_ts = (double)time(NULL);
    double diff = now_ts - a->last_used;
    long days = diff > 0.0 ? (long)(diff / SECONDS_PER_DAY) : 0L;
    if (days <= 0) return g_strdup("today");
    if (days == 1) return g_strdup("1 day ago");
    return g_strdup_printf("%ld days ago", days);
}

static char *build_stats_json(const DockApp *app) {
    GString *sb = g_string_new("{\n");
    for (int i = 0; i < app->cfg.app_count; i++) {
        const AppState *a = &app->cfg.apps[i];
        char *ts_str = format_timestamp(a);
        json_escape_append(sb, a->name);
        g_string_append(sb, ": {\n");
        g_string_append_printf(sb, "    \"clicks\": %d,\n", a->clicks);
        if (a->has_last_used) {
            char num_buf[G_ASCII_DTOSTR_BUF_SIZE];
            g_ascii_formatd(num_buf, sizeof(num_buf), "%.6f", a->last_used);
            g_string_append_printf(sb, "    \"last_used\": %s,\n", num_buf);
        } else {
            g_string_append(sb, "    \"last_used\": null,\n");
        }
        g_string_append(sb, "    \"last_used_at\": ");
        json_escape_append(sb, ts_str);
        g_string_append(sb, ",\n");
        g_string_append_printf(sb, "    \"abc_group\": \"%c\",\n", a->abc_group);
        g_string_append_printf(sb, "    \"is_stale\": %s\n", a->is_stale ? "true" : "false");
        g_string_append_printf(sb, "  }%s\n", (i + 1 < app->cfg.app_count) ? "," : "");
        g_free(ts_str);
    }
    g_string_append(sb, "}\n");
    return g_string_free(sb, FALSE);
}

static bool try_parse_stats_into(DockApp *app, const char *raw_json) {
    JsonVal *root = json_parse_doc(raw_json);
    if (!root || root->type != J_OBJECT) {
        json_free(root);
        return false;
    }

    for (size_t i = 0; i < root->obj.len; i++) {
        const char *key = root->obj.pairs[i].key;
        JsonVal *val = root->obj.pairs[i].val;

        int target_idx = -1;
        for (int k = 0; k < app->cfg.app_count; k++) {
            if (strcmp(app->cfg.apps[k].name, key) == 0) {
                target_idx = k;
                break;
            }
        }
        if (target_idx < 0) continue;

        AppState *a = &app->cfg.apps[target_idx];
        if (val->type == J_NUMBER) {
            int c = (int)llround(val->num);
            if (c >= 0 && c <= INT32_MAX) {
                a->clicks = c;
                a->has_last_used = false;
                a->last_used = 0.0;
            }
        } else if (val->type == J_OBJECT) {
            JsonVal *cv = json_obj_get(val, "clicks");
            if (cv && cv->type == J_NUMBER) {
                int c = (int)llround(cv->num);
                if (c >= 0 && c <= INT32_MAX) {
                    a->clicks = c;
                }
            }
            JsonVal *lv = json_obj_get(val, "last_used");
            if (lv && lv->type == J_NUMBER) {
                a->has_last_used = true;
                a->last_used = lv->num;
            } else {
                a->has_last_used = false;
                a->last_used = 0.0;
            }
        }
    }

    json_free(root);
    return true;
}

static void save_stats(DockApp *app, bool make_backup) {
    if (make_backup && g_file_test(app->data_path, G_FILE_TEST_IS_REGULAR)) {
        char *cur = NULL;
        if (g_file_get_contents(app->data_path, &cur, NULL, NULL)) {
            JsonVal *check = json_parse_doc(cur);
            if (check && check->type == J_OBJECT) {
                write_atomic_file(app->backup_path, cur);
            }
            json_free(check);
            g_free(cur);
        }
    }

    char *serialized = build_stats_json(app);
    write_atomic_file(app->data_path, serialized);
    g_free(serialized);
}

static void load_stats(DockApp *app) {
    const char *paths[2] = { app->data_path, app->backup_path };
    for (int idx = 0; idx < 2; idx++) {
        if (!g_file_test(paths[idx], G_FILE_TEST_IS_REGULAR)) continue;
        char *content = NULL;
        if (!g_file_get_contents(paths[idx], &content, NULL, NULL)) continue;
        bool ok = try_parse_stats_into(app, content);
        g_free(content);
        if (ok) {
            if (idx == 1) {
                evaluate_abc_and_staleness(app);
                save_stats(app, false);
            }
            return;
        }
    }
}

/* --- Icon loading --- */

static GtkWidget *create_app_icon_widget(const AppState *a, int icon_size) {
    GtkIconTheme *theme = gtk_icon_theme_get_default();

    for (int i = 0; i < a->icon_count; i++) {
        GError *err = NULL;
        GdkPixbuf *pb = gtk_icon_theme_load_icon(
            theme, a->icon_names[i], icon_size, GTK_ICON_LOOKUP_FORCE_SIZE, &err
        );
        if (err) g_error_free(err);
        if (pb) {
            GtkWidget *img = gtk_image_new_from_pixbuf(pb);
            g_object_unref(pb);
            return img;
        }
    }

    const char *fallback_dirs[3] = {
        "/usr/share/icons/Yaru/48x48/apps",
        "/usr/share/icons/hicolor/48x48/apps",
        "/usr/share/pixmaps"
    };
    const char *exts[2] = { ".png", ".xpm" };

    for (int i = 0; i < a->icon_count; i++) {
        for (int d = 0; d < 3; d++) {
            for (int e = 0; e < 2; e++) {
                char *fname = g_strdup_printf("%s%s", a->icon_names[i], exts[e]);
                char *fpath = g_build_filename(fallback_dirs[d], fname, NULL);
                g_free(fname);

                if (g_file_test(fpath, G_FILE_TEST_IS_REGULAR)) {
                    GError *err = NULL;
                    GdkPixbuf *pb = gdk_pixbuf_new_from_file_at_scale(
                        fpath, icon_size, icon_size, TRUE, &err
                    );
                    if (err) g_error_free(err);
                    g_free(fpath);
                    if (pb) {
                        GtkWidget *img = gtk_image_new_from_pixbuf(pb);
                        g_object_unref(pb);
                        return img;
                    }
                } else {
                    g_free(fpath);
                }
            }
        }
    }

    return gtk_image_new_from_icon_name("application-x-executable", GTK_ICON_SIZE_LARGE_TOOLBAR);
}

/* --- Panel geometry, visibility, and actions --- */

static void apply_panel_state(DockApp *app, bool hidden) {
    app->is_hidden = hidden;
    int height = hidden ? app->cfg.hidden_height : app->cfg.full_height;
    int width = hidden ? MAX(140, app->panel_width / 2) : app->panel_width;

    GtkStyleContext *ctx = gtk_widget_get_style_context(app->window);
    if (hidden) {
        gtk_widget_hide(app->box);
        gtk_style_context_add_class(ctx, "dock-strip");
    } else {
        gtk_style_context_remove_class(ctx, "dock-strip");
        gtk_widget_show(app->box);
    }

    GdkDisplay *display = gtk_widget_get_display(app->window);
    GdkMonitor *monitor = display ? gdk_display_get_primary_monitor(display) : NULL;
    if (!monitor && display && gdk_display_get_n_monitors(display) > 0) {
        monitor = gdk_display_get_monitor(display, 0);
    }

    GdkRectangle geom = { .x = 0, .y = 0, .width = 1920, .height = 1080 };
    if (monitor) {
        gdk_monitor_get_geometry(monitor, &geom);
    }
    if (geom.width <= 0) geom.width = 1920;
    if (geom.height <= 0) geom.height = 1080;

    if (width > geom.width) width = geom.width;
    int x = geom.x + (geom.width - width) / 2;
    int y = geom.y + geom.height - height;

    gtk_widget_set_size_request(app->window, width, height);
    gtk_window_resize(GTK_WINDOW(app->window), width, height);
    gtk_window_move(GTK_WINDOW(app->window), x, y);

    GdkWindow *gdk_win = gtk_widget_get_window(app->window);
    if (gdk_win) {
        gdk_window_move_resize(gdk_win, x, y, width, height);
        gdk_window_raise(gdk_win);
    }
}

static void show_panel_now(DockApp *app) {
    if (app->hide_timer_id > 0) {
        g_source_remove(app->hide_timer_id);
        app->hide_timer_id = 0;
    }
    apply_panel_state(app, false);
}

static gboolean hide_panel_cb(gpointer user_data) {
    DockApp *app = (DockApp *)user_data;
    app->hide_timer_id = 0;

    GdkDisplay *display = gdk_display_get_default();
    GdkSeat *seat = display ? gdk_display_get_default_seat(display) : NULL;
    GdkDevice *pointer = seat ? gdk_seat_get_pointer(seat) : NULL;

    if (pointer) {
        int px = 0, py = 0, wx = 0, wy = 0, ww = 0, wh = 0;
        gdk_device_get_position(pointer, NULL, &px, &py);
        gtk_window_get_position(GTK_WINDOW(app->window), &wx, &wy);
        gtk_window_get_size(GTK_WINDOW(app->window), &ww, &wh);
        if (px >= wx && px <= wx + ww && py >= wy && py <= wy + wh) {
            app->hide_timer_id = g_timeout_add((guint)app->cfg.hide_delay_ms, hide_panel_cb, app);
            return G_SOURCE_REMOVE;
        }
    }

    apply_panel_state(app, true);
    return G_SOURCE_REMOVE;
}

static gboolean on_map_event(GtkWidget *widget, GdkEvent *event, gpointer user_data) {
    (void)widget;
    (void)event;
    DockApp *app = (DockApp *)user_data;
    apply_panel_state(app, app->is_hidden);
    return FALSE;
}

static gboolean on_enter_notify(GtkWidget *widget, GdkEventCrossing *event, gpointer user_data) {
    (void)widget;
    (void)event;
    DockApp *app = (DockApp *)user_data;
    show_panel_now(app);
    return FALSE;
}

static gboolean on_leave_notify(GtkWidget *widget, GdkEventCrossing *event, gpointer user_data) {
    (void)widget;
    (void)event;
    DockApp *app = (DockApp *)user_data;
    if (app->hide_timer_id > 0) {
        g_source_remove(app->hide_timer_id);
    }
    app->hide_timer_id = g_timeout_add((guint)app->cfg.hide_delay_ms, hide_panel_cb, app);
    return FALSE;
}

static void launch_detached(const char *cmd) {
    gint argc = 0;
    gchar **argv = NULL;
    GError *err = NULL;

    if (!g_shell_parse_argv(cmd, &argc, &argv, &err)) {
        g_warning("Failed to parse command '%s': %s", cmd, err ? err->message : "unknown");
        if (err) g_error_free(err);
        return;
    }

    if (argc <= 0 || !argv) {
        g_strfreev(argv);
        return;
    }

    const char *home = g_get_home_dir();
    for (int i = 0; i < argc; i++) {
        if (argv[i][0] == '~' && (argv[i][1] == '\0' || argv[i][1] == '/')) {
            char *expanded = g_build_filename(home, argv[i] + 1, NULL);
            g_free(argv[i]);
            argv[i] = expanded;
        }
    }

    GSubprocessLauncher *launcher = g_subprocess_launcher_new(
        G_SUBPROCESS_FLAGS_STDIN_INHERIT | G_SUBPROCESS_FLAGS_STDOUT_SILENCE | G_SUBPROCESS_FLAGS_STDERR_SILENCE
    );
    g_subprocess_launcher_set_flags(launcher, G_SUBPROCESS_FLAGS_NONE);

    GSubprocess *proc = g_subprocess_launcher_spawnv(launcher, (const gchar *const *)argv, &err);
    if (!proc) {
        g_warning("Failed to launch '%s': %s", cmd, err ? err->message : "unknown");
        if (err) g_error_free(err);
    } else {
        g_object_unref(proc);
    }

    g_object_unref(launcher);
    g_strfreev(argv);
}


static void rebuild_dock_ui(DockApp *app);

static void refresh_after_change(DockApp *app, bool make_backup) {
    evaluate_abc_and_staleness(app);
    save_stats(app, make_backup);
    rebuild_dock_ui(app);
    show_panel_now(app);
}

static gboolean consume_event(GtkWidget *widget, GdkEvent *event, gpointer user_data) {
    (void)widget;
    (void)event;
    (void)user_data;
    return TRUE;
}

static void on_reset_clicks(GtkMenuItem *item, gpointer user_data) {
    (void)item;
    AppActionCtx *ctx = (AppActionCtx *)user_data;
    AppState *a = &ctx->app->cfg.apps[ctx->app_index];
    a->clicks = 0;
    a->has_last_used = false;
    a->last_used = 0.0;
    refresh_after_change(ctx->app, true);
}

static void on_quit_dock(GtkMenuItem *item, gpointer user_data) {
    (void)item;
    (void)user_data;
    gtk_main_quit();
}

static void add_info_item(DockApp *app, GtkWidget *menu, const char *text, bool bold) {
    GtkWidget *item = gtk_menu_item_new();
    GtkWidget *label = gtk_label_new(NULL);
    gtk_label_set_xalign(GTK_LABEL(label), 0.0f);

    if (bold) {
        char *escaped = g_markup_escape_text(text, -1);
        char *markup = g_strdup_printf("<b>%s</b>", escaped);
        gtk_label_set_markup(GTK_LABEL(label), markup);
        g_free(markup);
        g_free(escaped);
    } else {
        gtk_label_set_text(GTK_LABEL(label), text);
    }

    gtk_container_add(GTK_CONTAINER(item), label);

    GtkStyleContext *ctx = gtk_widget_get_style_context(item);
    gtk_style_context_add_provider(
        ctx, GTK_STYLE_PROVIDER(app->css_provider), GTK_STYLE_PROVIDER_PRIORITY_USER
    );
    gtk_style_context_add_class(ctx, "menu-info");

    g_signal_connect(item, "button-press-event", G_CALLBACK(consume_event), NULL);
    g_signal_connect(item, "button-release-event", G_CALLBACK(consume_event), NULL);
    g_signal_connect(item, "activate", G_CALLBACK(consume_event), NULL);

    gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
}

static void on_app_clicked(GtkButton *button, gpointer user_data) {
    (void)button;
    AppActionCtx *ctx = (AppActionCtx *)user_data;
    DockApp *app = ctx->app;
    AppState *a = &app->cfg.apps[ctx->app_index];

    a->clicks += 1;
    a->has_last_used = true;
    a->last_used = (double)time(NULL);

    launch_detached(a->cmd);
    refresh_after_change(app, true);
}

static gboolean on_button_press(GtkWidget *widget, GdkEventButton *event, gpointer user_data) {
    (void)widget;
    if (event->type == GDK_BUTTON_PRESS && event->button == 3) {
        AppActionCtx *ctx = (AppActionCtx *)user_data;
        DockApp *app = ctx->app;
        const AppState *a = &app->cfg.apps[ctx->app_index];

        GtkWidget *menu = gtk_menu_new();

        add_info_item(app, menu, a->name, true);

        char *abc_line = g_strdup_printf("ABC group: %c (%d clicks)", a->abc_group, a->clicks);
        add_info_item(app, menu, abc_line, false);
        g_free(abc_line);

        char *ts = format_timestamp(a);
        char *rel = format_relative_days(a);
        char *used_line = g_strdup_printf("Last used: %s (%s)", ts, rel);
        add_info_item(app, menu, used_line, false);
        g_free(used_line);
        g_free(ts);
        g_free(rel);

        if (a->is_stale) {
            char *stale_line = g_strdup_printf("Status: unused for more than %d days", app->cfg.stale_days);
            add_info_item(app, menu, stale_line, false);
            g_free(stale_line);
        }

        gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());

        GtkWidget *reset_item = gtk_menu_item_new_with_label("Reset counter");
        g_signal_connect(reset_item, "activate", G_CALLBACK(on_reset_clicks), ctx);
        gtk_menu_shell_append(GTK_MENU_SHELL(menu), reset_item);

        gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());

        GtkWidget *quit_item = gtk_menu_item_new_with_label("Quit dock");
        g_signal_connect(quit_item, "activate", G_CALLBACK(on_quit_dock), app);
        gtk_menu_shell_append(GTK_MENU_SHELL(menu), quit_item);

        gtk_widget_show_all(menu);
        gtk_menu_popup_at_pointer(GTK_MENU(menu), (const GdkEvent *)event);
        return TRUE;
    }
    return FALSE;
}

static const char *plate_css_class(const AppState *a) {
    if (a->is_stale) return "plate-stale";
    if (a->abc_group == 'A') return "plate-a";
    if (a->abc_group == 'B') return "plate-b";
    return "plate-c";
}

static void free_action_ctx(gpointer data, GClosure *closure) {
    (void)closure;
    g_free(data);
}

static void rebuild_dock_ui(DockApp *app) {
    for (int i = 0; i < app->cfg.app_count; i++) {
        for (int j = i + 1; j < app->cfg.app_count; j++) {
            AppState *a = &app->cfg.apps[i];
            AppState *b = &app->cfg.apps[j];
            if (b->clicks > a->clicks || (b->clicks == a->clicks && strcmp(b->name, a->name) < 0)) {
                AppState tmp = *a;
                *a = *b;
                *b = tmp;
            }
        }
    }

    GList *children = gtk_container_get_children(GTK_CONTAINER(app->box));
    for (GList *l = children; l != NULL; l = l->next) {
        gtk_container_remove(GTK_CONTAINER(app->box), GTK_WIDGET(l->data));
        gtk_widget_destroy(GTK_WIDGET(l->data));
    }
    g_list_free(children);

    for (int i = 0; i < app->cfg.app_count; i++) {
        const AppState *a = &app->cfg.apps[i];
        GtkWidget *btn = gtk_button_new();
        gtk_button_set_relief(GTK_BUTTON(btn), GTK_RELIEF_NONE);

        GtkStyleContext *ctx = gtk_widget_get_style_context(btn);
        gtk_style_context_add_provider(
            ctx, GTK_STYLE_PROVIDER(app->css_provider), GTK_STYLE_PROVIDER_PRIORITY_USER
        );
        gtk_style_context_add_class(ctx, "app-tile");
        gtk_style_context_add_class(ctx, plate_css_class(a));

        GtkWidget *icon = create_app_icon_widget(a, app->cfg.icon_size);
        gtk_container_add(GTK_CONTAINER(btn), icon);

        char *escaped_name = g_markup_escape_text(a->name, -1);
        char *markup = NULL;
        if (a->is_stale) {
            markup = g_strdup_printf("<b>%s</b>\nUnused for more than %d days", escaped_name, app->cfg.stale_days);
        } else {
            markup = g_strdup_printf("<b>%s</b>", escaped_name);
        }
        gtk_widget_set_tooltip_markup(btn, markup);
        g_free(markup);
        g_free(escaped_name);

        AppActionCtx *actx = g_new0(AppActionCtx, 1);
        actx->app = app;
        actx->app_index = i;

        g_signal_connect_data(btn, "clicked", G_CALLBACK(on_app_clicked), actx, free_action_ctx, 0);
        g_signal_connect(btn, "button-press-event", G_CALLBACK(on_button_press), actx);

        gtk_box_pack_start(GTK_BOX(app->box), btn, FALSE, FALSE, 0);
    }

    gtk_widget_show_all(app->box);
    GtkRequisition nat_req = {0};
    gtk_widget_get_preferred_size(app->box, NULL, &nat_req);
    app->panel_width = MAX(120, nat_req.width + 16);
}

static void setup_css(DockApp *app) {
    const DockConfig *c = &app->cfg;
    int min_tile = c->icon_size + 8;

    char *css = g_strdup_printf(
        "window.dock-strip {\n"
        "  background-color: %s;\n"
        "  border-radius: 3px 3px 0 0;\n"
        "  min-height: 0;\n"
        "  min-width: 0;\n"
        "  padding: 0;\n"
        "  margin: 0;\n"
        "}\n"
        "menuitem.menu-info,\n"
        "menuitem.menu-info:hover,\n"
        "menuitem.menu-info label,\n"
        "menuitem.menu-info:hover label {\n"
        "  color: %s;\n"
        "  background-color: transparent;\n"
        "  opacity: 0.95;\n"
        "}\n"
        "button.app-tile {\n"
        "  background-image: none;\n"
        "  border-radius: 6px;\n"
        "  padding: 4px;\n"
        "  min-width: %dpx;\n"
        "  min-height: %dpx;\n"
        "  transition: background-color 120ms ease, border-color 120ms ease;\n"
        "}\n"
        "button.app-tile.plate-stale {\n"
        "  background-color: %s;\n"
        "  border: 1px solid %s;\n"
        "}\n"
        "button.app-tile.plate-stale:hover {\n"
        "  background-color: %s;\n"
        "  border-color: %s;\n"
        "}\n"
        "button.app-tile.plate-a {\n"
        "  background-color: %s;\n"
        "  border: 1px solid %s;\n"
        "}\n"
        "button.app-tile.plate-a:hover {\n"
        "  background-color: %s;\n"
        "  border-color: %s;\n"
        "}\n"
        "button.app-tile.plate-b {\n"
        "  background-color: %s;\n"
        "  border: 1px solid %s;\n"
        "}\n"
        "button.app-tile.plate-b:hover {\n"
        "  background-color: %s;\n"
        "  border-color: %s;\n"
        "}\n"
        "button.app-tile.plate-c {\n"
        "  background-color: %s;\n"
        "  border: 1px solid %s;\n"
        "}\n"
        "button.app-tile.plate-c:hover {\n"
        "  background-color: %s;\n"
        "  border-color: %s;\n"
        "}\n",
        c->hidden_strip,
        c->menu_info_text,
        min_tile,
        min_tile,
        c->stale_bg, c->stale_border,
        c->stale_hover_bg, c->stale_hover_border,
        c->group_a_bg, c->group_a_border,
        c->group_a_hover_bg, c->group_a_hover_border,
        c->group_b_bg, c->group_b_border,
        c->group_b_hover_bg, c->group_b_hover_border,
        c->group_c_bg, c->group_c_border,
        c->group_c_hover_bg, c->group_c_hover_border
    );

    gtk_css_provider_load_from_data(app->css_provider, css, -1, NULL);
    g_free(css);

    GtkStyleContext *ctx = gtk_widget_get_style_context(app->window);
    gtk_style_context_add_provider(
        ctx, GTK_STYLE_PROVIDER(app->css_provider), GTK_STYLE_PROVIDER_PRIORITY_USER
    );
}

static char *resolve_executable_dir(const char *argv0) {
    char buf[4096];
    ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n > 0) {
        buf[n] = '\0';
        return g_path_get_dirname(buf);
    }
    char *canon = g_canonicalize_filename(argv0 ? argv0 : ".", NULL);
    char *dir = g_path_get_dirname(canon);
    g_free(canon);
    return dir;
}

int main(int argc, char **argv) {
    gtk_init(&argc, &argv);

    DockApp app;
    memset(&app, 0, sizeof(app));
    app.panel_width = 300;
    app.is_hidden = true;
    app.css_provider = gtk_css_provider_new();

    app.script_dir = resolve_executable_dir(argc > 0 ? argv[0] : NULL);
    app.config_path = g_build_filename(app.script_dir, "dock_config.json", NULL);
    app.data_path = g_build_filename(app.script_dir, "dock_clicks.json", NULL);
    app.backup_path = g_build_filename(app.script_dir, "dock_clicks.json.bak", NULL);

    load_or_create_config(app.config_path, &app.cfg);
    load_stats(&app);
    evaluate_abc_and_staleness(&app);

    app.window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_type_hint(GTK_WINDOW(app.window), GDK_WINDOW_TYPE_HINT_DOCK);
    gtk_window_set_decorated(GTK_WINDOW(app.window), FALSE);
    gtk_window_set_keep_above(GTK_WINDOW(app.window), TRUE);
    gtk_window_set_skip_taskbar_hint(GTK_WINDOW(app.window), TRUE);
    gtk_window_set_skip_pager_hint(GTK_WINDOW(app.window), TRUE);
    gtk_widget_add_events(app.window, GDK_ENTER_NOTIFY_MASK | GDK_LEAVE_NOTIFY_MASK);

    setup_css(&app);

    app.box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_container_set_border_width(GTK_CONTAINER(app.box), 2);
    gtk_container_add(GTK_CONTAINER(app.window), app.box);

    g_signal_connect(app.window, "enter-notify-event", G_CALLBACK(on_enter_notify), &app);
    g_signal_connect(app.window, "leave-notify-event", G_CALLBACK(on_leave_notify), &app);
    g_signal_connect(app.window, "map-event", G_CALLBACK(on_map_event), &app);
    g_signal_connect(app.window, "destroy", G_CALLBACK(gtk_main_quit), NULL);

    rebuild_dock_ui(&app);
    gtk_widget_show_all(app.window);
    apply_panel_state(&app, true);

    gtk_main();
    return 0;
}