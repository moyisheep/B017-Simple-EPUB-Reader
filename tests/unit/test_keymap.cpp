// SIMP-34：键位表自检。
//
// 这条测试守的是「单一来源」本身：动作有绑定、绑定无重复、绑定能解析回来，
// 以及几条用户点名的键真的落在预期动作上（F11=全屏、Tab=目录、Esc=链入口）。
// 它不看渲染，也不需要开应用 —— 键位表是纯数据，坏了必须在这里先红。

#include "../../src/App/KeyMap.h"
#include "../../src/App/AccelDefs.h"

#include <cstdio>
#include <map>
#include <set>
#include <string>

namespace {

int g_fail = 0;

void check(bool ok, const std::string& what)
{
    if (ok) {
        std::printf("ok   %s\n", what.c_str());
        return;
    }
    std::printf("FAIL %s\n", what.c_str());
    ++g_fail;
}

cmds::KeyGesture g(int key, bool ctrl = false, bool shift = false, bool alt = false)
{
    cmds::KeyGesture x;
    x.key = key;
    x.ctrl = ctrl;
    x.shift = shift;
    x.alt = alt;
    return x;
}

const keymap::Binding* hit(const cmds::KeyGesture& gg)
{
    return keymap::resolve(keymap::Scope::Reading, gg);
}

} // namespace

int main()
{
    // ① 表自身的一致性（无重复、无孤儿动作、每条都能解析回来）。
    std::string err;
    const bool ok = keymap::self_check(&err);
    check(ok, "self_check" + (ok ? std::string() : (": " + err)));

    // ② 样本数必须是真实条数，别让「空表也算通过」蒙过去。
    check(keymap::table().size() >= 20,
          "table has >= 20 bindings (actual " + std::to_string(keymap::table().size()) + ")");

    // ③ 用户点名的键落在预期动作上。
    const keymap::Binding* b = nullptr;

    // 菜单栏/状态栏只由 accel 表绑定 —— keymap 里必须**没有**这两个手势，
    // 否则一次按键会走两条路（症状是「按一下切换两下」）。
    check(hit(g('M', true)) == nullptr, "Ctrl+M 不在 keymap（由 accel 表独占）");
    check(hit(g('J', true)) == nullptr, "Ctrl+J 不在 keymap（由 accel 表独占）");

    b = hit(g(cmds::Key_F11));
    check(b && b->action == keymap::Action::ToggleFullscreen,
          "F11 -> toggle_fullscreen（临时桥；SIMP-17 的命令落地后改 RunCommand）");
    check(hit(g(cmds::Key_F11, true)) == nullptr && hit(g(cmds::Key_F11, false, true)) == nullptr,
          "F11 has no ctrl/shift variants (no accel collision)");

    b = hit(g(cmds::Key_Tab));
    check(b && b->action == keymap::Action::RunCommand && b->has_cmd &&
              b->cmd == cmds::Cmd::ToggleToc,
          "Tab -> ToggleToc");

    b = hit(g(cmds::Key_Escape));
    check(b && b->action == keymap::Action::Dismiss, "Esc -> dismiss");

    b = hit(g(cmds::Key_PageDown));
    check(b && b->action == keymap::Action::PageNext, "PgDn -> page_next");
    b = hit(g(cmds::Key_PageUp));
    check(b && b->action == keymap::Action::PagePrev, "PgUp -> page_prev");
    b = hit(g(' '));
    check(b && b->action == keymap::Action::PageNext, "Space -> page_next");
    b = hit(g(' ', false, true));
    check(b && b->action == keymap::Action::PagePrev, "Shift+Space -> page_prev");
    b = hit(g(cmds::Key_Home, true));
    check(b && b->action == keymap::Action::DocTopGlobal, "Ctrl+Home -> doc_top_global");
    b = hit(g(cmds::Key_End, true));
    check(b && b->action == keymap::Action::DocBottomGlobal, "Ctrl+End -> doc_bottom_global");
    b = hit(g('=', true, true));
    check(b && b->action == keymap::Action::LineSpacingNext, "Ctrl+Shift+= -> line_spacing_next");
    b = hit(g('-', true, true));
    check(b && b->action == keymap::Action::LineSpacingPrev, "Ctrl+Shift+- -> line_spacing_prev");
    b = hit(g(cmds::Key_F3));
    check(b && b->action == keymap::Action::FindNext, "F3 -> find_next");
    b = hit(g(cmds::Key_F3, false, true));
    check(b && b->action == keymap::Action::FindPrev, "Shift+F3 -> find_prev");
    b = hit(g('C', true));
    check(b && b->action == keymap::Action::CopySelection, "Ctrl+C -> copy_selection");

    // ④ 「无修饰的方向键必须存在」——它们同时决定长按连翻要接哪几颗键。
    check(hit(g(cmds::Key_Up)) && hit(g(cmds::Key_Down)) && hit(g(cmds::Key_Left)) &&
              hit(g(cmds::Key_Right)),
          "arrow keys all bound");

    // ⑤ 未登记的键必须返回 nullptr（不能默认吃键，否则输入框/其它窗口收不到键）。
    check(hit(g('Z')) == nullptr && hit(g(cmds::Key_F9)) == nullptr,
          "unbound keys resolve to nullptr");

    // ⑥ id 是动作名，同一动作可以有多个手势（PgDn 与 Space 都是 page_next），
    // 所以「id 唯一」不是要求；要求的是 id 非空、且 id ↔ 动作是一对一
    // （同一个 id 不能指向两个不同动作——那才是「按一下做两下」的来源）。
    bool idOk = true;
    std::string idProblem;
    std::set<std::string> ids;
    std::map<std::string, keymap::Action> idToAction;
    for (const keymap::Binding& x : keymap::table()) {
        const std::string id = x.id ? x.id : "";
        if (id.empty()) { idOk = false; idProblem = "empty id"; break; }
        ids.insert(id);
        auto it = idToAction.find(id);
        if (it == idToAction.end()) {
            idToAction[id] = x.action;
        } else if (it->second != x.action) {
            idOk = false;
            idProblem = id + " 指向两个动作";
            break;
        }
    }
    check(idOk, "binding ids non-empty and 1:1 with actions" +
                    (idOk ? std::string() : (": " + idProblem)));
    check(ids.size() >= 10, "id 数量合理（实际 " + std::to_string(ids.size()) + "）");

    // ⑦ 两张表不许有重复绑定：accel（用户可改的壳层手势）与 keymap（阅读作用域）
    // 的交集必须为空。重复登记的可见症状是「按一下切换两下」——本仓真出现过，
    // 所以这条做成硬断言：冲突时打印键组合与两边的动作 id。
    {
        struct Parsed {
            cmds::KeyGesture g;
            std::string gesture;
            std::string accel_key;
        };
        std::vector<Parsed> accelGestures;
        bool parseOk = true;

        auto namedKey = [](const std::string& name, int& out) {
            if (name.size() == 1) {
                out = static_cast<unsigned char>(name[0]);
                return true;
            }
            static const struct { const char* n; int k; } kNamed[] = {
                {"F1", cmds::Key_F1}, {"F2", cmds::Key_F2}, {"F3", cmds::Key_F3},
                {"F4", cmds::Key_F4}, {"F5", cmds::Key_F5}, {"F6", cmds::Key_F6},
                {"F7", cmds::Key_F7}, {"F8", cmds::Key_F8}, {"F9", cmds::Key_F9},
                {"F10", cmds::Key_F10}, {"F11", cmds::Key_F11}, {"F12", cmds::Key_F12},
                {"Up", cmds::Key_Up}, {"Down", cmds::Key_Down},
                {"Left", cmds::Key_Left}, {"Right", cmds::Key_Right},
                {"Home", cmds::Key_Home}, {"End", cmds::Key_End},
                {"PageUp", cmds::Key_PageUp}, {"PageDown", cmds::Key_PageDown},
                {"Tab", cmds::Key_Tab}, {"Return", cmds::Key_Return},
                {"Escape", cmds::Key_Escape}, {"Space", ' '},
                {"Insert", cmds::Key_Insert}, {"Delete", cmds::Key_Delete},
            };
            for (const auto& e : kNamed) {
                if (name == e.n) { out = e.k; return true; }
            }
            return false;
        };

        for (std::size_t i = 0; i < accel::count(); ++i) {
            const accel::Def& d = accel::table()[i];
            std::string spec = d.def ? d.def : "";
            while (!spec.empty()) {
                const std::size_t semi = spec.find(';');
                const std::string one = spec.substr(0, semi);
                spec = (semi == std::string::npos) ? std::string() : spec.substr(semi + 1);
                if (one.empty()) continue;
                Parsed pr;
                pr.gesture = one;
                pr.accel_key = d.key;
                std::string name = one;
                for (;;) {
                    if (name.rfind("Ctrl+", 0) == 0) { pr.g.ctrl = true; name = name.substr(5); }
                    else if (name.rfind("Shift+", 0) == 0) { pr.g.shift = true; name = name.substr(6); }
                    else if (name.rfind("Alt+", 0) == 0) { pr.g.alt = true; name = name.substr(4); }
                    else break;
                }
                int key = 0;
                if (!namedKey(name, key)) { parseOk = false; continue; }
                pr.g.key = key;
                accelGestures.push_back(pr);
            }
        }

        // 先证明解析器不是「什么都没解析出来」——否则交集为空是假绿。
        check(parseOk, "accel 默认手势全部可解析");
        check(accelGestures.size() >= accel::count(),
              "accel 手势样本数 >= 条目数（实际 " + std::to_string(accelGestures.size()) +
                  " vs " + std::to_string(accel::count()) + "）");

        std::vector<std::string> conflicts;
        for (const Parsed& pr : accelGestures) {
            for (const keymap::Binding& b : keymap::table()) {
                if (b.gesture.key != pr.g.key || b.gesture.ctrl != pr.g.ctrl ||
                    b.gesture.shift != pr.g.shift || b.gesture.alt != pr.g.alt) {
                    continue;
                }
                conflicts.push_back(pr.gesture + "：accel[" + pr.accel_key + "] ↔ keymap[" +
                                    std::string(b.id) + "]");
            }
        }
        std::string joined;
        for (const std::string& c : conflicts) joined += " | " + c;
        check(conflicts.empty(), "accel 与 keymap 无重复绑定" + joined);
    }

    if (g_fail == 0) std::printf("\nPASS keymap (%zu bindings)\n", keymap::table().size());
    else std::printf("\nFAILED %d check(s)\n", g_fail);
    return g_fail == 0 ? 0 : 1;
}
