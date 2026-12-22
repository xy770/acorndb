/*
 * schema.h
 * author: xy770
 * date:   2026-12-22
 *
 * 表结构（Schema）的内存表示与磁盘序列化。
 * 表结构记录保存在 Page 1 及其扩展页（page_type = 1）的槽位中，
 * 通过 next_page_id 串成链表；记录格式见 docs/文件结构规范.md 第 5 节。
 */

#ifndef SCHEMA_H
#define SCHEMA_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "pager.h"
#include "status.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---------- 名称与数量上限 ---------- */
#define ACORN_MAX_TABLE_NAME 64 /* 表名/库名缓冲大小：最多 63 个字符 + '\0' */
#define ACORN_MAX_COL_NAME   32 /* 二进制列名字段固定 32 字节：最多 31 个字符 */
#define ACORN_MAX_COLS       64 /* 单表最多支持的列数 */

/* 二进制格式中单个 ColumnDef 固定占 34 字节：len(1) + name(32) + type(1) */
#define ACORN_COL_DEF_SIZE   34u

/* 列的数据类型编码，与文件格式保持一致 */
#define ACORN_TYPE_INT       0u /* INT 类型：固定 4 字节小端序整数 */
#define ACORN_TYPE_VARCHAR   1u /* VARCHAR/CHAR 类型：2 字节长度 + 内容 */

/* 内存中的列定义 */
typedef struct {
    char name[ACORN_MAX_COL_NAME]; /* 以 '\0' 结尾的列名 */
    uint8_t type;                  /* ACORN_TYPE_INT 或 ACORN_TYPE_VARCHAR */
} ColumnDef;

/* 内存中的表结构 */
typedef struct {
    char name[ACORN_MAX_TABLE_NAME]; /* 表名 */
    uint32_t first_data_page_id;     /* 第一张数据页的页号，0 表示还没有数据页 */
    uint16_t col_count;              /* 列数量 */
    ColumnDef columns[ACORN_MAX_COLS];
} TableSchema;

/* 返回类型对应的展示名称：INT / VARCHAR */
const char *acorn_type_name(uint8_t type);

/* 把 TableSchema 清零初始化 */
void schema_init(TableSchema *ts);

/*
 * 把表结构编码为字节序列。
 * 返回 ACORN_STATUS_TOO_LONG 表示名称超长或列数非法，
 * 返回 ACORN_STATUS_NO_SPACE 表示输出缓冲区不足。
 */
AcornStatus schema_encode(const TableSchema *ts, uint8_t *buf, size_t buf_size,
                          size_t *out_len);

/* 从字节序列解码表结构，并做长度、列数、类型等合法性校验 */
AcornStatus schema_decode(const uint8_t *buf, size_t len, TableSchema *ts);

/* 在表结构页链表中查找表，找到时填充 out 并把 found 置为 true */
AcornStatus schema_find_table(Pager *pager, const char *name,
                              TableSchema *out, bool *found);

/* 新建表：先检查重名，再在表结构页链表尾部寻找空间插入记录 */
AcornStatus schema_create_table(Pager *pager, const TableSchema *ts);

/* 删除表：把对应的表结构槽位标记为死槽 */
AcornStatus schema_drop_table(Pager *pager, const char *name);

/* 更新某张表的 first_data_page_id 字段（插入第一行数据时调用） */
AcornStatus schema_set_first_data_page(Pager *pager, const char *name,
                                       uint32_t page_id);

#ifdef __cplusplus
}
#endif

#endif
