/*
 * schema.c
 * author: xy770
 * date:   2026-12-22
 *
 * 表结构序列化/反序列化以及表结构页链表的增删查改实现。
 * 所有多字节字段都严格按 docs/文件结构规范.md 的小端序布局读写。
 */

#include "schema.h"

#include <string.h>

#include "util.h"

/*
 * ============================ 模块设计说明 ============================
 *
 * 一、表结构记录的二进制布局
 *
 *   +----------------------+------------------------------------------+
 *   | 字段                 | 编码方式                                 |
 *   +----------------------+------------------------------------------+
 *   | table_name_len       | u8，表名实际长度（1..63）                |
 *   | table_name           | 原始字节，不含 '\0'                      |
 *   | first_data_page_id   | u32 小端序，0 表示尚无数据页             |
 *   | col_count            | u16 小端序，1..64                        |
 *   | columns[col_count]   | 每个 ColumnDef 固定 34 字节              |
 *   +----------------------+------------------------------------------+
 *
 *   ColumnDef（34 字节）：
 *     byte 0        col_name_len   u8，实际长度 1..31
 *     byte 1..32    col_name[32]   不足部分补 0（定长便于随机定位）
 *     byte 33       type          0 = INT，1 = VARCHAR
 *
 *   一条表结构记录的总长度 = 1 + 表名长度 + 4 + 2 + 34 * 列数。
 *   最多 64 列时约 2.2KB，可以放进 4KB 表结构页；
 *   一页放不下多条时通过 next_page_id 扩展出新的表结构页。
 *
 * 二、表结构页链表
 *
 *   meta page 的 schema_page_id 字段指向第 1 张表结构页（固定页号 1）。
 *   每张表结构页的页头 page_type = 1，next_page_id 指向下一张表结构页。
 *   表结构记录存放在页内的槽位中，删除表时把对应槽位的 offset 写成
 *   0xFFFF 标记为死槽，遍历时自动跳过。
 *
 * 三、主要操作说明
 *
 *   schema_create_table：
 *     1. schema_encode 校验并编码表结构记录；
 *     2. schema_find_table 检查同名表（大小写无关）是否已存在；
 *     3. 从第一张表结构页开始尝试页内插入，空间不足则沿着
 *        next_page_id 往后找；到链表尾部仍不足时申请新页并挂到尾部。
 *
 *   schema_find_table：
 *     遍历所有表结构页的所有有效槽位，逐条解码并比较表名，
 *     找到后把完整 TableSchema 拷贝给调用方。
 *
 *   schema_drop_table：
 *     遍历找到目标表后，用 page_mark_slot_dead 标记死槽实现逻辑删除。
 *
 *   schema_set_first_data_page：
 *     第一次向某张表插入数据时，需要把新分配的数据页页号写入表结构。
 *     由于记录长度不变，重新编码后原位覆盖槽位内容即可。
 *
 * 四、健壮性检查
 *
 * schema_decode 对每个字段都做边界检查：记录长度不足、表名/列名长度
 * 越界、列数为 0 或超过上限、列类型不是 0/1、实际长度与计算长度不符，
 * 都会返回 ACORN_STATUS_CORRUPT，避免损坏文件导致越界访问。
 * 遍历页链表时用 pages_visited 限制访问页数，防止损坏文件中的环导致死循环。
 *
 * 五、名称比较与大小写
 *
 * 表名和列名的比较统一使用 acorn_strcasecmp（ASCII 大小写无关），
 * 因此 CREATE TABLE User 之后可以用 SELECT * FROM user 查询，
 * 但同一数据库中不能同时存在 User 和 user 两张表。
 * 写入磁盘时保留用户输入的原始大小写，展示 INFO TABLE 时按原样输出。
 *
 * 六、与 Pager 的约定
 *
 * 修改任何页内容后必须把对应 Page.dirty 置为 true，否则 pager_close
 * 不会把改动写回文件。pager_alloc_page 可能 realloc 页缓存数组，
 * 之后的代码只能通过 pager_page 重新获取页指针，不能继续使用旧指针。
 * schema 层所有写操作都遵守该约定。
 */

/* 返回数据类型名称，用于 INFO TABLE 展示 */
const char *acorn_type_name(uint8_t type) {
    switch (type) {
    case ACORN_TYPE_INT:     return "INT";
    case ACORN_TYPE_VARCHAR: return "VARCHAR";
    default:                 return "UNKNOWN";
    }
}

/* 清零表结构，避免未初始化字段被写入磁盘 */
void schema_init(TableSchema *ts) {
    if (ts != NULL) memset(ts, 0, sizeof(*ts));
}

/*
 * 校验表结构字段并计算序列化后的总长度。
 * 编码格式：
 *   u8 table_name_len, char table_name[len],
 *   u32 first_data_page_id, u16 col_count,
 *   ColumnDef columns[col_count]（每个 34 字节：len(1) + name(32) + type(1)）
 */
static AcornStatus schema_validate(const TableSchema *ts, size_t *out_len) {
    if (ts == NULL) return ACORN_STATUS_INVALID_ARG;

    size_t name_len = strlen(ts->name);
    if (name_len == 0 || name_len >= ACORN_MAX_TABLE_NAME) {
        return ACORN_STATUS_TOO_LONG;
    }
    if (ts->col_count == 0 || ts->col_count > ACORN_MAX_COLS) {
        return ACORN_STATUS_INVALID_ARG;
    }

    size_t len = 1 + name_len + 4 + 2;
    for (uint16_t i = 0; i < ts->col_count; ++i) {
        const ColumnDef *col = &ts->columns[i];
        size_t col_len = strlen(col->name);
        if (col_len == 0 || col_len >= ACORN_MAX_COL_NAME) {
            return ACORN_STATUS_TOO_LONG;
        }
        if (col->type != ACORN_TYPE_INT && col->type != ACORN_TYPE_VARCHAR) {
            return ACORN_STATUS_INVALID_ARG;
        }
        len += ACORN_COL_DEF_SIZE;
    }
    if (len > ACORNDB_PAGE_SIZE) return ACORN_STATUS_NO_SPACE;
    if (out_len != NULL) *out_len = len;
    return ACORN_STATUS_OK;
}

/* 把表结构编码写入缓冲区，输出编码后的实际字节数 */
AcornStatus schema_encode(const TableSchema *ts, uint8_t *buf, size_t buf_size,
                          size_t *out_len) {
    if (buf == NULL) return ACORN_STATUS_INVALID_ARG;

    size_t total_len = 0;
    AcornStatus st = schema_validate(ts, &total_len);
    if (st != ACORN_STATUS_OK) return st;
    if (buf_size < total_len) return ACORN_STATUS_NO_SPACE;

    size_t pos = 0;
    size_t name_len = strlen(ts->name);

    /* 表名：1 字节长度 + 原始字节（不含 '\0'） */
    buf[pos++] = (uint8_t)name_len;
    memcpy(buf + pos, ts->name, name_len);
    pos += name_len;

    /* 第一张数据页页号与列数量 */
    acorn_write_u32(buf + pos, ts->first_data_page_id);
    pos += 4;
    acorn_write_u16(buf + pos, ts->col_count);
    pos += 2;

    /* 逐个编码列定义：长度 + 32 字节定长名称区（补 0） + 类型 */
    for (uint16_t i = 0; i < ts->col_count; ++i) {
        const ColumnDef *col = &ts->columns[i];
        size_t col_len = strlen(col->name);
        buf[pos++] = (uint8_t)col_len;
        memset(buf + pos, 0, 32);
        memcpy(buf + pos, col->name, col_len);
        pos += 32;
        buf[pos++] = col->type;
    }

    if (out_len != NULL) *out_len = total_len;
    return ACORN_STATUS_OK;
}

/* 从字节序列解出表结构，任何越界或非法字段都返回 CORRUPT */
AcornStatus schema_decode(const uint8_t *buf, size_t len, TableSchema *ts) {
    if (buf == NULL || ts == NULL) return ACORN_STATUS_INVALID_ARG;
    schema_init(ts);
    if (len < 7) return ACORN_STATUS_CORRUPT;

    size_t pos = 0;
    uint8_t name_len = buf[pos++];
    if (name_len == 0 || name_len >= ACORN_MAX_TABLE_NAME) return ACORN_STATUS_CORRUPT;
    if (pos + name_len + 6 > len) return ACORN_STATUS_CORRUPT;

    memcpy(ts->name, buf + pos, name_len);
    ts->name[name_len] = '\0';
    pos += name_len;

    ts->first_data_page_id = acorn_read_u32(buf + pos);
    pos += 4;
    ts->col_count = acorn_read_u16(buf + pos);
    pos += 2;
    if (ts->col_count == 0 || ts->col_count > ACORN_MAX_COLS) return ACORN_STATUS_CORRUPT;

    /* 校验总长度与列数量是否匹配 */
    size_t expected = pos + (size_t)ts->col_count * ACORN_COL_DEF_SIZE;
    if (expected != len) return ACORN_STATUS_CORRUPT;

    for (uint16_t i = 0; i < ts->col_count; ++i) {
        /* 读每个列定义前都做边界检查，避免损坏文件导致越界读取 */
        if (pos + ACORN_COL_DEF_SIZE > len) return ACORN_STATUS_CORRUPT;
        uint8_t col_len = buf[pos++];
        if (col_len == 0 || col_len >= ACORN_MAX_COL_NAME) return ACORN_STATUS_CORRUPT;
        /* 跳过整个 32 字节名称区，只复制有效长度部分并补 '\0' */
        memcpy(ts->columns[i].name, buf + pos, col_len);
        ts->columns[i].name[col_len] = '\0';
        pos += 32;
        ts->columns[i].type = buf[pos++];
        if (ts->columns[i].type != ACORN_TYPE_INT &&
            ts->columns[i].type != ACORN_TYPE_VARCHAR) {
            return ACORN_STATUS_CORRUPT;
        }
    }
    return ACORN_STATUS_OK;
}

/* 取元数据页中记录的第一个表结构页页号 */
static AcornStatus schema_head_page(Pager *pager, uint32_t *out_page_id) {
    if (pager == NULL || out_page_id == NULL) return ACORN_STATUS_INVALID_ARG;
    Page *meta = pager_page(pager, 0);
    if (meta == NULL || meta->buf == NULL) return ACORN_STATUS_CORRUPT;

    uint32_t page_id = acorn_read_u32(meta->buf + ACORNDB_META_OFF_SCHEMA_PAGE);
    if (page_id == 0) return ACORN_STATUS_CORRUPT;
    *out_page_id = page_id;
    return ACORN_STATUS_OK;
}

/*
 * 在表结构页链表中查找表。
 * 遍历时跳过死槽；用 pages_visited 限制最大遍历页数，防止损坏文件中的
 * 循环链表导致死循环。
 */
AcornStatus schema_find_table(Pager *pager, const char *name,
                              TableSchema *out, bool *found) {
    if (pager == NULL || name == NULL || out == NULL || found == NULL) {
        return ACORN_STATUS_INVALID_ARG;
    }
    *found = false;
    schema_init(out);

    uint32_t page_id = 0;
    AcornStatus st = schema_head_page(pager, &page_id);
    if (st != ACORN_STATUS_OK) return st;

    size_t pages_visited = 0;
    while (page_id != ACORNDB_PAGE_NIL) {
        if (++pages_visited > pager->pgs_cnt) return ACORN_STATUS_CORRUPT;
        Page *pg = pager_page(pager, page_id);
        if (pg == NULL || pg->buf == NULL) return ACORN_STATUS_CORRUPT;
        if (page_type(pg->buf) != ACORNDB_PAGE_TYPE_SCHEMA) return ACORN_STATUS_CORRUPT;

        uint16_t n = page_num_slots(pg->buf);
        for (uint16_t i = 0; i < n; ++i) {
            uint16_t off = 0;
            uint16_t rec_len = 0;
            if (!page_get_slot(pg->buf, i, &off, &rec_len)) continue; /* 跳过死槽 */

            TableSchema tmp;
            st = schema_decode(pg->buf + off, rec_len, &tmp);
            if (st != ACORN_STATUS_OK) return st;

            if (acorn_strcasecmp(tmp.name, name) == 0) {
                *out = tmp;
                *found = true;
                return ACORN_STATUS_OK;
            }
        }
        page_id = page_next_page_id(pg->buf);
    }
    return ACORN_STATUS_OK;
}

/*
 * 新建表：
 * 1. 编码并校验表结构；
 * 2. 检查同名表是否已存在；
 * 3. 沿表结构页链表从当前页尝试插入，空间不足则跳到下一页，
 *    到链表尾部仍不足时申请新的表结构页并挂到 next_page_id 上。
 */
AcornStatus schema_create_table(Pager *pager, const TableSchema *ts) {
    if (pager == NULL || ts == NULL) return ACORN_STATUS_INVALID_ARG;

    uint8_t rec[ACORNDB_PAGE_SIZE];
    size_t rec_len = 0;
    AcornStatus st = schema_encode(ts, rec, sizeof(rec), &rec_len);
    if (st != ACORN_STATUS_OK) return st;

    bool found = false;
    TableSchema existing;
    st = schema_find_table(pager, ts->name, &existing, &found);
    if (st != ACORN_STATUS_OK) return st;
    if (found) return ACORN_STATUS_EXISTS;

    uint32_t page_id = 0;
    st = schema_head_page(pager, &page_id);
    if (st != ACORN_STATUS_OK) return st;

    size_t pages_visited = 0;
    for (;;) {
        if (++pages_visited > pager->pgs_cnt) return ACORN_STATUS_CORRUPT;
        Page *pg = pager_page(pager, page_id);
        if (pg == NULL || pg->buf == NULL) return ACORN_STATUS_CORRUPT;
        if (page_type(pg->buf) != ACORNDB_PAGE_TYPE_SCHEMA) return ACORN_STATUS_CORRUPT;

        /* 先尝试把记录插入当前页 */
        st = page_insert_record(pg->buf, rec, (uint16_t)rec_len);
        if (st == ACORN_STATUS_OK) {
            pg->dirty = true;
            return ACORN_STATUS_OK;
        }
        if (st != ACORN_STATUS_NO_SPACE) return st;

        /* 当前页已满：如果还有下一页就继续向后找 */
        uint32_t next_id = page_next_page_id(pg->buf);
        if (next_id != ACORNDB_PAGE_NIL) {
            page_id = next_id;
            continue;
        }

        /* 已到链表尾部：申请新表结构页并链接到当前页之后 */
        uint32_t new_id = 0;
        st = pager_alloc_page(pager, ACORNDB_PAGE_TYPE_SCHEMA, &new_id);
        if (st != ACORN_STATUS_OK) return st;

        /* 注意：pager_alloc_page 可能 realloc 页数组，必须重新取当前页指针 */
        pg = pager_page(pager, page_id);
        if (pg == NULL || pg->buf == NULL) return ACORN_STATUS_CORRUPT;
        page_set_next_page_id(pg->buf, new_id);
        pg->dirty = true;

        Page *np = pager_page(pager, new_id);
        if (np == NULL || np->buf == NULL) return ACORN_STATUS_CORRUPT;
        st = page_insert_record(np->buf, rec, (uint16_t)rec_len);
        if (st != ACORN_STATUS_OK) return st;
        np->dirty = true;
        return ACORN_STATUS_OK;
    }
}

/* 删除表：找到对应表结构记录后把槽位标记为死槽（逻辑删除） */
AcornStatus schema_drop_table(Pager *pager, const char *name) {
    if (pager == NULL || name == NULL) return ACORN_STATUS_INVALID_ARG;

    uint32_t page_id = 0;
    AcornStatus st = schema_head_page(pager, &page_id);
    if (st != ACORN_STATUS_OK) return st;

    size_t pages_visited = 0;
    while (page_id != ACORNDB_PAGE_NIL) {
        if (++pages_visited > pager->pgs_cnt) return ACORN_STATUS_CORRUPT;
        Page *pg = pager_page(pager, page_id);
        if (pg == NULL || pg->buf == NULL) return ACORN_STATUS_CORRUPT;
        if (page_type(pg->buf) != ACORNDB_PAGE_TYPE_SCHEMA) return ACORN_STATUS_CORRUPT;

        uint16_t n = page_num_slots(pg->buf);
        for (uint16_t i = 0; i < n; ++i) {
            uint16_t off = 0;
            uint16_t rec_len = 0;
            if (!page_get_slot(pg->buf, i, &off, &rec_len)) continue;

            TableSchema tmp;
            st = schema_decode(pg->buf + off, rec_len, &tmp);
            if (st != ACORN_STATUS_OK) return st;
            if (acorn_strcasecmp(tmp.name, name) == 0) {
                page_mark_slot_dead(pg->buf, i);
                pg->dirty = true;
                return ACORN_STATUS_OK;
            }
        }
        page_id = page_next_page_id(pg->buf);
    }
    return ACORN_STATUS_NOT_FOUND;
}

/*
 * 更新表的 first_data_page_id：
 * 记录总长度不变，因此解码、改写字段、重新编码后原位覆盖槽位数据即可。
 */
AcornStatus schema_set_first_data_page(Pager *pager, const char *name,
                                       uint32_t page_id) {
    if (pager == NULL || name == NULL) return ACORN_STATUS_INVALID_ARG;

    uint32_t schema_page_id = 0;
    AcornStatus st = schema_head_page(pager, &schema_page_id);
    if (st != ACORN_STATUS_OK) return st;

    size_t pages_visited = 0;
    while (schema_page_id != ACORNDB_PAGE_NIL) {
        if (++pages_visited > pager->pgs_cnt) return ACORN_STATUS_CORRUPT;
        Page *pg = pager_page(pager, schema_page_id);
        if (pg == NULL || pg->buf == NULL) return ACORN_STATUS_CORRUPT;
        if (page_type(pg->buf) != ACORNDB_PAGE_TYPE_SCHEMA) return ACORN_STATUS_CORRUPT;

        uint16_t n = page_num_slots(pg->buf);
        for (uint16_t i = 0; i < n; ++i) {
            uint16_t off = 0;
            uint16_t rec_len = 0;
            if (!page_get_slot(pg->buf, i, &off, &rec_len)) continue;

            TableSchema tmp;
            st = schema_decode(pg->buf + off, rec_len, &tmp);
            if (st != ACORN_STATUS_OK) return st;
            if (acorn_strcasecmp(tmp.name, name) != 0) continue;

            tmp.first_data_page_id = page_id;
            uint8_t encoded[ACORNDB_PAGE_SIZE];
            size_t new_len = 0;
            st = schema_encode(&tmp, encoded, sizeof(encoded), &new_len);
            if (st != ACORN_STATUS_OK) return st;
            if (new_len != rec_len) return ACORN_STATUS_CORRUPT;

            memcpy(pg->buf + off, encoded, new_len);
            pg->dirty = true;
            return ACORN_STATUS_OK;
        }
        schema_page_id = page_next_page_id(pg->buf);
    }
    return ACORN_STATUS_NOT_FOUND;
}
