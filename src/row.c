/*
 * row.c
 * author: mikasazx
 * date:   2026-12-24
 *
 * 行记录编解码实现。
 * 编码时严格按 Schema 的列顺序拼接，不写入列名；
 * 解码时按列顺序逐步推进偏移量，任何越界都视为记录损坏。
 */

#include "row.h"

#include <string.h>

#include "util.h"

/*
 * ============================ 模块设计说明 ============================
 *
 * 一、行记录格式
 *
 * 一条记录只包含各列的值，不包含列名，严格按 TableSchema 中列的
 * 定义顺序依次拼接：
 *
 *   INT     : 4 字节小端序有符号整数
 *   VARCHAR : 2 字节小端序无符号长度 + 对应长度的原始字节
 *
 * 例如表 user(id INT, name VARCHAR) 的一行 (1, 'alice')：
 *
 *   01 00 00 00   05 00   61 6C 69 63 65
 *   \_________/   \___/   \_____________/
 *    id = 1      len = 5      "alice"
 *   总长度 = 4 + 2 + 5 = 11 字节。
 *
 * 二、编码与校验
 *
 * row_encode 在编码前逐个检查值类型是否与列类型一致，防止把字符串
 * 写入 INT 列或把整数写入 VARCHAR 列。写入前用 buf_size - pos 判断
 * 剩余空间，避免缓冲区溢出。调用方 exec.c 使用 4096 字节的临时数组，
 * 之后还会检查记录能否放进一页（4096 - 16 字节页头 - 4 字节槽位）。
 *
 * row_validate 按同样的规则走一遍记录长度，要求最终偏移恰好等于
 * rec_len；如果字段长度超出记录或尾部有多余字节，都判定为 CORRUPT。
 * 全表扫描时先校验再取值，可以尽早发现损坏的页数据。
 *
 * 三、值与字符串的生命周期
 *
 * AcornValue 有两种使用方式：
 *   1. 作为 SQL 常量：str_val 指向解析器 malloc 的内存，由 Statement 管理；
 *   2. 作为行字段：str_val 指向记录缓冲区内部，不拥有内存，只读使用，
 *      长度以 str_len 为准（记录中的字符串不保证以 '\0' 结尾）。
 * 因此展示字符串时必须使用长度精度（如 printf 的 %.*s），不能直接 %s。
 *
 * 四、比较语义
 *
 * INT 按有符号数值比较；VARCHAR 先比较公共长度部分的字节序，
 * 公共部分相同时较长的字符串更大（与 memcmp 字典序一致）。
 * WHERE 条件与 ORDER BY 排序都复用 row_compare_values，保证两者语义统一。
 * 调用方需保证被比较的两个值类型相同，执行器在调用前已做类型检查。
 */

/* 计算单个值占用的字节数：INT 固定 4 字节，VARCHAR 为 2 + 字符串长度 */
size_t row_field_size(const AcornValue *val) {
    if (val == NULL) return 0;
    if (val->type == ACORN_TYPE_INT) return 4;
    if (val->type == ACORN_TYPE_VARCHAR) return (size_t)2 + (size_t)val->str_len;
    return 0;
}

/*
 * 把一行值编码成记录：
 * 对每一列检查值的类型是否匹配，然后依次写入小端序 INT 或
 * [u16 len][bytes] 形式的 VARCHAR；任意一步缓冲区不足都返回 NO_SPACE。
 */
AcornStatus row_encode(const TableSchema *ts, const AcornValue *vals,
                       uint8_t *buf, size_t buf_size, size_t *out_len) {
    if (ts == NULL || vals == NULL || buf == NULL) return ACORN_STATUS_INVALID_ARG;

    size_t pos = 0;
    for (uint16_t i = 0; i < ts->col_count; ++i) {
        const ColumnDef *col = &ts->columns[i];
        const AcornValue *v = &vals[i];

        /* 类型必须与列定义一致，避免把字符串塞进 INT 列 */
        if (v->type != col->type) return ACORN_STATUS_TYPE_ERR;

        if (col->type == ACORN_TYPE_INT) {
            if (buf_size - pos < 4) return ACORN_STATUS_NO_SPACE;
            acorn_write_i32(buf + pos, v->int_val);
            pos += 4;
        } else {
            /* VARCHAR：str_len 为 uint16_t，直接计算所需空间并检查缓冲区 */
            size_t need = (size_t)2 + (size_t)v->str_len;
            if (buf_size - pos < need) return ACORN_STATUS_NO_SPACE;
            acorn_write_u16(buf + pos, v->str_len);
            pos += 2;
            if (v->str_len > 0) {
                if (v->str_val == NULL) return ACORN_STATUS_INVALID_ARG;
                memcpy(buf + pos, v->str_val, v->str_len);
            }
            pos += v->str_len;
        }
    }
    if (out_len != NULL) *out_len = pos;
    return ACORN_STATUS_OK;
}

/*
 * 校验记录：
 * 按列顺序计算每个字段应占的长度，检查是否越界，
 * 最终偏移量必须恰好等于 rec_len（不允许尾部多余字节）。
 */
AcornStatus row_validate(const uint8_t *rec, size_t rec_len, const TableSchema *ts) {
    if (rec == NULL || ts == NULL) return ACORN_STATUS_INVALID_ARG;

    size_t pos = 0;
    for (uint16_t i = 0; i < ts->col_count; ++i) {
        const ColumnDef *col = &ts->columns[i];
        if (col->type == ACORN_TYPE_INT) {
            if (rec_len - pos < 4) return ACORN_STATUS_CORRUPT;
            pos += 4;
        } else if (col->type == ACORN_TYPE_VARCHAR) {
            if (rec_len - pos < 2) return ACORN_STATUS_CORRUPT;
            uint16_t slen = acorn_read_u16(rec + pos);
            pos += 2;
            if (rec_len - pos < slen) return ACORN_STATUS_CORRUPT;
            pos += slen;
        } else {
            return ACORN_STATUS_CORRUPT;
        }
    }
    if (pos != rec_len) return ACORN_STATUS_CORRUPT;
    return ACORN_STATUS_OK;
}

/*
 * 从记录中取出指定列的值：
 * 从第 0 列开始顺序解析，直到到达目标列后停止，
 * 这样无需把整行所有值都保存下来。
 */
AcornStatus row_get_value(const uint8_t *rec, size_t rec_len, const TableSchema *ts,
                          uint16_t col_index, AcornValue *out) {
    if (rec == NULL || ts == NULL || out == NULL) return ACORN_STATUS_INVALID_ARG;
    if (col_index >= ts->col_count) return ACORN_STATUS_COLUMN_NOT_FOUND;

    memset(out, 0, sizeof(*out));
    size_t pos = 0;
    for (uint16_t i = 0; i <= col_index; ++i) {
        const ColumnDef *col = &ts->columns[i];
        if (col->type == ACORN_TYPE_INT) {
            if (rec_len - pos < 4) return ACORN_STATUS_CORRUPT;
            if (i == col_index) {
                out->type = ACORN_TYPE_INT;
                out->int_val = acorn_read_i32(rec + pos);
                out->str_val = NULL;
                out->str_len = 0;
            }
            pos += 4;
        } else if (col->type == ACORN_TYPE_VARCHAR) {
            if (rec_len - pos < 2) return ACORN_STATUS_CORRUPT;
            uint16_t slen = acorn_read_u16(rec + pos);
            pos += 2;
            if (rec_len - pos < slen) return ACORN_STATUS_CORRUPT;
            if (i == col_index) {
                out->type = ACORN_TYPE_VARCHAR;
                out->int_val = 0;
                /* 记录中的字符串不一定以 '\0' 结尾，展示时必须使用 str_len */
                out->str_val = (char *)(rec + pos);
                out->str_len = slen;
            }
            pos += slen;
        } else {
            return ACORN_STATUS_CORRUPT;
        }
    }
    return ACORN_STATUS_OK;
}

/* 比较两个同类型的值：INT 按数值大小，VARCHAR 按字典序 */
int row_compare_values(const AcornValue *a, const AcornValue *b) {
    if (a->type != b->type) return (int)a->type - (int)b->type;

    if (a->type == ACORN_TYPE_INT) {
        if (a->int_val < b->int_val) return -1;
        if (a->int_val > b->int_val) return 1;
        return 0;
    }

    /* 字符串比较：逐字节比较公共长度部分，长度不同时较长的更大 */
    uint16_t min_len = a->str_len < b->str_len ? a->str_len : b->str_len;
    int cmp = 0;
    if (min_len > 0) {
        if (a->str_val == NULL || b->str_val == NULL) return 0;
        cmp = memcmp(a->str_val, b->str_val, min_len);
    }
    if (cmp != 0) return cmp < 0 ? -1 : 1;
    if (a->str_len < b->str_len) return -1;
    if (a->str_len > b->str_len) return 1;
    return 0;
}
