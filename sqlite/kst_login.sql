-- ============================================================================
-- KST 登录数据库 — 建表脚本
-- Qt 运行时由 DbManager 在首次启动时自动执行
-- ============================================================================

CREATE TABLE IF NOT EXISTS login (
    id       INTEGER PRIMARY KEY AUTOINCREMENT,
    username TEXT    NOT NULL UNIQUE,
    password TEXT    NOT NULL,
    role     TEXT    NOT NULL DEFAULT 'operator'
);

-- 默认管理员账号 (密码 123456)
INSERT OR IGNORE INTO login (id, username, password, role)
VALUES (1, 'admin', '123456', 'administrator');
