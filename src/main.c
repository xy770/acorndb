/*
 * main.c
 * author: mikasazx
 * date:   2026-12-28
 *
 * AcornDB 交互式命令行入口。
 * 功能：
 *  - 显示 "acorn> " 提示符，逐行读取输入
 *  - 把多行输入拼接起来，直到遇到不在字符串内的分号 ';'
 *  - 调用解析器与执行器处理语句并打印结果
 *  - 支持输入 exit / quit 或按 Ctrl+D 退出
 */

#define _POSIX_C_SOURCE 200809L

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "db.h"
#include "exec.h"
#include "parser.h"
#include "util.h"

/*
 * ============================ 模块设计说明 ============================
 *
 * 一、交互流程
 *
 *   启动 -> 初始化空 DbSession -> 循环打印 "acorn> " 并读取一行
 *        -> 追加到输入缓冲区
 *        -> 循环查找字符串之外的分号，把每条完整语句交给解析/执行器
 *        -> 输入 exit / quit 或 EOF 时退出并关闭数据库
 *
 * 二、为什么要自己扫描分号
 *
 *   SQL 语句要求以分号结束，但字符串常量中也可能出现分号，例如：
 *       INSERT INTO t VALUES (1, 'a;b');
 *   如果简单地用 strchr(line, ';') 截断，就会把字符串从中间切开。
 *   find_statement_end 维护 in_string 状态，只有遇到字符串外的分号
 *   才认为是语句结束；连续两个单引号 '' 表示转义，不会结束字符串。
 *
 * 三、跨行输入
 *
 *   一条 SQL 可以分多行输入，例如：
 *       CREATE TABLE t (
 *           a INT,
 *           b VARCHAR
 *       );
 *   在读到第一个分号之前，所有行都保存在可增长的 LineBuf 中。
 *   若输入结束时缓冲区还有未以分号结束的内容，会打印提示并忽略。
 *
 * 四、退出方式
 *
 *   1. 输入 exit 或 quit（大小写无关，可带分号）。
 *   2. 输入流结束（Ctrl+D）。
 *   退出时调用 db_session_close，把内存中修改过的页 flush 到磁盘并释放内存。
 *
 * 五、错误展示
 *
 *   parse_sql 返回错误时优先展示详细的中文解析错误（含位置），
 *   否则展示 acorn_status_str 给出的通用描述；
 *   exec_statement 返回错误时统一展示 "错误: <状态描述>"。
 */

/* 可增长的输入缓冲区：用于保存尚未遇到分号的跨行语句 */
typedef struct {
    char *data;
    size_t len;
    size_t cap;
} LineBuf;

/* 确保缓冲区还能再容纳 extra 个字节（含结尾 '\0'） */
static bool linebuf_reserve(LineBuf *b, size_t extra) {
    if (b->len + extra + 1 <= b->cap) return true;
    size_t new_cap = b->cap == 0 ? 256 : b->cap;
    while (new_cap < b->len + extra + 1) new_cap *= 2;
    char *nd = (char *)realloc(b->data, new_cap);
    if (nd == NULL) return false;
    b->data = nd;
    b->cap = new_cap;
    return true;
}

/* 向缓冲区追加一段字节并维持末尾 '\0' */
static bool linebuf_append(LineBuf *b, const char *s, size_t n) {
    if (!linebuf_reserve(b, n)) return false;
    if (n > 0) memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = '\0';
    return true;
}

/*
 * 在输入缓冲区中寻找第一个字符串外的分号。
 * 单引号内的分号属于字符串内容，不能当作语句结束符；
 * 连续两个单引号 '' 表示转义后的单引号，不会结束字符串。
 * 找到返回下标，没有则返回 -1。
 */
static long find_statement_end(const char *s, size_t len) {
    bool in_string = false;
    for (size_t i = 0; i < len; ++i) {
        if (s[i] == '\'') {
            if (in_string && i + 1 < len && s[i + 1] == '\'') {
                ++i; /* 跳过转义的单引号 */
                continue;
            }
            in_string = !in_string;
        } else if (s[i] == ';' && !in_string) {
            return (long)i;
        }
    }
    return -1;
}

/* 去掉字符串首尾空白，返回新的起始指针并通过 out_len 返回长度 */
static char *trim_span(char *s, size_t len, size_t *out_len) {
    size_t start = 0;
    size_t end = len;
    while (start < end && isspace((unsigned char)s[start])) ++start;
    while (end > start && isspace((unsigned char)s[end - 1])) --end;
    s[end] = '\0';
    if (out_len != NULL) *out_len = end - start;
    return s + start;
}

/* 判断去掉空白后的文本是否为 exit 或 quit（大小写无关） */
static bool is_quit_word(const char *s, size_t len) {
    if (len == 4) {
        return acorn_strcasecmp(s, "exit") == 0 ||
               acorn_strcasecmp(s, "quit") == 0;
    }
    /* 容忍带分号的 exit; / quit; （分号已被截去，这里按 5 字节比较时剥离） */
    if (len == 5 && s[4] == ';') {
        char tmp[5];
        memcpy(tmp, s, 4);
        tmp[4] = '\0';
        return acorn_strcasecmp(tmp, "exit") == 0 ||
               acorn_strcasecmp(tmp, "quit") == 0;
    }
    return false;
}

/* 解析并执行一条语句，打印解析或执行错误 */
static void run_statement(DbSession *sess, const char *sql) {
    Statement stmt;
    char errbuf[256];

    AcornStatus st = parse_sql(sql, &stmt, errbuf, sizeof(errbuf));
    if (st != ACORN_STATUS_OK) {
        if (errbuf[0] != '\0') {
            fprintf(stderr, "错误: %s\n", errbuf);
        } else {
            fprintf(stderr, "错误: %s\n", acorn_status_str(st));
        }
        return;
    }

    st = exec_statement(sess, &stmt);
    if (st != ACORN_STATUS_OK) {
        fprintf(stderr, "错误: %s\n", acorn_status_str(st));
    }
    statement_free(&stmt);
}

int main(void) {
    DbSession sess;
    db_session_init(&sess);

    printf("AcornDB 0.1 - 输入 SQL 语句（以 ; 结尾），输入 exit 或 quit 退出。\n");

    LineBuf input;
    memset(&input, 0, sizeof(input));

    char *line = NULL;
    size_t line_cap = 0;
    bool quit = false;

    while (!quit) {
        printf("acorn> ");
        fflush(stdout);

        ssize_t nread = getline(&line, &line_cap, stdin);
        if (nread < 0) {
            printf("\n");
            break;
        }

        /* 单独一行的 exit / quit（可带分号）直接退出 */
        {
            size_t tlen = 0;
            char copy[64];
            if ((size_t)nread < sizeof(copy)) {
                memcpy(copy, line, (size_t)nread);
                copy[nread] = '\0';
                char *trimmed = trim_span(copy, (size_t)nread, &tlen);
                if (is_quit_word(trimmed, tlen)) {
                    quit = true;
                    break;
                }
            }
        }

        if (!linebuf_append(&input, line, (size_t)nread)) {
            fprintf(stderr, "错误: 内存不足\n");
            break;
        }

        /* 循环处理缓冲区中所有已完整（以字符串外分号结尾）的语句 */
        for (;;) {
            long end = find_statement_end(input.data, input.len);
            if (end < 0) break;

            /* 截取 [0, end) 作为一条语句并临时补 '\0' */
            input.data[end] = '\0';
            size_t stmt_len = 0;
            char *stmt_text = trim_span(input.data, (size_t)end, &stmt_len);

            if (stmt_len > 0) {
                if (is_quit_word(stmt_text, stmt_len)) {
                    quit = true;
                    break;
                }
                run_statement(&sess, stmt_text);
            }

            /* 把分号之后剩余的内容前移到缓冲区开头 */
            size_t rest = input.len - (size_t)end - 1;
            if (rest > 0) memmove(input.data, input.data + end + 1, rest);
            input.len = rest;
            input.data[input.len] = '\0';
        }
    }

    /* 输入结束时如果还有没以分号结尾的内容，给出提示并忽略 */
    size_t leftover = 0;
    if (input.len > 0 && input.data != NULL) {
        trim_span(input.data, input.len, &leftover);
        if (leftover > 0) {
            printf("提示: 有未以分号结束的语句已被忽略。\n");
        }
    }

    db_session_close(&sess);
    free(input.data);
    free(line);
    return 0;
}
