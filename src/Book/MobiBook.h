#ifndef MOBI_BOOK_H
#define MOBI_BOOK_H

#include <string>
#include <vector>
#include <map>
#include <cstdint>
#include <memory>
#include <fstream>
#include <sstream>
#include <algorithm>
#include <cstring>
#include <mutex>
#include "Book.h"
#include "OnDemand.h"

namespace mobi {

    // ==================== 数据结构定义 ====================

#pragma pack(push, 1)

// PDB头
// 根据规范修正的 PDB 头结构
    struct PDBHeader {
        char name[32];                  // 数据库名称，以0终止
        uint16_t attributes;            // 属性位域
        uint16_t version;               // 文件版本
        uint32_t creation_time;         // 创建时间：自1904年1月1日以来的秒数
        uint32_t modification_time;     // 修改时间
        uint32_t backup_time;          // 最后备份时间
        uint32_t modification_number;   // 修改编号
        uint32_t app_info_offset;      // Application Info 偏移（如果存在）
        uint32_t sort_info_offset;     // Sort Info 偏移（如果存在）
        char type[4];                   // 类型（例如 'BOOK', 'TEXt', 'MOBI'）
        char creator[4];                // 创建者
        uint32_t unique_id_seed;       // 唯一ID种子
        uint32_t next_record_list_id;  // 内存中使用，文件中设为0
        uint16_t num_records;          // 记录数量 N
    };

    // 记录信息结构（每个记录占8字节）
    struct RecordInfo {
        uint32_t data_offset;          // 记录数据偏移（相对于PDB开头）
        uint8_t attributes;            // 记录属性
        uint8_t unique_id[3];          // 唯一ID（3字节）
    };





    // PalmDOC 头（位于第一个记录的开头）
    struct PalmDocHeader {
        uint16_t compression;           // 压缩类型：1=无压缩，2=PalmDOC压缩，17480=HUFF/CDIC
        uint16_t unused;               // 总是0
        uint32_t text_length;          // 未压缩的文本总长度
        uint16_t record_count;         // 用于文本的PDB记录数量
        uint16_t record_size;          // 每个文本记录的最大大小，总是4096
        uint16_t encryption_type;      // 加密类型：0=无加密，1=旧加密，2=当前加密
        uint16_t unknown;              // 通常为0
    };

    // MOBI 头标识
    const char MOBI_IDENTIFIER[5] = "MOBI";

    // MOBI 头结构
    struct MobiHeader {
        char identifier[4];            // "MOBI" 标识
        uint32_t header_length;        // MOBI头长度（包括前4字节）
        uint32_t mobi_type;            // Mobipocket文件类型
        uint32_t text_encoding;        // 文本编码：1252=CP1252，65001=UTF-8
        uint32_t unique_id;            // 唯一ID
        uint32_t file_version;         // Mobipocket格式版本
        uint32_t orthographic_index;   // 正字法索引位置
        uint32_t inflection_index;     // 变形索引位置
        uint32_t index_names;          // 索引名称位置
        uint32_t index_keys;           // 索引键位置
        uint32_t extra_index0;         // 额外索引0位置
        uint32_t extra_index1;         // 额外索引1位置
        uint32_t extra_index2;         // 额外索引2位置
        uint32_t extra_index3;         // 额外索引3位置
        uint32_t extra_index4;         // 额外索引4位置
        uint32_t extra_index5;         // 额外索引5位置
        uint32_t first_non_book_index; // 第一个非文本记录编号
        uint32_t full_name_offset;     // 完整名称偏移（相对于记录0）
        uint32_t full_name_length;     // 完整名称长度
        uint32_t locale;               // 区域设置代码
        uint32_t input_language;       // 输入语言（用于字典）
        uint32_t output_language;      // 输出语言（用于字典）
        uint32_t min_version;          // 支持的最小版本
        uint32_t first_image_index;    // 第一个图像记录编号
        uint32_t huffman_record_offset; // Huffman压缩记录偏移
        uint32_t huffman_record_count; // Huffman压缩记录数量
        uint32_t huffman_table_offset; // Huffman表偏移
        uint32_t huffman_table_length; // Huffman表长度
        uint32_t exth_flags;           // EXTH标志位
        uint8_t unknown32[32];         // 32字节未知数据
        uint32_t unknown_a4;           // 未知，通常为0xFFFFFFFF
        uint32_t drm_offset;           // DRM密钥信息偏移
        uint32_t drm_count;            // DRM条目数量
        uint32_t drm_size;             // DRM信息字节数
        uint32_t drm_flags;            // DRM标志位

        // 以下字段只有当header_length >= 228时存在
        uint64_t unknown_b8;           // 未知的8字节

        // 以下字段只有当header_length >= 244时存在
        uint16_t first_content_record; // 第一个内容记录编号
        uint16_t last_content_record;  // 最后一个内容记录编号
        uint32_t unknown_c4;           // 未知，通常为0x00000001
        uint32_t fcis_record;          // FCIS记录编号
        uint32_t fcis_count;           // FCIS记录数量
        uint32_t flis_record;          // FLIS记录编号
        uint32_t flis_count;           // FLIS记录数量
        uint64_t unknown_d8;           // 未知的8字节
        uint32_t unknown_e0;           // 未知，通常为0xFFFFFFFF
        uint32_t first_compilation_section; // 第一个编译数据部分计数
        uint32_t num_compilation_sections;  // 编译数据部分数量
        uint32_t unknown_ec;           // 未知，通常为0xFFFFFFFF
        uint32_t extra_record_data_flags; // 额外记录数据标志

        // 以下字段只有当header_length >= 248时存在
        uint32_t indx_record_offset;   // INDX记录偏移
        uint32_t unknown_f8;           // 未知
        uint32_t unknown_fc;           // 未知

        // 以下字段只有当header_length >= 256时存在
        uint32_t unknown_100;          // 未知
        uint32_t unknown_104;          // 未知
        uint32_t unknown_108;          // 未知
        uint32_t unknown_10b;          // 未知
    };

    // EXTH 头标识
    const char EXTH_IDENTIFIER[5] = "EXTH";

    // EXTH 头结构
    struct ExthHeader {
        char identifier[4];            // "EXTH" 标识
        uint32_t header_length;        // EXTH头长度
        uint32_t record_count;         // EXTH记录数量
    };

    // EXTH 记录结构
    struct ExthRecord {
        uint32_t type;                 // 记录类型
        uint32_t length;               // 记录长度
        // 数据部分紧随其后
    };

    // FLIS 记录结构
    struct FlisRecord {
        char identifier[4];            // "FLIS"
        uint32_t unknown_4;            // 固定值: 8
        uint16_t unknown_8;            // 固定值: 65
        uint16_t unknown_a;            // 固定值: 0
        uint32_t unknown_c;            // 固定值: 0
        uint32_t unknown_10;           // 固定值: -1 (0xFFFFFFFF)
        uint16_t unknown_14;           // 固定值: 1
        uint16_t unknown_16;           // 固定值: 3
        uint32_t unknown_18;           // 固定值: 3
        uint32_t unknown_1c;           // 固定值: 1
        uint32_t unknown_20;           // 固定值: -1 (0xFFFFFFFF)
    };

    // FCIS 记录结构
    struct FcisRecord {
        char identifier[4];            // "FCIS"
        uint32_t unknown_4;            // 固定值: 20
        uint32_t unknown_8;            // 固定值: 16
        uint32_t unknown_c;            // 固定值: 1
        uint32_t unknown_10;           // 固定值: 0
        uint32_t text_length;          // 文本长度（与PalmDocHeader相同）
        uint32_t unknown_18;           // 固定值: 0
        uint32_t unknown_1c;           // 固定值: 32
        uint32_t unknown_20;           // 固定值: 8
        uint16_t unknown_24;           // 固定值: 1
        uint16_t unknown_26;           // 固定值: 1
        uint32_t unknown_28;           // 固定值: 0
    };

    // EOF 记录结构
    struct EofRecord {
        uint8_t byte0;                 // 固定值: 233 (0xe9)
        uint8_t byte1;                 // 固定值: 142 (0x8e)
        uint8_t byte2;                 // 固定值: 13 (0x0d) - CR
        uint8_t byte3;                 // 固定值: 10 (0x0a) - LF
    };

    // A SRCS record is a record whose content is a zip archive of all source files (i.e., .opf, .ncx, .htm, .jpg, ...) given to the command and puts it in the generated MOBI file. 
    struct SrcsRecord
    {
        char identifier[4];            // "SRCS"
        uint32_t unknown1;             // fixed value(?): 0x00000010
        uint32_t unknown2;             // fixed value(?): 0x0000002f
        uint32_t unknown3;             // fixed value(?): 0x00000001
        // zip	The zip archive continues to the end of this record
    };

    // A CMET record is a record whose content is the output of the compilation operation, and perhaps extra info. 
    struct CmetRecord
    {
        char identifier[4];            // "CMET"
        uint32_t unknown1;             // 	fixed value(?): 0x0000000C
        uint32_t text_length;          // 	(big endian)
        // 	variable	text	compilation output text, line endings are CRLF
        // 	variable	?	unknown data to the end of the record
    };

    struct AudiRecord
    {
        char identifier[4];            // "AUDI"
        uint32_t unknown1;             // 	unkown value
        uint32_t unknown2;             // 	unkown value
        // media	The media data continues to the end of this record
    };

    struct VideRecord
    {
        char identifier[4];            // "VIDE"
        uint32_t unknown1;             // 	unkown value
        uint32_t unknown2;             // 	unkown value
        // media	The media data continues to the end of this record
    };

    // INDX 头结构（索引元数据）
    struct IndxHeader {
        char identifier[4];            // "INDX"
        uint32_t header_length;        // INDX头长度
        uint32_t index_type;           // 索引类型：0=普通索引，2=变形索引
        uint32_t unknown_c;            // 未知
        uint32_t unknown_10;           // 未知
        uint32_t idxt_offset;          // IDXT部分偏移
        uint32_t index_record_count;   // 索引记录数量
        uint32_t index_encoding;       // 索引编码：1252=CP1252，65001=UTF-8
        uint32_t index_language;       // 索引语言代码
        uint32_t total_index_count;    // 索引条目总数
        uint32_t ordt_offset;          // ORDT部分偏移
        uint32_t ligt_offset;          // LIGT部分偏移
        uint32_t unknown_30;           // 未知
        uint32_t unknown_34;           // 未知
    };

    // TAGX 头结构
    struct TagxHeader {
        char identifier[4];            // "TAGX"
        uint32_t header_length;        // TAGX头长度
        uint32_t control_byte_count;   // 控制字节数量
        // 标签表紧随其后
    };

    // 如果解析图像记录时有索引结构
    struct ImageRecordIndex {
        uint32_t offset;
        uint32_t length;
        uint16_t width;
        uint16_t height;
        uint8_t type;  // 1=JPEG, 2=GIF, 3=PNG
    };
#pragma pack(pop)

    enum CompressionType {
        COMPRESSION_NONE = 1,
        COMPRESSION_PALMDOC = 2,
        COMPRESSION_HUFFCDIC = 17480
    };

    enum EncryptionType {
        ENCRYPTION_NONE = 0,
        ENCRYPTION_OLD_MOBI = 1,
        ENCRYPTION_MOBI = 2
    };

    enum MobiType {
        MOBI_TYPE_BOOK = 2,            // Mobipocket Book
        MOBI_TYPE_PALMDOC = 3,         // PalmDoc Book
        MOBI_TYPE_AUDIO = 4,           // Audio
        MOBI_TYPE_KINDLEGEN1 = 232,    // KindleGen 1.2 生成
        MOBI_TYPE_KF8 = 248,           // KF8: KindleGen 2 生成
        MOBI_TYPE_NEWS = 257,          // News
        MOBI_TYPE_NEWS_FEED = 258,     // News_Feed
        MOBI_TYPE_NEWS_MAGAZINE = 259, // News_Magazine
        MOBI_TYPE_PICS = 513,          // PICS
        MOBI_TYPE_WORD = 514,          // WORD
        MOBI_TYPE_XLS = 515,           // XLS
        MOBI_TYPE_PPT = 516,           // PPT
        MOBI_TYPE_TEXT = 517,          // TEXT
        MOBI_TYPE_HTML = 518           // HTML
    };

    // ==================== TextEncoding 枚举 ====================
    enum TextEncoding {
        // 标准编码
        ENCODING_LATIN1 = 1,        // ISO-8859-1 (Latin-1)
        ENCODING_UCS2 = 2,        // UCS-2 (UCS-2 Big Endian)
        ENCODING_UTF16 = 3,        // UTF-16 (UTF-16 Big Endian)

        // Windows Code Pages
        ENCODING_CP1250 = 4,        // Windows-1250 (Central European)
        ENCODING_CP1251 = 5,        // Windows-1251 (Cyrillic)
        ENCODING_CP1252 = 1252,     // Windows-1252 (Western European)
        ENCODING_CP1253 = 6,        // Windows-1253 (Greek)
        ENCODING_CP1254 = 7,        // Windows-1254 (Turkish)
        ENCODING_CP1255 = 8,        // Windows-1255 (Hebrew)
        ENCODING_CP1256 = 9,        // Windows-1256 (Arabic)
        ENCODING_CP1257 = 10,       // Windows-1257 (Baltic)
        ENCODING_CP1258 = 11,       // Windows-1258 (Vietnamese)

        // 亚洲编码
        ENCODING_JIS = 12,       // JIS (Japanese Industrial Standard)
        ENCODING_SJIS = 13,       // Shift-JIS (Japanese)
        ENCODING_GB2312 = 14,       // GB2312 (Simplified Chinese)
        ENCODING_BIG5 = 15,       // Big5 (Traditional Chinese)
        ENCODING_EUC_KR = 16,       // EUC-KR (Korean)

        // UTF 编码
        ENCODING_UTF16BE = 17,       // UTF-16 Big Endian (正式名称)
        ENCODING_UTF8 = 65001,    // UTF-8

        // 其他编码
        ENCODING_MAC_ROMAN = 10000,    // Mac Roman
        ENCODING_MAC_JAPANESE = 10001,    // Mac Japanese
        ENCODING_MAC_TRADCHINESE = 10002, // Mac Traditional Chinese
        ENCODING_MAC_KOREAN = 10003,    // Mac Korean
        ENCODING_MAC_ARABIC = 10004,    // Mac Arabic
        ENCODING_MAC_HEBREW = 10005,    // Mac Hebrew
        ENCODING_MAC_GREEK = 10006,    // Mac Greek
        ENCODING_MAC_CYRILLIC = 10007,    // Mac Cyrillic
        ENCODING_MAC_DEVANAGARI = 10008,  // Mac Devanagari
        ENCODING_MAC_GURMUKHI = 10009,    // Mac Gurmukhi

        // 少见的编码
        ENCODING_ISO_8859_2 = 18,       // ISO-8859-2 (Latin-2)
        ENCODING_ISO_8859_3 = 19,       // ISO-8859-3 (Latin-3)
        ENCODING_ISO_8859_4 = 20,       // ISO-8859-4 (Latin-4)
        ENCODING_ISO_8859_5 = 21,       // ISO-8859-5 (Cyrillic)
        ENCODING_ISO_8859_6 = 22,       // ISO-8859-6 (Arabic)
        ENCODING_ISO_8859_7 = 23,       // ISO-8859-7 (Greek)
        ENCODING_ISO_8859_8 = 24,       // ISO-8859-8 (Hebrew)
        ENCODING_ISO_8859_9 = 25,       // ISO-8859-9 (Latin-5)
        ENCODING_ISO_8859_10 = 26,       // ISO-8859-10 (Latin-6)
        ENCODING_ISO_8859_11 = 27,       // ISO-8859-11 (Thai)
        ENCODING_ISO_8859_13 = 28,       // ISO-8859-13 (Latin-7)
        ENCODING_ISO_8859_14 = 29,       // ISO-8859-14 (Latin-8)
        ENCODING_ISO_8859_15 = 30,       // ISO-8859-15 (Latin-9)
        ENCODING_ISO_8859_16 = 31        // ISO-8859-16 (Latin-10)
    };

    // ==================== Locale 枚举 ====================
    enum Locale {
        // 英语
        LOCALE_EN_US = 0x0409,          // English (United States)
        LOCALE_EN_GB = 0x0809,          // English (United Kingdom)
        LOCALE_EN_CA = 0x1009,          // English (Canada)
        LOCALE_EN_AU = 0x0C09,          // English (Australia)
        LOCALE_EN_NZ = 0x1409,          // English (New Zealand)
        LOCALE_EN_IE = 0x1809,          // English (Ireland)
        LOCALE_EN_IN = 0x4009,          // English (India)
        LOCALE_EN_SG = 0x4809,          // English (Singapore)

        // 简体中文
        LOCALE_ZH_CN = 0x0804,          // Chinese (Simplified, China)
        LOCALE_ZH_SG = 0x1004,          // Chinese (Simplified, Singapore)

        // 繁体中文
        LOCALE_ZH_TW = 0x0404,          // Chinese (Traditional, Taiwan)
        LOCALE_ZH_HK = 0x0C04,          // Chinese (Traditional, Hong Kong)
        LOCALE_ZH_MO = 0x1404,          // Chinese (Traditional, Macau)

        // 日语
        LOCALE_JA_JP = 0x0411,          // Japanese (Japan)

        // 韩语
        LOCALE_KO_KR = 0x0412,          // Korean (Korea)

        // 法语
        LOCALE_FR_FR = 0x040C,          // French (France)
        LOCALE_FR_CA = 0x0C0C,          // French (Canada)
        LOCALE_FR_CH = 0x100C,          // French (Switzerland)
        LOCALE_FR_BE = 0x140C,          // French (Belgium)

        // 德语
        LOCALE_DE_DE = 0x0407,          // German (Germany)
        LOCALE_DE_AT = 0x0C07,          // German (Austria)
        LOCALE_DE_CH = 0x0807,          // German (Switzerland)

        // 西班牙语
        LOCALE_ES_ES = 0x0C0A,          // Spanish (Spain)
        LOCALE_ES_MX = 0x080A,          // Spanish (Mexico)
        LOCALE_ES_AR = 0x2C0A,          // Spanish (Argentina)

        // 意大利语
        LOCALE_IT_IT = 0x0410,          // Italian (Italy)
        LOCALE_IT_CH = 0x0810,          // Italian (Switzerland)

        // 葡萄牙语
        LOCALE_PT_BR = 0x0416,          // Portuguese (Brazil)
        LOCALE_PT_PT = 0x0816,          // Portuguese (Portugal)

        // 俄语
        LOCALE_RU_RU = 0x0419,          // Russian (Russia)

        // 阿拉伯语
        LOCALE_AR_SA = 0x0401,          // Arabic (Saudi Arabia)
        LOCALE_AR_EG = 0x0C01,          // Arabic (Egypt)

        // 印地语
        LOCALE_HI_IN = 0x0439,          // Hindi (India)

        // 其他亚洲语言
        LOCALE_TH_TH = 0x041E,          // Thai (Thailand)
        LOCALE_VI_VN = 0x042A,          // Vietnamese (Vietnam)

        // 北欧语言
        LOCALE_SV_SE = 0x041D,          // Swedish (Sweden)
        LOCALE_NB_NO = 0x0414,          // Norwegian Bokmål (Norway)
        LOCALE_DA_DK = 0x0406,          // Danish (Denmark)
        LOCALE_FI_FI = 0x040B,          // Finnish (Finland)

        // 中东欧语言
        LOCALE_PL_PL = 0x0415,          // Polish (Poland)
        LOCALE_CS_CZ = 0x0405,          // Czech (Czech Republic)
        LOCALE_HU_HU = 0x040E,          // Hungarian (Hungary)
        LOCALE_RO_RO = 0x0418,          // Romanian (Romania)
        LOCALE_EL_GR = 0x0408,          // Greek (Greece)
        LOCALE_TR_TR = 0x041F,          // Turkish (Turkey)

        // 希伯来语
        LOCALE_HE_IL = 0x040D,          // Hebrew (Israel)

        // 荷兰语
        LOCALE_NL_NL = 0x0413,          // Dutch (Netherlands)
        LOCALE_NL_BE = 0x0813,          // Dutch (Belgium)


    };

    enum ExthRecordType {
        EXTH_AUTHOR = 100,
        EXTH_PUBLISHER = 101,
        EXTH_IMPRINT = 102,
        EXTH_DESCRIPTION = 103,
        EXTH_ISBN = 104,
        EXTH_SUBJECT = 105,
        EXTH_PUBLISHING_DATE = 106,
        EXTH_REVIEW = 107,
        EXTH_CONTRIBUTOR = 108,
        EXTH_RIGHTS = 109,
        EXTH_SUBJECT_CODE = 110,
        EXTH_TYPE = 111,
        EXTH_SOURCE = 112,
        EXTH_ASIN = 113,
        EXTH_VERSION_NUMBER = 114,
        EXTH_SAMPLE = 115,
        EXTH_START_READING = 116,
        EXTH_ADULT = 117,
        EXTH_RETAIL_PRICE = 118,
        EXTH_RETAIL_PRICE_CURRENCY = 119,
        EXTH_KF8_BOUNDARY_OFFSET = 121,
        EXTH_FIXED_LAYOUT = 122,
        EXTH_BOOK_TYPE = 123,
        EXTH_ORIENTATION_LOCK = 124,
        EXTH_COUNT_OF_RESOURCES = 125,
        EXTH_ORIGINAL_RESOLUTION = 126,
        EXTH_ZERO_GUTTER = 127,
        EXTH_ZERO_MARGIN = 128,
        EXTH_METADATA_RESOURCE_URI = 129,
        EXTH_UNKNOWN_131 = 131,
        EXTH_UNKNOWN_132 = 132,
        EXTH_DICTIONARY_SHORT_NAME = 200,
        EXTH_COVER_OFFSET = 201,
        EXTH_THUMB_OFFSET = 202,
        EXTH_HAS_FAKE_COVER = 203,
        EXTH_CREATOR_SOFTWARE = 204,
        EXTH_CREATOR_MAJOR_VERSION = 205,
        EXTH_CREATOR_MINOR_VERSION = 206,
        EXTH_CREATOR_BUILD_NUMBER = 207,
        EXTH_WATERMARK = 208,
        EXTH_TAMPER_PROOF_KEYS = 209,
        EXTH_FONT_SIGNATURE = 300,
        EXTH_CLIPPING_LIMIT = 401,
        EXTH_PUBLISHER_LIMIT = 402,
        EXTH_TTS_FLAG = 404,
        EXTH_RENT_BORROW_FLAG = 405,
        EXTH_RENT_BORROW_EXPIRATION = 406,
        EXTH_UNKNOWN_407 = 407,
        EXTH_CDE_TYPE = 501,
        EXTH_LAST_UPDATE_TIME = 502,
        EXTH_UPDATED_TITLE = 503,
        EXTH_ASIN2 = 504,
        EXTH_LANGUAGE = 524,
        EXTH_WRITING_MODE = 525,
        EXTH_CREATOR_BUILD_NUMBER2 = 535,
        EXTH_UNKNOWN_536 = 536,
        EXTH_UNIX_TIMESTAMP = 542,
        EXTH_IN_MEMORY = 547
    };

    enum ExtraRecordDataFlags {
        EXTRA_MULTIBYTE_BYTES = 0x0001,
        EXTRA_TBS_INDEXING = 0x0002,
        EXTRA_UNCROSSABLE_BREAKS = 0x0004
    };

    static const uint8_t VAR_INT_CONTINUE_MASK_FORWARD = 0x80;  // 前向编码：MSB=1表示继续
    static const uint8_t VAR_INT_CONTINUE_MASK_BACKWARD = 0x01; // 后向编码：LSB=1表示继续
    // ==================== MobiBook类 ====================

    class MobiBook : public Book {
    private:
        // 并发契约（同 EPUBBook::m_zipMtx）：解码字典/章节内容/资源缓存可变，
        // UI/worker 并发访问同一实例时全程持锁；load 复用 clear()，故用递归锁。
        mutable std::recursive_mutex mtx_;
        // 内部状态
        std::string book_path_;
        std::string current_dir_;
        bool is_loaded_ = false;
        bool m_has_mobi_header = false;   // 是否含 MOBI 头（否则为纯 PalmDOC 文本）
        bool m_is_plain_text = false;     // 纯文本模式（TEXt 等）

        // 磁盘句柄背衬（按需 seek/read，不常驻整包）；记录载荷按偏移 read_at 取回
        bookutil::RandomAccessFile m_file;
        uint64_t m_file_size_ = 0;

        // 头部信息
        PDBHeader m_pdb_header{};
        MobiHeader m_mobi_header{};
        PalmDocHeader m_palm_doc_header{};
        ExthHeader m_exth_header{};

        std::string m_full_name;
        std::vector<IndxHeader> m_indx_list;
        std::vector<TagxHeader> m_tagx_list;
        FlisRecord m_flis_record{};
        FcisRecord m_fcis_record{};
        EofRecord m_eof_record{};
        SrcsRecord m_srcs_record{};

        // 记录与内容
        std::vector<RecordInfo> m_record_info_list;
        std::map<uint32_t, std::string> m_exth_records;

        // 章节级惰性解码（2026-12-01 G3）：load 期只定位记录索引，不驻留解压正文；
        // 章节文档在 get_binary/get_string 时按记录区间惰性解压、转码、改写，
        // 产物入有界 LRU。
        struct ChapterRec {
            uint32_t rec_first = 0;        // 区间首记录（含）
            uint32_t rec_last = 0;         // 区间末记录（含）；MOBI7 与 rec_first 相同
            uint32_t content_cut = 0xFFFFFFFF; // MOBI7 混合记录：仅保留解压流前 N 字节（裁掉尾部裸 CSS）
            uint64_t stream_begin = 0;     // KF8：章节起点在拼接解压流中的偏移
            uint64_t stream_end = 0;        // KF8：章节终点（不含）
            uint32_t kf8_part = 0xFFFFFFFF; // KF8 骨架 part 序号（有效时按骨架+片段重建）
            bool valid = false;
        };
        std::vector<ChapterRec> m_chapters;
        std::vector<uint64_t> m_record_cum;             // KF8：各记录解压后累计偏移（含末尾）
        uint64_t m_cache_mtime = 0;    // 共享章节缓存键：文件修改时间
        uint64_t m_cache_epoch = 0;    // 共享章节缓存键：失效代号（clear/TOC 注入后递增）
        std::string m_load_error;      // B6：最近一次 load 失败细节
        LoadErrorKind m_load_error_kind = LoadErrorKind::None;  // B6：失败类别
        // 字数惰性统计：首次 get_total_words 计算后缓存（不参与 load 热路径）
        size_t m_total_words = 0;
        bool m_words_computed = false;
        // 资源记录：图像走 off/len 单记录切片；flow 资源（书内 CSS 等）可跨多条
        // 连续记录，rec_last 为区间末记录（含，单记录 = rec_index），decomp_begin
        // 为资源起点在首记录解压流内的偏移（含，纯单记录 = 0）。
        struct ResRec {
            uint64_t off = 0;
            uint32_t len = 0;
            uint32_t rec_index = 0;
            uint32_t rec_last = 0;
            uint32_t decomp_begin = 0;
            std::string ext;
            std::string mime;
        };
        std::vector<ResRec> m_res_records;                   // 图像资源（原 image_records_）
        std::vector<ResRec> m_flow_records;                  // KF8 flow 资源（书内 CSS / 内嵌字体 / SVG 等）
        std::vector<size_t> m_text_offsets;                  // 各章节在全文中的累计偏移（INDX 定位用）

        // ---------- KF8（mobi8 头）FDST / 骨架 / 片段索引 ----------
        // 依据 KindleUnpack mobi_k8proc：rawML 由 FDST 切成流片（[0]=正文，
        // 1..N=CSS/SVG/字体），章节 = 骨架 + 按位置插入的片段。
        uint32_t m_fdst_index = 0xFFFFFFFF;   // FDST 记录号（mobi8: 0xC0）
        uint32_t m_fdst_count = 0;            // FDST 流片数（0xC4）
        uint32_t m_frag_index = 0xFFFFFFFF;   // Fragment Index（0xF8）
        uint32_t m_skel_index = 0xFFFFFFFF;   // Skeleton Index（0xFC）
        struct Kf8Flow {
            std::vector<uint8_t> data;
            std::string ext;
            std::string mime;
        };
        std::vector<Kf8Flow> m_kf8_flows;     // [0] 为正文流（运行时置空），1.. 为资源
        struct Kf8Frag {
            uint32_t insertpos = 0;           // rawML 中的插入位置（绝对）
            uint32_t start = 0;               // 片段内容起点（rawML）
            uint32_t len = 0;
            uint32_t fileno = 0;              // 所属 part（骨架）序号
            uint32_t seq = 0;
        };
        struct Kf8Skel {
            uint32_t start = 0;               // 骨架内容起点（rawML）
            uint32_t len = 0;
            uint32_t frag_first = 0;          // m_kf8_frags 起始下标
            uint32_t frag_count = 0;
        };
        std::vector<Kf8Frag> m_kf8_frags;
        std::vector<Kf8Skel> m_kf8_skels;
        // 骨架(part)下标 → 章节下标；空骨架会被跳过，两者并非天然 1:1。
        std::vector<int> m_kf8_part_to_chapter;
        bool m_kf8_parts_ready = false;       // 骨架/片段表可用（否则回退文档切分）
        bool m_indx_overflow = false;         // 通用 INDX 读取累计条目超限（畸形文件，load 明确失败）
        // kindle:pos 锚点定位用的 part 文本缓存（按需重建，最多保留 8 个 part）。
        mutable std::map<uint32_t, std::string> m_kf8_part_cache;
        std::vector<std::string> m_image_names;              // image_N.ext
        std::map<uint32_t, std::string> m_image_hrefs;       // recindex(1基) -> image_N.ext
        std::vector<std::string> m_chapter_labels;           // 各章节显示名称
        // MOBI7 同章多目录项：章节 HTML 无 id=filepos 锚点时，在解码后的记录文本
        // 对应偏移注入隐藏锚点（chapter → 全局 filepos 列表）。
        std::map<int, std::vector<uint32_t>> m_toc_inject_filepos;
        // KF8 同章多目录项：按 TAGX6 的 [fragment 行, 偏移] 换算成组装文档内的
        // 局部偏移，注入隐藏锚点（chapter → (local offset, filepos) 升序）。
        std::map<int, std::vector<std::pair<uint64_t, uint32_t>>> m_toc_inject_kf8pos;
        bool m_is_kf8 = false;                               // 纯 KF8（azw3）文件
        // INDX/NCX 真实目录已解析（否则 package.toc 是逐章兜底 "Chapter N"，不算大纲能力）
        bool m_toc_from_indx = false;

        // HUFF/CDIC 压缩表
        struct HuffCdic {
            bool valid = false;
            uint32_t table1[256]{};        // 256 项缓存表
            uint32_t mincode[33]{};        // 最小码表（按码长索引）
            uint32_t maxcode[33]{};        // 最大码表
            uint32_t code_length = 0;      // CDIC 分区位数
            uint32_t index_count = 0;      // 符号总数
            std::vector<uint32_t> symbol_offsets;          // 符号在 CDIC 数据区内的偏移
            std::vector<std::vector<uint8_t>> symbols;     // 各 CDIC 记录数据区（自偏移16起）
        };
        HuffCdic m_huffcdic;

        // OCF包信息
        OCFPackage m_ocf_package;

        uint32_t m_palm_doc_header_offset = 0;
        uint32_t m_mobi_header_offset = 0;
        uint32_t m_exth_header_offset = 0;
        uint32_t m_kf8_boundary = 0;       // KF8 边界记录号（0 = 无）

        // ---------- 安全读取工具（全部带边界检查） ----------
        bool inBounds(uint64_t off, uint64_t len) const;
        uint16_t readBE16(uint64_t off) const;
        uint32_t readBE32(uint64_t off) const;
        uint64_t readBE64(uint64_t off) const;
        std::string readStr(uint64_t off, uint32_t len) const;
        uint32_t recordOffset(uint32_t idx) const;
        uint32_t recordLengthSafe(uint32_t idx) const;

        // 可变宽度整数（0x80 为停止位，最多 4 字节）
        bool readVarIntFwd(const uint8_t* data, uint32_t size, uint32_t& off, uint32_t& value) const;
        bool readVarIntBwd(const uint8_t* data, uint32_t size, uint32_t& pos, uint32_t& value, uint32_t& len) const;

        // 兼容旧接口的前向/后向变宽整数读取
        uint32_t readForwardVarWidthInt(const uint8_t* data, uint32_t data_size, uint32_t& offset);
        uint32_t readBackwardVarWidthInt(const uint8_t* data, uint32_t data_size, uint32_t& offset);
        std::vector<uint8_t> readVariableWidthInteger(const uint8_t* data, uint32_t& offset, bool forward_encoded) const;
        uint32_t decodeVariableWidthInteger(const std::vector<uint8_t>& bytes) const;

        // ---------- 解析管线 ----------
        bool parsePDBHeader();
        bool parseRecordIndices();
        bool parseRecord0();
        bool parseExthRecords(uint32_t start_offset, uint32_t data_length, uint32_t record_count);
        bool parseSpecialRecords();
        bool parseContentRecords();
        void setupOCFPackage();

        // ---------- 压缩/解压 ----------
        bool loadHuffCdic();
        std::vector<uint8_t> decompressPalmDoc(const uint8_t* data, uint32_t length);
        bool decompressHuffCdic(const uint8_t* data, uint32_t length, std::vector<uint8_t>& out, int depth);
        bool decompressRecord(uint32_t record_index, std::vector<uint8_t>& out);
        // 惰性构建指定章节的完整 HTML 文档（解压→转码→改写→包壳），命中 LRU 则零重建。
        std::vector<uint8_t> buildChapterDoc(size_t chapter_idx);
        // 目录锚点轻量扫描：只解压该章覆盖的记录并收集 id="fileposNNN"，
        // 不转码/不改写/不包壳（load 期同章多目录项定位用，替代整章构建）。
        std::vector<std::string> scanFileposAnchors(size_t chapter_idx);
        std::string chapterCacheKey(size_t chapter_idx) const;
        size_t calcExtraSize(const uint8_t* data, uint32_t length, uint16_t flags, bool& ok) const;

        // ---------- 文本处理 ----------
        std::string decodeText(const uint8_t* data, uint32_t length);
        static std::string cp1252ToUtf8(const uint8_t* data, size_t len);
        static std::string sanitizeUtf8(const std::string& in);
        static std::string escapeHtml(const std::string& in);
        std::string rewriteHtml(const std::string& html);
        static std::string wrapHtmlDocument(const std::string& body);

        // ---------- KF8 骨架/片段（KindleUnpack mobi_k8proc 口径） ----------
        struct GenericIndxEntry {
            std::string name;                          // 条目名字段（骨架名/片段插入位置等）
            std::map<uint8_t, std::vector<uint32_t>> tags;
        };
        bool readIndexEntries(uint32_t start_rec, std::vector<GenericIndxEntry>& out);
        // 从 rawML 构建骨架/片段表（成功置 m_kf8_parts_ready）。
        void buildKf8Parts(const std::string& rawml, size_t text_end);
        // 惰性重建指定 part 的 XHTML（按骨架区间解压 + 片段插入）。
        std::string assembleKf8Part(size_t part_idx);
        // 把全部 CSS flow 以 <link> 注入文档 head（缺 head 时补壳）。
        std::string injectKf8Styles(std::string doc) const;
        // kindle:pos:fid:XXXX:off:YYYY → part 序号 + 最近锚点（id/name/aid-X）。
        bool kf8ResolvePos(const std::string& fid, const std::string& off,
                           int& part, std::string& anchor);
        static long long kf8Base32(const std::string& s);
        // 片段行 → 所属 part（骨架）序号；无有效归属返回 -1。
        int kf8PartOfFrag(uint32_t row) const;
        // 片段 (row, off) 在 assembleKf8Part 产物中的字节偏移（与插入次序同口径）。
        bool kf8FragLocal(uint32_t part, uint32_t row, uint32_t off, uint64_t& local) const;
        // 绝对 rawML 位置 → 该 part 组装文档内的字节偏移。
        bool kf8LocalFromPos(uint32_t part, uint64_t pos, uint64_t& local) const;

        // ---------- 图像 ----------
        void extractImages();
        static bool detectImageType(const std::vector<uint8_t>& data, std::string& ext, std::string& mime);
        static bool detectImageType(const uint8_t* data, size_t len, std::string& ext, std::string& mime);

        // ---------- KF8 flow 资源（CSS / 内嵌字体 / SVG / JS） ----------
        void extractFlowResources();
        // MOBI7/混合 azw：把追加在正文流末尾的裸 CSS 记录从章节表中裁掉
        //（混合记录记下截断点），避免 CSS 规则被当正文渲染。
        void pruneFlowCssChapters();
        static bool detectFlowType(const uint8_t* data, size_t len, std::string& ext, std::string& mime);
        // 读取 flow 资源：跨记录区间逐记录解压拼接并按 decomp_begin 切片；
        // 单记录且 decomp_begin==0 的快路径保留在 get_binary 内（原始读 + 魔数防护）。
        std::vector<uint8_t> readFlowResource(const ResRec& r);

        // ---------- INDX/NCX 目录 ----------
        struct IndxEntry {
            uint32_t filepos = 0xFFFFFFFF, cncx = 0xFFFFFFFF, level = 0;
            // 显式父子链（TAGX 21/22/23；无此链时为 -1）。kindlegen 的 NCX
            // 条目按层级分组存放，必须用该链（或 filepos）还原树序。
            int32_t parent = -1, child1 = -1, childn = -1;
            // KF8 导航坐标（TAGX 6 = [fragment 行号, 行内偏移]）：与正文
            // kindle:pos:fid/off 同一坐标系，filepos 在 KF8 下不可直接用作锚点。
            int32_t nav_row = -1;
            uint32_t nav_off = 0xFFFFFFFF;
        };
        bool collectIndxEntries(std::vector<IndxEntry>& entries,
                                std::vector<uint8_t>& cncx_data, uint32_t& cncx_encoding);
        void buildTocFromParsedIndx(const std::vector<IndxEntry>& entries,
                                    const std::vector<uint8_t>& cncx_data, uint32_t cncx_encoding);
        void buildTocFromIndx();
        bool buildKf8Content();

        std::string getFullName() const;
        std::string getExthRecord(ExthRecordType);
        uint32_t getExthRecordU32(ExthRecordType);

        // 字节序转换函数
        static uint16_t swapUint16(uint16_t value);
        static uint32_t swapUint32(uint32_t value);
        static int32_t swapInt32(int32_t value);
        static uint64_t swapUint64(uint64_t value);

        static IndxHeader swapIndxHeader(const IndxHeader& header);
        static TagxHeader swapTagxHeader(const TagxHeader& header);
        static PalmDocHeader swapPalmDocHeader(const PalmDocHeader& header);
        static MobiHeader swapMobiHeader(const MobiHeader& header);
        PDBHeader swapPDBHeader(const PDBHeader& header);
        RecordInfo swapRecordInfo(const RecordInfo& index);
        static ExthHeader swapExthHeader(const ExthHeader& header);
        static ExthRecord swapExthRecord(const ExthRecord& record);
        FlisRecord swapFlisRecord(const FlisRecord& record);
        FcisRecord swapFcisRecord(const FcisRecord& record);
        ImageRecordIndex swapImageRecordIndex(const ImageRecordIndex& index);

        std::string convertPalmTime(uint32_t palm_time) const;

        // ---------- 调试输出（仅在定义 MOBI_DEBUG 时启用） ----------
        void printPDBHeader() const;
        void printRecordInfoStat() const;
        void printRecordInfoList() const;
        void printPalmDocHeader() const;
        void printMobiHeader() const;
        void printExthHeader() const;
        void printExthRecords() const;
        void printRecord0() const;

        // CNCX 字符串表：cncx 偏移 → 标题（格式：cword(offset) + cword(len) + 字符串）
        std::map<uint32_t, std::string> parseCncxStrings(const std::vector<uint8_t>& cncx_data,
                                                         uint32_t encoding) const;

        // ---------- 名称/格式化辅助 ----------
        std::string getIndexTypeName(uint32_t type) const;
        std::string getEncodingNameFromCode(uint32_t encoding) const;
        std::string getTypeDescription(const std::string& type) const;
        std::string getCreatorDescription(const std::string& creator) const;
        void printField(const std::string& label, const std::string& value, int label_width) const;
        void printHexDecField(const std::string& label, uint32_t value, int label_width) const;
        std::string formatFileSize(size_t bytes) const;
        std::string getCompressionName(uint16_t compression) const;
        std::string getEncryptionName(uint16_t encryption) const;
        std::string getMobiTypeName(uint32_t mobi_type) const;
        std::string getEncodingName(uint32_t encoding) const;
        std::string getLocaleName(uint32_t locale) const;
        std::string getExthTypeName(uint32_t type) const;
        bool validatePalmDocHeader() const;
        bool validateMobiHeader() const;
        std::string toHexString(uint32_t value) const;
        std::string formatExthValue(uint32_t type, const std::string& data) const;
        uint32_t getRecordLength(uint32_t record_index) const;

    public:
        MobiBook() = default;
        virtual ~MobiBook() { clear(); }

        // Book接口实现
        bool load(const bookio::Source& source) override;
        using Book::load;   // 兼容糖可见：load(path) 走基类非虚转发
        std::vector<uint8_t> get_binary(std::string base_url, std::string url) override;
        std::vector<uint8_t> get_cover() override;   // F3：封面图原始字节
        std::string get_string(const std::string& path) override;
        std::string get_book_path() override { return book_path_; }
        std::string get_current_dir() override { return current_dir_; }
        std::string get_chapter_name_by_id(int spine_id) override;
        std::string get_title() override;
        std::string get_author() override { return getExthRecord(EXTH_AUTHOR); }
        std::string get_version() override { return m_ocf_package.meta["version"]; }
        // B6：load 失败细节与类别（DRM/损坏/不支持的压缩）。
        std::string get_error() override { return m_load_error; }
        LoadErrorKind load_error_kind() const override { return m_load_error_kind; }
        std::vector<uint32_t> get_chapter_text_sizes() override;
        // 字数：首查时逐章惰性构建文档并计数（后台线程调用；不在 load 热路径）。
        size_t get_total_words() override;
        bool defer_word_count() const override { return true; }
        BookFormatInfo format_info() const override;
        const std::vector<OCFRef>& get_spine() const override { return m_ocf_package.spine; }
        const OCFPackage& get_ocf_package() const override { return m_ocf_package; }
        bool has_script() override { return false; }
        bool has_font() override;
        bool has_css() override;
        void clear() override;
        std::string resolve_path(std::string base_url, std::string href) override;

        // D4 诊断：记录级分类摘要（测试/取证用，不参与产品链路）。
        std::string debug_record_summary();

        // Mobi特有方法
        bool isLoaded() const { return is_loaded_; }
        size_t getFileSize() const { return static_cast<size_t>(m_file_size_); }
        std::string getPublisher() { return getExthRecord(EXTH_PUBLISHER); }
        std::string getISBN() { return getExthRecord(EXTH_ISBN); }

        // 内部工具（MobiImage.cpp 实现）：CSS 形态判定 / 记录边界 CSS 残留清理
        static bool looksLikeCssRules(const std::string& s);
        static void stripLeadingCssResidue(std::string& html);

    private:
        bool readFile(const std::string& path);
        std::string normalizePath(const std::string& path);
    };



} // namespace mobi

#endif // MOBI_BOOK_H
