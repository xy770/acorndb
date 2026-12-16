/*
 * pager.h
 * author: mikasazx
 * date:   2026-12-16
 *
 * 页管理器（Pager）与页级操作接口。
 * 文件由固定 4096 字节的页组成，内存中缓存全部页，
 * 修改时标记 dirty，关闭或显式 flush 时再统一写回磁盘。
 *
 * 使用约定：
 *   1. 新建数据库使用 pager_new，打开已有数据库使用 pager_open；
 *   2. 任何修改页内容的操作都要自行把 Page.dirty 置为 true；
 *   3. 调用 pager_alloc_page 后，之前取得的 Page* 指针可能失效，
 *      必须重新通过 pager_page 获取；
 *   4. 使用完毕调用 pager_close，它会先 flush 再释放所有内存；
 *   5. 页内所有整数均以小端序存放，读写必须使用 util.h 中的辅助函数。
 */

#ifndef PAGER_H
#define PAGER_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdbool.h>

#include "status.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---------- 文件格式常量（与 docs/文件结构规范.md 保持一致） ---------- */
#define ACORNDB_PAGE_SIZE        4096u  /* 每页固定 4KB */
#define ACORNDB_PAGE_HEADER_SIZE 16u    /* 通用页头长度 */
#define ACORNDB_SLOT_SIZE        4u     /* 每个槽位 4 字节：offset + length */
#define ACORNDB_PAGE_NIL         0u     /* 空页号，表示链表结束 */

/* 页类型：1=表结构页，2=数据页 */
#define ACORNDB_PAGE_TYPE_SCHEMA 1u
#define ACORNDB_PAGE_TYPE_HEAP   2u

/* 元数据页（Page 0）各字段的字节偏移 */
#define ACORNDB_META_OFF_MAGIC        0u
#define ACORNDB_META_OFF_VERSION      4u
#define ACORNDB_META_OFF_PAGE_SIZE    8u
#define ACORNDB_META_OFF_PAGE_COUNT   12u
#define ACORNDB_META_OFF_SCHEMA_PAGE  16u

#define ACORNDB_META_MAGIC    0x41434F52u /* ASCII "ACOR" */
#define ACORNDB_FORMAT_VERSION 1u

/* 通用页头各字段的字节偏移 */
#define ACORNDB_HDR_OFF_NUM_SLOTS 0u
#define ACORNDB_HDR_OFF_FREE_START 2u
#define ACORNDB_HDR_OFF_FREE_END  4u
#define ACORNDB_HDR_OFF_PAGE_TYPE 6u
#define ACORNDB_HDR_OFF_NEXT_PAGE 8u

/* 死槽标记：槽位 offset 为 0xFFFF 时表示该记录已删除 */
#define ACORNDB_SLOT_DEAD 0xFFFFu

/* 内存中的一页缓存 */
typedef struct {
    uint8_t *buf;   /* 指向 4096 字节的页数据 */
    size_t cap;     /* 缓冲区容量 */
    size_t used;    /* 实际使用大小 */
    bool dirty;     /* 是否有未写回磁盘的修改 */
} Page;

/* 分页管理器：管理一个数据库文件的全部页 */
typedef struct {
    FILE *fp;           /* 底层文件句柄 */
    char *file_path;    /* 数据库文件路径（拷贝保存） */
    Page *pgs;          /* 页缓存数组，下标即页号 */
    size_t pgs_cnt;     /* 当前页数量（与 meta.page_count 一致） */
} Pager;

/* ---------- Pager 生命周期 ---------- */
AcornStatus pager_new(Pager *pager, const char *file_path);
AcornStatus pager_open(Pager *pager, const char *file_path);
AcornStatus pager_close(Pager *pager);
AcornStatus pager_flush(Pager *pager);

/* 按页号取得页缓存指针，越界时返回 NULL */
Page *pager_page(Pager *pager, uint32_t page_id);

/* 分配一个新页并初始化其页头，同时更新元数据页中的 page_count */
AcornStatus pager_alloc_page(Pager *pager, uint16_t page_type, uint32_t *out_page_id);

/* ---------- 页级字段访问与操作 ---------- */
uint16_t page_num_slots(const uint8_t *buf);
void page_set_num_slots(uint8_t *buf, uint16_t n);
uint16_t page_free_start(const uint8_t *buf);
void page_set_free_start(uint8_t *buf, uint16_t v);
uint16_t page_free_end(const uint8_t *buf);
void page_set_free_end(uint8_t *buf, uint16_t v);
uint16_t page_type(const uint8_t *buf);
uint32_t page_next_page_id(const uint8_t *buf);
void page_set_next_page_id(uint8_t *buf, uint32_t page_id);

/* 把一页初始化为空页：页头字段复位，空闲区覆盖整页剩余空间 */
void page_init(uint8_t *buf, uint16_t type);

/* 读取指定槽位；死槽或非法槽位返回 false */
bool page_get_slot(const uint8_t *buf, uint16_t slot_idx,
                   uint16_t *out_offset, uint16_t *out_length);

/* 把一条记录追加插入页内，空间不足返回 ACORN_STATUS_NO_SPACE */
AcornStatus page_insert_record(uint8_t *buf, const uint8_t *record, uint16_t rec_len);

/* 把指定槽位标记为死槽（用于删除表结构记录） */
void page_mark_slot_dead(uint8_t *buf, uint16_t slot_idx);

#ifdef __cplusplus
}
#endif

#endif
