#ifndef PDF_OBJECT_H
#define PDF_OBJECT_H

// PDFObject.h —— PDF 对象模型（8 类直接对象 + 间接引用 + 流描述）。
//
// 值型结构：`type` 标明当前使用哪个字段；`dict` 在 Stream 类型下仍是该流的字典。
// 流本身不携带字节——只记 `stream_offset/stream_length`，字节由解析器按需读取
// （方案 §5.2 零拷贝 / 流数据不物化进对象）。

#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace pdfdoc {

enum class PDFValueType : uint8_t {
  Null = 0, Bool, Int, Real, String, Name, Array, Dict, Ref, Stream
};

struct PDFValue {
  PDFValueType type = PDFValueType::Null;
  bool b = false;                          // Bool
  int64_t i = 0;                           // Int；Ref 的对象号
  int64_t g = 0;                           // Ref 的代际号
  double r = 0.0;                          // Real
  std::string s;                           // String 的字节 / Name 的文本
  std::vector<PDFValue> arr;               // Array
  std::map<std::string, PDFValue> dict;    // Dict（Stream 时是流的字典）
  uint64_t stream_offset = 0;              // Stream：数据在文件中的字节偏移
  uint64_t stream_length = 0;              // Stream：/Length 为直接整数时的长度
  bool stream_len_unknown = false;         // `/Length` 是间接引用或缺失（解析器兜底扫描）
  int obj_num = 0;                         // 顶层对象号（解析器填写；解密按对象派生密钥）
  int obj_gen = 0;                         // 顶层代际号

  bool is_null() const { return type == PDFValueType::Null; }
  bool is_bool() const { return type == PDFValueType::Bool; }
  bool is_int() const { return type == PDFValueType::Int; }
  bool is_real() const { return type == PDFValueType::Real; }
  bool is_number() const { return type == PDFValueType::Int || type == PDFValueType::Real; }
  bool is_string() const { return type == PDFValueType::String; }
  bool is_name() const { return type == PDFValueType::Name; }
  bool is_array() const { return type == PDFValueType::Array; }
  bool is_dict() const { return type == PDFValueType::Dict || type == PDFValueType::Stream; }
  bool is_ref() const { return type == PDFValueType::Ref; }
  bool is_stream() const { return type == PDFValueType::Stream; }

  double number() const { return type == PDFValueType::Int ? static_cast<double>(i) : r; }
  int64_t to_int() const {
    if (type == PDFValueType::Int) return i;
    if (type == PDFValueType::Real) return static_cast<int64_t>(r);
    return 0;
  }

  const PDFValue* find(const std::string& key) const {
    auto it = dict.find(key);
    return it == dict.end() ? nullptr : &it->second;
  }
  PDFValue* find(const std::string& key) {
    auto it = dict.find(key);
    return it == dict.end() ? nullptr : &it->second;
  }
  bool has(const std::string& key) const { return find(key) != nullptr; }

  // 取名字字段的文本；不是 Name 时返回空串。
  std::string name_of(const std::string& key) const {
    const PDFValue* v = find(key);
    return (v && v->is_name()) ? v->s : std::string();
  }

  static PDFValue make_bool(bool v) { PDFValue o; o.type = PDFValueType::Bool; o.b = v; return o; }
  static PDFValue make_int(int64_t v) { PDFValue o; o.type = PDFValueType::Int; o.i = v; return o; }
  static PDFValue make_real(double v) { PDFValue o; o.type = PDFValueType::Real; o.r = v; return o; }
  static PDFValue make_string(std::string v) { PDFValue o; o.type = PDFValueType::String; o.s = std::move(v); return o; }
  static PDFValue make_name(std::string v) { PDFValue o; o.type = PDFValueType::Name; o.s = std::move(v); return o; }
  static PDFValue make_array() { PDFValue o; o.type = PDFValueType::Array; return o; }
  static PDFValue make_dict() { PDFValue o; o.type = PDFValueType::Dict; return o; }
  static PDFValue make_ref(int num, int gen) {
    PDFValue o; o.type = PDFValueType::Ref; o.i = num; o.g = gen; return o;
  }
};

// 调试用类型名。
inline const char* pdf_value_type_name(PDFValueType t) {
  switch (t) {
    case PDFValueType::Null: return "null";
    case PDFValueType::Bool: return "bool";
    case PDFValueType::Int: return "int";
    case PDFValueType::Real: return "real";
    case PDFValueType::String: return "string";
    case PDFValueType::Name: return "name";
    case PDFValueType::Array: return "array";
    case PDFValueType::Dict: return "dict";
    case PDFValueType::Ref: return "ref";
    case PDFValueType::Stream: return "stream";
  }
  return "?";
}

}  // namespace pdfdoc

#endif  // PDF_OBJECT_H
