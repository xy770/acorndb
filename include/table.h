/*
 * table.h
 * author: mikasazx
 * date:   2026-12-24
 *
 * 表数据（Heap 数据页链表）相关操作：
 *  - 向表中插入一行记录
 *  - 全表扫描迭代器
 *  - 统计行数
 *  - 建表/删表的薄封装
 */

#ifndef TABLE_H
#define TABLE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "pager.h"
#include "schema.h"
#include "status.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 创建表：直接委托给表结构模块 */
AcornStatus table_create(Pager *pager, const TableSchema *ts);

/* 删除表：直接委托给表结构模块 */
AcornStatus table_drop(Pager *pager, const char *name);

/*
 * 向表中插入一条已编码的记录：
 * 1. 如果表还没有数据页，申请第一个数据页并更新表结构中的 first_data_page_id；
 * 2. 顺着 next_page_id 找到尾页；
 * 3. 尾页空间不足时申请新数据页并链接到尾部，再把记录插入新页。
 */
AcornStatus table_insert(Pager *pager, const TableSchema *ts,
                         const uint8_t *record, uint16_t rec_len);

/* 全表扫描迭代器：按页号顺序、槽位顺序遍历所有有效记录 */
typedef struct {
    Pager *pager;
    const TableSchema *schema;
    uint32_t page_id;       /* 当前页号 */
    bool started;           /* 当前页是否已经开始扫描槽位 */
    bool done;              /* 是否已经扫描结束 */
    uint16_t slot_idx;      /* 当前页下一个待扫描的槽位下标 */
    size_t pages_visited;   /* 已访问页数，用于防止链表成环 */
} TableIter;

/* 初始化迭代器，从表的第一个数据页开始扫描 */
void table_iter_init(TableIter *it, Pager *pager, const TableSchema *schema);

/*
 * 取下一条有效记录：
 * 返回指向页缓存内部记录数据的指针，长度为 *out_len；
 * 扫描完毕返回 NULL。返回的指针在下一次写操作前一直有效。
 */
const uint8_t *table_iter_next(TableIter *it, uint16_t *out_len);

/* 统计表中有效记录的行数 */
uint64_t table_count_rows(Pager *pager, const TableSchema *schema);

#ifdef __cplusplus
}
#endif

#endif
