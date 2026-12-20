// SdlCompat 基础层：字符串 / 对象 / 几何 / 颜色 / 字体 / 图像 / 常量。
#pragma once
#ifndef SR_SDLCOMPAT_BASE_H
#define SR_SDLCOMPAT_BASE_H

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <cwctype>
#include <cctype>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <tuple>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

class SkCanvas;
class SkSurface;
class SkPaint;

#define wxT(x) L##x
#define wxEmptyString wxString()

typedef wchar_t wxChar;
typedef wxChar wxUChar;
typedef int wxCoord;
typedef int wxWindowID;
typedef double wxDouble;
typedef int wxEventType;

namespace plat {
    std::wstring utf8_to_wide(const char* s, size_t n);
    std::wstring utf8_to_wide(const std::string& s);
    std::string wide_to_utf8(const wchar_t* s, size_t n);
    std::string wide_to_utf8(const std::wstring& s);
    // 可执行文件完整路径（UTF-8）。权威声明在 Platform/Platform.h，这里只做前置声明，
    // 让兼容层不必为此包含整个 Platform.h。
    std::string exe_path();
} // namespace plat

// ---------------------------------------------------------------------------
// wxUniChar / wxString
// ---------------------------------------------------------------------------
class wxUniChar {
public:
    wchar_t v_ = 0;
    wxUniChar() {}
    wxUniChar(wchar_t c) : v_(c) {}
    wxUniChar(int c) : v_(static_cast<wchar_t>(c)) {}
    wxUniChar(unsigned int c) : v_(static_cast<wchar_t>(c)) {}
    wxUniChar(char c) : v_(static_cast<wchar_t>(static_cast<unsigned char>(c))) {}
    wchar_t GetValue() const { return v_; }
    operator wchar_t() const { return v_; }
    bool operator==(int c) const { return static_cast<int>(v_) == c; }
    bool operator!=(int c) const { return static_cast<int>(v_) != c; }
    bool operator<(int c) const { return static_cast<int>(v_) < c; }
    bool operator>(int c) const { return static_cast<int>(v_) > c; }
    bool operator<=(int c) const { return static_cast<int>(v_) <= c; }
    bool operator>=(int c) const { return static_cast<int>(v_) >= c; }
    bool operator==(const wxUniChar& o) const { return v_ == o.v_; }
    bool operator!=(const wxUniChar& o) const { return v_ != o.v_; }
};

struct wxMBConvUTF8 {};
inline const wxMBConvUTF8 wxConvUTF8;
inline const wxMBConvUTF8 wxConvAuto{};

class wxUtf8Buf {
    std::string data_;
public:
    explicit wxUtf8Buf(const std::wstring& w) : data_(plat::wide_to_utf8(w)) {}
    operator const char*() const { return data_.c_str(); }
    const char* c_str() const { return data_.c_str(); }
    const char* data() const { return data_.data(); }
    size_t length() const { return data_.size(); }
    size_t size() const { return data_.size(); }
    std::string str() const { return data_; }
};

class wxString {
public:
    std::wstring s_;
    static const size_t npos = static_cast<size_t>(-1);

    wxString() {}
    wxString(const wchar_t* s) : s_(s ? s : L"") {}
    wxString(const std::wstring& s) : s_(s) {}
    wxString(std::wstring&& s) : s_(std::move(s)) {}
    wxString(const char* s) : s_(s ? plat::utf8_to_wide(std::string(s)) : std::wstring()) {}
    wxString(const std::string& s) : s_(plat::utf8_to_wide(s)) {}
    wxString(const wxUniChar& ch) : s_(1, ch.v_) {}
    wxString(const wxUniChar& ch, size_t n) : s_(n, ch.v_) {}
    wxString(const wchar_t* s, size_t n) : s_(s ? s : L"", s ? n : 0) {}
    wxString(wchar_t c, size_t n = 1) : s_(n, c) {}
    wxString(const wxString& o) : s_(o.s_) {}
    wxString(wxString&& o) noexcept : s_(std::move(o.s_)) {}
    wxString& operator=(const wxString& o) { s_ = o.s_; return *this; }
    wxString& operator=(wxString&& o) noexcept { s_ = std::move(o.s_); return *this; }

    static wxString FromUTF8(const char* s) { return wxString(s ? std::string(s) : std::string()); }
    static wxString FromUTF8(const std::string& s) { return wxString(s); }
    static wxString FromUTF8(const char* s, size_t n) { return wxString(plat::utf8_to_wide(s, n)); }
    static wxString FromAscii(const char* s) { return wxString(plat::utf8_to_wide(s ? s : "")); }
    static wxString From8BitData(const char* s, size_t n) { return wxString(plat::utf8_to_wide(s, n)); }
    static wxString FromDouble(double v) {
        wchar_t buf[64];
        std::swprintf(buf, 64, L"%.10g", v);
        return wxString(buf);
    }
    static wxString FromLong(long v) {
        wchar_t buf[32];
        std::swprintf(buf, 32, L"%ld", v);
        return wxString(buf);
    }

    const wchar_t* c_str() const { return s_.c_str(); }
    const wchar_t* wc_str() const { return s_.c_str(); }
    const wchar_t* data() const { return s_.data(); }
    const std::wstring& wstr() const { return s_; }
    std::wstring& wstr() { return s_; }
    wxUtf8Buf utf8_str() const { return wxUtf8Buf(s_); }
    std::string utf8_string() const { return plat::wide_to_utf8(s_); }
    std::string ToStdString() const { return plat::wide_to_utf8(s_); }
    std::string ToStdString(const wxMBConvUTF8&) const { return plat::wide_to_utf8(s_); }
    std::string ToUTF8() const { return plat::wide_to_utf8(s_); }

    size_t length() const { return s_.size(); }
    size_t Len() const { return s_.size(); }
    size_t size() const { return s_.size(); }
    bool empty() const { return s_.empty(); }
    bool IsEmpty() const { return s_.empty(); }
    void Clear() { s_.clear(); }
    void clear() { s_.clear(); }

    wxUniChar operator[](size_t i) const { return i < s_.size() ? wxUniChar(s_[i]) : wxUniChar(); }
    wxUniChar Last() const { return s_.empty() ? wxUniChar() : wxUniChar(s_.back()); }
    std::wstring substr(size_t pos = 0, size_t n = npos) const {
        if (pos > s_.size()) return std::wstring();
        return s_.substr(pos, n);
    }

    wxString Left(size_t n) const { return wxString(s_.substr(0, n < s_.size() ? n : s_.size())); }
    wxString Right(size_t n) const { return wxString(n >= s_.size() ? s_ : s_.substr(s_.size() - n)); }
    wxString Mid(size_t pos, size_t n = npos) const {
        if (pos >= s_.size()) return wxString();
        return wxString(s_.substr(pos, n));
    }
    wxString BeforeFirst(wchar_t c) const {
        size_t p = s_.find(c);
        return p == npos ? *this : wxString(s_.substr(0, p));
    }
    wxString BeforeFirst(const wxString& t) const {
        size_t p = s_.find(t.s_);
        return p == npos ? *this : wxString(s_.substr(0, p));
    }
    wxString AfterFirst(wchar_t c) const {
        size_t p = s_.find(c);
        return p == npos ? wxString() : wxString(s_.substr(p + 1));
    }
    wxString AfterFirst(const wxString& t) const {
        size_t p = s_.find(t.s_);
        return p == npos ? wxString() : wxString(s_.substr(p + t.s_.size()));
    }
    wxString BeforeLast(wchar_t c) const {
        size_t p = s_.rfind(c);
        return p == npos ? *this : wxString(s_.substr(0, p));
    }
    wxString AfterLast(wchar_t c) const {
        size_t p = s_.rfind(c);
        return p == npos ? wxString() : wxString(s_.substr(p + 1));
    }

    bool Contains(const wxString& t) const { return s_.find(t.s_) != npos; }
    bool Contains(wchar_t c) const { return s_.find(c) != npos; }
    bool Contains(const char* t) const { return s_.find(plat::utf8_to_wide(t ? std::string(t) : std::string())) != npos; }
    int Find(const wxString& t, bool fromEnd = false) const {
        size_t p = fromEnd ? s_.rfind(t.s_) : s_.find(t.s_);
        return p == npos ? -1 : static_cast<int>(p);
    }
    int Find(wchar_t c, bool fromEnd = false) const {
        size_t p = fromEnd ? s_.rfind(c) : s_.find(c);
        return p == npos ? -1 : static_cast<int>(p);
    }
    int find(const wxString& t) const { return Find(t); }
    int find(const wchar_t* t) const { return Find(wxString(t)); }
    int find(wchar_t c) const { return Find(c); }
    int find(const wchar_t* t, size_t start) const {
        size_t p = s_.find(t ? t : L"", start);
        return p == npos ? -1 : static_cast<int>(p);
    }
    int rfind(wchar_t c) const { return Find(c, true); }
    int rfind(const wxString& t) const { return Find(t, true); }
    bool StartsWith(const wxString& t, wxString* rest = nullptr) const {
        if (s_.size() < t.s_.size() || s_.compare(0, t.s_.size(), t.s_) != 0) return false;
        if (rest) *rest = wxString(s_.substr(t.s_.size()));
        return true;
    }
    bool EndsWith(const wxString& t, wxString* rest = nullptr) const {
        if (s_.size() < t.s_.size() || s_.compare(s_.size() - t.s_.size(), t.s_.size(), t.s_) != 0) return false;
        if (rest) *rest = wxString(s_.substr(0, s_.size() - t.s_.size()));
        return true;
    }

    wxString& MakeLower() {
        for (auto& c : s_) c = static_cast<wchar_t>(std::towlower(c));
        return *this;
    }
    wxString& MakeUpper() {
        for (auto& c : s_) c = static_cast<wchar_t>(std::towupper(c));
        return *this;
    }
    wxString Lower() const { wxString r(*this); r.MakeLower(); return r; }
    wxString Upper() const { wxString r(*this); r.MakeUpper(); return r; }
    void RemoveLast(size_t n = 1) {
        if (n >= s_.size()) s_.clear(); else s_.erase(s_.size() - n);
    }
    wxString& erase(size_t pos, size_t n = npos) { s_.erase(pos, n); return *this; }
    wxString& insert(size_t pos, const wxString& t) { s_.insert(pos, t.s_); return *this; }
    wxString& insert(size_t pos, wchar_t c) { s_.insert(pos, 1, c); return *this; }
    wxString& append(const wxString& t) { s_ += t.s_; return *this; }
    wxString& Append(const wxString& t) { s_ += t.s_; return *this; }
    wxString& Append(wchar_t c) { s_ += c; return *this; }
    wxString& append(const char* t) { s_ += plat::utf8_to_wide(t ? std::string(t) : std::string()); return *this; }
    wxString& Replace(const wxString& from, const wxString& to, bool replaceAll = true) {
        if (from.s_.empty()) return *this;
        size_t pos = 0;
        while ((pos = s_.find(from.s_, pos)) != npos) {
            s_.replace(pos, from.s_.size(), to.s_);
            pos += to.s_.size();
            if (!replaceAll) break;
        }
        return *this;
    }
    wxString& Trim(bool fromRight = true) {
        if (fromRight) {
            while (!s_.empty() && std::iswspace(s_.back())) s_.pop_back();
        } else {
            size_t i = 0;
            while (i < s_.size() && std::iswspace(s_[i])) ++i;
            s_.erase(0, i);
        }
        return *this;
    }
    wxString& TrimLeft() { return Trim(false); }
    wxString& TrimRight() { return Trim(true); }

    int Cmp(const wxString& o) const {
        int c = s_.compare(o.s_);
        return c < 0 ? -1 : (c > 0 ? 1 : 0);
    }
    int Cmp(const wchar_t* o) const { return Cmp(wxString(o ? o : L"")); }
    int CmpNoCase(const wxString& o) const {
        size_t n = std::min(s_.size(), o.s_.size());
        for (size_t i = 0; i < n; ++i) {
            wchar_t a = static_cast<wchar_t>(std::towlower(s_[i]));
            wchar_t b = static_cast<wchar_t>(std::towlower(o.s_[i]));
            if (a != b) return a < b ? -1 : 1;
        }
        return s_.size() == o.s_.size() ? 0 : (s_.size() < o.s_.size() ? -1 : 1);
    }
    bool IsSameAs(const wxString& o, bool ignoreCase = false) const {
        return ignoreCase ? CmpNoCase(o) == 0 : s_ == o.s_;
    }

    wxString& operator+=(const wxString& o) { s_ += o.s_; return *this; }
    wxString& operator+=(const wchar_t* o) { if (o) s_ += o; return *this; }
    wxString& operator+=(const char* o) { if (o) s_ += plat::utf8_to_wide(std::string(o)); return *this; }
    wxString& operator+=(const std::string& o) { s_ += plat::utf8_to_wide(o); return *this; }
    wxString& operator+=(const std::wstring& o) { s_ += o; return *this; }
    wxString& operator+=(wchar_t c) { s_ += c; return *this; }
    wxString& operator+=(const wxUniChar& c) { s_ += c.v_; return *this; }

    wxString operator+(const wxString& o) const { return wxString(s_ + o.s_); }
    wxString operator+(const wchar_t* o) const { return wxString(s_ + (o ? o : L"")); }
    wxString operator+(const wchar_t c) const { wxString r(*this); r.s_ += c; return r; }
    wxString operator+(const char* o) const { return wxString(s_ + plat::utf8_to_wide(o ? std::string(o) : std::string())); }
    wxString operator+(const std::string& o) const { return wxString(s_ + plat::utf8_to_wide(o)); }
    wxString operator+(const wxUniChar& c) const { wxString r(*this); r.s_ += c.v_; return r; }

    bool operator==(const wxString& o) const { return s_ == o.s_; }
    bool operator==(const wchar_t* o) const { return s_ == (o ? o : L""); }
    bool operator==(const char* o) const { return s_ == plat::utf8_to_wide(o ? std::string(o) : std::string()); }
    bool operator!=(const wxString& o) const { return s_ != o.s_; }
    bool operator!=(const wchar_t* o) const { return !(*this == o); }
    bool operator!=(const char* o) const { return !(*this == o); }
    bool operator<(const wxString& o) const { return s_ < o.s_; }
    bool operator>(const wxString& o) const { return s_ > o.s_; }
    bool operator<=(const wxString& o) const { return s_ <= o.s_; }
    bool operator>=(const wxString& o) const { return s_ >= o.s_; }
    friend wxString operator+(const wchar_t* a, const wxString& b) {
        return wxString(std::wstring(a ? a : L"") + b.s_);
    }
    friend wxString operator+(const std::string& a, const wxString& b) {
        return wxString(plat::utf8_to_wide(a) + b.s_);
    }
    friend wxString operator+(const char* a, const wxString& b) {
        return wxString(plat::utf8_to_wide(std::string(a ? a : "")) + b.s_);
    }

private:
    struct FmtSpec {
        std::string flags;
        int width = -1;
        int prec = -1;
        bool hasPrec = false;
        char conv = 0;
    };
    template<class T>
    static std::wstring fmt_to_w(const T& v) {
        using D = std::decay_t<T>;
        if constexpr (std::is_same_v<D, wxString>) return v.s_;
        else if constexpr (std::is_same_v<D, std::wstring>) return v;
        else if constexpr (std::is_same_v<D, wxUtf8Buf>) return plat::utf8_to_wide(std::string(static_cast<const char*>(v)));
        else if constexpr (std::is_same_v<D, std::string>) return plat::utf8_to_wide(v);
        else if constexpr (std::is_same_v<D, wxUniChar>) return std::wstring(1, v.v_);
        else if constexpr (std::is_same_v<D, wchar_t>) return std::wstring(1, v);
        else if constexpr (std::is_convertible_v<const T&, const wchar_t*>) return std::wstring(static_cast<const wchar_t*>(v));
        else if constexpr (std::is_convertible_v<const T&, const char*>) return plat::utf8_to_wide(std::string(static_cast<const char*>(v)));
        else return L"";
    }
    static std::wstring pad_w(const std::wstring& ws, const FmtSpec& sp) {
        if (sp.width <= static_cast<int>(ws.size())) return ws;
        std::wstring pad(static_cast<size_t>(sp.width) - ws.size(), L' ');
        if (sp.flags.find('-') != std::string::npos) return ws + pad;
        return pad + ws;
    }
    template<class T>
    static std::wstring fmt_one(const FmtSpec& sp, const T& v) {
        using D = std::decay_t<T>;
        const char conv = sp.conv;
        if (conv == 's') {
            std::wstring ws = fmt_to_w(v);
            if (sp.hasPrec && sp.prec >= 0 && static_cast<size_t>(sp.prec) < ws.size())
                ws.resize(static_cast<size_t>(sp.prec));
            return pad_w(ws, sp);
        }
        if (conv == 'c') {
            wchar_t ch = L' ';
            if constexpr (std::is_integral_v<D>) ch = static_cast<wchar_t>(v);
            else { std::wstring w = fmt_to_w(v); if (!w.empty()) ch = w[0]; }
            return pad_w(std::wstring(1, ch), sp);
        }
        std::string spec = "%";
        spec += sp.flags;
        if (sp.width > 0) spec += std::to_string(sp.width);
        if (sp.hasPrec) { spec += "."; spec += std::to_string(sp.prec < 0 ? 0 : sp.prec); }
        wchar_t buf[512];
        if (conv == 'd' || conv == 'i' || conv == 'u' || conv == 'x' || conv == 'X' || conv == 'o') {
            spec += "ll";
            spec += conv;
            std::wstring wspec(spec.begin(), spec.end());
            if (conv == 'd' || conv == 'i') {
                long long x = 0;
                if constexpr (std::is_integral_v<D>) {
                    if constexpr (std::is_signed_v<D>) x = static_cast<long long>(v);
                    else x = static_cast<long long>(static_cast<unsigned long long>(v));
                } else if constexpr (std::is_same_v<D, wxString>) {
                    x = wcstoll(v.s_.c_str(), nullptr, 10);
                } else if constexpr (std::is_convertible_v<const T&, const wchar_t*>) {
                    x = wcstoll(static_cast<const wchar_t*>(v), nullptr, 10);
                } else {
                    x = static_cast<long long>(v);
                }
                std::swprintf(buf, 512, wspec.c_str(), x);
            } else {
                unsigned long long x = 0;
                if constexpr (std::is_integral_v<D>) x = static_cast<unsigned long long>(v);
                else if constexpr (std::is_same_v<D, wxString>) {
                    x = wcstoull(v.s_.c_str(), nullptr, 10);
                } else x = static_cast<unsigned long long>(static_cast<long long>(v));
                std::swprintf(buf, 512, wspec.c_str(), x);
            }
            return std::wstring(buf);
        }
        if (conv == 'f' || conv == 'F' || conv == 'e' || conv == 'E' || conv == 'g' || conv == 'G') {
            spec += conv;
            std::wstring wspec(spec.begin(), spec.end());
            double d = 0.0;
            if constexpr (std::is_arithmetic_v<D>) d = static_cast<double>(v);
            std::swprintf(buf, 512, wspec.c_str(), d);
            return std::wstring(buf);
        }
        if (conv == 'p') {
            spec += conv;
            std::wstring wspec(spec.begin(), spec.end());
            const void* p = nullptr;
            if constexpr (std::is_pointer_v<D>) p = static_cast<const void*>(v);
            std::swprintf(buf, 512, wspec.c_str(), p);
            return std::wstring(buf);
        }
        return L"";
    }
    template<size_t I, class Tuple>
    static bool fmt_apply(const FmtSpec& sp, const Tuple& tp, size_t idx, std::wstring& out) {
        if constexpr (I < std::tuple_size_v<Tuple>) {
            if (idx == I) {
                out += fmt_one(sp, std::get<I>(tp));
                return true;
            }
            return fmt_apply<I + 1>(sp, tp, idx, out);
        } else {
            (void)sp; (void)tp; (void)idx; (void)out;
            return false;
        }
    }
    template<class Tuple>
    static wxString fmt_impl(const wxString& fmt, const Tuple& tp) {
        std::wstring out;
        const std::wstring& f = fmt.s_;
        size_t argIdx = 0;
        for (size_t i = 0; i < f.size(); ++i) {
            wchar_t c = f[i];
            if (c != L'%') { out += c; continue; }
            if (i + 1 >= f.size()) break;
            if (f[i + 1] == L'%') { out += L'%'; ++i; continue; }
            size_t j = i + 1;
            FmtSpec sp;
            while (j < f.size() && std::wcschr(L"-+ #0'", f[j])) sp.flags += static_cast<char>(f[j++]);
            if (j < f.size() && f[j] == L'*') ++j;
            int w = 0; bool hasW = false;
            while (j < f.size() && f[j] >= L'0' && f[j] <= L'9') { w = w * 10 + (f[j++] - L'0'); hasW = true; }
            if (hasW) sp.width = w;
            if (j < f.size() && f[j] == L'.') {
                ++j; sp.hasPrec = true; int p = 0;
                while (j < f.size() && f[j] >= L'0' && f[j] <= L'9') { p = p * 10 + (f[j++] - L'0'); }
                sp.prec = p;
            }
            while (j < f.size() && std::wcschr(L"hlzL", f[j])) ++j;
            if (j >= f.size()) break;
            sp.conv = static_cast<char>(f[j]);
            i = j;
            fmt_apply<0>(sp, tp, argIdx, out);
            ++argIdx;
        }
        return wxString(std::move(out));
    }

public:
    static wxString Format(const wxString& fmt) { return fmt; }
    template<class... Args>
    static wxString Format(const wxString& fmt, const Args&... args) {
        return fmt_impl(fmt, std::tuple<const Args&...>(args...));
    }
};

class wxArrayString {
    std::vector<wxString> v_;
public:
    wxArrayString() {}
    size_t GetCount() const { return v_.size(); }
    size_t Count() const { return v_.size(); }
    bool IsEmpty() const { return v_.empty(); }
    size_t size() const { return v_.size(); }
    bool empty() const { return v_.empty(); }
    auto begin() { return v_.begin(); }
    auto end() { return v_.end(); }
    auto begin() const { return v_.begin(); }
    auto end() const { return v_.end(); }
    void Clear() { v_.clear(); }
    void Empty() { v_.clear(); }
    void reserve(size_t n) { v_.reserve(n); }
    wxString& operator[](size_t i) { return v_[i]; }
    const wxString& operator[](size_t i) const { return v_[i]; }
    const wxString& Item(size_t i) const { return v_[i]; }
    wxString& Item(size_t i) { return v_[i]; }
    const wxString& Last() const { return v_.back(); }
    wxString& Last() { return v_.back(); }
    void Add(const wxString& s) { v_.push_back(s); }
    void Add(const wxString& s, size_t) { v_.push_back(s); }
    void push_back(const wxString& s) { v_.push_back(s); }
    void assign(std::set<wxString>::const_iterator b, std::set<wxString>::const_iterator e) { v_.assign(b, e); }
    template<class It>
    void assign(It b, It e) { v_.assign(b, e); }
    int Index(const wxString& s, bool caseSensitive = true, bool fromEnd = false) const {
        if (fromEnd) {
            for (size_t i = v_.size(); i > 0; --i) {
                bool eq = caseSensitive ? (v_[i - 1] == s) : (v_[i - 1].CmpNoCase(s) == 0);
                if (eq) return static_cast<int>(i - 1);
            }
        } else {
            for (size_t i = 0; i < v_.size(); ++i) {
                bool eq = caseSensitive ? (v_[i] == s) : (v_[i].CmpNoCase(s) == 0);
                if (eq) return static_cast<int>(i);
            }
        }
        return -1;
    }
    void Sort(bool reverseOrder = false) {
        std::stable_sort(v_.begin(), v_.end());
        if (reverseOrder) std::reverse(v_.begin(), v_.end());
    }
    void Remove(const wxString& s) {
        for (auto it = v_.begin(); it != v_.end();) {
            if (*it == s) it = v_.erase(it); else ++it;
        }
    }
};

// ---------------------------------------------------------------------------
// wxObject / wxWeakRef / wxDynamicCast
// ---------------------------------------------------------------------------
class wxObject {
public:
    std::shared_ptr<int> m_alive{std::make_shared<int>(1)};
    wxObject() {}
    wxObject(const wxObject&) : m_alive(std::make_shared<int>(1)) {}
    wxObject& operator=(const wxObject&) { return *this; }
    virtual ~wxObject() { m_alive.reset(); }
};

template<class T>
class wxWeakRef {
    T* ptr_ = nullptr;
    std::weak_ptr<int> weak_;
public:
    wxWeakRef() {}
    wxWeakRef(T* p) { reset(p); }
    wxWeakRef(const wxWeakRef& o) : ptr_(o.ptr_), weak_(o.weak_) {}
    template<class U>
    wxWeakRef(const wxWeakRef<U>& o) : ptr_(o.get()), weak_(o.weak_ptr()) {}
    wxWeakRef& operator=(T* p) { reset(p); return *this; }
    wxWeakRef& operator=(const wxWeakRef& o) { ptr_ = o.ptr_; weak_ = o.weak_; return *this; }
    T* get() const { return weak_.expired() ? nullptr : ptr_; }
    std::weak_ptr<int> weak_ptr() const { return weak_; }
    void reset(T* p) {
        if (p) {
            wxObject* obj = static_cast<wxObject*>(p);
            weak_ = obj->m_alive;
            ptr_ = p;
        } else {
            ptr_ = nullptr;
            weak_.reset();
        }
    }
    operator T*() const { return get(); }
    T* operator->() const { return get(); }
    T& operator*() const { return *get(); }
    explicit operator bool() const { return get() != nullptr; }
};

template<class T, class U>
inline T* dynamic_cast_fn(U* p) { return dynamic_cast<T*>(p); }

// wx 宏语义：wxDynamicCast(ptr, className) → dynamic_cast<className*>(ptr)
#define wxDynamicCast(ptr, className) dynamic_cast<className*>(ptr)

// ---------------------------------------------------------------------------
// 几何 / 颜色 / 画笔
// ---------------------------------------------------------------------------
inline const int wxDefaultCoord = -1;

class wxPoint {
public:
    int x = 0, y = 0;
    wxPoint() {}
    wxPoint(int x_, int y_) : x(x_), y(y_) {}
    wxPoint operator+(const wxPoint& o) const { return wxPoint(x + o.x, y + o.y); }
    wxPoint operator-(const wxPoint& o) const { return wxPoint(x - o.x, y - o.y); }
    wxPoint& operator+=(const wxPoint& o) { x += o.x; y += o.y; return *this; }
    wxPoint& operator-=(const wxPoint& o) { x -= o.x; y -= o.y; return *this; }
    wxPoint operator/(int d) const { return wxPoint(x / d, y / d); }
    bool operator==(const wxPoint& o) const { return x == o.x && y == o.y; }
    bool operator!=(const wxPoint& o) const { return !(*this == o); }
};
inline wxPoint operator*(const wxPoint& p, int d) { return wxPoint(p.x * d, p.y * d); }
inline wxPoint operator*(int d, const wxPoint& p) { return wxPoint(p.x * d, p.y * d); }
inline const wxPoint wxDefaultPosition(wxDefaultCoord, wxDefaultCoord);

class wxSize {
public:
    int x = 0, y = 0;
    wxSize() {}
    wxSize(int w, int h) : x(w), y(h) {}
    int GetWidth() const { return x; }
    int GetHeight() const { return y; }
    void SetWidth(int w) { x = w; }
    void SetHeight(int h) { y = h; }
    wxSize operator+(const wxSize& o) const { return wxSize(x + o.x, y + o.y); }
    wxSize operator-(const wxSize& o) const { return wxSize(x - o.x, y - o.y); }
    wxSize& operator+=(const wxSize& o) { x += o.x; y += o.y; return *this; }
    wxSize& operator-=(const wxSize& o) { x -= o.x; y -= o.y; return *this; }
    wxSize operator*(int d) const { return wxSize(x * d, y * d); }
    wxSize operator/(int d) const { return wxSize(x / d, y / d); }
    bool operator==(const wxSize& o) const { return x == o.x && y == o.y; }
    bool operator!=(const wxSize& o) const { return !(*this == o); }
};
inline const wxSize wxDefaultSize(wxDefaultCoord, wxDefaultCoord);

class wxRect {
public:
    int x = 0, y = 0, width = 0, height = 0;
    wxRect() {}
    wxRect(int x_, int y_, int w_, int h_) : x(x_), y(y_), width(w_), height(h_) {}
    wxRect(const wxPoint& p, const wxSize& s) : x(p.x), y(p.y), width(s.x), height(s.y) {}
    wxRect(const wxPoint& tl, const wxPoint& br)
        : x(tl.x), y(tl.y), width(br.x - tl.x + 1), height(br.y - tl.y + 1) {}
    int GetX() const { return x; }
    int GetY() const { return y; }
    int GetWidth() const { return width; }
    int GetHeight() const { return height; }
    int GetLeft() const { return x; }
    int GetTop() const { return y; }
    int GetRight() const { return x + width - 1; }
    int GetBottom() const { return y + height - 1; }
    void SetX(int v) { x = v; }
    void SetY(int v) { y = v; }
    void SetWidth(int v) { width = v; }
    void SetHeight(int v) { height = v; }
    void SetPosition(const wxPoint& p) { x = p.x; y = p.y; }
    void SetSize(const wxSize& s) { width = s.x; height = s.y; }
    wxPoint GetPosition() const { return wxPoint(x, y); }
    wxSize GetSize() const { return wxSize(width, height); }
    wxPoint GetTopLeft() const { return wxPoint(x, y); }
    wxPoint GetBottomRight() const { return wxPoint(x + width - 1, y + height - 1); }
    bool IsEmpty() const { return width <= 0 || height <= 0; }
    bool Contains(int px, int py) const { return px >= x && py >= y && px < x + width && py < y + height; }
    bool Contains(const wxPoint& p) const { return Contains(p.x, p.y); }
    bool Contains(const wxRect& r) const {
        return r.x >= x && r.y >= y && r.x + r.width <= x + width && r.y + r.height <= y + height;
    }
    wxRect& Inflate(int dx, int dy) { x -= dx; y -= dy; width += 2 * dx; height += 2 * dy; return *this; }
    wxRect& Inflate(const wxSize& s) { return Inflate(s.x, s.y); }
    wxRect& Inflate(int d) { return Inflate(d, d); }
    wxRect& Deflate(int dx, int dy) { return Inflate(-dx, -dy); }
    wxRect& Deflate(const wxSize& s) { return Inflate(-s.x, -s.y); }
    wxRect& Deflate(int d) { return Inflate(-d, -d); }
    wxRect Intersect(const wxRect& r) const {
        int l = std::max(x, r.x), t = std::max(y, r.y);
        int rr = std::min(GetRight(), r.GetRight()), b = std::min(GetBottom(), r.GetBottom());
        if (rr < l || b < t) return wxRect();
        return wxRect(l, t, rr - l + 1, b - t + 1);
    }
    wxRect Union(const wxRect& r) const {
        if (r.width <= 0 || r.height <= 0) return *this;
        if (width <= 0 || height <= 0) return r;
        const int l = std::min(x, r.x), t = std::min(y, r.y);
        const int rr = std::max(GetRight(), r.GetRight()), b = std::max(GetBottom(), r.GetBottom());
        return wxRect(l, t, rr - l + 1, b - t + 1);
    }
    bool operator==(const wxRect& o) const { return x == o.x && y == o.y && width == o.width && height == o.height; }
    bool operator!=(const wxRect& o) const { return !(*this == o); }
};

class wxColour {
    unsigned char r_ = 0, g_ = 0, b_ = 0, a_ = 255;
    bool ok_ = false;
public:
    wxColour() {}
    wxColour(unsigned char r, unsigned char g, unsigned char b, unsigned char a = 255)
        : r_(r), g_(g), b_(b), a_(a), ok_(true) {}
    wxColour(const wxString& s) { *this = s; }
    wxColour& operator=(const wxString& s) {
        std::string h(s.utf8_str());
        if (!h.empty() && h[0] == '#') h.erase(0, 1);
        auto hex = [&](size_t pos, size_t n) -> int {
            if (pos + n > h.size()) return -1;
            int v = 0;
            for (size_t i = 0; i < n; ++i) {
                char c = h[pos + i];
                int d = (c >= '0' && c <= '9') ? c - '0'
                      : (c >= 'a' && c <= 'f') ? c - 'a' + 10
                      : (c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1;
                if (d < 0) return -1;
                v = v * 16 + d;
            }
            return v;
        };
        ok_ = false;
        if (h.size() == 3) {
            int r = hex(0, 1), g = hex(1, 1), b = hex(2, 1);
            if (r >= 0 && g >= 0 && b >= 0) {
                r_ = (unsigned char)(r * 17); g_ = (unsigned char)(g * 17); b_ = (unsigned char)(b * 17);
                a_ = 255; ok_ = true;
            }
        } else if (h.size() == 6) {
            int r = hex(0, 2), g = hex(2, 2), b = hex(4, 2);
            if (r >= 0 && g >= 0 && b >= 0) {
                r_ = (unsigned char)r; g_ = (unsigned char)g; b_ = (unsigned char)b; a_ = 255; ok_ = true;
            }
        } else if (h.size() == 8) {
            int a = hex(0, 2), r = hex(2, 2), g = hex(4, 2), b = hex(6, 2);
            if (r >= 0 && g >= 0 && b >= 0 && a >= 0) {
                r_ = (unsigned char)r; g_ = (unsigned char)g; b_ = (unsigned char)b; a_ = (unsigned char)a; ok_ = true;
            }
        }
        return *this;
    }
    unsigned char Red() const { return r_; }
    unsigned char Green() const { return g_; }
    unsigned char Blue() const { return b_; }
    unsigned char Alpha() const { return a_; }
    unsigned char GetRed() const { return r_; }
    unsigned char GetGreen() const { return g_; }
    unsigned char GetBlue() const { return b_; }
    unsigned char GetAlpha() const { return a_; }
    bool IsOk() const { return ok_; }
    bool IsTransparent() const { return a_ == 0; }
    wxString GetAsString(long flags = 0) const;
    bool operator==(const wxColour& o) const { return r_ == o.r_ && g_ == o.g_ && b_ == o.b_ && a_ == o.a_; }
    bool operator!=(const wxColour& o) const { return !(*this == o); }
};
typedef wxColour wxColor;

enum {
    wxPENSTYLE_INVALID = -1,
    wxPENSTYLE_SOLID = 100,
    wxPENSTYLE_DOT = 101,
    wxPENSTYLE_DASH = 102,
    wxBRUSHSTYLE_SOLID = 100,
    wxBRUSHSTYLE_TRANSPARENT = 102,
};

class wxBrush {
    wxColour colour_;
    int style_ = wxBRUSHSTYLE_SOLID;
public:
    wxBrush() {}
    wxBrush(const wxColour& c, int style = wxBRUSHSTYLE_SOLID) : colour_(c), style_(style) {}
    const wxColour& GetColour() const { return colour_; }
    int GetStyle() const { return style_; }
    bool IsTransparent() const { return style_ == wxBRUSHSTYLE_TRANSPARENT; }
    bool IsOk() const { return true; }
};

class wxPen {
    wxColour colour_;
    int width_ = 1;
    int style_ = wxPENSTYLE_SOLID;
public:
    wxPen() {}
    wxPen(const wxColour& c, int width = 1, int style = wxPENSTYLE_SOLID)
        : colour_(c), width_(width), style_(style) {}
    const wxColour& GetColour() const { return colour_; }
    int GetWidth() const { return width_; }
    int GetStyle() const { return style_; }
    bool IsTransparent() const { return style_ == wxBRUSHSTYLE_TRANSPARENT || colour_.Alpha() == 0; }
};

// wx 风格：全局画笔/画刷为指针（调用处使用 *wxTRANSPARENT_PEN）
extern const wxBrush* const wxTRANSPARENT_BRUSH;
extern const wxPen* const wxTRANSPARENT_PEN;

// ---------------------------------------------------------------------------
// 字体
// ---------------------------------------------------------------------------
enum {
    wxFONTWEIGHT_INVALID = -1,
    wxFONTWEIGHT_THIN = 100,
    wxFONTWEIGHT_EXTRALIGHT = 200,
    wxFONTWEIGHT_NORMAL = 400,
    wxFONTWEIGHT_MEDIUM = 500,
    wxFONTWEIGHT_SEMIBOLD = 600,
    wxFONTWEIGHT_BOLD = 700,
    wxFONTWEIGHT_HEAVY = 900,
    wxFONTSTYLE_NORMAL = 0,
    wxFONTSTYLE_ITALIC = 1,
    wxFONTFAMILY_DEFAULT = 70,
};

class wxFontInfo {
public:
    double pt_ = 10.0;
    int px_ = 0;
    std::wstring face_;
    int weight_ = wxFONTWEIGHT_NORMAL;
    bool italic_ = false;
    wxFontInfo() {}
    explicit wxFontInfo(double pt) : pt_(pt) {}
    explicit wxFontInfo(int pt) : pt_(pt) {}
    explicit wxFontInfo(const wxSize& px) : px_(px.y) {}
    wxFontInfo& FaceName(const wxString& face) { face_ = face.s_; return *this; }
    wxFontInfo& Family(int) { return *this; }
    wxFontInfo& Bold(bool on = true) { weight_ = on ? wxFONTWEIGHT_BOLD : wxFONTWEIGHT_NORMAL; return *this; }
    wxFontInfo& Light(bool on = true) { weight_ = on ? wxFONTWEIGHT_EXTRALIGHT : wxFONTWEIGHT_NORMAL; return *this; }
    wxFontInfo& Italic(bool on = true) { italic_ = on; return *this; }
    wxFontInfo& Weight(int w) { weight_ = w; return *this; }
    wxFontInfo& Underlined(bool = true) { return *this; }
};

class wxFont {
public:
    std::wstring face_;
    double pt_ = 9.0;
    int px_ = 0;
    int pxWidth_ = 0;
    int weight_ = wxFONTWEIGHT_NORMAL;
    bool italic_ = false;
    bool ok_ = true;

    wxFont() {}
    explicit wxFont(const wxFontInfo& fi)
        : face_(fi.face_), pt_(fi.pt_), px_(fi.px_), weight_(fi.weight_), italic_(fi.italic_) {}
    wxFont(int size, int family, int style, int weight, bool underline = false, const wxString& face = wxEmptyString)
        : face_(face.s_), pt_(size), weight_(weight), italic_(style == wxFONTSTYLE_ITALIC) { (void)underline; (void)family; }
    bool IsOk() const { return ok_ && (px_ > 0 || pt_ > 0); }
    double GetFractionalPointSize() const { return pt_; }
    int GetPointSize() const { return static_cast<int>(pt_ + 0.5); }
    void SetFractionalPointSize(double pt) { pt_ = pt; px_ = 0; ok_ = true; }
    void SetPointSize(int pt) { SetFractionalPointSize(pt); }
    void SetPixelSize(const wxSize& sz) { px_ = sz.y; pxWidth_ = sz.x; ok_ = true; }
    wxSize GetPixelSize() const { return wxSize(pxWidth_, px_); }
    void SetFaceName(const wxString& f) { face_ = f.s_; }
    wxString GetFaceName() const { return wxString(face_); }
    void MakeBold(bool on = true) { weight_ = on ? wxFONTWEIGHT_BOLD : wxFONTWEIGHT_NORMAL; }
    void MakeItalic(bool on = true) { italic_ = on; }
    bool IsBold() const { return weight_ >= 600; }
    int GetWeight() const { return weight_; }
    void SetWeight(int w) { weight_ = w; }
    void SetUnderlined(bool) {}
    bool operator==(const wxFont& o) const {
        return face_ == o.face_ && std::fabs(pt_ - o.pt_) < 1e-6 && px_ == o.px_ && pxWidth_ == o.pxWidth_ &&
               weight_ == o.weight_ && italic_ == o.italic_;
    }
    bool operator!=(const wxFont& o) const { return !(*this == o); }
};

class wxFontEnumerator {
public:
    wxArrayString GetFacenames();
    bool EnumerateFacenames(int = 0, const wxString& = wxEmptyString) { return true; }
};

// ---------------------------------------------------------------------------
// 图像 / 位图
// ---------------------------------------------------------------------------
class wxImage {
    int w_ = 0, h_ = 0;
    bool ok_ = false;
    bool hasAlpha_ = false;
    std::vector<unsigned char> rgb_;
    std::vector<unsigned char> alpha_;
public:
    wxImage() {}
    wxImage(int w, int h, bool clear = true)
        : w_(w), h_(h), ok_(w > 0 && h > 0),
          rgb_(static_cast<size_t>(std::max(0, w)) * static_cast<size_t>(std::max(0, h)) * 3,
               static_cast<unsigned char>(clear ? 255 : 0)) {}
    wxImage(const wxImage&) = default;
    wxImage(wxImage&&) = default;
    wxImage& operator=(const wxImage&) = default;
    wxImage& operator=(wxImage&&) = default;
    bool Create(int w, int h, bool clear = true) {
        w_ = w; h_ = h; ok_ = w > 0 && h > 0;
        hasAlpha_ = false; alpha_.clear();
        rgb_.assign(static_cast<size_t>(std::max(0, w)) * static_cast<size_t>(std::max(0, h)) * 3,
                    static_cast<unsigned char>(clear ? 255 : 0));
        return ok_;
    }
    bool Ok() const { return ok_; }
    bool IsOk() const { return ok_; }
    int GetWidth() const { return w_; }
    int GetHeight() const { return h_; }
    unsigned char* GetData() { return rgb_.empty() ? nullptr : rgb_.data(); }
    const unsigned char* GetData() const { return rgb_.empty() ? nullptr : rgb_.data(); }
    void InitAlpha();
    bool HasAlpha() const { return hasAlpha_; }
    unsigned char* GetAlpha() { return hasAlpha_ && !alpha_.empty() ? alpha_.data() : nullptr; }
    const unsigned char* GetAlpha() const { return hasAlpha_ && !alpha_.empty() ? alpha_.data() : nullptr; }
    wxImage Scale(int w, int h, int quality = 0) const;
    wxImage Copy() const { return *this; }
    bool SaveFile(const wxString& name, int type = 0) const;
};

class wxBitmap {
    int w_ = 0, h_ = 0;
    int depth_ = 24; // 24=RGB24 (w*3), 32=RGBA (w*4, straight alpha)
    bool ok_ = false;
    std::shared_ptr<std::vector<unsigned char>> data_;
public:
    wxBitmap() {}
    wxBitmap(int w, int h, int depth = 24);
    explicit wxBitmap(const wxSize& sz, int depth = 24) : wxBitmap(sz.x, sz.y, depth) {}
    explicit wxBitmap(const wxImage& img);
    bool IsOk() const { return ok_; }
    int GetWidth() const { return w_; }
    int GetHeight() const { return h_; }
    int GetDepth() const { return depth_; }
    wxSize GetSize() const { return wxSize(w_, h_); }
    unsigned char* pixel_data() { return (data_ && !data_->empty()) ? data_->data() : nullptr; }
    const unsigned char* pixel_data() const { return (data_ && !data_->empty()) ? data_->data() : nullptr; }
    bool has_alpha() const { return depth_ == 32; }
    wxImage ConvertToImage() const;
    bool SaveFile(const wxString& name, int type = 0) const;
};
extern wxBitmap wxNullBitmap;

class wxNativePixelFormat {
public:
    enum { RED = 0, GREEN = 1, BLUE = 2, ALPHA = 3, SizePixel = 3 };
};

class wxNativePixelData {
    wxBitmap* bmp_ = nullptr;
    int w_ = 0, h_ = 0, stride_ = 0;
    unsigned char* data_ = nullptr;
public:
    wxNativePixelData(wxBitmap& bmp);
    operator bool() const { return data_ != nullptr; }
    int GetWidth() const { return w_; }
    int GetHeight() const { return h_; }
    int GetRowStride() const { return stride_; }
    struct Iterator {
        unsigned char* m_ptr = nullptr;
        explicit Iterator(unsigned char* p = nullptr) : m_ptr(p) {}
        unsigned char* operator*() const { return m_ptr; }
        Iterator& operator++() { m_ptr += wxNativePixelFormat::SizePixel; return *this; }
    };
    Iterator GetPixels() { return Iterator(data_); }
};

class wxIcon {
    bool ok_ = false;
    wxString path_;
public:
    wxIcon() {}
    // 兼容层不解码图标像素，但 IsOk() 必须如实反映「这个文件存在」：恒 false 会让
    // 调用方（ApplyAppIcon）以为图标加载失败，属于静默说谎。
    wxIcon(const wxString& path, int = 0) : path_(path) { ok_ = !path.empty(); }
    bool IsOk() const { return ok_; }
    const wxString& GetPath() const { return path_; }
};

class wxIconBundle {
    std::vector<wxIcon> icons_;   // 统一按登记顺序存放（路径与对象两种入口同一份表）
public:
    void AddIcon(const wxString& path, int type = 0) { icons_.push_back(wxIcon(path, type)); }
    // 旧实现是空体：调用方按对象加进来的图标会被静默丢弃（GetIconCount 不增、
    // GetIcon 取不回），等于丢数据。
    void AddIcon(const wxIcon& icon) { if (icon.IsOk()) icons_.push_back(icon); }
    size_t GetIconCount() const { return icons_.size(); }
    // 供调用方按序号取回（真实 wx 语义：缺省取第一个）。
    wxIcon GetIcon(size_t index = 0, int = 0) const {
        return index < icons_.size() ? icons_[index] : wxIcon();
    }
};

enum {
    wxCURSOR_ARROW = 1,
    wxCURSOR_HAND = 2,
    wxCURSOR_IBEAM = 3,
    wxCURSOR_SIZEWE = 4,
    wxCURSOR_SIZENS = 5,
};
class wxCursor {
public:
    int type_ = wxCURSOR_ARROW;
    wxCursor(int t = wxCURSOR_ARROW) : type_(t) {}
};

// ---------------------------------------------------------------------------
// 常量 / 键码 / 事件类型
// ---------------------------------------------------------------------------
enum {
    wxID_ANY = -1,
    wxID_SEPARATOR = -2,
    wxID_NONE = -3,
    wxID_LOWEST = 4999,
    wxID_OK = 5100,
    wxID_CANCEL = 5101,
    wxID_YES = 5103,
    wxID_NO = 5104,
    wxID_HIGHEST = 5999,
    wxNOT_FOUND = -1,
};

enum {
    wxNO_BORDER = 0,
    wxBORDER_NONE = 0x00200000,
    wxBORDER_SIMPLE = 0x02000000,
    wxBORDER_SUNKEN = 0x04000000,
    wxBORDER_DEFAULT = 0,
    wxWANTS_CHARS = 0x00040000,
    wxTAB_TRAVERSAL = 0x00010000,
    wxBG_STYLE_PAINT = 1,
    wxBG_STYLE_ERASE = 2,
    wxBG_STYLE_SYSTEM = 3,
    wxDEFAULT_FRAME_STYLE = (0x00000001 | 0x00000002 | 0x00000004 | 0x00000008 | 0x00000010),
    wxDEFAULT_DIALOG_STYLE = (0x00000200 | 0x00000800 | 0x00000001),
    wxRESIZE_BORDER = 0x00000040,
    wxMAXIMIZE_BOX = 0x00002000,
    wxMINIMIZE_BOX = 0x00004000,
    wxCAPTION = 0x00000001,
    wxCLOSE_BOX = 0x00001000,
    wxFRAME_NO_TASKBAR = 0x00001000,
    wxFRAME_TOOL_WINDOW = 0x00000400,
    wxSTAY_ON_TOP = 0x00008000,
    wxSP_LIVE_UPDATE = 0x0004,
    wxBU_EXACTFIT = 0x0001,
    wxTE_PROCESS_ENTER = 0x0400,
    wxTE_PROCESS_TAB = 0x0100,
    wxTE_NOHIDESEL = 0x0200,
    wxTE_MULTILINE = 0x0020,
    wxTE_READONLY = 0x0002,
    wxFD_OPEN = 1,
    wxFD_SAVE = 2,
    wxFD_OVERWRITE_PROMPT = 4,
    wxFD_FILE_MUST_EXIST = 0x20,
    wxFD_DEFAULT_STYLE = wxFD_OPEN,
    wxDD_DEFAULT_STYLE = 0,
    wxDD_DIR_MUST_EXIST = 0x1,
    wxITEM_NORMAL = 0,
    wxITEM_SEPARATOR = 1,
    wxITEM_CHECK = 2,
    wxITEM_RADIO = 3,
    wxACCEL_NORMAL = 0,
    wxACCEL_CTRL = 1,
    wxACCEL_ALT = 2,
    wxACCEL_SHIFT = 4,
    wxSB_VERTICAL = 4,
    wxSB_HORIZONTAL = 8,
    wxHORIZONTAL = 0,
    wxVERTICAL = 1,
    wxLEFT = 0x0010,
    wxRIGHT = 0x0020,
    wxTOP = 0x0040,
    wxBOTTOM = 0x0080,
    wxALL = (wxLEFT | wxRIGHT | wxTOP | wxBOTTOM),
    wxEXPAND = 0x2000,
    wxSHAPED = 0x1000,
    wxALIGN_INVALID = -1,
    wxALIGN_CENTER_HORIZONTAL = 0x0100,
    wxALIGN_CENTER_VERTICAL = 0x0200,
    wxALIGN_CENTER = (wxALIGN_CENTER_HORIZONTAL | wxALIGN_CENTER_VERTICAL),
    wxALIGN_LEFT = 0x0010,
    wxALIGN_TOP = 0x0040,
    wxALIGN_RIGHT = 0x0020,
    wxALIGN_BOTTOM = 0x0080,
    wxELLIPSIZE_NONE = 0,
    wxELLIPSIZE_START = 1,
    wxELLIPSIZE_MIDDLE = 2,
    wxELLIPSIZE_END = 3,
    wxFILE_SEP_PATH = L'/',
    wxC2S_HTML_SYNTAX = 0,
    wxIMAGE_QUALITY_NEAREST = 0,
    wxIMAGE_QUALITY_HIGH = 1,
    wxIMAGE_QUALITY_BILINEAR = 2,
    wxBITMAP_TYPE_INVALID = 0,
    wxBITMAP_TYPE_ICO = 3,
    wxBITMAP_TYPE_PNG = 15,
    wxDF_INVALID = 0,
    wxDF_TEXT = 1,
    wxDF_UNICODETEXT = 13,
    wxLANGUAGE_DEFAULT = 0,
    wxSYS_DEFAULT_GUI_FONT = 0,
    wxSYS_VSCROLL_X = 1,
    wxSYS_HSCROLL_Y = 2,
    wxOK = 0x0004,
    wxYES_NO = 0x0002,
    wxYES = 2,
    wxNO = 8,
};

enum {
    WXK_NONE = 0,
    WXK_BACK = 8,
    WXK_TAB = 9,
    WXK_RETURN = 13,
    WXK_ESCAPE = 27,
    WXK_SPACE = 32,
    WXK_DELETE = 127,
    WXK_START = 300,
    WXK_SHIFT = 306,
    WXK_ALT = 307,
    WXK_CONTROL = 308,
    WXK_END = 312,
    WXK_HOME = 313,
    WXK_LEFT = 314,
    WXK_UP = 315,
    WXK_RIGHT = 316,
    WXK_DOWN = 317,
    WXK_INSERT = 322,
    WXK_NUMPAD0 = 324,
    WXK_NUMPAD1 = 325,
    WXK_NUMPAD2 = 326,
    WXK_NUMPAD3 = 327,
    WXK_NUMPAD4 = 328,
    WXK_NUMPAD5 = 329,
    WXK_NUMPAD6 = 330,
    WXK_NUMPAD7 = 331,
    WXK_NUMPAD8 = 332,
    WXK_NUMPAD9 = 333,
    WXK_F1 = 340,
    WXK_F2 = 341,
    WXK_F3 = 342,
    WXK_F4 = 343,
    WXK_F5 = 344,
    WXK_F6 = 345,
    WXK_F7 = 346,
    WXK_F8 = 347,
    WXK_F9 = 348,
    WXK_F10 = 349,
    WXK_F11 = 350,
    WXK_F12 = 351,
    WXK_PAGEUP = 366,
    WXK_PAGEDOWN = 367,
    WXK_NUMPAD_ENTER = 370,
    WXK_NUMPAD_LEFT = 371,
    WXK_NUMPAD_RIGHT = 372,
    WXK_NUMPAD_UP = 373,
    WXK_NUMPAD_DOWN = 374,
    WXK_NUMPAD_HOME = 375,
    WXK_NUMPAD_END = 376,
    WXK_NUMPAD_PAGEUP = 377,
    WXK_NUMPAD_PAGEDOWN = 378,
};

enum {
    wxEVT_NULL = 0,
    wxEVT_FIRST = 10000,
    wxEVT_ANY = 0,
    wxEVT_ACTIVATE = wxEVT_FIRST + 1,
    wxEVT_ACTIVATE_APP,
    wxEVT_BUTTON,
    wxEVT_CHAR,
    wxEVT_CHAR_HOOK,
    wxEVT_CLOSE_WINDOW,
    wxEVT_CONTEXT_MENU,
    wxEVT_DESTROY,
    wxEVT_ENTER_WINDOW,
    wxEVT_ERASE_BACKGROUND,
    wxEVT_ICONIZE,
    wxEVT_KEY_DOWN,
    wxEVT_KEY_UP,
    wxEVT_KILL_FOCUS,
    wxEVT_LEAVE_WINDOW,
    wxEVT_LEFT_DCLICK,
    wxEVT_LEFT_DOWN,
    wxEVT_LEFT_UP,
    wxEVT_MENU,
    wxEVT_MENU_CLOSE,
    wxEVT_MENU_HIGHLIGHT,
    wxEVT_MENU_OPEN,
    wxEVT_MIDDLE_DCLICK,
    wxEVT_MIDDLE_DOWN,
    wxEVT_MIDDLE_UP,
    wxEVT_MOTION,
    wxEVT_MOUSEWHEEL,
    wxEVT_MOUSE_CAPTURE_LOST,
    wxEVT_PAINT,
    wxEVT_RIGHT_DCLICK,
    wxEVT_RIGHT_DOWN,
    wxEVT_RIGHT_UP,
    wxEVT_SET_FOCUS,
    wxEVT_SIZE,
    wxEVT_TEXT,
    wxEVT_TEXT_ENTER,
    wxEVT_TIMER,
    wxEVT_SCROLL_TOP,
    wxEVT_SCROLL_BOTTOM,
    wxEVT_SCROLL_LINEUP,
    wxEVT_SCROLL_LINEDOWN,
    wxEVT_SCROLL_PAGEUP,
    wxEVT_SCROLL_PAGEDOWN,
    wxEVT_SCROLL_THUMBTRACK,
    wxEVT_SCROLL_THUMBRELEASE,
    wxEVT_SCROLL_CHANGED,
    wxEVT_MENU_LAST
};

// 命令面 ID 常量（wxID_* 之外的常用 ID）
enum {
    wxID_TOOLBAR = 5105,
};

#endif // SR_SDLCOMPAT_BASE_H
