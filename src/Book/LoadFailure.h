#pragma once

// LoadFailure.h —— 加载失败的结构化记录（core/Book 层，仅标准库）。
//
// 与既有 LoadErrorKind 的关系：kind 仍是「六个大类」，错误页文案分派继续以它为准；
// 这里只是**并列**补充四件用户排障真正需要的信息：
//
//   stage   —— 失败发生在加载链的哪一步（Probe/Container/Manifest/Encoding/Resource/Render）
//   code    —— 稳定机器码，供用户报错时引用
//   file    —— 涉及文件（书路径，或包内路径）
//   detail  —— 技术细节（errno / zip entry / miniz 错误号 / FPDF 错误号等）
//
// message 是解析器原文（= get_error() 快照），保留不动。
//
// **稳定码口径（已发布码永不改变含义，只允许新增）**
//   FS-01      文件不存在或无读取权限
//   IO-01      读取 / 运行环境失败
//   FMT-01     格式不受支持（工厂层判定）
//   DATA-01    结构性损坏，未能细分到具体容器/元数据
//   ZIP-01     容器（zip）解包失败
//   RAR-01     RAR/CBR 解包失败
//   OPF-01     包结构元数据缺失或非法（container.xml / OPF / manifest）
//   SPINE-01   目录（spine）为空或条目全部悬空
//   ENC-01     文本编码无法识别
//   DRM-01     内容加密（DRM / 平台混淆），无法解密
//   PDF-01     PDF 解析失败
//   MOBI-01    MOBI/AZW/PRC 解析失败
//   CHM-01     CHM 解析失败
//   DJVU-01    DjVu 解析失败
//   HTML-01    HTML 解析失败
//   MD-01      Markdown 解析失败
//   TXT-01     TXT 解析失败

#include <string>

namespace bookfail {

// 加载链阶段。数值顺序不影响语义，仅用于日志/展示排序。
enum class LoadErrorStage : int {
    None = 0,
    Probe,      // 打开文件、探测格式、读文件头
    Container,  // 容器解包（zip / rar / chm / lit）
    Manifest,   // 结构元数据（container.xml / OPF / spine / toc）
    Encoding,   // 字符集识别与解码
    Resource,   // 包内资源读取（章节 / 图片 / 字体 / CSS）
    Render,     // 排版 / 首帧
};

struct LoadFailure {
    int            kind = 0;                    // Book::LoadErrorKind 的整数值（0 = None）
    LoadErrorStage stage = LoadErrorStage::None;
    std::string    code;
    std::string    file;
    std::string    message;
    std::string    detail;

    bool empty() const {
        return stage == LoadErrorStage::None && code.empty() && message.empty();
    }
    void reset() { *this = LoadFailure(); }
};

// 英文稳定名（写日志、可复制文本用）。**不本地化**——用户可见的阶段名走 lang 表。
inline const char* stage_name(LoadErrorStage stage) {
    switch (stage) {
        case LoadErrorStage::Probe:     return "probe";
        case LoadErrorStage::Container: return "container";
        case LoadErrorStage::Manifest:  return "manifest";
        case LoadErrorStage::Encoding:  return "encoding";
        case LoadErrorStage::Resource:  return "resource";
        case LoadErrorStage::Render:    return "render";
        case LoadErrorStage::None:      return "";
    }
    return "";
}

// 按既有 LoadErrorKind 兜底映射稳定码（kind == 0 时返回空串）。
inline const char* default_code(int kind) {
    switch (kind) {
        case 1:  return "FS-01";     // NotFound
        case 2:  return "FMT-01";    // Unsupported
        case 3:  return "DATA-01";   // Corrupt
        case 4:  return "DRM-01";    // Encrypted
        case 5:  return "IO-01";     // Io
        default: return "";
    }
}

// 按既有 LoadErrorKind 兜底推断阶段。推断不确定时返回 None（界面显示「—」），
// 精细阶段由各解析器在失败点显式标注。
inline LoadErrorStage default_stage(int kind) {
    switch (kind) {
        case 1:  return LoadErrorStage::Probe;    // NotFound
        case 2:  return LoadErrorStage::Probe;    // Unsupported
        case 4:  return LoadErrorStage::Manifest; // Encrypted（加密声明在包元数据里）
        case 5:  return LoadErrorStage::Probe;    // Io
        default: return LoadErrorStage::None;     // Corrupt 无法从大类推出步骤
    }
}

} // namespace bookfail
