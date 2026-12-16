/*
 * pager.c
 * author: mikasazx
 * date:   2026-12-16
 *
 * 页管理器实现：
 *  - 新建/打开数据库文件并校验元数据页
 *  - 内存页缓存与延迟写回（dirty 标记）
 *  - 页头/槽位读写与页内记录插入
 */

#include "pager.h"

#include <stdlib.h>
#include <string.h>

#include "util.h"

/*
 * ============================ 模块设计说明 ============================
 *
 * 一、磁盘布局（与 docs/文件结构规范.md 对应）
 *
 *   +----------------------------------------------------+
 *   | Page 0: Meta Page                                  |
 *   |   0..3   magic = 0x41434F52 ("ACOR")               |
 *   |   4..7   version = 1                               |
 *   |   8..11  page_size = 4096                          |
 *   |   12..15 page_count = 当前文件总页数               |
 *   |   16..19 schema_page_id = 第一个表结构页（固定为 1）|
 *   +----------------------------------------------------+
 *   | Page 1..X: Schema Pages (page_type = 1)            |
 *   |   按 next_page_id 串联，存放表结构记录             |
 *   +----------------------------------------------------+
 *   | Page X+1..End: Heap Data Pages (page_type = 2)     |
 *   |   每张表各有一条数据页链表，存放在表结构记录中     |
 *   +----------------------------------------------------+
 *
 * 二、页内布局
 *
 *   偏移 0..15  : 通用页头（16 字节）
 *     0..1   num_slots     当前槽位数量
 *     2..3   free_start    槽位区结束位置，初始 16，向页尾生长
 *     4..5   free_end      数据区起始位置，初始 4096，向页头生长
 *     6..7   page_type     1 = 表结构页，2 = 数据页
 *     8..11  next_page_id  同类型下一页页号，0 表示没有下一页
 *     12..15 reserved      保留，填 0
 *   偏移 16.. : 槽位数组，每项 4 字节 (offset u16, length u16)
 *   偏移 free_end..4095 : 记录数据区，记录从页尾向前依次存放
 *
 *   约束：始终满足 16 <= free_start <= free_end <= 4096。
 *   空闲空间大小 = free_end - free_start。
 *
 * 三、Pager 的缓存策略
 *
 * 打开/新建数据库时把全部页读入内存数组 pgs[]，下标即页号。
 * 修改页内容的函数需要把对应 Page.dirty 置为 true；
 * pager_flush 把所有 dirty 页写回文件，pager_close 会先 flush 再释放。
 * 由于学习型项目的数据量不大，这种"全量缓存"实现简单且读取很快；
 * 若以后数据量增大，可以在这里替换成 LRU 页缓存而不影响上层接口。
 *
 * 四、写入顺序与一致性
 *
 * pager_flush 先写页号 >= 1 的数据页/表结构页，最后写 Page 0 元数据页。
 * 这样即使在写盘过程中断电，文件尾部的 page_count 也不会提前指向
 * 尚未写入的新页。pager_open 会检查文件大小是否严格等于
 * page_count * 4096，并校验魔数、版本、页大小，发现不一致返回 CORRUPT。
 *
 * 五、错误处理与边界检查
 *
 * - 所有页号访问都经过 pager_page 的越界检查。
 * - page_insert_record 在写入前检查空闲区是否足够 record_len + 4。
 * - pager_alloc_page 可能 realloc pgs 数组，调用方在分配新页后不能
 *   继续使用旧的 Page* 指针，必须重新用 pager_page 获取（schema.c 与
 *   table.c 中都遵循了这一点）。
 * - 读取文件失败、内存申请失败统一返回 ACORN_STATUS_IO_ERR，
 *   格式非法返回 ACORN_STATUS_CORRUPT。
 *
 * 六、生命周期与资源清理
 *
 * pager_new / pager_open 成功时初始化 Pager 的所有字段；任何失败路径
 * 都会释放已申请的缓冲区、关闭文件句柄并把结构体恢复为空状态，
 * 避免调用方拿到半初始化的 Pager。pager_close 可以在任意阶段调用
 * （只要传入了合法的 Pager 指针），即使 pager_open 失败后结构体
 * 已被清零，再次 close 也是安全的空操作。
 *
 * pager_release_memory 只释放 Page.buf、pgs 数组与 file_path 字符串，
 * 不负责 fclose 和 fflush；文件句柄的关闭统一放在 pager_close 中处理。
 *
 * 七、页号与容量限制
 *
 * 页号使用 uint32_t，从 0 开始依次分配给新页；元数据页 page_count
 * 与内存数组长度 pgs_cnt 始终同步。页内 num_slots、free_start、free_end
 * 均为 uint16_t，由 page_insert_record 保证槽位区与数据区不相交。
 * 当 pgs_cnt 达到 uint32 上限时返回 NO_SPACE，实际使用中不会触及。
 */

/* 私有辅助函数：释放 Pager 内部申请的资源（不负责 fclose 之外的错误处理） */
static void pager_release_memory(Pager *pager) {
    if (pager == NULL) return;
    if (pager->pgs != NULL) {
        for (size_t i = 0; i < pager->pgs_cnt; ++i) {
            free(pager->pgs[i].buf);
        }
        free(pager->pgs);
    }
    free(pager->file_path);
    pager->pgs = NULL;
    pager->file_path = NULL;
    pager->pgs_cnt = 0;
}

/* 私有辅助函数：调用 pager_page 获取页，并把页内容序列化后写入文件 */
static AcornStatus pager_write_page(Pager *pager, uint32_t page_id) {
    Page *pg = pager_page(pager, page_id);
    if (pg == NULL || pg->buf == NULL) return ACORN_STATUS_CORRUPT;

    long offset = (long)page_id * (long)ACORNDB_PAGE_SIZE;
    if (fseek(pager->fp, offset, SEEK_SET) != 0) return ACORN_STATUS_IO_ERR;
    if (fwrite(pg->buf, 1, ACORNDB_PAGE_SIZE, pager->fp) != ACORNDB_PAGE_SIZE) {
        return ACORN_STATUS_IO_ERR;
    }
    pg->dirty = false;
    return ACORN_STATUS_OK;
}

/* 创建新数据库文件：初始化 Page 0 元数据页和 Page 1 表结构页 */
AcornStatus pager_new(Pager *pager, const char *file_path) {
    if (pager == NULL || file_path == NULL || file_path[0] == '\0') {
        return ACORN_STATUS_INVALID_ARG;
    }
    memset(pager, 0, sizeof(*pager));
    pager->file_path = (char *)malloc(strlen(file_path) + 1);
    if (pager->file_path == NULL) return ACORN_STATUS_IO_ERR;
    strcpy(pager->file_path, file_path);

    pager->fp = fopen(file_path, "w+b");
    if (pager->fp == NULL) {
        free(pager->file_path);
        pager->file_path = NULL;
        return ACORN_STATUS_IO_ERR;
    }

    /* 新文件固定包含 2 页：Page 0 元数据页 + Page 1 表结构页 */
    pager->pgs = (Page *)calloc(2, sizeof(Page));
    if (pager->pgs == NULL) {
        fclose(pager->fp);
        pager->fp = NULL;
        free(pager->file_path);
        pager->file_path = NULL;
        return ACORN_STATUS_IO_ERR;
    }
    pager->pgs_cnt = 2;

    for (size_t i = 0; i < 2; ++i) {
        pager->pgs[i].buf = (uint8_t *)calloc(1, ACORNDB_PAGE_SIZE);
        if (pager->pgs[i].buf == NULL) {
            pager_release_memory(pager);
            fclose(pager->fp);
            pager->fp = NULL;
            return ACORN_STATUS_IO_ERR;
        }
        pager->pgs[i].cap = ACORNDB_PAGE_SIZE;
        pager->pgs[i].used = ACORNDB_PAGE_SIZE;
        pager->pgs[i].dirty = true;
    }

    /* 初始化元数据页（Page 0） */
    uint8_t *meta = pager->pgs[0].buf;
    acorn_write_u32(meta + ACORNDB_META_OFF_MAGIC, ACORNDB_META_MAGIC);
    acorn_write_u32(meta + ACORNDB_META_OFF_VERSION, ACORNDB_FORMAT_VERSION);
    acorn_write_u32(meta + ACORNDB_META_OFF_PAGE_SIZE, ACORNDB_PAGE_SIZE);
    acorn_write_u32(meta + ACORNDB_META_OFF_PAGE_COUNT, 2u);
    acorn_write_u32(meta + ACORNDB_META_OFF_SCHEMA_PAGE, 1u);

    /* 初始化第一个表结构页（Page 1） */
    page_init(pager->pgs[1].buf, ACORNDB_PAGE_TYPE_SCHEMA);

    AcornStatus st = pager_flush(pager);
    if (st != ACORN_STATUS_OK) {
        pager_release_memory(pager);
        fclose(pager->fp);
        pager->fp = NULL;
        return st;
    }
    return ACORN_STATUS_OK;
}

/* 打开已存在的数据库文件：读取并校验 Page 0，然后把所有页加载进内存 */
AcornStatus pager_open(Pager *pager, const char *file_path) {
    if (pager == NULL || file_path == NULL || file_path[0] == '\0') {
        return ACORN_STATUS_INVALID_ARG;
    }
    memset(pager, 0, sizeof(*pager));

    pager->fp = fopen(file_path, "r+b");
    if (pager->fp == NULL) return ACORN_STATUS_IO_ERR;

    /* 读取文件大小，用于和元数据页中的 page_count 做一致性校验 */
    if (fseek(pager->fp, 0, SEEK_END) != 0) {
        fclose(pager->fp);
        pager->fp = NULL;
        return ACORN_STATUS_IO_ERR;
    }
    long file_size = ftell(pager->fp);
    if (file_size < (long)(2 * ACORNDB_PAGE_SIZE)) {
        fclose(pager->fp);
        pager->fp = NULL;
        return ACORN_STATUS_CORRUPT;
    }

    /* 先读取前 4096 字节的元数据页并检查魔数与版本 */
    uint8_t meta[ACORNDB_PAGE_SIZE];
    if (fseek(pager->fp, 0, SEEK_SET) != 0 ||
        fread(meta, 1, ACORNDB_PAGE_SIZE, pager->fp) != ACORNDB_PAGE_SIZE) {
        fclose(pager->fp);
        pager->fp = NULL;
        return ACORN_STATUS_IO_ERR;
    }
    uint32_t magic = acorn_read_u32(meta + ACORNDB_META_OFF_MAGIC);
    uint32_t version = acorn_read_u32(meta + ACORNDB_META_OFF_VERSION);
    uint32_t page_size = acorn_read_u32(meta + ACORNDB_META_OFF_PAGE_SIZE);
    uint32_t page_count = acorn_read_u32(meta + ACORNDB_META_OFF_PAGE_COUNT);
    if (magic != ACORNDB_META_MAGIC || version != ACORNDB_FORMAT_VERSION ||
        page_size != ACORNDB_PAGE_SIZE || page_count < 2) {
        fclose(pager->fp);
        pager->fp = NULL;
        return ACORN_STATUS_CORRUPT;
    }
    /* 文件实际大小必须与 page_count * PAGE_SIZE 完全吻合 */
    if ((uint64_t)file_size != (uint64_t)page_count * ACORNDB_PAGE_SIZE) {
        fclose(pager->fp);
        pager->fp = NULL;
        return ACORN_STATUS_CORRUPT;
    }

    pager->pgs = (Page *)calloc(page_count, sizeof(Page));
    if (pager->pgs == NULL) {
        fclose(pager->fp);
        pager->fp = NULL;
        return ACORN_STATUS_IO_ERR;
    }
    pager->file_path = (char *)malloc(strlen(file_path) + 1);
    if (pager->file_path == NULL) {
        free(pager->pgs);
        pager->pgs = NULL;
        fclose(pager->fp);
        pager->fp = NULL;
        return ACORN_STATUS_IO_ERR;
    }
    strcpy(pager->file_path, file_path);
    pager->pgs_cnt = page_count;

    /* 逐页读入内存缓存 */
    for (uint32_t i = 0; i < page_count; ++i) {
        pager->pgs[i].buf = (uint8_t *)malloc(ACORNDB_PAGE_SIZE);
        if (pager->pgs[i].buf == NULL) {
            pager_release_memory(pager);
            fclose(pager->fp);
            pager->fp = NULL;
            return ACORN_STATUS_IO_ERR;
        }
        pager->pgs[i].cap = ACORNDB_PAGE_SIZE;
        pager->pgs[i].used = ACORNDB_PAGE_SIZE;
        pager->pgs[i].dirty = false;
    }
    for (uint32_t i = 0; i < page_count; ++i) {
        long offset = (long)i * (long)ACORNDB_PAGE_SIZE;
        if (fseek(pager->fp, offset, SEEK_SET) != 0 ||
            fread(pager->pgs[i].buf, 1, ACORNDB_PAGE_SIZE, pager->fp) != ACORNDB_PAGE_SIZE) {
            pager_release_memory(pager);
            fclose(pager->fp);
            pager->fp = NULL;
            return ACORN_STATUS_IO_ERR;
        }
    }
    /* 打开完成后把文件指针移回文件开头，避免影响后续 fseek 语义 */
    fseek(pager->fp, 0, SEEK_SET);
    return ACORN_STATUS_OK;
}

/* 把所有 dirty 的页按页号顺序写回磁盘，并清空 dirty 标记 */
AcornStatus pager_flush(Pager *pager) {
    if (pager == NULL || pager->fp == NULL) return ACORN_STATUS_INVALID_ARG;

    /* 元数据页最后写：先把数据页落盘，再更新 page_count，降低断电不一致风险 */
    for (uint32_t i = 1; i < (uint32_t)pager->pgs_cnt; ++i) {
        if (pager->pgs[i].dirty) {
            AcornStatus st = pager_write_page(pager, i);
            if (st != ACORN_STATUS_OK) return st;
        }
    }
    if (pager->pgs[0].dirty) {
        AcornStatus st = pager_write_page(pager, 0);
        if (st != ACORN_STATUS_OK) return st;
    }
    if (fflush(pager->fp) != 0) return ACORN_STATUS_IO_ERR;
    return ACORN_STATUS_OK;
}

/* 关闭数据库：先 flush 再释放内存并关闭文件句柄 */
AcornStatus pager_close(Pager *pager) {
    if (pager == NULL) return ACORN_STATUS_INVALID_ARG;

    AcornStatus st = ACORN_STATUS_OK;
    if (pager->fp != NULL) {
        st = pager_flush(pager);
        fclose(pager->fp);
        pager->fp = NULL;
    }
    pager_release_memory(pager);
    memset(pager, 0, sizeof(*pager));
    return st;
}

/* 返回指定页号的页缓存指针，越界则返回 NULL */
Page *pager_page(Pager *pager, uint32_t page_id) {
    if (pager == NULL || page_id >= pager->pgs_cnt) return NULL;
    return &pager->pgs[page_id];
}

/*
 * 分配新页：
 * 新页号等于当前 page_count，同时把元数据页中的 page_count 自增。
 * 新页初始化为空页，并标记 dirty 等待写回。
 */
AcornStatus pager_alloc_page(Pager *pager, uint16_t type, uint32_t *out_page_id) {
    if (pager == NULL || out_page_id == NULL) return ACORN_STATUS_INVALID_ARG;
    if (pager->pgs_cnt >= 0xFFFFFFFFu) return ACORN_STATUS_NO_SPACE;

    uint32_t new_id = (uint32_t)pager->pgs_cnt;
    Page *new_pgs = (Page *)realloc(pager->pgs, (pager->pgs_cnt + 1) * sizeof(Page));
    if (new_pgs == NULL) return ACORN_STATUS_IO_ERR;
    pager->pgs = new_pgs;

    Page *pg = &pager->pgs[new_id];
    memset(pg, 0, sizeof(*pg));
    pg->buf = (uint8_t *)calloc(1, ACORNDB_PAGE_SIZE);
    if (pg->buf == NULL) return ACORN_STATUS_IO_ERR;
    pg->cap = ACORNDB_PAGE_SIZE;
    pg->used = ACORNDB_PAGE_SIZE;
    pg->dirty = true;
    page_init(pg->buf, type);

    pager->pgs_cnt++;

    /* 同步元数据页中的 page_count 字段 */
    Page *meta = &pager->pgs[0];
    if (meta->buf == NULL) return ACORN_STATUS_CORRUPT;
    acorn_write_u32(meta->buf + ACORNDB_META_OFF_PAGE_COUNT, (uint32_t)pager->pgs_cnt);
    meta->dirty = true;

    *out_page_id = new_id;
    return ACORN_STATUS_OK;
}

/* ---------- 页头字段访问函数 ---------- */

uint16_t page_num_slots(const uint8_t *buf) {
    return acorn_read_u16(buf + ACORNDB_HDR_OFF_NUM_SLOTS);
}

void page_set_num_slots(uint8_t *buf, uint16_t n) {
    acorn_write_u16(buf + ACORNDB_HDR_OFF_NUM_SLOTS, n);
}

uint16_t page_free_start(const uint8_t *buf) {
    return acorn_read_u16(buf + ACORNDB_HDR_OFF_FREE_START);
}

void page_set_free_start(uint8_t *buf, uint16_t v) {
    acorn_write_u16(buf + ACORNDB_HDR_OFF_FREE_START, v);
}

uint16_t page_free_end(const uint8_t *buf) {
    return acorn_read_u16(buf + ACORNDB_HDR_OFF_FREE_END);
}

void page_set_free_end(uint8_t *buf, uint16_t v) {
    acorn_write_u16(buf + ACORNDB_HDR_OFF_FREE_END, v);
}

uint16_t page_type(const uint8_t *buf) {
    return acorn_read_u16(buf + ACORNDB_HDR_OFF_PAGE_TYPE);
}

uint32_t page_next_page_id(const uint8_t *buf) {
    return acorn_read_u32(buf + ACORNDB_HDR_OFF_NEXT_PAGE);
}

void page_set_next_page_id(uint8_t *buf, uint32_t page_id) {
    acorn_write_u32(buf + ACORNDB_HDR_OFF_NEXT_PAGE, page_id);
}

/*
 * 初始化空页：
 * num_slots = 0，free_start = 16（紧接页头），free_end = 4096（页尾）。
 * 页头前面的 16 字节按规范清零后写入 page_type。
 */
void page_init(uint8_t *buf, uint16_t type) {
    memset(buf, 0, ACORNDB_PAGE_SIZE);
    page_set_num_slots(buf, 0);
    page_set_free_start(buf, (uint16_t)ACORNDB_PAGE_HEADER_SIZE);
    page_set_free_end(buf, (uint16_t)ACORNDB_PAGE_SIZE);
    acorn_write_u16(buf + ACORNDB_HDR_OFF_PAGE_TYPE, type);
    page_set_next_page_id(buf, ACORNDB_PAGE_NIL);
}

/*
 * 读取槽位信息：
 * 槽位数组紧跟在 16 字节页头之后，每个槽位 (offset, length) 各占 2 字节。
 * 死槽（offset == 0xFFFF）或下标越界时返回 false。
 */
bool page_get_slot(const uint8_t *buf, uint16_t slot_idx,
                   uint16_t *out_offset, uint16_t *out_length) {
    uint16_t n = page_num_slots(buf);
    if (slot_idx >= n) return false;

    size_t pos = ACORNDB_PAGE_HEADER_SIZE + (size_t)slot_idx * ACORNDB_SLOT_SIZE;
    if (pos + ACORNDB_SLOT_SIZE > ACORNDB_PAGE_SIZE) return false;

    uint16_t off = acorn_read_u16(buf + pos);
    uint16_t len = acorn_read_u16(buf + pos + 2);
    if (off == ACORNDB_SLOT_DEAD) return false;
    if (off < ACORNDB_PAGE_HEADER_SIZE || off > ACORNDB_PAGE_SIZE) return false;
    if ((size_t)off + (size_t)len > ACORNDB_PAGE_SIZE) return false;

    if (out_offset != NULL) *out_offset = off;
    if (out_length != NULL) *out_length = len;
    return true;
}

/*
 * 页内插入记录（对应规范 7.1）：
 * 1. 检查空闲区是否足够容纳 record_len + 4 字节槽位；
 * 2. 数据区从页尾向前生长：free_end -= record_len 后写入记录；
 * 3. 槽位区从页头向后生长：在 free_start 处写入 (offset, length)，
 *    free_start += 4，num_slots 自增 1。
 */
AcornStatus page_insert_record(uint8_t *buf, const uint8_t *record, uint16_t rec_len) {
    if (buf == NULL || record == NULL) return ACORN_STATUS_INVALID_ARG;

    uint16_t free_start = page_free_start(buf);
    uint16_t free_end = page_free_end(buf);
    if (free_start < ACORNDB_PAGE_HEADER_SIZE || free_end > ACORNDB_PAGE_SIZE ||
        free_start > free_end) {
        return ACORN_STATUS_CORRUPT;
    }
    /* 空闲空间不足：至少需要记录本身长度加上 4 字节槽位 */
    size_t need = (size_t)rec_len + ACORNDB_SLOT_SIZE;
    if ((size_t)free_end - (size_t)free_start < need) {
        return ACORN_STATUS_NO_SPACE;
    }
    if (rec_len > ACORNDB_PAGE_SIZE) return ACORN_STATUS_NO_SPACE;

    /* 数据区从 free_end 前移，新记录紧贴已用数据区之前 */
    uint16_t rec_offset = (uint16_t)(free_end - rec_len);
    if (rec_len > 0) memcpy(buf + rec_offset, record, rec_len);

    /* 槽位区追加一个新的 (offset, length) 对 */
    uint16_t n = page_num_slots(buf);
    size_t slot_pos = ACORNDB_PAGE_HEADER_SIZE + (size_t)n * ACORNDB_SLOT_SIZE;
    if (slot_pos + ACORNDB_SLOT_SIZE > (size_t)rec_offset) {
        return ACORN_STATUS_NO_SPACE;
    }
    acorn_write_u16(buf + slot_pos, rec_offset);
    acorn_write_u16(buf + slot_pos + 2, rec_len);

    page_set_num_slots(buf, (uint16_t)(n + 1));
    page_set_free_start(buf, (uint16_t)(free_start + ACORNDB_SLOT_SIZE));
    page_set_free_end(buf, rec_offset);
    return ACORN_STATUS_OK;
}

/* 把指定槽位的 offset 字段改写为 0xFFFF，标记该记录已被删除 */
void page_mark_slot_dead(uint8_t *buf, uint16_t slot_idx) {
    if (buf == NULL) return;
    if (slot_idx >= page_num_slots(buf)) return;

    size_t pos = ACORNDB_PAGE_HEADER_SIZE + (size_t)slot_idx * ACORNDB_SLOT_SIZE;
    if (pos + ACORNDB_SLOT_SIZE > ACORNDB_PAGE_SIZE) return;
    acorn_write_u16(buf + pos, ACORNDB_SLOT_DEAD);
}
