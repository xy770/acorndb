/*
 * parser.h
 * author: mao
 * date:   2026-12-26
 *
 * SQL 词法分析与语法分析接口。
 * 支持 README 中列出的四类命令：
 * 数据库操作、表操作、数据写入、数据查询。
 */

#ifndef PARSER_H
#define PARSER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "row.h"
#include "schema.h"
#include "status.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 语句类型 */
typedef enum {
    STMT_CREATE_DATABASE, /* CREATE DATABASE <name> */
    STMT_DROP_DATABASE,   /* DROP DATABASE <name> */
    STMT_USE_DATABASE,    /* USE <name> */
    STMT_CREATE_TABLE,    /* CREATE TABLE <name> (...) */
    STMT_DROP_TABLE,      /* DROP TABLE <name> */
    STMT_INFO_TABLE,      /* INFO TABLE <name> */
    STMT_INSERT_VALUES,   /* INSERT INTO <table> VALUES (...) */
    STMT_INSERT_SET,      /* INSERT INTO <table> SET col=val, ... */
    STMT_SELECT           /* SELECT ... FROM ... [WHERE ...] [ORDER BY ...] */
} StmtType;

/* WHERE 条件支持的比较运算符 */
typedef enum {
    CMP_EQ, /* =  */
    CMP_NE, /* != 或 <> */
    CMP_LT, /* <  */
    CMP_LE, /* <= */
    CMP_GT, /* >  */
    CMP_GE  /* >= */
} CompareOp;

/* CREATE TABLE 中的一列定义 */
typedef struct {
    char name[ACORN_MAX_COL_NAME];
    uint8_t type;
} CreateColDef;

/* INSERT ... SET 中的一项赋值 */
typedef struct {
    char col_name[ACORN_MAX_COL_NAME];
    AcornValue value; /* 字符串值由 statement_free 负责释放 */
} SetAssign;

/* WHERE 条件 */
typedef struct {
    char col_name[ACORN_MAX_COL_NAME];
    CompareOp op;
    AcornValue value; /* 字符串值由 statement_free 负责释放 */
} WhereCond;

/*
 * 解析后的语句结构。
 * 为简化内存管理，所有子句字段都平铺在同一个结构体中，
 * 使用前调用 statement_init 清零，使用后调用 statement_free 释放字符串。
 */
typedef struct {
    StmtType type;

    char db_name[ACORN_MAX_TABLE_NAME];
    char table_name[ACORN_MAX_TABLE_NAME];

    /* CREATE TABLE */
    uint16_t create_col_count;
    CreateColDef create_cols[ACORN_MAX_COLS];

    /* INSERT ... VALUES */
    uint16_t insert_value_count;
    AcornValue insert_values[ACORN_MAX_COLS];

    /* INSERT ... SET */
    uint16_t assign_count;
    SetAssign assigns[ACORN_MAX_COLS];

    /* SELECT 列列表 */
    bool select_all;
    uint16_t select_col_count;
    char select_cols[ACORN_MAX_COLS][ACORN_MAX_COL_NAME];

    /* SELECT ... WHERE */
    bool has_where;
    WhereCond where;

    /* SELECT ... ORDER BY */
    bool has_order;
    char order_col[ACORN_MAX_COL_NAME];
    bool order_desc;
} Statement;

/* 清零初始化语句结构 */
void statement_init(Statement *stmt);

/* 释放语句结构中由解析器动态申请的字符串 */
void statement_free(Statement *stmt);

/*
 * 解析一条 SQL 语句（输入不应包含末尾分号）。
 * 成功返回 ACORN_STATUS_OK；失败返回具体状态码，并把中文错误信息
 * 写入 errbuf 中（errbuf 可以为 NULL）。
 */
AcornStatus parse_sql(const char *sql, Statement *out,
                      char *errbuf, size_t errbuf_size);

#ifdef __cplusplus
}
#endif

#endif
