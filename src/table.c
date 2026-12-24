/*
 * table.c
 * author: mikasazx
 * date:   2026-12-24
 *
 * 堆表（Heap Table）实现：数据页通过 next_page_id 构成单向链表，
 * 页内使用槽位数组管理变长记录。插入逻辑严格遵循规范第 7 节。
 */

#include "table.h"

#include "util.h"

/*
 * ============================ 模块设计说明 ============================
 *
 * 一、堆表组织方式
 *
 * 每张表在表结构记录中保存 first_data_page_id，指向该表的第一张
 * 数据页（page_type = 2）。所有数据页通过页头中的 next_page_id
 * 串成单向链表，页内记录通过槽位数组管理。
 *
 *   user 表： Page 2 <-> Page 5 <-> Page 7 <-> 0
 *   score 表：Page 3 <-> Page 6 <-> 0
 *   （不同表的数据页互相独立，页号在文件中不要求连续）
 *
 * 二、插入算法（对应规范第 7 节）
 *
 * 1. 若 first_data_page_id 为 0，说明表还没有数据页：
 *      申请一张新的 HEAP 页，并把页号回写到表结构记录中。
 * 2. 否则从头顺着 next_page_id 一直走到尾页（next_page_id == 0）。
 * 3. 尝试在尾页插入记录：
 *      - 若尾页空闲区足够（free_end - free_start >= rec_len + 4），
 *        直接在该页插入并标记 dirty；
 *      - 否则申请新的 HEAP 页，把它链接为尾页的下一页，
 *        再把记录插入新页中。
 * 4. 单条记录最大为 4096 - 16 - 4 = 4076 字节，超过则返回 NO_SPACE。
 *
 * 注意：pager_alloc_page 内部可能 realloc 页缓存数组，导致之前取得的
 * Page* 指针失效。因此每次申请新页后都会重新调用 pager_page 取尾页指针，
 * 而不是继续使用旧指针，这也是调试阶段重点检查过的问题。
 *
 * 三、全表扫描迭代器
 *
 * table_iter_next 按页号链表的顺序、页内槽位的顺序依次返回有效记录：
 *   - 死槽（offset == 0xFFFF）和越界槽位被跳过；
 *   - 当前页槽位扫描完后进入 next_page_id 指向的下一页；
 *   - 用 pages_visited 限制最多访问 pager->pgs_cnt 页，防止损坏文件
 *     中的环形链表导致死循环；
 *   - 返回的记录指针直接指向页缓存内部，调用方在只读查询期间使用，
 *     如需长期保存（例如 SELECT 排序）需要自行复制。
 *
 * 四、删除表的处理
 *
 * table_drop 只把表结构槽位标记为死槽，表的数据页暂时不回收，
 * 也不修改其他表的页链表。对于课程学习型数据库来说，这样实现简单、
 * 不易引入页回收错误；被删除表占用的空间不会再被访问。
 */

/* 创建表：表结构模块内部会完成重名检查与页分配 */
AcornStatus table_create(Pager *pager, const TableSchema *ts) {
    return schema_create_table(pager, ts);
}

/* 删除表：把表结构槽位标记为死槽 */
AcornStatus table_drop(Pager *pager, const char *name) {
    return schema_drop_table(pager, name);
}

/*
 * 插入一条记录：
 * 先拷贝一份 TableSchema，便于在第一次分配数据页后立即更新本地的
 * first_data_page_id，避免反复回查表结构。
 */
AcornStatus table_insert(Pager *pager, const TableSchema *ts,
                         const uint8_t *record, uint16_t rec_len) {
    if (pager == NULL || ts == NULL || record == NULL) {
        return ACORN_STATUS_INVALID_ARG;
    }
    if (rec_len == 0 || (size_t)rec_len + ACORNDB_SLOT_SIZE >
                        ACORNDB_PAGE_SIZE - ACORNDB_PAGE_HEADER_SIZE) {
        return ACORN_STATUS_NO_SPACE;
    }

    TableSchema schema = *ts;
    AcornStatus st = ACORN_STATUS_OK;

    /* 情况一：该表还没有任何数据页，申请第一张数据页并写回表结构 */
    if (schema.first_data_page_id == ACORNDB_PAGE_NIL) {
        uint32_t new_id = 0;
        st = pager_alloc_page(pager, ACORNDB_PAGE_TYPE_HEAP, &new_id);
        if (st != ACORN_STATUS_OK) return st;

        st = schema_set_first_data_page(pager, schema.name, new_id);
        if (st != ACORN_STATUS_OK) return st;
        schema.first_data_page_id = new_id;
    }

    /* 情况二：顺着 next_page_id 走到链表尾页 */
    uint32_t page_id = schema.first_data_page_id;
    size_t pages_visited = 0;
    Page *tail = NULL;
    while (page_id != ACORNDB_PAGE_NIL) {
        if (++pages_visited > pager->pgs_cnt) return ACORN_STATUS_CORRUPT;
        tail = pager_page(pager, page_id);
        if (tail == NULL || tail->buf == NULL) return ACORN_STATUS_CORRUPT;
        if (page_type(tail->buf) != ACORNDB_PAGE_TYPE_HEAP) return ACORN_STATUS_CORRUPT;

        uint32_t next_id = page_next_page_id(tail->buf);
        if (next_id == ACORNDB_PAGE_NIL) break;
        page_id = next_id;
    }
    if (tail == NULL) return ACORN_STATUS_CORRUPT;
    uint32_t tail_id = page_id;

    /* 先尝试在尾页中插入 */
    st = page_insert_record(tail->buf, record, rec_len);
    if (st == ACORN_STATUS_OK) {
        tail->dirty = true;
        return ACORN_STATUS_OK;
    }
    if (st != ACORN_STATUS_NO_SPACE) return st;

    /* 尾页空间不足：申请新数据页，并挂到当前尾页的 next_page_id 上 */
    uint32_t new_id = 0;
    st = pager_alloc_page(pager, ACORNDB_PAGE_TYPE_HEAP, &new_id);
    if (st != ACORN_STATUS_OK) return st;

    /* 注意：分配新页可能导致页数组 realloc，需重新获取尾页指针 */
    tail = pager_page(pager, tail_id);
    if (tail == NULL || tail->buf == NULL) return ACORN_STATUS_CORRUPT;
    page_set_next_page_id(tail->buf, new_id);
    tail->dirty = true;

    Page *np = pager_page(pager, new_id);
    if (np == NULL || np->buf == NULL) return ACORN_STATUS_CORRUPT;
    st = page_insert_record(np->buf, record, rec_len);
    if (st != ACORN_STATUS_OK) return st;
    np->dirty = true;
    return ACORN_STATUS_OK;
}

/* 初始化表扫描迭代器：从第一个数据页的 0 号槽位开始 */
void table_iter_init(TableIter *it, Pager *pager, const TableSchema *schema) {
    if (it == NULL) return;
    it->pager = pager;
    it->schema = schema;
    it->page_id = (schema != NULL) ? schema->first_data_page_id : ACORNDB_PAGE_NIL;
    it->started = false;
    it->done = false;
    it->slot_idx = 0;
    it->pages_visited = 0;
}

/*
 * 取下一条有效记录：
 * 逐个槽位检查，死槽（offset == 0xFFFF）和越界槽位直接跳过；
 * 当前页扫描完后沿 next_page_id 进入下一页，直到链表结束。
 */
const uint8_t *table_iter_next(TableIter *it, uint16_t *out_len) {
    if (it == NULL || it->done || it->pager == NULL) return NULL;

    while (it->page_id != ACORNDB_PAGE_NIL) {
        Page *pg = pager_page(it->pager, it->page_id);
        if (pg == NULL || pg->buf == NULL) {
            it->done = true;
            return NULL;
        }
        if (!it->started) {
            if (page_type(pg->buf) != ACORNDB_PAGE_TYPE_HEAP) {
                it->done = true;
                return NULL;
            }
            it->started = true;
            it->slot_idx = 0;
            /* 页号链表最多包含 page_count 个不同页，超过说明文件损坏成环 */
            if (++it->pages_visited > it->pager->pgs_cnt) {
                it->done = true;
                return NULL;
            }
        }

        uint16_t n = page_num_slots(pg->buf);
        while (it->slot_idx < n) {
            uint16_t idx = it->slot_idx++;
            uint16_t off = 0;
            uint16_t len = 0;
            if (!page_get_slot(pg->buf, idx, &off, &len)) continue;
            if (out_len != NULL) *out_len = len;
            return pg->buf + off;
        }

        /* 当前页遍历完毕，跳到同类型的下一页 */
        it->page_id = page_next_page_id(pg->buf);
        it->started = false;
    }

    it->done = true;
    return NULL;
}

/* 遍历表的所有数据页并统计有效记录数量 */
uint64_t table_count_rows(Pager *pager, const TableSchema *schema) {
    if (pager == NULL || schema == NULL) return 0;

    TableIter it;
    table_iter_init(&it, pager, schema);
    uint64_t count = 0;
    while (table_iter_next(&it, NULL) != NULL) {
        ++count;
    }
    return count;
}
