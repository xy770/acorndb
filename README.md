# AcornDB 学习性质的数据库程序

一个用 C11 编写的交互式微型数据库，实现了数据库/表管理、数据插入与条件查询，
数据以自定义的 4KB 分页二进制格式持久化到 `.acorn` 文件中。

## 编译与运行

```bash
make              # 生成 build/app
make run          # 编译并启动交互式终端
make clean        # 清理构建产物

# 非交互式执行 SQL 脚本
printf "CREATE DATABASE school; USE school;\nCREATE TABLE user (id INT, name CHAR(20), math INT);\nINSERT INTO user SET id=1, name='alice', math=85;\nSELECT * FROM user;\n" | ./build/app
```

## 自动化测试

```bash
make && python3 tests/test_acorndb.py
```

测试覆盖基本 SQL 命令、错误处理、持久化、跨多页数据、多张表结构页以及二进制文件格式校验。

## 目录结构

| 路径 | 说明 |
| :--- | :--- |
| `include/status.h`, `src/status.c` | 统一状态码与错误描述 |
| `include/util.h`, `src/util.c` | 小端序读写、大小写无关比较、安全字符串拷贝 |
| `include/pager.h`, `src/pager.c` | 页缓存管理、文件读写、页内记录插入 |
| `include/schema.h`, `src/schema.c` | 表结构编码/解码与表结构页链表 |
| `include/row.h`, `src/row.c` | 行记录编解码与值比较 |
| `include/table.h`, `src/table.c` | 堆数据页链表、插入与全表扫描 |
| `include/parser.h`, `src/parser.c` | SQL 词法分析与语法分析 |
| `include/db.h`, `src/db.c` | 数据库会话与文件管理 |
| `include/exec.h`, `src/exec.c` | SQL 执行器与结果输出 |
| `src/main.c` | 交互式命令行入口 |
| `docs/文件结构规范.md` | 二进制文件格式规范 |
| `docs/实验报告.md` | 综合题目实验报告 |

## 支持的命令

AcornDB 的命令分为以下四类。在交互式终端中，所有 SQL 语句均需以分号 `;` 结尾。

### 1. 数据库操作 (Database)
用于管理数据库实例。

**语法：**
```sql
CREATE DATABASE <db_name>;
DROP DATABASE <db_name>;
USE <db_name>;
```
* `<db_name>`：数据库名称（字符串）。

**示例：**
```text
acorn> CREATE DATABASE school;
acorn> USE school;
```

### 2. 表操作 (Table)
用于管理数据表结构。

**语法：**
```sql
CREATE TABLE <table_name> (<col_name> <type>, ...);
DROP TABLE <table_name>;
INFO TABLE <table_name>;
```
* `<table_name>`：表名。
* `<col_name> <type>`：列名及数据类型（例如 `id INT`，`name CHAR(32)`）。

**示例：**
```text
acorn> CREATE TABLE user (id INT, name CHAR(20), math INT);
acorn> INFO TABLE user;
```

### 3. 数据写入 (Insert)
向表中插入数据。AcornDB 支持 `VALUES` 和 `SET` 两种语法。

**语法：**
```sql
-- 语法一：标准 SQL
INSERT INTO <table_name> VALUES (<val1>, <val2>, ...);

-- 语法二：键值对形式
INSERT INTO <table_name> SET <col_name>=<value>, ...;
```

**示例：**
```text
acorn> INSERT INTO user SET id=1, name='alice', math=85;
```

### 4. 数据查询 (Select)
从表中查询数据，支持条件过滤和排序。

**语法：**
```sql
SELECT <col1>, <col2> FROM <table_name> 
[WHERE <condition>] 
[ORDER BY <col_name> [ASC|DESC]];
```
* `[ ]` 表示可选参数。
* `<condition>`：条件表达式（如 `math < 60`）。

**示例：**
```sql
-- 查询数学不及格的学生
SELECT id, name FROM user WHERE math < 60;

-- 查询数学不及格的学生并按分数降序排列
SELECT id, name, math FROM user WHERE math < 60 ORDER BY math DESC;
```

## 作者

| 姓名 | 学号 |
| :--- | :--- |
| Mao | 26039100151 |
| xy770 | 26030180001 |
| MiKasazx | 26009300076 |
