
    // P5 冒烟钩子：统计对话框 / 偏好对话框 / 无头 CSV 落盘（独立 SR_SETTINGS_DIR 隔离）。
    // 单个 dy 的重复处理器，既永远拿不到文件，又让「只写一个数字」的含义在两次排查里
    // 被解释成两种东西（D5 误报即由此而来），已删除。
    // 脚注就地预览验收脚本（见文件内 FootnoteScript 注释）。
    footnote_script_step(dir);
    imgview_script_step(dir);
