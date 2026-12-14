/*
 * status.c
 * author: xy770
 * date:   2026-12-14
 *
 * 状态码与可读文本之间的映射。
 */

#include "status.h"

/*
 * 状态码统一约定：
 *   - 0 表示成功；
 *   - 1..13 表示不同类型的失败，便于调用方区分错误并做不同处理；
 *   - 每个状态码都有唯一的中文描述，交互终端直接展示该描述；
 *   - 新增状态码时需要同步更新 status.h 与下面的 switch。
 *
 * 之所以不直接在各层打印错误，是为了保持模块可复用：
 * 例如测试程序可以调用 schema_create_table 并根据 EXISTS 判断重名，
 * 而不必解析输出文本。
 */

/* 根据状态码返回对应的中文说明，未知状态返回兜底文本 */
const char *acorn_status_str(AcornStatus status) {
    switch (status) {
    case ACORN_STATUS_OK:               return "成功";
    case ACORN_STATUS_IO_ERR:           return "文件读写错误";
    case ACORN_STATUS_INVALID_ARG:      return "参数无效";
    case ACORN_STATUS_CORRUPT:          return "数据文件已损坏";
    case ACORN_STATUS_EXISTS:           return "对象已存在";
    case ACORN_STATUS_NOT_FOUND:        return "对象不存在";
    case ACORN_STATUS_NO_SPACE:         return "空间不足";
    case ACORN_STATUS_NO_DB:            return "尚未选择数据库";
    case ACORN_STATUS_TYPE_ERR:         return "值类型不匹配";
    case ACORN_STATUS_SYNTAX_ERR:       return "语法错误";
    case ACORN_STATUS_TOO_LONG:         return "名称或数据过长";
    case ACORN_STATUS_COLUMN_COUNT:     return "列数量不匹配";
    case ACORN_STATUS_COLUMN_NOT_FOUND: return "列不存在";
    case ACORN_STATUS_DUPLICATE_COLUMN: return "列名重复";
    default:                            return "未知错误";
    }
}
