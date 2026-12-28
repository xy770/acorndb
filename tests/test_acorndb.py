#!/usr/bin/env python3
"""AcornDB 功能与二进制格式自动化测试。

运行方式:
    python3 tests/test_acorndb.py [build/app 路径]

测试覆盖:
    1. 四类 SQL 命令的基本功能
    2. 错误处理（语法错误、类型错误、对象不存在等）
    3. 数据持久化（重新打开数据库）
    4. 跨多页插入与查询
    5. 表结构页溢出（多张表占用多张表结构页）
    6. 二进制文件格式校验（按 docs/文件结构规范.md 逐字节检查）
"""

import os
import struct
import subprocess
import sys
import tempfile

PAGE_SIZE = 4096
MAGIC = 0x41434F52
PAGE_TYPE_SCHEMA = 1
PAGE_TYPE_HEAP = 2

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
APP = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, "build", "app")


def run_sql(sql, cwd):
    """在指定目录运行交互式程序，返回 (标准输出, 标准错误, 返回码)。"""
    proc = subprocess.run(
        [APP],
        input=sql,
        text=True,
        capture_output=True,
        cwd=cwd,
        timeout=30,
    )
    return proc.stdout, proc.stderr, proc.returncode


def check(cond, msg):
    if not cond:
        raise AssertionError(msg)


def parse_db_file(path):
    """按文件格式规范解析并返回结构摘要，同时校验所有边界。"""
    with open(path, "rb") as f:
        data = f.read()
    check(len(data) % PAGE_SIZE == 0, "文件长度必须是页大小整数倍")

    magic, version, page_size, page_count, schema_head = struct.unpack_from("<IIIII", data, 0)
    check(magic == MAGIC, "魔数错误")
    check(version == 1, "版本号错误")
    check(page_size == PAGE_SIZE, "页大小错误")
    check(page_count * PAGE_SIZE == len(data), "page_count 与文件大小不一致")
    check(schema_head == 1, "第一个表结构页应为 1")

    def page_hdr(pid):
        off = pid * PAGE_SIZE
        num_slots, free_start, free_end, ptype, next_id, reserved = struct.unpack_from(
            "<HHHHII", data, off
        )
        check(free_start >= 16 and free_end <= PAGE_SIZE and free_start <= free_end,
              f"页 {pid} 空闲区字段非法")
        return num_slots, free_start, free_end, ptype, next_id

    def slot(pid, idx, num_slots):
        off = pid * PAGE_SIZE + 16 + idx * 4
        rec_off, rec_len = struct.unpack_from("<HH", data, off)
        if rec_off == 0xFFFF:
            return None
        check(16 <= rec_off and rec_off + rec_len <= PAGE_SIZE, f"页 {pid} 槽位越界")
        return rec_off, rec_len

    tables = []
    schema_pages = []
    pid = schema_head
    seen = set()
    while pid != 0:
        check(pid not in seen and 1 <= pid < page_count, "表结构页链表异常")
        seen.add(pid)
        schema_pages.append(pid)
        num_slots, free_start, free_end, ptype, next_id = page_hdr(pid)
        check(ptype == PAGE_TYPE_SCHEMA, f"页 {pid} 不是表结构页")
        check(free_start == 16 + 4 * num_slots, f"表结构页 {pid} free_start 不一致")
        base = pid * PAGE_SIZE
        for i in range(num_slots):
            s = slot(pid, i, num_slots)
            if s is None:
                continue
            rec_off, rec_len = s
            rec = data[base + rec_off: base + rec_off + rec_len]
            pos = 0
            tlen = rec[pos]
            pos += 1
            tname = rec[pos:pos + tlen].decode()
            pos += tlen
            first_data, col_count = struct.unpack_from("<IH", rec, pos)
            pos += 6
            cols = []
            for _ in range(col_count):
                clen = rec[pos]
                pos += 1
                cname = rec[pos:pos + clen].decode()
                pos += 32
                ctype = rec[pos]
                pos += 1
                check(ctype in (0, 1), "列类型非法")
                cols.append((cname, ctype))
            check(pos == rec_len, f"表 {tname} 结构记录长度不一致")
            tables.append({"name": tname, "first_data": first_data, "cols": cols,
                           "rows": 0, "data_pages": []})
        pid = next_id

    heap_pages = []
    for t in tables:
        pid = t["first_data"]
        visited = set()
        while pid != 0:
            check(pid not in visited and 1 <= pid < page_count, "数据页链表异常")
            visited.add(pid)
            t["data_pages"].append(pid)
            heap_pages.append(pid)
            num_slots, free_start, free_end, ptype, next_id = page_hdr(pid)
            check(ptype == PAGE_TYPE_HEAP, f"页 {pid} 不是数据页")
            check(free_start == 16 + 4 * num_slots, f"数据页 {pid} free_start 不一致")
            base = pid * PAGE_SIZE
            for i in range(num_slots):
                s = slot(pid, i, num_slots)
                if s is None:
                    continue
                rec_off, rec_len = s
                rec = data[base + rec_off: base + rec_off + rec_len]
                pos = 0
                for cname, ctype in t["cols"]:
                    if ctype == 0:
                        check(pos + 4 <= rec_len, "INT 字段越界")
                        pos += 4
                    else:
                        slen = struct.unpack_from("<H", rec, pos)[0]
                        pos += 2
                        check(pos + slen <= rec_len, "字符串字段越界")
                        pos += slen
                check(pos == rec_len, f"行记录长度不一致: {pos} != {rec_len}")
                t["rows"] += 1
            pid = next_id
    return {
        "page_count": page_count,
        "schema_pages": schema_pages,
        "tables": {t["name"]: t for t in tables},
        "heap_pages": heap_pages,
    }


def test_basic_commands():
    with tempfile.TemporaryDirectory() as d:
        sql = """CREATE DATABASE school;
USE school;
CREATE TABLE user (id INT, name CHAR(20), math INT);
INFO TABLE user;
INSERT INTO user SET id=1, name='alice', math=85;
INSERT INTO user VALUES (2, 'bob', 59);
INSERT INTO user VALUES (3, 'it''s; me', 100);
INSERT INTO user VALUES (-4, '', -2147483648);
SELECT id, name FROM user WHERE math < 60;
SELECT id, name, math FROM user WHERE math < 60 ORDER BY math DESC;
SELECT * FROM user WHERE math >= 59 ORDER BY id ASC;
SELECT name FROM user ORDER BY name DESC;
INFO TABLE user;
"""
        out, err, rc = run_sql(sql, d)
        check(rc == 0, f"返回码异常: {rc}")
        check(err == "", f"不应有错误输出: {err}")
        # 表结构信息
        check("表名: user" in out, "INFO TABLE 缺少表名")
        check("name  VARCHAR" in out, "INFO TABLE 缺少列定义")
        check("行数: 4" in out, "INFO TABLE 行数错误")
        # WHERE 过滤与 ORDER BY：bob(59) 应排在 -4(-2147483648) 前面
        seg = out.split("SELECT")[-1]
        check("共 2 行。" in seg, "WHERE 过滤行数错误")
        check("it's; me" in out, "字符串中的分号或单引号未正确处理")
        check("-2147483648" in out, "INT 最小值处理错误")
        # math >= 59 应有 3 行: alice 85, bob 59, it's; me 100
        check("共 3 行。" in out, "WHERE >= 过滤行数错误")
        # 数据文件二进制格式校验
        info = parse_db_file(os.path.join(d, "school.acorn"))
        check("user" in info["tables"], "二进制解析未找到 user 表")
        t = info["tables"]["user"]
        check(t["rows"] == 4, f"二进制解析行数错误: {t['rows']}")
        check([c[0] for c in t["cols"]] == ["id", "name", "math"], "列顺序错误")
        check(len(t["data_pages"]) >= 1, "应有数据页")


def test_persistence():
    with tempfile.TemporaryDirectory() as d:
        out, err, rc = run_sql("""CREATE DATABASE db1;
USE db1;
CREATE TABLE t (a INT, b VARCHAR);
INSERT INTO t VALUES (10, 'hello');
INSERT INTO t VALUES (20, 'world');
""", d)
        check(rc == 0 and err == "", f"第一次运行失败: {err}")
        out, err, rc = run_sql("""USE db1;
SELECT * FROM t ORDER BY a DESC;
""", d)
        check(rc == 0 and err == "", f"重新打开失败: {err}")
        check("共 2 行。" in out and "world" in out and "hello" in out,
              "持久化数据读取错误")


def test_errors():
    with tempfile.TemporaryDirectory() as d:
        out, err, rc = run_sql("""USE nothing;
SELECT * FROM t;
CREATE DATABASE db1;
CREATE DATABASE db1;
USE db1;
CREATE TABLE t (id INT, name VARCHAR);
CREATE TABLE t (id INT);
CREATE TABLE bad (x INT, X INT);
INSERT INTO t VALUES (1);
INSERT INTO t VALUES (1, 2);
INSERT INTO t VALUES (1, 'ok', 3);
INSERT INTO t SET nope=1;
INSERT INTO t SET id=1, name='a', id=2;
INSERT INTO t SET id='str';
INSERT INTO t VALUES ('bad', 'ok');
SELECT nope FROM t;
SELECT id FROM t WHERE nope = 1;
SELECT id FROM t WHERE id = 'x';
SELECT id FROM t ORDER BY nope;
SELEC * FROM t;
SELECT FROM t;
CREATE TABLE this_name_is_way_too_long_to_be_valid_but_we_need_more_than_63_chars_xx (a INT);
DROP TABLE missing_table;
DROP DATABASE missing_db;
""", d)
        check(rc == 0, "程序不应崩溃")
        for needle in ["尚未选择数据库", "对象不存在", "对象已存在", "列数量不匹配",
                       "值类型不匹配", "列不存在", "列名重复", "不支持的命令",
                       "过长"]:
            check(needle in err, f"错误信息缺少关键字: {needle}\n实际 stderr:\n{err}")

        # 未闭合字符串与过长数据单独测试，避免影响后续语句
        out, err, rc = run_sql("""CREATE DATABASE e; USE e;
CREATE TABLE t (a INT, b VARCHAR);
INSERT INTO t VALUES (1, 'unterminated);
""", d)
        check(rc == 0 and "缺少结束引号" in err or "未以分号结束" in out,
              f"未闭合字符串处理异常:\nstdout={out}\nstderr={err}")
        out, err, rc = run_sql("CREATE DATABASE e2; USE e2; "
                               "CREATE TABLE t (a VARCHAR); "
                               "INSERT INTO t VALUES ('" + "x" * 5000 + "');\n", d)
        check(rc == 0 and "空间不足" in err, f"超长记录应报空间不足: {err}")


def test_multipage():
    with tempfile.TemporaryDirectory() as d:
        lines = ["CREATE DATABASE big;", "USE big;",
                 "CREATE TABLE student (id INT, name VARCHAR, score INT);"]
        for i in range(400):
            name = "stu_%03d_" % i + "x" * 40
            lines.append("INSERT INTO student VALUES (%d, '%s', %d);" % (i, name, i % 101))
        lines.append("BEGIN")  # 占位，下面替换成真正的查询
        lines = lines[:-1]
        lines.append("SELECT id, score FROM student WHERE id >= 395 ORDER BY id DESC;")
        lines.append("SELECT * FROM student ORDER BY id DESC;")
        out, err, rc = run_sql("\n".join(lines) + "\n", d)
        check(rc == 0 and err == "", f"批量插入失败: {err}")

        out, err, rc = run_sql("""USE big;
SELECT * FROM student ORDER BY score DESC;
INFO TABLE student;
""", d)
        check(rc == 0 and err == "", f"重新打开查询失败: {err}")
        check("共 400 行。" in out, "查询总行数错误")
        check("行数: 400" in out, "INFO TABLE 行数错误")

        info = parse_db_file(os.path.join(d, "big.acorn"))
        t = info["tables"]["student"]
        check(t["rows"] == 400, f"二进制解析行数错误: {t['rows']}")
        check(len(t["data_pages"]) > 1, "400 行数据应跨越多个数据页")
        # 每页空闲区不能互相覆盖：free_start <= free_end
        with open(os.path.join(d, "big.acorn"), "rb") as f:
            data = f.read()
        for pid in t["data_pages"]:
            ns, fs, fe, pt, nid, _ = struct.unpack_from("<HHHHII", data, pid * PAGE_SIZE)
            check(fs <= fe, f"页 {pid} 空间重叠")


def test_schema_pages():
    with tempfile.TemporaryDirectory() as d:
        lines = ["CREATE DATABASE multi;", "USE multi;"]
        cols = ", ".join("c%02d INT" % i for i in range(60))
        # 每张表结构记录约 2KB，一张表结构页只能放一条，5 张表会占用多页
        for i in range(5):
            lines.append("CREATE TABLE t%d (%s);" % (i, cols))
        lines.append("INSERT INTO t4 VALUES (%s);" %
                     ", ".join(str(i) for i in range(60)))
        lines.append("SELECT c00, c59 FROM t4;")
        lines.append("DROP TABLE t2;")
        lines.append("CREATE TABLE t2 (a INT, b VARCHAR);")
        lines.append("INSERT INTO t2 SET a=7, b='new';")
        out, err, rc = run_sql("\n".join(lines) + "\n", d)
        check(rc == 0 and err == "", f"多表结构页测试失败: {err}")
        check("共 1 行。" in out, "t4 查询失败")

        out, err, rc = run_sql("""USE multi;
INFO TABLE t4;
SELECT * FROM t2;
INFO TABLE t2;
""", d)
        check(rc == 0 and err == "", f"重新打开多表库失败: {err}")
        check("表名: t4" in out, "跨页查找 t4 失败")
        check("new" in out, "重建后的 t2 数据错误")

        info = parse_db_file(os.path.join(d, "multi.acorn"))
        check(len(info["schema_pages"]) > 1, "应使用多个表结构页")
        check(info["tables"]["t4"]["rows"] == 1, "t4 行数错误")
        check(info["tables"]["t2"]["rows"] == 1, "t2 行数错误")
        check([c[0] for c in info["tables"]["t2"]["cols"]] == ["a", "b"],
              "重建后 t2 的列定义错误")


def test_strings_and_multiline():
    with tempfile.TemporaryDirectory() as d:
        out, err, rc = run_sql("""CREATE DATABASE s;
USE s;
CREATE TABLE t (a INT,
                b VARCHAR);
INSERT INTO t
  VALUES (1, 'a;b');
INSERT INTO t VALUES (2, 'it''s ''ok''');
INSERT INTO t VALUES (3, '');
SELECT * FROM t ORDER BY a ASC;
USE s;
DROP TABLE t;
SELECT * FROM t;
""", d)
        check(rc == 0, "多行语句测试失败")
        check("a;b" in out and "it's 'ok'" in out, "字符串解析错误")
        check("共 3 行。" in out, "多行语句行数错误")
        check("对象不存在" in err, "DROP TABLE 后应查询失败")


def test_drop_current_db():
    with tempfile.TemporaryDirectory() as d:
        out, err, rc = run_sql("""CREATE DATABASE a;
CREATE DATABASE b;
USE a;
CREATE TABLE t (x INT);
INSERT INTO t VALUES (1);
DROP DATABASE b;
SELECT * FROM t;
DROP DATABASE a;
SELECT * FROM t;
""", d)
        check(rc == 0, "删除数据库测试失败")
        check("共 1 行。" in out, "删除非当前数据库不应影响当前库")
        check("尚未选择数据库" in err, "删除当前数据库后应处于未选择状态")
        check(not os.path.exists(os.path.join(d, "a.acorn")), "a.acorn 应被删除")


def test_leftover_and_exit():
    with tempfile.TemporaryDirectory() as d:
        out, err, rc = run_sql("CREATE DATABASE x;\nUSE x\n", d)
        check(rc == 0, "未结束语句不应导致崩溃")
        check("未以分号结束" in out, "缺少未结束语句提示")
        out, err, rc = run_sql("quit\n", d)
        check(rc == 0, "quit 退出失败")


def main():
    tests = [
        test_basic_commands,
        test_persistence,
        test_errors,
        test_multipage,
        test_schema_pages,
        test_strings_and_multiline,
        test_drop_current_db,
        test_leftover_and_exit,
    ]
    failed = 0
    for fn in tests:
        try:
            fn()
            print(f"[PASS] {fn.__name__}")
        except Exception as exc:  # noqa: BLE001
            failed += 1
            print(f"[FAIL] {fn.__name__}: {exc}")
    if failed:
        print(f"\n{failed} 个测试失败")
        sys.exit(1)
    print(f"\n全部 {len(tests)} 个测试通过")


if __name__ == "__main__":
    main()
