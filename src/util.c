/*
 * util.c
 * author: xy770
 * date:   2026-12-14
 *
 * 通用工具函数实现。所有多字节整数均按小端序逐字节拼接，
 * 这样在不同平台、不同编译器下生成的数据库文件格式完全一致。
 */

#include "util.h"

#include <string.h>

/*
 * ============================ 模块设计说明 ============================
 *
 * 一、为什么需要手工的字节序读写函数
 *
 * 直接把文件中的字节强转成 struct 指针再读字段会受编译器对齐规则、
 * 填充字节（padding）以及主机字节序影响。例如 32 位整数 0x41434F52
 * 在大端机器和小端机器上的内存布局不同，结构体也可能在 uint8_t 与
 * uint32_t 之间插入 3 字节填充，导致文件格式随平台变化。
 *
 * 本模块统一按"小端序、逐字节拼接"的方式读写：
 *
 *   数值 0x41434F52 的写入结果：
 *     p[0] = 0x52  最低有效字节
 *     p[1] = 0x4F
 *     p[2] = 0x43
 *     p[3] = 0x41  最高有效字节
 *
 * 读取时反向移位合并，写入时依次右移掩码。所有整数类型（含 64 位）
 * 都按同样规则处理，保证任何平台生成的 .acorn 文件都能互相打开。
 *
 * 二、有符号整数转换
 *
 * 将 uint32_t 直接强转成 int32_t 在超出范围时属于实现定义行为，
 * 因此读写有符号整数时先用 memcpy 复制位模式，再按无符号数进行
 * 字节序转换。"alice" 等字符串不做任何转换，直接逐字节拷贝。
 *
 * 三、字符串工具
 *
 * acorn_strcasecmp 只处理 ASCII 字母的大小写转换，用于 SQL 关键字、
 * 表名、列名的比较，不依赖 locale，结果稳定可预测。
 *
 * acorn_strlcpy 与 BSD strlcpy 语义一致：总是保证目标缓冲区以 '\0'
 * 结尾（dst_size > 0 时），返回源字符串长度，调用方可用返回值 > dst_size-1
 * 判断是否需要提示截断。本项目在拷贝已由解析器校验过长度的名称时使用它。
 */

/* 读取 16 位无符号整数（小端序：低字节在前） */
uint16_t acorn_read_u16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

/* 读取 32 位无符号整数（小端序） */
uint32_t acorn_read_u32(const uint8_t *p) {
    return (uint32_t)p[0]
         | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16)
         | ((uint32_t)p[3] << 24);
}

/* 读取 64 位无符号整数（小端序） */
uint64_t acorn_read_u64(const uint8_t *p) {
    uint64_t v = 0;
    for (int i = 7; i >= 0; --i) {
        v = (v << 8) | (uint64_t)p[i];
    }
    return v;
}

/* 写入 16 位无符号整数（小端序） */
void acorn_write_u16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

/* 写入 32 位无符号整数（小端序） */
void acorn_write_u32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

/* 写入 64 位无符号整数（小端序） */
void acorn_write_u64(uint8_t *p, uint64_t v) {
    for (int i = 0; i < 8; ++i) {
        p[i] = (uint8_t)((v >> (8 * i)) & 0xFFu);
    }
}

/* 读取有符号 32 位整数：先按位还原再拷贝到有符号变量中 */
int32_t acorn_read_i32(const uint8_t *p) {
    uint32_t u = acorn_read_u32(p);
    int32_t v = 0;
    memcpy(&v, &u, sizeof(v));
    return v;
}

/* 写入有符号 32 位整数：先拷贝成无符号位模式再写出 */
void acorn_write_i32(uint8_t *p, int32_t v) {
    uint32_t u = 0;
    memcpy(&u, &v, sizeof(u));
    acorn_write_u32(p, u);
}

/* 大小写无关比较：逐个字符转小写后比较，遇到结束符停止 */
int acorn_strcasecmp(const char *a, const char *b) {
    const unsigned char *pa = (const unsigned char *)a;
    const unsigned char *pb = (const unsigned char *)b;

    while (*pa != '\0' && *pb != '\0') {
        unsigned char ca = *pa;
        unsigned char cb = *pb;
        if (ca >= 'A' && ca <= 'Z') ca = (unsigned char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (unsigned char)(cb - 'A' + 'a');
        if (ca != cb) return (int)ca - (int)cb;
        ++pa;
        ++pb;
    }
    return (int)*pa - (int)*pb;
}

/* 安全拷贝字符串，总是补 '\0'，返回源串长度供调用方检测截断 */
size_t acorn_strlcpy(char *dst, size_t dst_size, const char *src) {
    size_t src_len = strlen(src);
    if (dst_size == 0) return src_len;

    size_t copy_len = src_len;
    if (copy_len >= dst_size) copy_len = dst_size - 1;
    if (copy_len > 0) memcpy(dst, src, copy_len);
    dst[copy_len] = '\0';
    return src_len;
}
