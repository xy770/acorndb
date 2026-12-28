/*
 * db.c
 * author: xy770
 * date:   2026-12-28
 *
 * 数据库文件（<name>.acorn）的创建、删除、切换与关闭。
 * 数据库名由词法分析器限制为标识符，因此不会包含路径分隔符，
 * 这里仍然通过 snprintf 检查路径长度，避免缓冲区溢出。
 */

#include "db.h"

#include <stdio.h>
#include <string.h>

#include "util.h"

/*
 * ============================ 模块设计说明 ============================
 *
 * 一、数据库与文件的一一对应
 *
 * AcornDB 不做复杂的目录管理，每个数据库就是当前工作目录下的一个
 * 独立文件："<db_name>.acorn"。数据库名在词法分析阶段被限制为标识符
 * （字母/下划线开头，只含字母数字下划线），因此不会包含 '/'、'.' 等
 * 路径字符。db_build_path 仍然检查 snprintf 的返回值，防止超长路径截断。
 *
 * 二、会话状态
 *
 * DbSession 最多同时打开一个数据库：
 *   has_db = false 时，执行表操作、插入、查询会返回 NO_DB；
 *   has_db = true  时，pager 保存该数据库所有页的内存缓存。
 * CREATE DATABASE 只创建文件，不自动切换到新库（与 README 示例一致，
 * 需要再执行 USE school）。
 *
 * 三、切换与删除的安全性
 *
 * db_use 先打开目标文件到局部 Pager，成功后才关闭旧库并替换会话，
 * 因此目标文件损坏或不存在时不会破坏当前已打开的数据库。
 * db_drop 如果要删除的是当前正在使用的数据库，会先 flush 并关闭它，
 * 再 remove 文件，避免已删除文件仍被进程句柄占用或继续写入。
 *
 * 四、异常情况
 *
 * - 创建时若目标文件已存在返回 EXISTS，不覆盖原文件。
 * - 打开不存在的数据库返回 NOT_FOUND；文件格式错误返回 CORRUPT。
 * - 创建过程中 pager_new 失败会尝试 remove 可能残留的空文件。
 * - 删除不存在的数据库返回 NOT_FOUND。
 */

/* 把数据库名拼成当前目录下的 "<name>.acorn" 路径 */
bool db_build_path(const char *name, char *out, size_t out_size) {
    if (name == NULL || out == NULL || out_size == 0) return false;
    int n = snprintf(out, out_size, "%s%s", name, ACORN_DB_FILE_EXT);
    return n > 0 && (size_t)n < out_size;
}

/* 判断文件是否存在：用只读方式尝试打开，成功即存在 */
static bool file_exists(const char *path) {
    FILE *fp = fopen(path, "rb");
    if (fp == NULL) return false;
    fclose(fp);
    return true;
}

/* 初始化会话：Pager 清零，标记为尚未选择数据库 */
void db_session_init(DbSession *sess) {
    if (sess == NULL) return;
    memset(sess, 0, sizeof(*sess));
    sess->has_db = false;
}

/* 关闭当前数据库：关闭 Pager 并清空会话状态 */
void db_session_close(DbSession *sess) {
    if (sess == NULL) return;
    if (sess->has_db) {
        pager_close(&sess->pager);
        sess->has_db = false;
    }
    sess->db_name[0] = '\0';
}

/*
 * 创建数据库：
 * 先检查同名文件是否已存在，然后调用 pager_new 生成包含元数据页和
 * 第一个表结构页的新数据库文件。
 */
AcornStatus db_create(DbSession *sess, const char *name) {
    (void)sess; /* 创建数据库不会自动切换当前会话 */
    if (name == NULL || name[0] == '\0') return ACORN_STATUS_INVALID_ARG;

    char path[ACORN_MAX_TABLE_NAME + 16];
    if (!db_build_path(name, path, sizeof(path))) return ACORN_STATUS_TOO_LONG;
    if (file_exists(path)) return ACORN_STATUS_EXISTS;

    Pager pager;
    AcornStatus st = pager_new(&pager, path);
    if (st != ACORN_STATUS_OK) {
        remove(path); /* 创建失败时清理可能残留的半个文件 */
        return st;
    }
    st = pager_close(&pager);
    return st;
}

/*
 * 切换到指定数据库：
 * 先确认目标文件存在并成功打开，再关闭旧数据库、替换会话中的 Pager，
 * 这样即使目标库打开失败也不会破坏当前会话。
 */
AcornStatus db_use(DbSession *sess, const char *name) {
    if (sess == NULL || name == NULL || name[0] == '\0') {
        return ACORN_STATUS_INVALID_ARG;
    }

    /* 已经在该数据库中，无需重复打开 */
    if (sess->has_db && strcmp(sess->db_name, name) == 0) {
        return ACORN_STATUS_OK;
    }

    char path[ACORN_MAX_TABLE_NAME + 16];
    if (!db_build_path(name, path, sizeof(path))) return ACORN_STATUS_TOO_LONG;
    if (!file_exists(path)) return ACORN_STATUS_NOT_FOUND;

    Pager new_pager;
    AcornStatus st = pager_open(&new_pager, path);
    if (st != ACORN_STATUS_OK) return st;

    if (sess->has_db) {
        pager_close(&sess->pager);
    }
    sess->pager = new_pager;
    sess->has_db = true;
    acorn_strlcpy(sess->db_name, sizeof(sess->db_name), name);
    return ACORN_STATUS_OK;
}

/*
 * 删除数据库：
 * 如果当前正打开该数据库，先 flush 并关闭会话，再删除磁盘文件。
 */
AcornStatus db_drop(DbSession *sess, const char *name) {
    if (sess == NULL || name == NULL || name[0] == '\0') {
        return ACORN_STATUS_INVALID_ARG;
    }

    char path[ACORN_MAX_TABLE_NAME + 16];
    if (!db_build_path(name, path, sizeof(path))) return ACORN_STATUS_TOO_LONG;

    if (sess->has_db && strcmp(sess->db_name, name) == 0) {
        db_session_close(sess);
    }
    if (!file_exists(path)) return ACORN_STATUS_NOT_FOUND;
    if (remove(path) != 0) return ACORN_STATUS_IO_ERR;
    return ACORN_STATUS_OK;
}
