/*
 * parser.c
 * author: mao
 * date:   2026-12-26
 *
 * SQL 词法分析 + 递归下降式语法分析。
 * 输入是一条已经去掉末尾分号的语句，解析结果填充 Statement 结构。
 *
 * 处理流程：
 *   字符流 --tokenize--> Token 数组 --parse_statement--> Statement
 */

#include "parser.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "util.h"

/*
 * ============================ 模块设计说明 ============================
 *
 * 一、支持的 SQL 子集
 *
 * 1. 数据库操作
 *      CREATE DATABASE <db_name>
 *      DROP DATABASE <db_name>
 *      USE <db_name>
 *
 * 2. 表操作
 *      CREATE TABLE <table_name> (<col_name> <type>, ...)
 *      DROP TABLE <table_name>
 *      INFO TABLE <table_name>
 *      其中 <type> 支持 INT、INTEGER、VARCHAR[(n)]、CHAR[(n)]；
 *      括号中的长度只做语法校验，实际存储统一按变长 VARCHAR 处理。
 *
 * 3. 数据写入
 *      INSERT INTO <table_name> VALUES (<val1>, <val2>, ...)
 *      INSERT INTO <table_name> SET <col>=<val>, ...
 *
 * 4. 数据查询
 *      SELECT <col1>, <col2> | * FROM <table_name>
 *        [WHERE <col> <op> <val>]
 *        [ORDER BY <col> [ASC | DESC]]
 *      其中 <op> 支持 =、==、!=、<>、<、<=、>、>=。
 *
 * 二、词法规则
 *
 * 1. 空白字符（空格、制表符、换行等）在分隔 token 时被跳过。
 * 2. "--" 到行尾的内容被视为注释并跳过。
 * 3. 标识符：以字母或下划线开头，后续可跟字母、数字、下划线。
 *    关键字（SELECT、FROM 等）在词法层面与标识符相同，解析时通过
 *    大小写无关比较来识别，因此 select / SELECT / Select 等价。
 * 4. 整数常量：十进制数字序列，可选前导负号，范围限制为 int32。
 *    超出范围（例如 2147483648 或 -2147483649）会立即报语法错误，
 *    避免溢出后产生错误的列值。
 * 5. 字符串常量：使用单引号包围，内部连续两个单引号 '' 表示一个
 *    真正的单引号字符。例如 'it''s' 解析后的值是 it's。
 *    字符串中的分号、空格、关键字都按普通字符处理。
 * 6. 运算符与标点： ( ) , * = == != <> < <= > >=
 *    其中 "==" 与 "=" 等价，"<>" 与 "!=" 等价。
 * 7. 其他字符（如 @、/、反斜杠等）会报 "不支持的字符" 错误。
 *
 * 三、解析器结构
 *
 * 词法分析得到 Token 数组后，解析器用一个下标 pos 在数组中移动，
 * 每个 parse_xxx 函数对应一类语句：
 *
 *   parse_statement
 *     ├── parse_create   -> CREATE DATABASE / CREATE TABLE
 *     ├── parse_drop     -> DROP DATABASE / DROP TABLE
 *     ├── parse_insert   -> INSERT ... VALUES / INSERT ... SET
 *     ├── parse_select   -> SELECT ... WHERE ... ORDER BY ...
 *     ├── USE <name>     -> 内联解析
 *     └── INFO TABLE     -> 内联解析
 *
 * 解析函数统一返回 bool：true 表示成功，false 表示失败；
 * 失败原因写入 Parser.err 缓冲区，同时把 Parser.status 设为
 * 对应的 AcornStatus（一般是 SYNTAX_ERR，名称过长是 TOO_LONG）。
 * 这种设计让上层既可以展示具体位置，也可以根据状态码做判断。
 *
 * 四、内存管理约定
 *
 * 1. Token 中的 IDENT/STRING 文本由词法分析器 malloc 申请，
 *    解析结束时由 tokenlist_free 统一释放。
 * 2. 写入 Statement 的字符串常量（INSERT 的字符串值、WHERE 的字符串
 *    比较值）在解析时复制一份，所有权交给 Statement，由
 *    statement_free 释放。
 * 3. 名称字段（库名、表名、列名）复制到 Statement 中的定长数组，
 *    不涉及动态内存。
 * 4. 解析失败时 parse_sql 会调用 statement_free 清理已经解析出的
 *    部分字符串，保证不会泄漏内存。
 *
 * 五、长度限制
 *
 *  - 数据库名、表名最多 63 个字符（缓冲 64 字节，留 '\0'）。
 *  - 列名最多 31 个字符（与二进制格式中 32 字节列名字段匹配）。
 *  - 单表、单条 INSERT、SELECT 列列表最多 64 项。
 *  - 字符串常量长度不超过 65535 字节（受记录中 uint16 长度限制）。
 *  - 这些都是静态上限，超过时返回 TOO_LONG 或语法错误，不会越界写入。
 *
 * 六、错误定位
 *
 * 每个 Token 都记录了它在原始 SQL 文本中的起始偏移 pos。
 * 语法错误信息统一附带"（位置 N）"，方便在交互式终端中定位问题；
 * 注意这里的位置是去掉末尾分号后的语句内偏移，从 0 开始计数。
 *
 * 七、典型输入与解析结果示例
 *
 *   CREATE TABLE user (id INT, name CHAR(20), math INT);
 *     -> STMT_CREATE_TABLE
 *        table_name = "user"
 *        create_cols = [(id, INT), (name, VARCHAR), (math, INT)]
 *
 *   INSERT INTO user SET id=1, name='alice', math=85;
 *     -> STMT_INSERT_SET
 *        assigns = [(id, INT 1), (name, VARCHAR "alice"), (math, INT 85)]
 *
 *   SELECT id, name FROM user WHERE math < 60 ORDER BY math DESC;
 *     -> STMT_SELECT
 *        select_cols = ["id", "name"]
 *        table_name = "user"
 *        has_where = true, where = (math, CMP_LT, INT 60)
 *        has_order = true, order_col = "math", order_desc = true
 *
 *   CREATE DATABASE school;
 *     -> STMT_CREATE_DATABASE, db_name = "school"
 *
 * 八、为什么不在解析阶段校验表和列是否存在
 *
 * 解析器只关心语法结构，不访问数据库文件，也不依赖当前数据库状态。
 * 表是否存在、列是否存在、值类型是否匹配等语义检查全部放到 exec.c，
 * 这样解析器可以独立测试，也符合"词法/语法/执行"分层的思想。
 *
 * 九、实现中的易错点与处理方式
 *
 * 1. 字符串与分号
 *    main.c 在把语句交给解析器前已经按"字符串外分号"切分，因此
 *    字符串里的分号不会被当作语句结束符。词法分析时只需按单引号
 *    规则读取字符串，并在遇到 '' 时替换为一个单引号。
 *
 * 2. 负数与注释的区分
 *    '-' 出现在数字前时按负号解析，例如 WHERE math > -5 中的 -5；
 *    连续两个 '-' 且后面不是数字时按行注释处理。因为本 SQL 子集
 *    不支持算术表达式，不存在减法运算，所以两者的区分不会产生歧义。
 *
 * 3. 整数溢出
 *    解析数字时使用 long long 累加，每一步都检查是否超过 2147483648；
 *    正数最终限制在 2147483647 以内，负数允许到 -2147483648。
 *    这样既不会发生有符号溢出，也能把错误定位到具体字符位置。
 *
 * 4. 关键字与标识符重名
 *    词法阶段不区分关键字和普通标识符，只在解析阶段按上下文判断。
 *    例如 SELECT 作为语句开头是关键字，而 SELECT * FROM select 中的
 *    第二个 select 被作为表名接受；CREATE TABLE from (a INT) 同理。
 *    这种宽松策略实现简单，也能满足课程作业中常见的命名习惯。
 *
 * 5. 语句尾部多余内容
 *    每条语句解析完成后都会调用 expect_eof 检查是否已经到达末尾，
 *    例如 "SELECT * FROM t garbage" 会报"语句末尾存在多余内容"，
 *    而不是静默忽略多余 token。
 *
 * 6. 可选长度声明
 *    CHAR(20)、VARCHAR(64) 中的长度按语法解析并检查为正整数，
 *    但当前存储格式的列类型只有 INT/VARCHAR 两种，没有保存长度字段，
 *    因此长度仅做合法性检查，后续可扩展二进制格式来保存它。
 *
 * 7. 空列表与多余逗号
 *    CREATE TABLE t ()、INSERT INTO t VALUES () 因为没有进入循环体，
 *    会在期望 ')' 之前报错；"a INT, )" 这种尾随逗号会在解析列名时
 *    遇到 ')' 并报"此处需要列名"，不会产生越界或空列定义。
 *
 * 8. 解析失败后的清理
 *    Statement 中所有字符串值初始为 NULL，解析函数每成功解析一个字面量
 *    就把它放进数组并递增计数。parse_sql 在失败时调用 statement_free，
 *    会释放已计入数组的字符串；由于清零步骤在前面执行，未使用字段
 *    的 free(NULL) 也是安全的，不会出现野指针释放。
 */

/* ---------- 词法单元定义 ---------- */
typedef enum {
    TOK_EOF,     /* 输入结束 */
    TOK_IDENT,   /* 标识符或关键字 */
    TOK_INT,     /* 整数字面量 */
    TOK_STRING,  /* 单引号字符串字面量 */
    TOK_LPAREN,  /* ( */
    TOK_RPAREN,  /* ) */
    TOK_COMMA,   /* , */
    TOK_STAR,    /* * */
    TOK_EQ,      /* = 或 == */
    TOK_NE,      /* != 或 <> */
    TOK_LT,      /* < */
    TOK_LE,      /* <= */
    TOK_GT,      /* > */
    TOK_GE       /* >= */
} TokenType;

typedef struct {
    TokenType type;
    char *text;       /* IDENT/STRING 持有动态申请的字符串，其余为 NULL */
    size_t len;       /* IDENT/STRING 的有效长度 */
    int32_t int_val;  /* TOK_INT 的数值 */
    size_t pos;       /* 在原始 SQL 文本中的起始位置，用于报错 */
} Token;

typedef struct {
    Token *items;
    size_t count;
    size_t cap;
} TokenList;

/*
 * TokenList 管理说明：
 *   - items 是动态数组，容量按 2 倍增长，count 是实际 token 数量；
 *   - IDENT/STRING 类型的 text 指向单独 malloc 的字符串；
 *   - 标点、运算符和 TOK_INT 的 text 为 NULL，不需要释放；
 *   - 词法分析结束（无论成功失败）都必须调用 tokenlist_free 释放所有
 *     文本和数组本身，避免在反复交互输入时持续泄漏内存；
 *   - 追加 token 时采用结构体值拷贝，text 指针的所有权随结构体一起
 *     转移给 TokenList，调用方在 push 失败时才需要自己 free。
 */

/* 释放 TokenList 中所有 token 的文本以及数组本身 */
static void tokenlist_free(TokenList *tl) {
    if (tl == NULL) return;
    for (size_t i = 0; i < tl->count; ++i) {
        free(tl->items[i].text);
    }
    free(tl->items);
    tl->items = NULL;
    tl->count = 0;
    tl->cap = 0;
}

/* 向 TokenList 追加一个 token，容量不足时按 2 倍扩容 */
static bool tokenlist_push(TokenList *tl, Token tok) {
    if (tl->count == tl->cap) {
        size_t new_cap = tl->cap == 0 ? 32 : tl->cap * 2;
        Token *items = (Token *)realloc(tl->items, new_cap * sizeof(Token));
        if (items == NULL) return false;
        tl->items = items;
        tl->cap = new_cap;
    }
    tl->items[tl->count++] = tok;
    return true;
}

/*
 * 错误信息格式化函数：
 *   - 使用可变参数便于拼装带位置、关键字、名称上限等动态信息的提示；
 *   - err 为 NULL 或 cap 为 0 时直接忽略，调用方可以只关心状态码；
 *   - 始终使用 vsnprintf 并传入缓冲区容量，保证不会越界写入；
 *   - 后续若缓冲区已被写满，vsnprintf 会自动截断并保证 '\0' 结尾。
 * 该函数只负责写字符串，不修改 Parser 的状态码，状态码由调用它的
 * 解析辅助函数根据错误种类（语法错误 / 长度错误）显式设置。
 */

/* 格式化错误信息，写入调用方提供的缓冲区 */
static void set_err(char *err, size_t cap, const char *fmt, ...) {
    if (err == NULL || cap == 0) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, cap, fmt, ap);
    va_end(ap);
}

/* 判断字符是否可以出现在标识符中：字母、数字、下划线 */
static bool is_ident_char(unsigned char c) {
    return isalnum(c) || c == '_';
}

/*
 * 词法分析：把 SQL 文本切分为 Token 数组，并在末尾追加 TOK_EOF。
 * 支持：
 *  - 跳过空白和 "--" 行注释
 *  - 标识符/关键字（字母或下划线开头）
 *  - 有符号十进制整数，检查 int32 范围
 *  - 单引号字符串，支持 '' 转义单引号
 *  - 括号、逗号、星号以及比较运算符
 */
static AcornStatus lex_sql(const char *sql, TokenList *tl,
                           char *err, size_t err_cap) {
    size_t i = 0;
    size_t n = strlen(sql);

    while (i < n) {
        unsigned char c = (unsigned char)sql[i];

        /* 跳过空白字符 */
        if (isspace(c)) {
            ++i;
            continue;
        }

        /* 跳过 "--" 开头的行注释 */
        if (c == '-' && i + 1 < n && sql[i + 1] == '-') {
            i += 2;
            while (i < n && sql[i] != '\n') ++i;
            continue;
        }

        /* 标识符或关键字 */
        if (isalpha(c) || c == '_') {
            size_t start = i;
            ++i;
            while (i < n && is_ident_char((unsigned char)sql[i])) ++i;
            size_t len = i - start;
            char *text = (char *)malloc(len + 1);
            if (text == NULL) {
                set_err(err, err_cap, "内存不足");
                return ACORN_STATUS_IO_ERR;
            }
            memcpy(text, sql + start, len);
            text[len] = '\0';
            Token tok = {TOK_IDENT, text, len, 0, start};
            if (!tokenlist_push(tl, tok)) {
                free(text);
                set_err(err, err_cap, "内存不足");
                return ACORN_STATUS_IO_ERR;
            }
            continue;
        }

        /* 整数字面量（允许负号，例如 -5） */
        if (isdigit(c) || (c == '-' && i + 1 < n &&
                           isdigit((unsigned char)sql[i + 1]))) {
            size_t start = i;
            bool neg = false;
            if (sql[i] == '-') {
                neg = true;
                ++i;
            }
            long long val = 0;
            while (i < n && isdigit((unsigned char)sql[i])) {
                val = val * 10 + (sql[i] - '0');
                if (val > 2147483648LL) {
                    set_err(err, err_cap, "位置 %zu: 整数超出 INT 范围", start);
                    return ACORN_STATUS_SYNTAX_ERR;
                }
                ++i;
            }
            if (neg) {
                if (val > 2147483648LL) {
                    set_err(err, err_cap, "位置 %zu: 整数超出 INT 范围", start);
                    return ACORN_STATUS_SYNTAX_ERR;
                }
                val = -val;
            } else if (val > 2147483647LL) {
                set_err(err, err_cap, "位置 %zu: 整数超出 INT 范围", start);
                return ACORN_STATUS_SYNTAX_ERR;
            }
            Token tok = {TOK_INT, NULL, 0, (int32_t)val, start};
            if (!tokenlist_push(tl, tok)) {
                set_err(err, err_cap, "内存不足");
                return ACORN_STATUS_IO_ERR;
            }
            continue;
        }

        /* 单引号字符串：遇到两个连续单引号表示一个真正的单引号 */
        if (c == '\'') {
            size_t start = i;
            ++i;
            char *buf = (char *)malloc(n + 1);
            if (buf == NULL) {
                set_err(err, err_cap, "内存不足");
                return ACORN_STATUS_IO_ERR;
            }
            size_t out_len = 0;
            bool closed = false;
            while (i < n) {
                if (sql[i] == '\'') {
                    if (i + 1 < n && sql[i + 1] == '\'') {
                        buf[out_len++] = '\'';
                        i += 2;
                        continue;
                    }
                    closed = true;
                    ++i;
                    break;
                }
                buf[out_len++] = sql[i++];
            }
            if (!closed) {
                free(buf);
                set_err(err, err_cap, "位置 %zu: 字符串缺少结束引号", start);
                return ACORN_STATUS_SYNTAX_ERR;
            }
            buf[out_len] = '\0';
            Token tok = {TOK_STRING, buf, out_len, 0, start};
            if (!tokenlist_push(tl, tok)) {
                free(buf);
                set_err(err, err_cap, "内存不足");
                return ACORN_STATUS_IO_ERR;
            }
            continue;
        }

        /* 单字符或多字符运算符与标点 */
        Token tok = {TOK_EOF, NULL, 0, 0, i};
        switch (c) {
        case '(':
            tok.type = TOK_LPAREN;
            ++i;
            break;
        case ')':
            tok.type = TOK_RPAREN;
            ++i;
            break;
        case ',':
            tok.type = TOK_COMMA;
            ++i;
            break;
        case '*':
            tok.type = TOK_STAR;
            ++i;
            break;
        case '=':
            tok.type = TOK_EQ;
            ++i;
            if (i < n && sql[i] == '=') ++i; /* 容忍 == 写法 */
            break;
        case '!':
            if (i + 1 >= n || sql[i + 1] != '=') {
                set_err(err, err_cap, "位置 %zu: 意外的字符 '!'", i);
                return ACORN_STATUS_SYNTAX_ERR;
            }
            tok.type = TOK_NE;
            i += 2;
            break;
        case '<':
            if (i + 1 < n && sql[i + 1] == '=') {
                tok.type = TOK_LE;
                i += 2;
            } else if (i + 1 < n && sql[i + 1] == '>') {
                tok.type = TOK_NE;
                i += 2;
            } else {
                tok.type = TOK_LT;
                ++i;
            }
            break;
        case '>':
            if (i + 1 < n && sql[i + 1] == '=') {
                tok.type = TOK_GE;
                i += 2;
            } else {
                tok.type = TOK_GT;
                ++i;
            }
            break;
        default:
            set_err(err, err_cap, "位置 %zu: 不支持的字符 '%c'", i, sql[i]);
            return ACORN_STATUS_SYNTAX_ERR;
        }
        if (!tokenlist_push(tl, tok)) {
            set_err(err, err_cap, "内存不足");
            return ACORN_STATUS_IO_ERR;
        }
    }

    /* 末尾追加 EOF token，方便解析器统一使用 p_peek */
    Token eof = {TOK_EOF, NULL, 0, 0, n};
    if (!tokenlist_push(tl, eof)) {
        set_err(err, err_cap, "内存不足");
        return ACORN_STATUS_IO_ERR;
    }
    return ACORN_STATUS_OK;
}

/* ---------- 语法分析 ---------- */

/*
 * 语法分析采用"按关键字分发 + 顺序读取 token"的递归下降风格：
 *
 *   1. Parser 结构体保存 TokenList 指针、当前下标 pos、错误缓冲区与状态码；
 *   2. p_peek / p_advance 负责查看和消费当前 token，EOF 不会被消费；
 *   3. expect_kw / expect_type / expect_name / expect_eof 做基础匹配，
 *      匹配成功返回 true 并前进，失败则记录带位置的错误信息；
 *   4. 各 parse_xxx 函数只负责自己那类语句的 token 顺序，
 *      遇到第一个不符合语法的地方立即失败返回。
 *
 * Statement 的每个字段在解析前都由 statement_init 清零，因此：
 *   - 计数器从 0 开始递增；
 *   - 未被使用的 AcornValue.str_val 为 NULL，statement_free 可安全释放；
 *   - Statement 类型在进入对应分支时才赋值，便于调试和错误排查。
 *
 * 解析器不会申请除字符串字面量之外的动态内存，所有 token 文本在
 * parse_sql 结束时统一释放；因此即使中途失败也不会残留 token 内存。
 */

typedef struct {
    TokenList *tl;
    size_t pos;
    char *err;
    size_t err_cap;
    AcornStatus status;
} Parser;

/* 取当前 token（不移动位置） */
static Token *p_peek(Parser *p) {
    if (p->pos >= p->tl->count) return &p->tl->items[p->tl->count - 1];
    return &p->tl->items[p->pos];
}

/* 消费当前 token（EOF 不移动） */
static void p_advance(Parser *p) {
    if (p->pos < p->tl->count && p->tl->items[p->pos].type != TOK_EOF) {
        p->pos++;
    }
}

/* 记录语法错误并返回 false */
static bool p_err(Parser *p, const char *msg) {
    p->status = ACORN_STATUS_SYNTAX_ERR;
    set_err(p->err, p->err_cap, "%s（位置 %zu）", msg, p_peek(p)->pos);
    return false;
}

/* 记录长度类错误并返回 false */
static bool p_err_too_long(Parser *p, const char *msg) {
    p->status = ACORN_STATUS_TOO_LONG;
    set_err(p->err, p->err_cap, "%s（位置 %zu）", msg, p_peek(p)->pos);
    return false;
}

/* 判断当前 token 是否为指定关键字（大小写无关） */
static bool tok_is_kw(const Token *t, const char *kw) {
    return t->type == TOK_IDENT && t->text != NULL &&
           acorn_strcasecmp(t->text, kw) == 0;
}

/* 期望当前 token 是指定关键字 */
static bool expect_kw(Parser *p, const char *kw) {
    if (tok_is_kw(p_peek(p), kw)) {
        p_advance(p);
        return true;
    }
    char msg[80];
    snprintf(msg, sizeof(msg), "此处需要关键字 %s", kw);
    return p_err(p, msg);
}

/* 期望当前 token 是某种标点/运算符 */
static bool expect_type(Parser *p, TokenType tt, const char *what) {
    if (p_peek(p)->type == tt) {
        p_advance(p);
        return true;
    }
    char msg[64];
    snprintf(msg, sizeof(msg), "此处需要符号 %s", what);
    return p_err(p, msg);
}

/* 期望当前位置是一个标识符，并拷贝到容量为 cap 的缓冲区中 */
static bool expect_name(Parser *p, char *dst, size_t cap, const char *what) {
    Token *t = p_peek(p);
    if (t->type != TOK_IDENT) {
        char msg[80];
        snprintf(msg, sizeof(msg), "此处需要%s", what);
        return p_err(p, msg);
    }
    if (t->len == 0 || t->len >= cap) {
        char msg[80];
        snprintf(msg, sizeof(msg), "%s过长（最多 %zu 个字符）", what, cap - 1);
        return p_err_too_long(p, msg);
    }
    memcpy(dst, t->text, t->len);
    dst[t->len] = '\0';
    p_advance(p);
    return true;
}

/* 期望语句结束，即后续只剩 EOF */
static bool expect_eof(Parser *p) {
    if (p_peek(p)->type != TOK_EOF) {
        return p_err(p, "语句末尾存在多余内容");
    }
    return true;
}

/* 解析一个 INT 或字符串字面量，字符串所有权转交给 out */
static bool parse_literal(Parser *p, AcornValue *out) {
    Token *t = p_peek(p);
    memset(out, 0, sizeof(*out));

    if (t->type == TOK_INT) {
        out->type = ACORN_TYPE_INT;
        out->int_val = t->int_val;
        p_advance(p);
        return true;
    }
    if (t->type == TOK_STRING) {
        if (t->len > 65535u) {
            return p_err_too_long(p, "字符串字面量过长");
        }
        char *copy = (char *)malloc(t->len + 1);
        if (copy == NULL) {
            p->status = ACORN_STATUS_IO_ERR;
            set_err(p->err, p->err_cap, "内存不足");
            return false;
        }
        memcpy(copy, t->text, t->len + 1);
        out->type = ACORN_TYPE_VARCHAR;
        out->str_val = copy;
        out->str_len = (uint16_t)t->len;
        p_advance(p);
        return true;
    }
    return p_err(p, "此处需要一个常量值（整数或字符串）");
}

/* 解析比较运算符 */
static bool parse_op(Parser *p, CompareOp *out) {
    Token *t = p_peek(p);
    switch (t->type) {
    case TOK_EQ: *out = CMP_EQ; break;
    case TOK_NE: *out = CMP_NE; break;
    case TOK_LT: *out = CMP_LT; break;
    case TOK_LE: *out = CMP_LE; break;
    case TOK_GT: *out = CMP_GT; break;
    case TOK_GE: *out = CMP_GE; break;
    default:
        return p_err(p, "此处需要比较运算符（=, !=, <, <=, >, >=）");
    }
    p_advance(p);
    return true;
}

/* 解析 CREATE 语句：CREATE DATABASE 或 CREATE TABLE */
static bool parse_create(Parser *p, Statement *st) {
    p_advance(p); /* 跳过 CREATE */

    if (tok_is_kw(p_peek(p), "DATABASE")) {
        p_advance(p);
        st->type = STMT_CREATE_DATABASE;
        if (!expect_name(p, st->db_name, sizeof(st->db_name), "数据库名")) return false;
        return expect_eof(p);
    }

    if (tok_is_kw(p_peek(p), "TABLE")) {
        p_advance(p);
        st->type = STMT_CREATE_TABLE;
        if (!expect_name(p, st->table_name, sizeof(st->table_name), "表名")) return false;
        if (!expect_type(p, TOK_LPAREN, "(")) return false;

        for (;;) {
            if (st->create_col_count >= ACORN_MAX_COLS) {
                return p_err(p, "列数量超过上限");
            }
            CreateColDef *def = &st->create_cols[st->create_col_count];
            if (!expect_name(p, def->name, sizeof(def->name), "列名")) return false;

            /* 解析列类型：INT / INTEGER / VARCHAR / CHAR */
            Token *ty = p_peek(p);
            if (ty->type != TOK_IDENT) return p_err(p, "此处需要列类型");
            if (tok_is_kw(ty, "INT") || tok_is_kw(ty, "INTEGER")) {
                def->type = ACORN_TYPE_INT;
            } else if (tok_is_kw(ty, "VARCHAR") || tok_is_kw(ty, "CHAR")) {
                def->type = ACORN_TYPE_VARCHAR;
            } else {
                return p_err(p, "不支持的列类型（仅支持 INT / VARCHAR / CHAR）");
            }
            p_advance(p);

            /* 可选的长度声明，如 CHAR(32)、VARCHAR(64)：解析并校验正整数后忽略 */
            if (p_peek(p)->type == TOK_LPAREN) {
                p_advance(p);
                Token *len_tok = p_peek(p);
                if (len_tok->type != TOK_INT || len_tok->int_val <= 0) {
                    return p_err(p, "类型长度需要是正整数");
                }
                p_advance(p);
                if (!expect_type(p, TOK_RPAREN, ")")) return false;
            }

            st->create_col_count++;
            if (p_peek(p)->type == TOK_COMMA) {
                p_advance(p);
                continue;
            }
            break;
        }
        if (!expect_type(p, TOK_RPAREN, ")")) return false;
        return expect_eof(p);
    }

    return p_err(p, "CREATE 之后应为 DATABASE 或 TABLE");
}

/* 解析 DROP 语句：DROP DATABASE 或 DROP TABLE */
static bool parse_drop(Parser *p, Statement *st) {
    p_advance(p); /* 跳过 DROP */

    if (tok_is_kw(p_peek(p), "DATABASE")) {
        p_advance(p);
        st->type = STMT_DROP_DATABASE;
        if (!expect_name(p, st->db_name, sizeof(st->db_name), "数据库名")) return false;
        return expect_eof(p);
    }
    if (tok_is_kw(p_peek(p), "TABLE")) {
        p_advance(p);
        st->type = STMT_DROP_TABLE;
        if (!expect_name(p, st->table_name, sizeof(st->table_name), "表名")) return false;
        return expect_eof(p);
    }
    return p_err(p, "DROP 之后应为 DATABASE 或 TABLE");
}

/* 解析 INSERT 语句：支持 VALUES 与 SET 两种写法 */
static bool parse_insert(Parser *p, Statement *st) {
    p_advance(p); /* 跳过 INSERT */
    if (!expect_kw(p, "INTO")) return false;
    if (!expect_name(p, st->table_name, sizeof(st->table_name), "表名")) return false;

    if (tok_is_kw(p_peek(p), "VALUES")) {
        p_advance(p);
        st->type = STMT_INSERT_VALUES;
        if (!expect_type(p, TOK_LPAREN, "(")) return false;

        for (;;) {
            if (st->insert_value_count >= ACORN_MAX_COLS) {
                return p_err(p, "值的数量超过上限");
            }
            AcornValue *v = &st->insert_values[st->insert_value_count];
            if (!parse_literal(p, v)) return false;
            st->insert_value_count++;

            if (p_peek(p)->type == TOK_COMMA) {
                p_advance(p);
                continue;
            }
            break;
        }
        if (!expect_type(p, TOK_RPAREN, ")")) return false;
        return expect_eof(p);
    }

    if (tok_is_kw(p_peek(p), "SET")) {
        p_advance(p);
        st->type = STMT_INSERT_SET;

        for (;;) {
            if (st->assign_count >= ACORN_MAX_COLS) {
                return p_err(p, "赋值项数量超过上限");
            }
            SetAssign *as = &st->assigns[st->assign_count];
            if (!expect_name(p, as->col_name, sizeof(as->col_name), "列名")) return false;
            if (!expect_type(p, TOK_EQ, "=")) return false;
            if (!parse_literal(p, &as->value)) return false;
            st->assign_count++;

            if (p_peek(p)->type == TOK_COMMA) {
                p_advance(p);
                continue;
            }
            break;
        }
        return expect_eof(p);
    }

    return p_err(p, "INSERT 之后应为 VALUES 或 SET");
}

/* 解析 SELECT ... FROM ... [WHERE ...] [ORDER BY ...] */
static bool parse_select(Parser *p, Statement *st) {
    p_advance(p); /* 跳过 SELECT */
    st->type = STMT_SELECT;

    /* 选择列列表：星号代表全部列，否则是逗号分隔的列名 */
    if (p_peek(p)->type == TOK_STAR) {
        st->select_all = true;
        p_advance(p);
    } else {
        for (;;) {
            if (st->select_col_count >= ACORN_MAX_COLS) {
                return p_err(p, "查询列数量超过上限");
            }
            char *dst = st->select_cols[st->select_col_count];
            if (!expect_name(p, dst, ACORN_MAX_COL_NAME, "列名")) return false;
            st->select_col_count++;

            if (p_peek(p)->type == TOK_COMMA) {
                p_advance(p);
                continue;
            }
            break;
        }
    }

    if (!expect_kw(p, "FROM")) return false;
    if (!expect_name(p, st->table_name, sizeof(st->table_name), "表名")) return false;

    /* 可选 WHERE 子句：列名 运算符 常量 */
    if (tok_is_kw(p_peek(p), "WHERE")) {
        p_advance(p);
        st->has_where = true;
        if (!expect_name(p, st->where.col_name, sizeof(st->where.col_name), "列名")) {
            return false;
        }
        if (!parse_op(p, &st->where.op)) return false;
        if (!parse_literal(p, &st->where.value)) return false;
    }

    /* 可选 ORDER BY 子句：列名 [ASC|DESC] */
    if (tok_is_kw(p_peek(p), "ORDER")) {
        p_advance(p);
        if (!expect_kw(p, "BY")) return false;
        st->has_order = true;
        if (!expect_name(p, st->order_col, sizeof(st->order_col), "排序列名")) {
            return false;
        }
        if (tok_is_kw(p_peek(p), "ASC")) {
            p_advance(p);
            st->order_desc = false;
        } else if (tok_is_kw(p_peek(p), "DESC")) {
            p_advance(p);
            st->order_desc = true;
        }
    }

    return expect_eof(p);
}

/* 根据首个关键字分发到具体语句解析函数 */
static bool parse_statement(Parser *p, Statement *st) {
    Token *t = p_peek(p);
    if (t->type != TOK_IDENT) {
        return p_err(p, "语句应以 SQL 关键字开头");
    }

    if (tok_is_kw(t, "CREATE")) return parse_create(p, st);
    if (tok_is_kw(t, "DROP"))   return parse_drop(p, st);
    if (tok_is_kw(t, "INSERT")) return parse_insert(p, st);
    if (tok_is_kw(t, "SELECT")) return parse_select(p, st);

    if (tok_is_kw(t, "USE")) {
        p_advance(p);
        st->type = STMT_USE_DATABASE;
        if (!expect_name(p, st->db_name, sizeof(st->db_name), "数据库名")) return false;
        return expect_eof(p);
    }
    if (tok_is_kw(t, "INFO")) {
        p_advance(p);
        if (!expect_kw(p, "TABLE")) return false;
        st->type = STMT_INFO_TABLE;
        if (!expect_name(p, st->table_name, sizeof(st->table_name), "表名")) return false;
        return expect_eof(p);
    }

    return p_err(p, "不支持的命令");
}

/* 语句结构初始化：清零，保证 statement_free 可以安全处理未使用字段 */
void statement_init(Statement *stmt) {
    if (stmt != NULL) memset(stmt, 0, sizeof(*stmt));
}

/* 释放语句中所有动态申请的字符串值 */
void statement_free(Statement *stmt) {
    if (stmt == NULL) return;

    for (uint16_t i = 0; i < stmt->insert_value_count; ++i) {
        free(stmt->insert_values[i].str_val);
        stmt->insert_values[i].str_val = NULL;
    }
    for (uint16_t i = 0; i < stmt->assign_count; ++i) {
        free(stmt->assigns[i].value.str_val);
        stmt->assigns[i].value.str_val = NULL;
    }
    if (stmt->has_where) {
        free(stmt->where.value.str_val);
        stmt->where.value.str_val = NULL;
    }
    stmt->insert_value_count = 0;
    stmt->assign_count = 0;
    stmt->has_where = false;
}

/*
 * 对外解析入口：
 * 1. 词法分析生成 token 流；
 * 2. 语法分析生成 Statement；
 * 3. 无论成功失败都释放 token 流；失败时同时清理 Statement。
 */
AcornStatus parse_sql(const char *sql, Statement *out,
                      char *errbuf, size_t errbuf_size) {
    if (sql == NULL || out == NULL) return ACORN_STATUS_INVALID_ARG;
    if (errbuf != NULL && errbuf_size > 0) errbuf[0] = '\0';
    statement_init(out);

    TokenList tl;
    memset(&tl, 0, sizeof(tl));
    AcornStatus st = lex_sql(sql, &tl, errbuf, errbuf_size);
    if (st != ACORN_STATUS_OK) {
        tokenlist_free(&tl);
        return st;
    }

    Parser p;
    p.tl = &tl;
    p.pos = 0;
    p.err = errbuf;
    p.err_cap = errbuf_size;
    p.status = ACORN_STATUS_OK;

    bool ok = parse_statement(&p, out);
    tokenlist_free(&tl);

    if (!ok) {
        statement_free(out);
        return (p.status != ACORN_STATUS_OK) ? p.status : ACORN_STATUS_SYNTAX_ERR;
    }
    return ACORN_STATUS_OK;
}
