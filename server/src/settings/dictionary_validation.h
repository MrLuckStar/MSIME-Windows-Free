#pragma once

#include "engine/quanpin/quanpin_query.h"

#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace SettingsDictionary::Validation
{
// 缺省权重按词库区分。拼音表与五笔表的量级差三个数量级——实测拼音 2 字词
// p50=2805、max=9931703，五笔 2 字词 p50=10、max=110。同一个 10000 落在拼音的
// p50~p60 合理区间，搬到五笔就是全库 max 的 91 倍，导入的词会碾压原生词条。
// 拼音这一档现在只剩备份恢复在用（keepWeights：原样写回导出时的权重，缺权重列才落到它）；
// 设置页的拼音类导入改按 MapImportFrequencies 换算。
inline constexpr int kDefaultPinyinImportWeight = 10000;
inline constexpr int kDefaultWubiImportWeight = 30;

// 设置页拼音类导入（全拼批量导入、纯汉字导入、字母词导入、导入其他词库）的权重区间。
// 出厂全拼二字词中位数 235、P90 1981，三字、四字词 P99 不到 3000：导入的词落在这个区间里，
// 能补上读音的空位，又不会大批压过同音的出厂常用词；常用的词靠选词调频自己升上去。
inline constexpr int kMinImportWeight = 10;
inline constexpr int kMaxImportWeight = 1000;

// 一份文件里各词条的词频换算成导入权重：不同的词频值从小到大排名次，最小的记
// kMinImportWeight、最大的记 kMaxImportWeight，中间按名次均分。只看名次不看数值，各家词频
// 的量纲（整数次数、libime 的负对数概率）就都能用。没有词频的词条、以及整份文件只有一种
// 词频值（分不出高低）时，记 kMinImportWeight。
std::vector<int> MapImportFrequencies(const std::vector<std::optional<double>> &frequencies);

// 单字到全码的映射，供 ComposeWubiPhraseCode 按 86 词组取码规则组合词码。
using WubiCharCodes = std::unordered_map<std::string, std::string>;

// 按 86 词组取码规则由纯汉字词组推算五笔码：
//   1 字  该字全码原样
//   2 字  首字前 2 位 + 次字前 2 位
//   3 字  首字 1 位 + 次字 1 位 + 末字前 2 位
//   4+字 首、次、三、末各 1 位
// 多字词恒为四位；单字保持自然码长，**不补 z**——wubi86 表里 26600 条单字行本就按
// 自然码长存放，补位会让「节」既在 abj 又在 abjz 变成重复词条。
// 任一字查不到全码则返回空串，由调用方决定如何报错。
// 规则本身实测可复现词库 99.94% 的词码，未命中的 0.06% 是作者为避重码手工改过的。
std::string ComposeWubiPhraseCode(const std::string &word, const WubiCharCodes &char_codes);

bool NormalizeFullPinyin(const std::string &input, quanpin::Segments &segments, std::string &normalized,
                         std::size_t expected_syllables = 0);

// 一个字在词库里以 initial 开头的读音，常见的在前。
using PinyinReadings =
    std::function<std::vector<std::string>(const std::string &character, char initial)>;

// 简拼、简拼与全拼混写的编码（nh、ni'h、nih）按词里的每个字补成全拼：characters 是词拆开的
// 每个汉字，一字对应编码的一段，段要么是完整音节，要么是一个首字母，首字母用 readings 补全。
// 不带分隔符时先按尽量少的简拼段切，所以 xian 切成 xi'an 而不是 xia'n。
// typed 收到用户输入的编码本身（统一小写，空格当作 ' ），设置页的列表显示它而不是补全后的全拼。
bool NormalizeAbbreviatedPinyin(const std::string &input, const std::vector<std::string> &characters,
                                const PinyinReadings &readings, quanpin::Segments &segments,
                                std::string &normalized, std::string &message, std::string *typed = nullptr);

// 带简拼的查询在词库里匹配 key 的 LIKE 串：每段后面接一个音节剩下的字母（%），段与段之间是
// 词库存的分隔符 '，所以 n'h 对应 ni'hao、na'hei，ni'h 只对应 ni'hao。每段的字母已由 jp 列限定。
std::string BuildAbbreviatedPinyinPattern(const quanpin::Segments &segments);
bool ShouldSkipImportLine(const std::string &line, bool &in_yaml_header);
bool ParseCodedImportLine(const std::string &line, std::string &word, std::string &code, int &weight,
                          std::string &message, int default_weight = kDefaultPinyinImportWeight);
bool QuickPhraseFitsNamedPipe(const std::string &phrase);

// 快捷短语正文里的换行统一成 \n：编辑框里敲出来的是 \n，粘贴进来的可能是 \r\n 或裸 \r。
std::string NormalizeQuickPhraseText(const std::string &text);

// 导入导出走单行 TSV，字段内的换行/Tab/反斜杠写成 \\n、\\t、\\\\；未知转义原样保留，
// 免得手写文件里的正则或路径被吃掉。
std::string EscapeQuickPhraseField(const std::string &text);
std::string UnescapeQuickPhraseField(const std::string &text);
} // namespace SettingsDictionary::Validation
