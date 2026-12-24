/*
 * row.h
 * author: mikasazx
 * date:   2026-12-24
 *
 * 行记录的编码、解码与值比较。
 * 记录格式见 docs/文件结构规范.md 第 6 节：
 * 按表结构列顺序拼接，INT 占 4 字节，VARCHAR 为 [u16 长度][字节内容]。
 */

#ifndef ROW_H
#define ROW_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "schema.h"
#include "status.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * 一个字段的值：
 *  - 解析 SQL 常量时，字符串由 str_val 动态申请并拥有所有权；
 *  - 从数据行解码时，str_val 指向记录内部字节（只读，不拥有所有权），
 *    因此不能直接 free，长度由 str_len 给出。
 */
typedef struct {
    uint8_t type;       /* ACORN_TYPE_INT 或 ACORN_TYPE_VARCHAR */
    int32_t int_val;    /* INT 值 */
    char *str_val;      /* VARCHAR 值起始位置 */
    uint16_t str_len;   /* VARCHAR 值的字节长度 */
} AcornValue;

/* 计算单个字段在记录中占用的字节数 */
size_t row_field_size(const AcornValue *val);

/*
 * 按表结构把一行值编码为字节序列。
 * 会检查每个值的类型是否与列类型一致，并检查缓冲区是否足够。
 */
AcornStatus row_encode(const TableSchema *ts, const AcornValue *vals,
                       uint8_t *buf, size_t buf_size, size_t *out_len);

/* 校验一条记录的长度和字段边界是否与表结构一致 */
AcornStatus row_validate(const uint8_t *rec, size_t rec_len, const TableSchema *ts);

/*
 * 从记录中取出第 col_index 列的值。
 * 返回的 VARCHAR 值指向 rec 内部，生命周期跟随 rec 缓冲区。
 */
AcornStatus row_get_value(const uint8_t *rec, size_t rec_len, const TableSchema *ts,
                          uint16_t col_index, AcornValue *out);

/* 比较两个同类型值：a < b 返回 -1，相等返回 0，a > b 返回 1 */
int row_compare_values(const AcornValue *a, const AcornValue *b);

#ifdef __cplusplus
}
#endif

#endif
