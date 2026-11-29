/*
 * SPDX-FileCopyrightText: 2026 xiixiixixi
 * SPDX-License-Identifier: Apache-2.0
 *
 * 章节正文转纯文本的实现。
 * Chapter content to plain text.
 */

#include "wr_text.h"

#include <string.h>

/* ---- UTF-8 / UTF-8 ---- */

size_t wr_utf8_next(const char* s, size_t remaining, uint32_t* codepoint) {
    const unsigned char* p = (const unsigned char*)s;
    if (remaining == 0) {
        *codepoint = 0;
        return 0;
    }
    if (p[0] < 0x80) {
        *codepoint = p[0];
        return 1;
    }
    size_t n = 0;
    uint32_t value = 0;
    if (p[0] >= 0xc2 && p[0] <= 0xdf && remaining >= 2) {
        n = 2;
        value = p[0] & 0x1fu;
    } else if (p[0] >= 0xe0 && p[0] <= 0xef && remaining >= 3) {
        n = 3;
        value = p[0] & 0x0fu;
    } else if (p[0] >= 0xf0 && p[0] <= 0xf4 && remaining >= 4) {
        n = 4;
        value = p[0] & 0x07u;
    }
    if (n) {
        for (size_t i = 1; i < n; ++i) {
            if ((p[i] & 0xc0) != 0x80) {
                n = 0;
                break;
            }
            value = (value << 6) | (p[i] & 0x3fu);
        }
        // 拒绝过长编码、代理区与越界码点。
        // Reject overlong forms, surrogates and out-of-range code points.
        bool ok = (n == 2 && value >= 0x80) ||
                  (n == 3 && value >= 0x800 && !(value >= 0xd800 && value <= 0xdfff)) ||
                  (n == 4 && value >= 0x10000 && value <= 0x10ffff);
        if (!ok) n = 0;
    }
    if (!n) {
        *codepoint = 0xfffd;
        return 1;
    }
    *codepoint = value;
    return n;
}

static size_t utf8_encode(uint32_t cp, char out[4]) {
    if (cp < 0x80) {
        out[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800) {
        out[0] = (char)(0xc0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3f));
        return 2;
    }
    if (cp < 0x10000) {
        out[0] = (char)(0xe0 | (cp >> 12));
        out[1] = (char)(0x80 | ((cp >> 6) & 0x3f));
        out[2] = (char)(0x80 | (cp & 0x3f));
        return 3;
    }
    out[0] = (char)(0xf0 | (cp >> 18));
    out[1] = (char)(0x80 | ((cp >> 12) & 0x3f));
    out[2] = (char)(0x80 | ((cp >> 6) & 0x3f));
    out[3] = (char)(0x80 | (cp & 0x3f));
    return 4;
}

size_t wr_utf16_length(const char* s, size_t len) {
    size_t n = 0;
    size_t i = 0;
    while (i < len) {
        uint32_t cp;
        size_t used = wr_utf8_next(s + i, len - i, &cp);
        n += cp >= 0x10000 ? 2 : 1;
        i += used;
    }
    return n;
}

// 汉字、全角符号与中文排版引号之间不留空格。
// No space between CJK characters, full-width punctuation and Chinese typographic quotes.
static bool is_cjk(uint32_t cp) {
    return (cp >= 0x2e80 && cp <= 0x9fff) || (cp >= 0xac00 && cp <= 0xd7af) ||
           (cp >= 0xf900 && cp <= 0xfaff) || (cp >= 0xfe30 && cp <= 0xfe4f) ||
           (cp >= 0xff00 && cp <= 0xffef) || (cp >= 0x2010 && cp <= 0x2027) ||
           (cp >= 0x2030 && cp <= 0x205e);
}

static bool is_blank(uint32_t cp) {
    return cp == ' ' || cp == '\t' || cp == '\n' || cp == '\r' || cp == '\f' || cp == '\v' ||
           cp == 0x3000 || cp == 0xa0 || cp == 0x2028 || cp == 0x2029 || cp == 0xfeff;
}

/* ---- TXT 规范化 / TXT normalization ---- */

size_t wr_txt_normalize(const char* in, size_t len, char* out, size_t cap) {
    if (!out || cap < len + 1 || (!in && len)) return 0;
    if (len >= 3 && (unsigned char)in[0] == 0xef && (unsigned char)in[1] == 0xbb &&
        (unsigned char)in[2] == 0xbf) {
        in += 3;
        len -= 3;
    }
    size_t n = 0;
    size_t i = 0;
    while (i < len) {
        size_t start = i;
        while (i < len && in[i] != '\n' && in[i] != '\r') ++i;
        size_t end = i;
        // CRLF 是一个换行，单独的 CR 或 LF 也是换行。
        // CRLF is one break; a lone CR or LF is a break too.
        if (i < len && in[i] == '\r' && i + 1 < len && in[i + 1] == '\n') i += 2;
        else if (i < len) ++i;
        while (end > start && (in[end - 1] == ' ' || in[end - 1] == '\t')) --end;
        if (end == start) continue;
        memcpy(out + n, in + start, end - start);
        n += end - start;
        out[n++] = '\n';
    }
    out[n] = '\0';
    return n;
}

/* ---- XHTML 转文本 / XHTML to text ---- */

typedef struct {
    char* out;
    size_t cap;
    size_t n;
    bool ok;
    bool line_open; ///< 当前行已写入内容（含缩进）。/ Current line has content, indent included.
    bool pending_space; ///< 待输出的词间空白。/ Whitespace waiting for the next glyph.
    bool no_indent; ///< 标题或换行后的续行不缩进。/ Headings and continuation lines are not indented.
    bool in_li;
    bool bullet_used;
    bool has_prev;
    uint32_t prev_cp;
} wr_text_st;

static void put(wr_text_st* s, const char* p, size_t n) {
    if (!s->ok) return;
    if (n >= s->cap - s->n) {
        s->ok = false;
        return;
    }
    memcpy(s->out + s->n, p, n);
    s->n += n;
}

static void end_line(wr_text_st* s) {
    if (s->line_open) put(s, "\n", 1);
    s->line_open = false;
    s->pending_space = false;
    s->no_indent = false;
}

static void start_line(wr_text_st* s) {
    if (s->in_li && !s->bullet_used) {
        put(s, "　　· ", 9);
        s->bullet_used = true;
    } else if (!s->no_indent) {
        put(s, "　　", 6);
    }
    s->line_open = true;
}

static void emit_cp(wr_text_st* s, const char* p, size_t n, uint32_t cp) {
    bool continuation = s->line_open;
    if (!continuation) start_line(s);
    if (continuation && s->pending_space) {
        if (!(s->has_prev && is_cjk(s->prev_cp) && is_cjk(cp))) put(s, " ", 1);
        s->pending_space = false;
    }
    put(s, p, n);
    s->prev_cp = cp;
    s->has_prev = true;
}

static void emit_text(wr_text_st* s, const char* p, size_t n) {
    size_t i = 0;
    while (i < n && s->ok) {
        uint32_t cp;
        size_t used = wr_utf8_next(p + i, n - i, &cp);
        if (is_blank(cp)) s->pending_space = true;
        else emit_cp(s, p + i, used, cp);
        i += used;
    }
}

static void emit_codepoint(wr_text_st* s, uint32_t cp) {
    char bytes[4];
    size_t n = utf8_encode(cp, bytes);
    if (is_blank(cp)) s->pending_space = true;
    else emit_cp(s, bytes, n, cp);
}

typedef struct {
    const char* name;
    uint32_t cp;
} wr_entity_t;

static const wr_entity_t k_entities[] = {
    {"amp", '&'},      {"lt", '<'},        {"gt", '>'},        {"quot", '"'},      {"apos", '\''},
    {"nbsp", ' '},     {"ensp", ' '},      {"emsp", ' '},      {"thinsp", ' '},    {"zwnj", 0},
    {"zwj", 0},        {"hellip", 0x2026}, {"mdash", 0x2014},  {"ndash", 0x2013},  {"lsquo", 0x2018},
    {"rsquo", 0x2019}, {"ldquo", 0x201c},  {"rdquo", 0x201d},  {"laquo", 0xab},    {"raquo", 0xbb},
    {"copy", 0xa9},    {"reg", 0xae},      {"trade", 0x2122},  {"middot", 0xb7},   {"bull", 0x2022},
    {"times", 0xd7},   {"divide", 0xf7},   {"deg", 0xb0},      {"plusmn", 0xb1},   {"sect", 0xa7},
    {"para", 0xb6},    {"prime", 0x2032},  {"Prime", 0x2033},  {"dagger", 0x2020}, {"Dagger", 0x2021},
    {"permil", 0x2030}, {"lsaquo", 0x2039}, {"rsaquo", 0x203a}, {"minus", 0x2212}, {"infin", 0x221e},
    {"ne", 0x2260},    {"le", 0x2264},     {"ge", 0x2265},     {"larr", 0x2190},   {"uarr", 0x2191},
    {"rarr", 0x2192},  {"darr", 0x2193},   {"circ", 0x2c6},    {"tilde", 0x2dc},
};

static bool lookup_entity(const char* name, size_t len, uint32_t* cp) {
    for (size_t i = 0; i < sizeof(k_entities) / sizeof(k_entities[0]); ++i) {
        if (strlen(k_entities[i].name) == len && memcmp(k_entities[i].name, name, len) == 0) {
            *cp = k_entities[i].cp;
            return true;
        }
    }
    return false;
}

static bool name_is(const char* name, size_t len, const char* lower) {
    if (strlen(lower) != len) return false;
    for (size_t i = 0; i < len; ++i) {
        char c = name[i];
        if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
        if (c != lower[i]) return false;
    }
    return true;
}

static bool name_in(const char* name, size_t len, const char* const list[]) {
    for (size_t i = 0; list[i]; ++i) {
        if (name_is(name, len, list[i])) return true;
    }
    return false;
}

static bool is_heading(const char* name, size_t len) {
    return len == 2 && name[0] == 'h' && name[1] >= '1' && name[1] <= '6';
}

// 大小写不敏感地找到子串，失败返回 (size_t)-1。
// Case-insensitive substring search; returns (size_t)-1 when absent.
static size_t find_ci(const char* hay, size_t len, const char* needle) {
    size_t nl = strlen(needle);
    if (nl == 0 || nl > len) return (size_t)-1;
    for (size_t i = 0; i + nl <= len; ++i) {
        size_t j = 0;
        while (j < nl) {
            char a = hay[i + j], b = needle[j];
            if (a >= 'A' && a <= 'Z') a = (char)(a + 32);
            if (a != b) break;
            ++j;
        }
        if (j == nl) return i;
    }
    return (size_t)-1;
}

size_t wr_xhtml_to_text(const char* in, size_t len, char* out, size_t cap) {
    static const char* const k_block[] = {
        "p",     "div",    "section",  "article", "blockquote", "ul",       "ol",     "dl",      "dt",
        "dd",    "table",  "thead",    "tbody",   "tfoot",      "tr",       "caption", "figure", "figcaption",
        "pre",   "hr",     "body",     "html",    "header",     "footer",   "aside",  "nav",     "address",
        "main",  "center", "form",     "fieldset", "details",   "summary",  NULL,
    };
    static const char* const k_skip[] = {
        "head", "script", "style", "rt", "rp", "title", "svg", "math", "noscript", "template",
        "iframe", "object", "embed", "select", "button", "canvas", "audio", "video", "map", NULL,
    };
    if (!out || (!in && len) || cap < 2) return 0;
    wr_text_st s = {0};
    s.out = out;
    s.cap = cap;
    s.ok = true;

    size_t i = 0;
    while (i < len && s.ok) {
        char c = in[i];
        if (c == '<') {
            if (i + 1 < len && in[i + 1] == '!') {
                if (len - i >= 4 && memcmp(in + i, "<!--", 4) == 0) {
                    size_t close = i + 4;
                    while (close + 3 <= len && memcmp(in + close, "-->", 3) != 0) ++close;
                    i = close + 3 <= len ? close + 3 : len;
                } else if (len - i >= 9 && memcmp(in + i, "<![CDATA[", 9) == 0) {
                    size_t close = i + 9;
                    while (close + 3 <= len && memcmp(in + close, "]]>", 3) != 0) ++close;
                    emit_text(&s, in + i + 9, (close < len ? close : len) - (i + 9));
                    i = close + 3 <= len ? close + 3 : len;
                } else {
                    while (i < len && in[i] != '>') ++i;
                    if (i < len) ++i;
                }
                continue;
            }
            if (i + 1 < len && in[i + 1] == '?') {
                while (i + 2 <= len && !(in[i] == '?' && i + 1 < len && in[i + 1] == '>')) ++i;
                i = i + 2 <= len ? i + 2 : len;
                continue;
            }
            bool closing = i + 1 < len && in[i + 1] == '/';
            size_t j = i + (closing ? 2 : 1);
            size_t name_start = j;
            while (j < len) {
                char nc = in[j];
                bool alnum = (nc >= 'a' && nc <= 'z') || (nc >= 'A' && nc <= 'Z') || (nc >= '0' && nc <= '9');
                if (!alnum && nc != '-' && nc != '_' && nc != ':') break;
                ++j;
            }
            const char* name = in + name_start;
            size_t name_len = j - name_start;
            // 跳过属性直到 '>'，引号内的 '>' 不算结束。
            // Skip attributes to '>'; a quoted '>' does not close the tag.
            char quote = 0;
            while (j < len && (quote || in[j] != '>')) {
                if (quote) {
                    if (in[j] == quote) quote = 0;
                } else if (in[j] == '"' || in[j] == '\'') {
                    quote = in[j];
                }
                ++j;
            }
            bool self_closing = j > name_start + name_len && j > 0 && in[j - 1] == '/';
            i = j < len ? j + 1 : len;
            if (name_len == 0) continue;

            if (name_is(name, name_len, "br")) {
                if (s.line_open) put(&s, "\n", 1);
                s.line_open = false;
                s.pending_space = false;
                s.no_indent = true;
                continue;
            }
            if (name_is(name, name_len, "img")) {
                static const char k_image[] = "［图片］";
                emit_text(&s, k_image, sizeof(k_image) - 1);
                continue;
            }
            if (is_heading(name, name_len)) {
                end_line(&s);
                if (!closing) s.no_indent = true;
                continue;
            }
            if (name_is(name, name_len, "li")) {
                end_line(&s);
                if (closing) {
                    s.in_li = false;
                } else {
                    s.in_li = true;
                    s.bullet_used = false;
                }
                continue;
            }
            if (name_is(name, name_len, "td") || name_is(name, name_len, "th")) {
                s.pending_space = true;
                continue;
            }
            if (!closing && !self_closing && name_in(name, name_len, k_skip)) {
                // 跳到同名结束标签；未找到则跳到文末。
                // Skip to the matching close tag, or to the end when absent.
                char close_tag[24] = "</";
                if (name_len < sizeof(close_tag) - 2) {
                    memcpy(close_tag + 2, name, name_len);
                    close_tag[2 + name_len] = '\0';
                    size_t at = find_ci(in + i, len - i, close_tag);
                    size_t resume = at == (size_t)-1 ? len : i + at;
                    while (resume < len && in[resume] != '>') ++resume;
                    i = resume < len ? resume + 1 : len;
                }
                // rt/rp 是行内注音，跳过后不中断当前行。
                // rt/rp are inline ruby text; skipping them must not break the line.
                if (!name_is(name, name_len, "rt") && !name_is(name, name_len, "rp")) end_line(&s);
                continue;
            }
            if (name_in(name, name_len, k_block)) end_line(&s);
            continue;
        }
        if (c == '&') {
            size_t semi = 0;
            while (semi < 12 && i + semi < len && in[i + semi] != ';') ++semi;
            bool done = false;
            if (semi > 1 && semi < 12 && i + semi < len) {
                const char* e = in + i + 1;
                size_t el = semi - 1;
                uint32_t cp = 0;
                bool valid = false;
                if (el > 1 && e[0] == '#') {
                    valid = true;
                    size_t k = (e[1] == 'x' || e[1] == 'X') ? 2 : 1;
                    for (; k < el; ++k) {
                        char d = e[k];
                        uint32_t v;
                        if (d >= '0' && d <= '9') v = (uint32_t)(d - '0');
                        else if (d >= 'a' && d <= 'f') v = (uint32_t)(d - 'a' + 10);
                        else if (d >= 'A' && d <= 'F') v = (uint32_t)(d - 'A' + 10);
                        else {
                            valid = false;
                            break;
                        }
                        cp = cp * ((e[1] == 'x' || e[1] == 'X') ? 16 : 10) + v;
                    }
                    if (cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff)) valid = false;
                } else {
                    valid = lookup_entity(e, el, &cp);
                }
                if (valid) {
                    if (cp) emit_codepoint(&s, cp);
                    i += semi + 1;
                    done = true;
                }
            }
            if (!done) {
                emit_cp(&s, in + i, 1, '&');
                ++i;
            }
            continue;
        }
        {
            uint32_t cp;
            size_t n = wr_utf8_next(in + i, len - i, &cp);
            if (is_blank(cp)) s.pending_space = true;
            else emit_cp(&s, in + i, n, cp);
            i += n;
        }
    }
    if (!s.ok) return 0;
    end_line(&s);
    if (!s.ok) return 0;
    out[s.n] = '\0';
    return s.n;
}
