#pragma once

#include <cstdio>
#include <string>

// Small append-only JSON writer.
class Json {
public:
    Json &open(char c) { comma(); text += c; first = true; return *this; }
    Json &close(char c) { text += c; first = false; return *this; }
    Json &key(const char *name) { comma(); text += '"'; text += name; text += "\":"; first = true; return *this; }
    Json &name(const char *text) { str(text); this->text += ':'; first = true; return *this; }
    Json &raw(const std::string &v) { comma(); text += v; return *this; }
    Json &num(long long v) { return raw(std::to_string(v)); }
    Json &flag(bool v) { return raw(v ? "true" : "false"); }
    Json &real(double v) {
        char buf[40];
        snprintf(buf, sizeof buf, "%.3f", v);
        return raw(buf);
    }
    Json &str(const char *s, size_t max = 1024) {
        comma();
        text += '"';
        for (size_t i = 0; i < max && s[i]; ) i += add_char(s + i, max - i);
        text += '"';
        return *this;
    }
    std::string text;

private:
    void comma() { if (!first) text += ','; first = false; }

    // Keeps UTF-8, converts Latin-1.
    size_t add_char(const char *s, size_t left) {
        unsigned char c = s[0];
        if (c == '"' || c == '\\') { text += '\\'; text += char(c); return 1; }
        if (c < 0x20) { char b[8]; snprintf(b, sizeof b, "\\u%04x", c); text += b; return 1; }
        if (c < 0x80) { text += char(c); return 1; }
        size_t n = c >= 0xC2 && c < 0xE0 ? 2 : c >= 0xE0 && c < 0xF0 ? 3 : c >= 0xF0 && c < 0xF5 ? 4 : 0;
        bool valid = n && n <= left;
        for (size_t i = 1; valid && i < n; i++) valid = (s[i] & 0xC0) == 0x80;
        if (valid) { text.append(s, n); return n; }
        text += char(0xC0 | c >> 6);
        text += char(0x80 | (c & 0x3F));
        return 1;
    }
    bool first = true;
};
