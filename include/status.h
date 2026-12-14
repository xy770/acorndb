/*
 * status.h
 * author: xy770
 * date:   2026-12-14
 *
 * AcornDB 统一状态码定义。
 * 所有模块的函数都通过 AcornStatus 返回执行结果，
 * 由调用方决定如何展示错误信息，避免在各层直接打印日志。
 */

#ifndef STATUS_H
#define STATUS_H

#ifdef __cplusplus
extern "C" {
#endif

/*
 * 所有可能出现的执行状态：
 *   - 0 表示成功，其余均为失败原因；
 *   - 各枚举值含义固定，便于上层按状态码分类处理。
 */
typedef enum {
    ACORN_STATUS_OK             = 0,  /* 操作成功 */
    ACORN_STATUS_IO_ERR         = 1,  /* 文件打开/读写失败 */
    ACORN_STATUS_INVALID_ARG    = 2,  /* 参数不合法（空指针、越界等） */
    ACORN_STATUS_CORRUPT        = 3,  /* 文件格式校验失败或内容损坏 */
    ACORN_STATUS_EXISTS         = 4,  /* 数据库/表已存在 */
    ACORN_STATUS_NOT_FOUND      = 5,  /* 数据库/表不存在 */
    ACORN_STATUS_NO_SPACE       = 6,  /* 页内或记录空间不足 */
    ACORN_STATUS_NO_DB          = 7,  /* 当前会话尚未选择数据库 */
    ACORN_STATUS_TYPE_ERR       = 8,  /* 值的类型与列定义不匹配 */
    ACORN_STATUS_SYNTAX_ERR     = 9,  /* SQL 语句语法错误 */
    ACORN_STATUS_TOO_LONG       = 10, /* 名称或字符串超过长度限制 */
    ACORN_STATUS_COLUMN_COUNT   = 11, /* 插入值的数量与列数不一致 */
    ACORN_STATUS_COLUMN_NOT_FOUND = 12, /* 指定的列不存在 */
    ACORN_STATUS_DUPLICATE_COLUMN = 13  /* 列名重复 */
} AcornStatus;

/* 把状态码转换为便于在终端展示的中文描述 */
const char *acorn_status_str(AcornStatus status);

#ifdef __cplusplus
}
#endif

#endif
