/*
 * exec.h
 * author: xy770
 * date:   2026-12-28
 *
 * SQL 语句执行器接口：把解析后的 Statement 作用到当前数据库会话上，
 * 并在标准输出打印执行结果。
 */

#ifndef EXEC_H
#define EXEC_H

#include "db.h"
#include "parser.h"
#include "status.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 执行一条已解析的语句，返回执行状态 */
AcornStatus exec_statement(DbSession *sess, const Statement *stmt);

#ifdef __cplusplus
}
#endif

#endif
