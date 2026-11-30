// LocaleFallback.h —— 启动期 locale 回退中性层（纯标准库，零 wx / 平台依赖）。
//
// 背景：Linux 用户环境只生成 C / C.utf8 / POSIX，但 LANG 指向未生成的
// en_US.UTF-8 时，setlocale(LC_ALL, "") 返回 NULL；wxLocale::Init 内部据此
// 弹阻塞式模态警告框，挡住整个 GUI。本模块在标准库层判定默认 locale 是否可用，
// 不可用时从候选列表挑首个可用 locale，供启动序在 Init 之前回退环境变量。
#pragma once

#include <string>
#include <vector>

namespace srlocale {

// 默认（继承环境 LANG/LC_*）locale 是否可被 setlocale(LC_ALL, "") 接受。
bool default_locale_available();

// 探测给定 locale 名能否被 setlocale(LC_ALL, name) 接受；探测后恢复原 locale。
bool probe_locale(const std::string& name);

// 依次尝试候选，返回首个可用值；全不可用返回空串。
// probe 可注入以便单测隔离真实 setlocale；默认走 probe_locale。
std::string pick_fallback(const std::vector<std::string>& candidates,
                           bool (*probe)(const std::string&) = probe_locale);

} // namespace srlocale
