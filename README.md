# AcornDB 学习性质的数据库程序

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
