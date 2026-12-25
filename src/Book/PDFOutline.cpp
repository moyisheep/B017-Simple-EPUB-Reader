#include "PDFOutline.h"

#include <functional>
#include <map>
#include <set>
#include <string>

#include "PDFMetadata.h"
#include "PDFPages.h"
#include "PDFResolver.h"

namespace pdfdoc {

namespace {

void walk_name_tree(PDFResolver& res, const std::shared_ptr<const PDFValue>& node,
                    std::map<std::string, PDFValue>& out, int depth) {
    if (!node || !node->is_dict() || depth > 64) return;
    if (const PDFValue* names = node->find("Names"); names && names->is_array()) {
        for (std::size_t i = 0; i + 1 < names->arr.size(); i += 2) {
            const PDFValue& k = names->arr[i];
            if (k.is_string()) out.emplace(k.s, names->arr[i + 1]);
            else if (k.is_name()) out.emplace(k.s, names->arr[i + 1]);
        }
    }
    if (const PDFValue* kids = node->find("Kids"); kids && kids->is_array()) {
        for (const PDFValue& k : kids->arr) {
            if (!k.is_ref()) continue;
            walk_name_tree(res, res.get(static_cast<int>(k.i)), out, depth + 1);
        }
    }
}

}  // namespace

std::vector<PDFOutlineItem> PDFOutline::read(PDFResolver& resolver,
                                             const std::shared_ptr<const PDFValue>& catalog,
                                             PDFPages& pages) {
    std::vector<PDFOutlineItem> out;
    if (!catalog || !catalog->is_dict()) return out;
    const PDFValue* outlines_ref = catalog->find("Outlines");
    if (!outlines_ref) return out;
    auto root = resolver.deref(outlines_ref);
    if (!root || !root->is_dict()) return out;

    // 命名目标表：/Names /Dests（名字树）+ Catalog /Dests（字典）
    std::map<std::string, PDFValue> named;
    if (const PDFValue* names = catalog->find("Names"); names) {
        auto names_dict = resolver.deref(names);
        if (names_dict && names_dict->is_dict()) {
            if (const PDFValue* dests = names_dict->find("Dests"); dests) {
                walk_name_tree(resolver, resolver.deref(dests), named, 0);
            }
        }
    }
    if (const PDFValue* dests = catalog->find("Dests"); dests) {
        auto d = resolver.deref(dests);
        if (d && d->is_dict()) {
            for (const auto& kv : d->dict) named.emplace(kv.first, kv.second);
        }
    }

    std::function<int(const PDFValue&, int)> page_of_dest;
    page_of_dest = [&](const PDFValue& dest, int depth) -> int {
        if (dest.is_array() && !dest.arr.empty() && dest.arr[0].is_ref()) {
            return pages.index_of_page_object(static_cast<int>(dest.arr[0].i));
        }
        if (dest.is_string() || dest.is_name()) {
            if (depth > 2) return -1;
            auto it = named.find(dest.s);
            if (it == named.end()) return -1;
            return page_of_dest(it->second, depth + 1);
        }
        return -1;
    };

    std::set<int> visited;
    int total = 0;
    std::function<void(int, int)> walk = [&](int item_obj, int depth) {
        int cur = item_obj;
        for (int guard = 0; cur > 0 && guard < 10000; ++guard) {
            if (depth > 64 || total >= 10000) return;
            if (!visited.insert(cur).second) return;
            auto node = resolver.get(cur);
            if (!node || !node->is_dict()) return;
            PDFOutlineItem item;
            if (const PDFValue* t = node->find("Title")) item.title = pdf_decode_text_string(*t);
            item.depth = depth;
            item.page = -1;
            if (const PDFValue* dest = node->find("Dest"); dest) {
                item.page = page_of_dest(*dest, 0);
            } else if (const PDFValue* act = node->find("A"); act) {
                auto a = resolver.deref(act);
                if (a && a->is_dict() && a->name_of("S") == "GoTo") {
                    if (const PDFValue* d = a->find("D")) item.page = page_of_dest(*d, 0);
                }
            }
            out.push_back(std::move(item));
            ++total;
            if (depth < 64) {
                if (const PDFValue* first = node->find("First"); first && first->is_ref()) {
                    walk(static_cast<int>(first->i), depth + 1);
                }
            }
            const PDFValue* next = node->find("Next");
            if (!next || !next->is_ref()) break;
            cur = static_cast<int>(next->i);
        }
    };
    if (const PDFValue* first = root->find("First"); first && first->is_ref()) {
        walk(static_cast<int>(first->i), 0);
    }
    return out;
}

}  // namespace pdfdoc
