/*
 * db.h
 * author: xy770
 * date:   2026-12-28
 *
 * 数据库会话管理：
 * 一个数据库对应当前目录下的一个 <name>.acorn 文件，
 * 会话保存当前选中的数据库及其 Pager。
 */

#ifndef DB_H
#define DB_H

#include <stdbool.h>

#include "pager.h"
#include "schema.h"
#include "status.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ACORN_DB_FILE_EXT ".acorn" /* 数据库文件扩展名 */

/* 当前交互会话：最多同时打开一个数据库 */
typedef struct {
    Pager pager;
    bool has_db;
    char db_name[ACORN_MAX_TABLE_NAME];
} DbSession;

/* 初始化空会话（未选择数据库） */
void db_session_init(DbSession *sess);

/* 创建数据库文件（重名返回 EXISTS） */
AcornStatus db_create(DbSession *sess, const char *name);

/* 删除数据库文件；若删除的是当前库则先关闭会话 */
AcornStatus db_drop(DbSession *sess, const char *name);

/* 打开并切换到指定数据库（不存在返回 NOT_FOUND） */
AcornStatus db_use(DbSession *sess, const char *name);

/* 关闭当前数据库并清空会话状态 */
void db_session_close(DbSession *sess);

/* 根据数据库名拼出磁盘文件路径，返回是否成功 */
bool db_build_path(const char *name, char *out, size_t out_size);

#ifdef __cplusplus
}
#endif

#endif
