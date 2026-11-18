#include "BookFactory.h"
#include "EPUBBook.h"
#include "MOBIBook.h"
#include "DJVUBook.h"
#include "TXTBook.h"
#include "HtmlBook.h"
#include "MarkdownBook.h"
#include "CBZBook.h"
#include "CBRBook.h"
#include "CHMBook.h"
#include <cctype>

namespace {

    // 取小写扩展名（含点）；无扩展名返回空
    std::string lower_ext(const std::string& path) {
        const size_t pos = path.find_last_of('.');
        if (pos == std::string::npos) return {};
        std::string ext = path.substr(pos);
        for (auto& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return ext;
    }

} // anonymous namespace

std::shared_ptr<Book> BookFactory::create(const std::string& path) {
    const std::string ext = lower_ext(path);
    if (ext == ".epub") return std::make_shared<EPUBBook>();
    if (ext == ".mobi" || ext == ".azw" || ext == ".azw3" || ext == ".prc")
        return std::make_shared<mobi::MobiBook>();
    if (ext == ".djvu") return std::make_shared<DjVuBook>();
    if (ext == ".txt" || ext == ".log") return std::make_shared<TextBook>();
    if (ext == ".html" || ext == ".xhtml" || ext == ".htm" || ext == ".xht")
        return std::make_shared<HtmlBook>();
    if (ext == ".md" || ext == ".markdown")
        return std::make_shared<MarkdownBook>();
    if (ext == ".cbz" || ext == ".zip")
        return std::make_shared<CBZBook>();
    if (ext == ".cbr")
        return std::make_shared<CBRBook>();
    if (ext == ".chm")
        return std::make_shared<CHMBook>();
    // pdf 暂不支持
    return nullptr;
}

bool BookFactory::is_supported(const std::string& path) {
    return create(path) != nullptr;
}
