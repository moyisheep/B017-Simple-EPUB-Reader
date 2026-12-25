#include "PDFPages.h"

#include <cmath>
#include <functional>
#include <utility>
#include <vector>

#include "PDFResolver.h"

namespace pdfdoc {

namespace {

int page_rotate_normalize(int r) {
    int v = r % 360;
    if (v < 0) v += 360;
    v = ((v + 45) / 90) * 90;
    return v % 360;
}

bool read_box(const PDFValue* v, double& x0, double& y0, double& x1, double& y1) {
    if (!v || !v->is_array() || v->arr.size() != 4) return false;
    for (const PDFValue& e : v->arr) {
        if (!e.is_number()) return false;
    }
    x0 = v->arr[0].number();
    y0 = v->arr[1].number();
    x1 = v->arr[2].number();
    y1 = v->arr[3].number();
    if (x1 < x0) std::swap(x0, x1);
    if (y1 < y0) std::swap(y0, y1);
    return true;
}

}  // namespace

bool PDFPages::init(PDFResolver& resolver, std::shared_ptr<const PDFValue> catalog, std::string* err) {
    res_ = &resolver;
    catalog_ = std::move(catalog);
    root_.reset();
    count_ = 0;
    if (!catalog_ || !catalog_->is_dict()) {
        if (err) *err = "catalog is not a dictionary";
        return false;
    }
    const PDFValue* pages = catalog_->find("Pages");
    if (!pages) {
        if (err) *err = "catalog has no /Pages";
        return false;
    }
    root_ = resolver.deref(pages);
    if (!root_ || !root_->is_dict()) {
        if (err) *err = "page tree root is not a dictionary";
        return false;
    }
    const PDFValue* cnt = root_->find("Count");
    if (cnt && cnt->is_int() && cnt->i > 0) count_ = static_cast<int>(cnt->i);
    if (count_ <= 0) {
        // 缺 /Count：退化为遍历叶子计数（深度受限）
        int n = 0;
        std::vector<std::shared_ptr<const PDFValue>> stack;
        stack.push_back(root_);
        for (int guard = 0; !stack.empty() && guard < 100000; ++guard) {
            auto node = stack.back();
            stack.pop_back();
            if (!node || !node->is_dict()) continue;
            const PDFValue* kids = node->find("Kids");
            if (!kids || !kids->is_array()) {
                ++n;
                continue;
            }
            for (const PDFValue& k : kids->arr) {
                if (k.is_ref()) stack.push_back(resolver.get(static_cast<int>(k.i)));
            }
        }
        count_ = n;
    }
    return count_ > 0;
}

bool PDFPages::find_page(int index, std::shared_ptr<const PDFValue>& page, int& rotate_out) {
    page.reset();
    rotate_out = 0;
    if (!res_ || !root_ || index < 0) return false;
    std::shared_ptr<const PDFValue> node = root_;
    int idx = index;
    int rotate = 0;
    for (int depth = 0; depth < 64 && node; ++depth) {
        if (const PDFValue* r = node->find("Rotate"); r && r->is_int()) rotate = static_cast<int>(r->i);
        const PDFValue* kids = node->find("Kids");
        if (!kids || !kids->is_array()) {
            if (idx != 0) return false;
            page = node;
            rotate_out = rotate;
            return true;
        }
        bool descended = false;
        for (const PDFValue& k : kids->arr) {
            if (!k.is_ref()) continue;
            auto kid = res_->get(static_cast<int>(k.i));
            if (!kid || !kid->is_dict()) continue;
            int cnt = 1;
            const PDFValue* kk = kid->find("Kids");
            if (kk && kk->is_array()) {
                const PDFValue* c = kid->find("Count");
                cnt = (c && c->is_int() && c->i > 0) ? static_cast<int>(c->i) : 1;
            }
            if (idx < cnt) {
                node = kid;
                descended = true;
                break;
            }
            idx -= cnt;
        }
        if (!descended) return false;
    }
    return false;
}

std::shared_ptr<const PDFValue> PDFPages::page_dict(int index) {
    std::shared_ptr<const PDFValue> page;
    int rot = 0;
    if (!find_page(index, page, rot)) return nullptr;
    return page;
}

PDFPageSize PDFPages::page_size(int index) {
    PDFPageSize out;
    if (!res_ || !root_ || index < 0) return out;
    std::shared_ptr<const PDFValue> node = root_;
    int idx = index;
    double mx0 = 0, my0 = 0, mx1 = 612, my1 = 792;
    double cx0 = 0, cy0 = 0, cx1 = 0, cy1 = 0;
    bool has_media = false, has_crop = false;
    int rotate = 0;
    for (int depth = 0; depth < 64 && node; ++depth) {
        if (const PDFValue* r = node->find("Rotate"); r && r->is_int()) rotate = static_cast<int>(r->i);
        if (double a, b, c, d; read_box(node->find("MediaBox"), a, b, c, d)) {
            mx0 = a; my0 = b; mx1 = c; my1 = d;
            has_media = true;
        }
        if (double a, b, c, d; read_box(node->find("CropBox"), a, b, c, d)) {
            cx0 = a; cy0 = b; cx1 = c; cy1 = d;
            has_crop = true;
        }
        const PDFValue* kids = node->find("Kids");
        if (!kids || !kids->is_array()) {
            if (idx != 0) return out;
            break;
        }
        bool descended = false;
        for (const PDFValue& k : kids->arr) {
            if (!k.is_ref()) continue;
            auto kid = res_->get(static_cast<int>(k.i));
            if (!kid || !kid->is_dict()) continue;
            int cnt = 1;
            const PDFValue* kk = kid->find("Kids");
            if (kk && kk->is_array()) {
                const PDFValue* c = kid->find("Count");
                cnt = (c && c->is_int() && c->i > 0) ? static_cast<int>(c->i) : 1;
            }
            if (idx < cnt) {
                node = kid;
                descended = true;
                break;
            }
            idx -= cnt;
        }
        if (!descended) return out;
    }
    if (!has_media && !has_crop) {
        mx0 = 0; my0 = 0; mx1 = 612; my1 = 792;
    }
    if (has_crop) {
        out.width_pt = std::fabs(cx1 - cx0);
        out.height_pt = std::fabs(cy1 - cy0);
    } else {
        out.width_pt = std::fabs(mx1 - mx0);
        out.height_pt = std::fabs(my1 - my0);
    }
    out.rotate = page_rotate_normalize(rotate);
    return out;
}

std::shared_ptr<const PDFValue> PDFPages::page_resources(int index) {
    if (!res_ || !root_ || index < 0) return nullptr;
    std::shared_ptr<const PDFValue> node = root_;
    int idx = index;
    PDFValue inherited;
    bool has_inherited = false;
    for (int depth = 0; depth < 64 && node; ++depth) {
        if (const PDFValue* r = node->find("Resources"); r) {
            auto res = res_->deref(r);
            if (res && res->is_dict()) {
                inherited = *res;
                has_inherited = true;
            }
        }
        const PDFValue* kids = node->find("Kids");
        if (!kids || !kids->is_array()) {
            if (idx != 0) return nullptr;
            if (has_inherited) return std::make_shared<const PDFValue>(std::move(inherited));
            return nullptr;
        }
        bool descended = false;
        for (const PDFValue& k : kids->arr) {
            if (!k.is_ref()) continue;
            auto kid = res_->get(static_cast<int>(k.i));
            if (!kid || !kid->is_dict()) continue;
            int cnt = 1;
            const PDFValue* kk = kid->find("Kids");
            if (kk && kk->is_array()) {
                const PDFValue* c = kid->find("Count");
                cnt = (c && c->is_int() && c->i > 0) ? static_cast<int>(c->i) : 1;
            }
            if (idx < cnt) {
                node = kid;
                descended = true;
                break;
            }
            idx -= cnt;
        }
        if (!descended) return nullptr;
    }
    return nullptr;
}

int PDFPages::index_of_page_object(int objnum) {
    if (!res_ || !root_) return -1;
    int counter = 0;
    int found = -1;
    std::function<bool(const std::shared_ptr<const PDFValue>&, int)> walk =
        [&](const std::shared_ptr<const PDFValue>& node, int onum) -> bool {
        if (!node || !node->is_dict()) return false;
        const PDFValue* kids = node->find("Kids");
        if (!kids || !kids->is_array()) {
            if (onum == objnum) {
                found = counter;
                return true;
            }
            ++counter;
            return false;
        }
        for (const PDFValue& k : kids->arr) {
            if (!k.is_ref()) continue;
            auto kid = res_->get(static_cast<int>(k.i));
            if (!kid) continue;
            if (walk(kid, static_cast<int>(k.i))) return true;
        }
        return false;
    };
    walk(root_, -1);
    return found;
}

}  // namespace pdfdoc
