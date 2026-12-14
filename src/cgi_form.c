#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_INPUT (1024 * 1024)

static void html_escape(const char *s)
{
    for (; *s; s++) {
        switch (*s) {
        case '<': fputs("&lt;", stdout); break;
        case '>': fputs("&gt;", stdout); break;
        case '&': fputs("&amp;", stdout); break;
        case '"': fputs("&quot;", stdout); break;
        case '\'': fputs("&#39;", stdout); break;
        default: putchar(*s);
        }
    }
}

static void url_decode(char *s)
{
    char *out = s;

    for (; *s; s++) {
        if (*s == '+') {
            *out++ = ' ';
        } else if (*s == '%' && isxdigit((unsigned char)s[1]) && isxdigit((unsigned char)s[2])) {
            char hex[3] = { s[1], s[2], '\0' };
            *out++ = (char)strtol(hex, NULL, 16);
            s += 2;
        } else {
            *out++ = *s;
        }
    }
    *out = '\0';
}

static char *read_body(void)
{
    const char *len_env = getenv("CONTENT_LENGTH");
    long len = len_env ? atol(len_env) : 0;
    char *body;
    size_t got = 0;

    if (len < 0 || len > MAX_INPUT)
        return NULL;
    if ((body = malloc((size_t)len + 1)) == NULL)
        return NULL;
    while (got < (size_t)len) {
        size_t n = fread(body + got, 1, (size_t)len - got, stdin);
        if (n == 0)
            break;
        got += n;
    }
    body[got] = '\0';
    return body;
}

int main(void)
{
    const char *method = getenv("REQUEST_METHOD");
    const char *type = getenv("CONTENT_TYPE");
    char *data;
    int fields = 0;

    if (method == NULL) {
        fprintf(stderr, "form.cgi: run me through the web server (REQUEST_METHOD unset)\n");
        return 1;
    }
    if (strcmp(method, "POST") == 0) {
        data = read_body();
    } else {
        const char *q = getenv("QUERY_STRING");
        data = strdup(q ? q : "");
    }
    if (data == NULL) {
        printf("Status: 413 Content Too Large\r\nContent-Type: text/plain\r\n\r\ninput too large\n");
        return 0;
    }

    printf("Content-Type: text/html; charset=utf-8\r\n\r\n");
    printf("<!DOCTYPE html>\n<html lang=\"ko\"><head><meta charset=\"utf-8\">"
           "<title>form.cgi</title><link rel=\"stylesheet\" href=\"/style.css\"></head><body>\n");
    printf("<h1>CGI 폼 처리 결과</h1>\n<table>\n");
    printf("<tr><th>REQUEST_METHOD</th><td>");
    html_escape(method);
    printf("</td></tr>\n<tr><th>CONTENT_TYPE</th><td>");
    html_escape(type ? type : "");
    printf("</td></tr>\n<tr><th>원본 데이터</th><td><code>");
    html_escape(data);
    printf("</code></td></tr>\n</table>\n");

    int urlencoded = strcmp(method, "POST") != 0 || type == NULL || type[0] == '\0' ||
             strncmp(type, "application/x-www-form-urlencoded", 33) == 0;
    printf("<h2>필드</h2>\n");
    if (!urlencoded) {
        printf("<p>urlencoded 형식이 아니어서 원본만 표시합니다.</p>\n");
    } else {
        printf("<table>\n<tr><th>이름</th><th>값</th></tr>\n");
        char *save, *pair;
        for (pair = strtok_r(data, "&", &save); pair; pair = strtok_r(NULL, "&", &save)) {
            char *eq = strchr(pair, '=');
            char *value = "";
            if (eq != NULL) {
                *eq = '\0';
                value = eq + 1;
            }
            url_decode(pair);
            url_decode(value);
            printf("<tr><td>");
            html_escape(pair);
            printf("</td><td>");
            html_escape(value);
            printf("</td></tr>\n");
            fields++;
        }
        printf("</table>\n<p>필드 %d개</p>\n", fields);
    }
    printf("<p><a href=\"/\">처음으로</a></p>\n</body></html>\n");
    free(data);
    return 0;
}
