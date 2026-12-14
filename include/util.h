/*
 * util.h
 * author: xy770
 * date:   2026-12-14
 *
 * 通用小工具：小端序读写、大小写无关比较、安全字符串拷贝。
 * 二进制文件读写统一走这些函数，避免结构体对齐问题。
 */

#ifndef UTIL_H
#define UTIL_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 小端序整数读取：从字节数组 p 中还原 16/32/64 位无符号整数 */
uint16_t acorn_read_u16(const uint8_t *p);
uint32_t acorn_read_u32(const uint8_t *p);
uint64_t acorn_read_u64(const uint8_t *p);

/* 小端序整数写入：把整数按小端序写入字节数组 p */
void acorn_write_u16(uint8_t *p, uint16_t v);
void acorn_write_u32(uint8_t *p, uint32_t v);
void acorn_write_u64(uint8_t *p, uint64_t v);

/* 有符号 32 位整数读写：借助 memcpy 规避符号位转换的实现相关问题 */
int32_t acorn_read_i32(const uint8_t *p);
void acorn_write_i32(uint8_t *p, int32_t v);

/* 大小写无关的字符串比较，返回值语义与 strcmp 相同 */
int acorn_strcasecmp(const char *a, const char *b);

/*
 * 安全字符串拷贝：
 * 最多复制 dst_size - 1 个字符，并保证以 '\0' 结尾。
 * 返回源字符串长度，调用方可用它判断是否发生了截断。
 */
size_t acorn_strlcpy(char *dst, size_t dst_size, const char *src);

#ifdef __cplusplus
}
#endif

#endif
