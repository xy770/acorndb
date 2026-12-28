/*
 * exec.c
 * author: xy770
 * date:   2026-12-28
 *
 * SQL 执行器实现：
 *  - 数据库操作：CREATE/DROP/USE
 *  - 表操作：CREATE TABLE / DROP TABLE / INFO TABLE
 *  - 数据写入：INSERT VALUES / INSERT SET
 *  - 数据查询：SELECT ... [WHERE ...] [ORDER BY ...]
 */

#include "exec.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "table.h"
#include "util.h"

/*
 * ============================ 模块设计说明 ============================
 *
 * 一、职责划分
 *
 * parser.c 负责把 SQL 文本变成 Statement 结构体；
 * exec.c 负责把 Statement 作用到当前 DbSession 上，并输出结果。
 * 执行阶段才进行语义检查，包括：
 *   - 当前是否已选择数据库（否则返回 NO_DB）
 *   - 数据库/表/列是否存在（否则返回 NOT_FOUND / COLUMN_NOT_FOUND）
 *   - 表名、列名是否重复（否则返回 EXISTS / DUPLICATE_COLUMN）
 *   - 值的数量、类型是否与表结构匹配（否则返回 COLUMN_COUNT / TYPE_ERR）
 *   - 单条记录能否放进一个数据页（否则返回 NO_SPACE）
 *
 * 二、各类语句的执行流程
 *
 * 1. CREATE DATABASE <name>
 *      -> db_create：检查同名文件是否存在，不存在则新建 .acorn 文件。
 *      创建成功后不会自动切换当前数据库，需要再执行 USE。
 *
 * 2. DROP DATABASE <name>
 *      -> db_drop：如果删除的是当前打开的数据库，先 flush 并关闭会话，
 *      再删除磁盘文件；其他数据库不受影响。
 *
 * 3. USE <name>
 *      -> db_use：先打开目标文件并校验格式，成功后再替换当前 Pager，
 *      这样打开失败时原会话不会被破坏。
 *
 * 4. CREATE TABLE <name> (...)
 *      把 CreateColDef 转换为 TableSchema：
 *        - 检查同一张表内列名不能重复（大小写无关）
 *        - 逐列拷贝列名和类型
 *        - 调用 table_create 写入表结构页
 *
 * 5. DROP TABLE <name>
 *      -> table_drop：找到表结构记录并把槽位标记为死槽。
 *      该表的旧数据页暂时保留在文件中不再被引用（学习型数据库简化处理）。
 *
 * 6. INFO TABLE <name>
 *      查找表结构，打印表名、各列名称/类型、首个数据页页号以及行数。
 *      行数通过 table_count_rows 全表扫描统计。
 *
 * 7. INSERT INTO <table> VALUES (...)
 *      要求值的数量与列数完全相等，且每个值的类型与列类型一致；
 *      按列顺序编码成一条记录后插入堆表。
 *
 * 8. INSERT INTO <table> SET col=val, ...
 *      先把所有列初始化为默认值（INT 为 0，VARCHAR 为空串），
 *      再按 SET 列表逐个覆盖；未指定的列保持默认值。
 *      这样既支持完整赋值，也允许只写部分列。
 *
 * 9. SELECT ... FROM ... [WHERE ...] [ORDER BY ...]
 *      执行分为六个步骤：
 *        (1) 把输出的列名解析成列下标数组 out_cols
 *        (2) 解析 WHERE 列、ORDER BY 列的下标并检查类型
 *        (3) 使用 TableIter 全表扫描，按 WHERE 条件过滤，
 *            把命中的记录复制到动态数组 rows 中
 *        (4) 若指定 ORDER BY，用稳定插入排序按排序列排序
 *        (5) 计算每一列的输出宽度（列名与所有单元格的最大长度）
 *        (6) 按 MySQL 风格的表格形式输出，最后打印总行数
 *
 * 三、查询结果集的内存管理
 *
 * 扫描迭代器返回的记录指针指向页缓存内部，不能在排序或多次输出时
 * 长期依赖；因此命中的记录会 malloc 一份拷贝放入 RowEntry 数组。
 * RowEntry 的排序列值 key 中的字符串指针指向该行拷贝内部，排序时
 * 移动整个 RowEntry 结构体不会使指针失效。所有拷贝在查询结束后由
 * free_rows 统一释放；中途任何失败路径也会先释放再返回。
 *
 * 四、输出格式
 *
 * SELECT 输出采用类似 MySQL 的表格：
 *
 *   +----+-------+
 *   | id | name  |
 *   +----+-------+
 *   | 1  | alice |
 *   +----+-------+
 *   共 1 行。
 *
 * 列宽由列名和该列所有单元格的最大字符数决定；INT 用 "%d" 格式化，
 * VARCHAR 使用长度精度输出（因为记录中的字符串不保证以 '\0' 结尾）。
 *
 * 五、错误信息的展示策略
 *
 * exec 层只在成功时打印"查询成功: ..."等结果信息；
 * 失败时返回 AcornStatus，由 main.c 统一打印 "错误: <状态描述>"。
 * 这样错误信息格式一致，也避免同一错误在不同层被重复打印。
 *
 * 六、边界情况说明
 *
 * 1. 空表查询
 *    SELECT 仍会打印表头和边框，最后输出"共 0 行。"，不会访问空结果集。
 *
 * 2. 重复选择列与 SELECT *
 *    SELECT name, name FROM user 允许重复输出同一列；
 *    SELECT * 按表结构顺序输出全部列，列下标数组长度不超过 64。
 *
 * 3. WHERE 条件中的类型
 *    条件值必须是解析器识别出的常量：INT 列只能与整数比较，VARCHAR 列
 *    只能与字符串比较，否则在扫描前就返回 TYPE_ERR，避免运行期类型混乱。
 *
 * 4. 排序列
 *    ORDER BY 可以不出现在 SELECT 列列表中；排序列只需存在于表结构里。
 *    排序使用插入排序，对少量到几百行数据足够快，并且是稳定排序，
 *    相同键值的行保持插入顺序。
 *
 * 5. 插入时列默认值
 *    INSERT ... SET 未指定的列填充默认值（INT 0、VARCHAR 空串），
 *    这一点在测试中也有覆盖；插入值数量不匹配或类型错误均拒绝插入。
 *
 * 6. 大字符串与记录上限
 *    单列字符串很长时，row_encode 可能在 4096 字节缓冲区内就返回
 *    NO_SPACE；即使编码成功但超过 4076 字节可用空间，encode_and_insert
 *    也会再次检查并返回 NO_SPACE，保证页内插入不会越界。
 *
 * 7. 删除表后再次查询
 *    DROP TABLE 标记死槽后，schema_find_table 找不到该表，后续查询
 *    返回 NOT_FOUND；如果重新创建同名表，会生成新的表结构记录。
 */

/* 在表结构中按列名查找列下标（大小写无关），找不到返回 -1 */
static int find_column(const TableSchema *ts, const char *name) {
    for (uint16_t i = 0; i < ts->col_count; ++i) {
        if (acorn_strcasecmp(ts->columns[i].name, name) == 0) {
            return (int)i;
        }
    }
    return -1;
}

/* 查找表：把表不存在统一转换为 ACORN_STATUS_NOT_FOUND */
static AcornStatus lookup_table(DbSession *sess, const char *name,
                                TableSchema *out) {
    bool found = false;
    AcornStatus st = schema_find_table(&sess->pager, name, out, &found);
    if (st != ACORN_STATUS_OK) return st;
    return found ? ACORN_STATUS_OK : ACORN_STATUS_NOT_FOUND;
}

/* ---------- 创建表 ---------- */
static AcornStatus exec_create_table(DbSession *sess, const Statement *stmt) {
    if (!sess->has_db) return ACORN_STATUS_NO_DB;

    TableSchema ts;
    schema_init(&ts);
    acorn_strlcpy(ts.name, sizeof(ts.name), stmt->table_name);
    ts.first_data_page_id = ACORNDB_PAGE_NIL;
    ts.col_count = stmt->create_col_count;

    for (uint16_t i = 0; i < stmt->create_col_count; ++i) {
        /* 检查同一张表内列名是否重复 */
        for (uint16_t j = 0; j < i; ++j) {
            if (acorn_strcasecmp(stmt->create_cols[i].name,
                                 stmt->create_cols[j].name) == 0) {
                return ACORN_STATUS_DUPLICATE_COLUMN;
            }
        }
        acorn_strlcpy(ts.columns[i].name, sizeof(ts.columns[i].name),
                      stmt->create_cols[i].name);
        ts.columns[i].type = stmt->create_cols[i].type;
    }

    AcornStatus st = table_create(&sess->pager, &ts);
    if (st == ACORN_STATUS_OK) {
        printf("查询成功: 表 '%s' 已创建。\n", ts.name);
    }
    return st;
}

/* ---------- 把一行值编码后插入表中 ---------- */
static AcornStatus encode_and_insert(DbSession *sess, const TableSchema *ts,
                                     const AcornValue *vals) {
    uint8_t rec[ACORNDB_PAGE_SIZE];
    size_t rec_len = 0;

    AcornStatus st = row_encode(ts, vals, rec, sizeof(rec), &rec_len);
    if (st != ACORN_STATUS_OK) return st;
    if (rec_len > ACORNDB_PAGE_SIZE - ACORNDB_PAGE_HEADER_SIZE - ACORNDB_SLOT_SIZE) {
        return ACORN_STATUS_NO_SPACE;
    }

    st = table_insert(&sess->pager, ts, rec, (uint16_t)rec_len);
    if (st == ACORN_STATUS_OK) {
        printf("查询成功: 插入 1 行。\n");
    }
    return st;
}

/* ---------- INSERT INTO ... VALUES (...) ---------- */
static AcornStatus exec_insert_values(DbSession *sess, const Statement *stmt) {
    if (!sess->has_db) return ACORN_STATUS_NO_DB;

    TableSchema ts;
    AcornStatus st = lookup_table(sess, stmt->table_name, &ts);
    if (st != ACORN_STATUS_OK) return st;

    if (stmt->insert_value_count != ts.col_count) {
        return ACORN_STATUS_COLUMN_COUNT;
    }
    for (uint16_t i = 0; i < ts.col_count; ++i) {
        if (stmt->insert_values[i].type != ts.columns[i].type) {
            return ACORN_STATUS_TYPE_ERR;
        }
    }
    return encode_and_insert(sess, &ts, stmt->insert_values);
}

/* ---------- INSERT INTO ... SET col=value, ... ---------- */
static AcornStatus exec_insert_set(DbSession *sess, const Statement *stmt) {
    if (!sess->has_db) return ACORN_STATUS_NO_DB;

    TableSchema ts;
    AcornStatus st = lookup_table(sess, stmt->table_name, &ts);
    if (st != ACORN_STATUS_OK) return st;
    if (stmt->assign_count == 0) return ACORN_STATUS_INVALID_ARG;

    AcornValue vals[ACORN_MAX_COLS];
    bool assigned[ACORN_MAX_COLS];
    memset(vals, 0, sizeof(vals));
    memset(assigned, 0, sizeof(assigned));

    /* 未在 SET 中出现的列使用默认值：INT 为 0，VARCHAR 为空字符串 */
    for (uint16_t i = 0; i < ts.col_count; ++i) {
        vals[i].type = ts.columns[i].type;
        if (ts.columns[i].type == ACORN_TYPE_INT) {
            vals[i].int_val = 0;
            vals[i].str_val = NULL;
            vals[i].str_len = 0;
        } else {
            vals[i].int_val = 0;
            vals[i].str_val = (char *)"";
            vals[i].str_len = 0;
        }
    }

    for (uint16_t i = 0; i < stmt->assign_count; ++i) {
        const SetAssign *as = &stmt->assigns[i];
        int idx = find_column(&ts, as->col_name);
        if (idx < 0) return ACORN_STATUS_COLUMN_NOT_FOUND;
        if (assigned[idx]) return ACORN_STATUS_DUPLICATE_COLUMN;
        if (as->value.type != ts.columns[idx].type) return ACORN_STATUS_TYPE_ERR;

        /* 浅拷贝即可：字符串内存归 Statement 所有，在编码完成前一直有效 */
        vals[idx] = as->value;
        assigned[idx] = true;
    }

    return encode_and_insert(sess, &ts, vals);
}

/* ---------- SELECT 结果集条目 ---------- */
typedef struct {
    uint8_t *data;  /* 复制出来的记录字节 */
    uint16_t len;   /* 记录长度 */
    AcornValue key; /* 排序列的值，字符串指向 data 内部 */
} RowEntry;

/* 释放结果集中所有记录内存 */
static void free_rows(RowEntry *rows, size_t count) {
    if (rows == NULL) return;
    for (size_t i = 0; i < count; ++i) {
        free(rows[i].data);
    }
    free(rows);
}

/* 根据比较运算符判断 lhs 与 rhs 是否满足条件 */
static bool compare_match(const AcornValue *lhs, CompareOp op, const AcornValue *rhs) {
    int c = row_compare_values(lhs, rhs);
    switch (op) {
    case CMP_EQ: return c == 0;
    case CMP_NE: return c != 0;
    case CMP_LT: return c < 0;
    case CMP_LE: return c <= 0;
    case CMP_GT: return c > 0;
    case CMP_GE: return c >= 0;
    default:     return false;
    }
}

/* 对结果集按排序列做稳定的插入排序，desc 为真时降序 */
static void sort_rows(RowEntry *rows, size_t count, bool desc) {
    for (size_t i = 1; i < count; ++i) {
        RowEntry tmp = rows[i];
        size_t j = i;
        while (j > 0) {
            int c = row_compare_values(&rows[j - 1].key, &tmp.key);
            if (desc) c = -c;
            if (c <= 0) break;
            rows[j] = rows[j - 1];
            --j;
        }
        rows[j] = tmp;
    }
}

/* 打印表格的横向分隔线，例如 +----+-------+ */
static void print_border(const size_t *widths, uint16_t count) {
    putchar('+');
    for (uint16_t i = 0; i < count; ++i) {
        for (size_t k = 0; k < widths[i] + 2; ++k) putchar('-');
        putchar('+');
    }
    putchar('\n');
}

/* 把字段值格式化为字符串；INT 写入临时缓冲，VARCHAR 直接返回指针 */
static const char *format_value(const AcornValue *v, char *tmp, size_t tmp_size,
                                int *out_len) {
    if (v->type == ACORN_TYPE_INT) {
        int n = snprintf(tmp, tmp_size, "%d", v->int_val);
        *out_len = (n > 0) ? n : 0;
        return tmp;
    }
    *out_len = (int)v->str_len;
    return (v->str_val != NULL) ? v->str_val : "";
}

/* ---------- SELECT ---------- */
static AcornStatus exec_select(DbSession *sess, const Statement *stmt) {
    if (!sess->has_db) return ACORN_STATUS_NO_DB;

    TableSchema ts;
    AcornStatus st = lookup_table(sess, stmt->table_name, &ts);
    if (st != ACORN_STATUS_OK) return st;

    /* 1. 解析要输出的列下标列表 */
    int out_cols[ACORN_MAX_COLS];
    uint16_t out_count = 0;
    if (stmt->select_all) {
        out_count = ts.col_count;
        for (uint16_t i = 0; i < ts.col_count; ++i) out_cols[i] = (int)i;
    } else {
        for (uint16_t i = 0; i < stmt->select_col_count; ++i) {
            int idx = find_column(&ts, stmt->select_cols[i]);
            if (idx < 0) return ACORN_STATUS_COLUMN_NOT_FOUND;
            out_cols[out_count++] = idx;
        }
    }

    /* 2. 解析 WHERE / ORDER BY 涉及的列 */
    int where_idx = -1;
    if (stmt->has_where) {
        where_idx = find_column(&ts, stmt->where.col_name);
        if (where_idx < 0) return ACORN_STATUS_COLUMN_NOT_FOUND;
        if (stmt->where.value.type != ts.columns[where_idx].type) {
            return ACORN_STATUS_TYPE_ERR;
        }
    }
    int order_idx = -1;
    if (stmt->has_order) {
        order_idx = find_column(&ts, stmt->order_col);
        if (order_idx < 0) return ACORN_STATUS_COLUMN_NOT_FOUND;
    }

    /* 3. 全表扫描，过滤并复制满足条件的记录 */
    RowEntry *rows = NULL;
    size_t row_count = 0;
    size_t row_cap = 0;

    TableIter it;
    table_iter_init(&it, &sess->pager, &ts);
    uint16_t rec_len = 0;
    const uint8_t *rec = NULL;
    while ((rec = table_iter_next(&it, &rec_len)) != NULL) {
        st = row_validate(rec, rec_len, &ts);
        if (st != ACORN_STATUS_OK) {
            free_rows(rows, row_count);
            return st;
        }

        /* WHERE 过滤：取出条件列的值进行比较 */
        if (where_idx >= 0) {
            AcornValue rv;
            st = row_get_value(rec, rec_len, &ts, (uint16_t)where_idx, &rv);
            if (st != ACORN_STATUS_OK) {
                free_rows(rows, row_count);
                return st;
            }
            if (!compare_match(&rv, stmt->where.op, &stmt->where.value)) continue;
        }

        /* 扩容结果集数组 */
        if (row_count == row_cap) {
            size_t new_cap = (row_cap == 0) ? 16 : row_cap * 2;
            RowEntry *nr = (RowEntry *)realloc(rows, new_cap * sizeof(RowEntry));
            if (nr == NULL) {
                free_rows(rows, row_count);
                return ACORN_STATUS_IO_ERR;
            }
            rows = nr;
            row_cap = new_cap;
        }
        uint8_t *copy = (uint8_t *)malloc(rec_len > 0 ? rec_len : 1);
        if (copy == NULL) {
            free_rows(rows, row_count);
            return ACORN_STATUS_IO_ERR;
        }
        memcpy(copy, rec, rec_len);

        rows[row_count].data = copy;
        rows[row_count].len = rec_len;
        memset(&rows[row_count].key, 0, sizeof(AcornValue));
        if (order_idx >= 0) {
            st = row_get_value(copy, rec_len, &ts, (uint16_t)order_idx,
                               &rows[row_count].key);
            if (st != ACORN_STATUS_OK) {
                free(copy);
                free_rows(rows, row_count);
                return st;
            }
        }
        row_count++;
    }

    /* 4. 如果需要排序，按排序列对结果集排序 */
    if (order_idx >= 0 && row_count > 1) {
        sort_rows(rows, row_count, stmt->order_desc);
    }

    /* 5. 计算每列显示宽度：取列名与所有单元格的最大长度 */
    size_t widths[ACORN_MAX_COLS];
    for (uint16_t c = 0; c < out_count; ++c) {
        const ColumnDef *col = &ts.columns[out_cols[c]];
        widths[c] = strlen(col->name);
    }
    for (size_t r = 0; r < row_count; ++r) {
        for (uint16_t c = 0; c < out_count; ++c) {
            AcornValue v;
            st = row_get_value(rows[r].data, rows[r].len, &ts,
                               (uint16_t)out_cols[c], &v);
            if (st != ACORN_STATUS_OK) {
                free_rows(rows, row_count);
                return st;
            }
            char tmp[32];
            int n = 0;
            format_value(&v, tmp, sizeof(tmp), &n);
            size_t w = (n > 0) ? (size_t)n : 0;
            if (w > widths[c]) widths[c] = w;
        }
    }

    /* 6. 输出表格：边框 + 表头 + 数据行 */
    print_border(widths, out_count);
    putchar('|');
    for (uint16_t c = 0; c < out_count; ++c) {
        printf(" %-*s |", (int)widths[c], ts.columns[out_cols[c]].name);
    }
    putchar('\n');
    print_border(widths, out_count);

    for (size_t r = 0; r < row_count; ++r) {
        putchar('|');
        for (uint16_t c = 0; c < out_count; ++c) {
            AcornValue v;
            st = row_get_value(rows[r].data, rows[r].len, &ts,
                               (uint16_t)out_cols[c], &v);
            if (st != ACORN_STATUS_OK) {
                free_rows(rows, row_count);
                return st;
            }
            char tmp[32];
            int n = 0;
            const char *text = format_value(&v, tmp, sizeof(tmp), &n);
            /* 使用精度 n：记录中的字符串不以 '\0' 结尾，不能直接按 %s 输出 */
            printf(" %-*.*s |", (int)widths[c], n, text);
        }
        putchar('\n');
    }
    print_border(widths, out_count);
    printf("共 %zu 行。\n", row_count);

    free_rows(rows, row_count);
    return ACORN_STATUS_OK;
}

/* ---------- INFO TABLE ---------- */
static AcornStatus exec_info_table(DbSession *sess, const Statement *stmt) {
    if (!sess->has_db) return ACORN_STATUS_NO_DB;

    TableSchema ts;
    AcornStatus st = lookup_table(sess, stmt->table_name, &ts);
    if (st != ACORN_STATUS_OK) return st;

    size_t width = 0;
    for (uint16_t i = 0; i < ts.col_count; ++i) {
        size_t len = strlen(ts.columns[i].name);
        if (len > width) width = len;
    }

    printf("表名: %s\n", ts.name);
    printf("列定义:\n");
    for (uint16_t i = 0; i < ts.col_count; ++i) {
        printf("  %-*s  %s\n", (int)width, ts.columns[i].name,
               acorn_type_name(ts.columns[i].type));
    }
    printf("首个数据页: %u\n", ts.first_data_page_id);
    printf("行数: %llu\n",
           (unsigned long long)table_count_rows(&sess->pager, &ts));
    return ACORN_STATUS_OK;
}

/*
 * 执行入口：按语句类型分发到具体处理函数。
 * 各处理函数只在成功时打印结果，错误由上层根据返回状态统一展示。
 */
AcornStatus exec_statement(DbSession *sess, const Statement *stmt) {
    if (sess == NULL || stmt == NULL) return ACORN_STATUS_INVALID_ARG;

    switch (stmt->type) {
    case STMT_CREATE_DATABASE: {
        AcornStatus st = db_create(sess, stmt->db_name);
        if (st == ACORN_STATUS_OK) {
            printf("查询成功: 数据库 '%s' 已创建。\n", stmt->db_name);
        }
        return st;
    }
    case STMT_DROP_DATABASE: {
        AcornStatus st = db_drop(sess, stmt->db_name);
        if (st == ACORN_STATUS_OK) {
            printf("查询成功: 数据库 '%s' 已删除。\n", stmt->db_name);
        }
        return st;
    }
    case STMT_USE_DATABASE: {
        AcornStatus st = db_use(sess, stmt->db_name);
        if (st == ACORN_STATUS_OK) {
            printf("数据库已切换为 '%s'。\n", stmt->db_name);
        }
        return st;
    }
    case STMT_CREATE_TABLE:
        return exec_create_table(sess, stmt);
    case STMT_DROP_TABLE: {
        if (!sess->has_db) return ACORN_STATUS_NO_DB;
        AcornStatus st = table_drop(&sess->pager, stmt->table_name);
        if (st == ACORN_STATUS_OK) {
            printf("查询成功: 表 '%s' 已删除。\n", stmt->table_name);
        }
        return st;
    }
    case STMT_INFO_TABLE:
        return exec_info_table(sess, stmt);
    case STMT_INSERT_VALUES:
        return exec_insert_values(sess, stmt);
    case STMT_INSERT_SET:
        return exec_insert_set(sess, stmt);
    case STMT_SELECT:
        return exec_select(sess, stmt);
    default:
        return ACORN_STATUS_INVALID_ARG;
    }
}
