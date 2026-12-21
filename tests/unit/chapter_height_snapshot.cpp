// chapter_height_snapshot.cpp —— litehtml 升级的「章高快照」（test-only）。
//
// 为什么需要它：升级唯一可能悄悄伤到用户的地方是**分页漂移**——同一本书同一章
// 在换树后高度变了，用户翻页位置、页码、进度全跟着变。逐像素 golden 只能覆盖
// 少数页面，章高档能覆盖整个语料，且判据简单（差异逐条判「修正 / 回归」）。
//
// 用法：
//   chapter_height_snapshot <data-dir> <out-csv> [width] [max-chapters-per-book]
// 输出：每行 `书|章序号|章高（CSS px，两位小数）|状态`
//   状态：OK / LOAD_FAIL:kind / EMPTY / SKIP:<原因>
//
// 纪律（见 skills/assertion-discipline）：
//   · 不吞失败：加载失败要写进 CSV 并计入 fail；
//   · 零样本算失败：全书 0 章产出 → 退出码非 0；
//   · 宽度写进文件名/首行，跨宽度不可比。

#include "../Book/Book.h"
#include "../Book/BookFactory.h"
#include "../Render/HeadlessRenderer.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

static const char* kExts[] = {".epub", ".txt", ".md", ".html", ".htm"};

static bool has_wanted_ext(const std::string& name)
{
    const std::size_t dot = name.find_last_of('.');
    if (dot == std::string::npos) return false;
    std::string ext;
    for (std::size_t i = dot; i < name.size(); ++i) {
        char c = name[i];
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        ext.push_back(c);
    }
    for (const char* wanted : kExts)
        if (ext == wanted) return true;
    return false;
}

int main(int argc, char** argv)
{
    if (argc < 3) {
        std::printf("usage: chapter_height_snapshot <data-dir> <out-csv> [width] [max-chapters]\n");
        return 2;
    }
    const fs::path data_dir = fs::u8path(argv[1]);
    const fs::path out_csv = fs::u8path(argv[2]);
    const int width = (argc > 3) ? std::atoi(argv[3]) : 720;
    const int max_chapters = (argc > 4) ? std::atoi(argv[4]) : 40;
    if (width <= 0 || max_chapters <= 0) { std::printf("bad width/max_chapters\n"); return 2; }

    std::vector<fs::path> books;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(data_dir, ec)) {
        if (!entry.is_regular_file()) continue;
        const std::string name = entry.path().filename().u8string();
        if (name.empty() || name.front() == '_') continue;   // _cover.epub 之类探针样本跳过
        if (has_wanted_ext(name)) books.push_back(entry.path());
    }
    std::sort(books.begin(), books.end());

    std::ofstream out(out_csv, std::ios::binary);
    if (!out) { std::printf("cannot write %s\n", out_csv.u8string().c_str()); return 2; }
    out << "# chapter_height_snapshot width=" << width << " max_chapters=" << max_chapters << "\n";

    int rows = 0, fails = 0;
    for (const auto& path : books) {
        const std::string name = path.filename().u8string();
        std::shared_ptr<Book> book = BookFactory::create(path.u8string());
        if (!book || !book->load(path.u8string())) {
            const int kind = book ? static_cast<int>(book->load_error_kind()) : -1;
            out << name << "|0|0.00|LOAD_FAIL:" << kind << "\n";
            ++fails;
            continue;
        }
        const auto& spine = book->get_spine();
        const int n = std::min<int>(static_cast<int>(spine.size()), max_chapters);
        for (int i = 0; i < n; ++i) {
            const ChapterContent cc = book->get_content(spine[static_cast<std::size_t>(i)].href);
            if (cc.html.empty()) {
                out << name << "|" << i << "|0.00|EMPTY\n";
                ++rows;
                continue;
            }
            const double h = render::measure_html_height(cc.html, width);
            out << name << "|" << i << "|" << std::fixed << h << "|OK\n";
            ++rows;
        }
    }
    out.flush();

    std::printf("chapter_height_snapshot: books=%zu rows=%d load_fail=%d width=%d -> %s\n",
                books.size(), rows, fails, width, out_csv.u8string().c_str());
    // 零样本算失败（判据纪律）：一条章高都没量到，说明样本或排版路径根本没跑。
    if (rows == 0) { std::printf("FAIL: no chapter heights measured\n"); return 1; }
    return 0;
}
