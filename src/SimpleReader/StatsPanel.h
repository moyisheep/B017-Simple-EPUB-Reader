#pragma once
// ============================================================================
// SimpleReader —— 「阅读统计」窗口对外接口
//
// 数据来源：ReadingRecorder 的 sqlite 统计库（只读访问）。
//   数据库目录与 AppBootstrap.cpp 中 ReadingRecorder 的初始化完全一致：
//     documents_dir() / g_cfg.appName / "data"
//     即「文档\Simple Reader\data\」下的 Books.db / Time.db / Settings.db。
//   表结构与字段单位详见 testdata/stats_report.md。
//
// 展示内容：
//   * 总阅读时长 / 今日阅读时长 / 连续阅读天数 / 本周合计 / 日均
//   * 近 7 日每日时长柱状图（Direct2D 自绘，带数值标签）
//   * 每本书累计时长 Top 10（占比条 + 累计时长 + 最后阅读相对时间）
//   * F2.5：「导出」按钮——当前数据另存为 Markdown 报告
//     （默认名 阅读统计-YYYYMMDD.md；标题 + 总览 + 近 7 日表格 + Top 10 表格，
//     UTF-8 + BOM，宽字符对话框/写文件保证中文路径与书名正常）
// 主题与 DPI：颜色全部取自 theme::current() token；字号/布局随窗口 DPI 缩放。
// ============================================================================

#include <windows.h>

// 打开「阅读统计」窗口。
//   * 幂等：窗口已存在时直接前置激活，不重复创建；
//   * 窗口关闭（点 X / Alt+F4）仅隐藏（WM_CLOSE -> SW_HIDE），下次调用复用；
//   * 帧率无关：打开时查询一次数据库，之后仅通过「刷新」按钮手动查询；
//     可见期间有一个 700ms 低频主题轮询定时器（隐藏时停止），仅比较
//     theme::id 决定是否换肤重绘。
//
// 参数 hParent：统计窗口的 Owner（一般传主窗口 g_hWnd），可为 nullptr。
void stats_show(HWND hParent);
