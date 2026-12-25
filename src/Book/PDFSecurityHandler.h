#ifndef PDF_SECURITY_HANDLER_H
#define PDF_SECURITY_HANDLER_H

// PDFSecurityHandler.h —— Standard 安全处理器（ISO 32000-1 §7.6.3 / §7.6.4，PDF 2.0 同）：
//
//   R2/R3：RC4 40/128；R4：RC4-128 或 AES-128（/CF /AESV2）；R5/R6：AES-256（/CF /AESV3）。
//   口令：空口令自动尝试；非空用户口令 → password_required()，由宿主提示输入后重开。
//   权限位 /P 不强制执行（与多数阅读器一致）。
//
// 对象级解密：流与字符串按「对象号 + 代际号」派生各自密钥（R2–R4）或共用文件密钥 + 内嵌 IV
// （R5/R6，AESV3）。/Encrypt 字典自身不加密，由调用方跳过。

#include <cstdint>
#include <string>
#include <vector>

#include "PDFObject.h"

namespace pdfdoc {

class PDFSecurityHandler {
 public:
  ~PDFSecurityHandler();

  // encrypt_dict：trailer 的 /Encrypt 所指的字典；file_id：trailer /ID 的第一个串。
  // password：空 = 先试空口令。失败时 error() 给出原因。
  bool init(const PDFValue& encrypt_dict, const std::string& file_id, const std::string& password);

  bool ready() const { return ready_; }
  bool password_required() const { return password_required_; }
  const std::string& error() const { return error_; }
  int revision() const { return r_; }
  int key_bits() const { return static_cast<int>(key_len_ * 8); }
  bool aes() const { return str_method_ == Method::AESV2 || str_method_ == Method::AESV3; }
  bool encrypt_metadata() const { return encrypt_metadata_; }

  // 对象级解密（无效/未就绪时原样返回 false）。
  bool decrypt_string(int objnum, int gen, std::string& s) const;
  bool decrypt_stream(int objnum, int gen, std::vector<uint8_t>& data) const;

  // R6 口令散列（Algorithm 2.B），对外暴露供测试向量校验。
  static std::vector<uint8_t> hash_r6(const std::string& password, const std::vector<uint8_t>& salt,
                                      const std::vector<uint8_t>& udata);

 private:
  enum class Method { None, RC4, AESV2, AESV3 };

  bool init_legacy(const PDFValue& enc, const std::string& file_id, const std::string& password);
  bool init_aes256(const PDFValue& enc, const std::string& password);
  void compute_legacy_key(const std::vector<uint8_t>& padded_pw, const std::string& o_enc,
                          const std::string& file_id);
  bool user_key_matches(const std::string& u_enc) const;
  bool check_user_password(const std::string& password, const std::string& o_enc,
                           const std::string& u_enc, const std::string& file_id);
  bool derive_user_from_owner(const std::string& owner_pw, const std::string& o_enc,
                              const std::string& u_enc);
  std::vector<uint8_t> object_key(int objnum, int gen, bool aes_salt) const;
  bool decrypt_bytes(int objnum, int gen, bool is_stream, std::vector<uint8_t>& data) const;
  Method method_for(bool is_stream) const;

  bool ready_ = false;
  bool password_required_ = false;
  std::string error_;
  int v_ = 0;
  int r_ = 0;
  int32_t p_ = 0;
  bool encrypt_metadata_ = true;
  std::size_t key_len_ = 5;
  std::vector<uint8_t> key_;
  std::string o_, u_;
  std::string file_id_;
  Method str_method_ = Method::RC4;
  Method stm_method_ = Method::RC4;
};

}  // namespace pdfdoc

#endif  // PDF_SECURITY_HANDLER_H
