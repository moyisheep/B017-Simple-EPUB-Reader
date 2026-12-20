// SIMP-31：诊断通道命令注册表回归（重名拒绝 / 未知命令可读报错 / 成功与失败都显式返回）。
//
// 这三条锁的是「取证通道不再骗人」这个语义：
//   * 重名必须被拒绝（启动断言靠它 abort，而不是先注册者永久吃掉命令）；
//   * 成功与失败都必须有返回体，失败必须带可读原因（不许静默 0 次循环）；
//   * 未知/空命令名要给可读原因并附最接近的命令名（手误一眼能看出来）。
#include "DiagChannel.h"

#include <cstdio>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

void check(bool cond, const char* what)
{
    std::printf("%s %s\n", cond ? "PASS" : "FAIL", what);
    if (!cond) ++g_failures;
}

} // namespace

int main()
{
    diag::Registry reg;
    check(!reg.has("view.scroll"), "空注册表不含 view.scroll");

    const bool first = reg.add(
        "view.scroll",
        [](const std::vector<std::string>& args) {
            return diag::Reply::success("steps=" + (args.empty() ? std::string("-") : args[0]));
        },
        "test:1");
    check(first, "首次注册成功");
    check(reg.has("view.scroll"), "注册后 has() 为真");

    // 反向用例：重名注册必须失败，并给出两处注册点（finalize 就是拿这个 abort 的）。
    const bool second = reg.add(
        "view.scroll",
        [](const std::vector<std::string>&) { return diag::Reply::success("dup"); },
        "test:2");
    check(!second, "重名注册被拒绝");
    check(reg.duplicate_error().find("view.scroll") != std::string::npos, "重名报错含命令名");
    check(reg.duplicate_error().find("test:1") != std::string::npos &&
              reg.duplicate_error().find("test:2") != std::string::npos,
          "重名报错含两处注册点");
    check(reg.names().size() == 1, "重名没有插入第二条");

    // 成功路径：参数进、返回体出，原样带出。
    const diag::Reply ok = reg.invoke("view.scroll", {"40"});
    check(ok.ok && ok.text == "steps=40", "成功返回体原样带出");

    // 失败路径：处理器给的错误必须原样带到客户端（带可读原因）。
    reg.add(
        "book.open",
        [](const std::vector<std::string>&) { return diag::Reply::error("找不到文件：x.epub"); },
        "test:3");
    const diag::Reply bad = reg.invoke("book.open", {});
    check(!bad.ok && bad.text.find("找不到文件") != std::string::npos, "失败返回体带可读原因");

    // 未知命令：失败 + 最接近的命令名提示（编辑距离 1 的 view.scrol）。
    const diag::Reply unknown = reg.invoke("view.scrol", {});
    check(!unknown.ok, "未知命令返回失败");
    check(unknown.text.find("view.scroll") != std::string::npos, "未知命令给出最接近的命令名");

    // 边界：空命令名不能崩，也必须给可读原因。
    const diag::Reply empty = reg.invoke("", {});
    check(!empty.ok && !empty.text.empty(), "空命令名给可读原因");

    // 空处理器不能静默成功。
    reg.add("broken", diag::Handler(), "test:4");
    const diag::Reply broken = reg.invoke("broken", {});
    check(!broken.ok && broken.text.find("空处理器") != std::string::npos, "空处理器明确报错");

    if (g_failures) {
        std::printf("FAILED %d\n", g_failures);
        return 1;
    }
    std::printf("ALL PASS\n");
    return 0;
}
