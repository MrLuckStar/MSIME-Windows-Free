#include "dictionary_validation.h"

#include "ipc/ipc_protocol_limits.h"
#include "utils/common_utils.h"
#include "engine/quanpin/quanpin_utils.h"

#include <utf8.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <functional>
#include <sstream>
#include <utility>
#include <vector>

namespace SettingsDictionary::Validation
{
namespace
{
// 五笔码表里一个字可能有多个 4 级全码（实测 468 个字）。取字典序第一个即可：
// 全部 62662 条多字词条里，含「前 2 位互相冲突」的字的有 0 条，消歧是为不存在的问题写代码。
const std::string &PreferredWubiCode(const WubiCharCodes &char_codes, const std::string &ch)
{
    static const std::string kEmpty;
    const auto found = char_codes.find(ch);
    return found == char_codes.end() ? kEmpty : found->second;
}

bool SplitPinyinSlots(const std::string &source, std::size_t count, quanpin::Segments &pieces)
{
    const auto &valid = quanpin::intact_pinyin_set();
    const std::size_t total = source.size();
    // 简拼段越少越优先：budget 是还允许几个单字母段，先按 0 个试，不行再放宽。
    const std::function<bool(std::size_t, std::size_t, std::size_t)> solve =
        [&](std::size_t start, std::size_t left, std::size_t budget) {
            if (left == 0)
                return start == total;
            if (total - start < left)
                return false;
            // 最长的音节是 zhuang、chuang，6 个字母。
            for (std::size_t length = (std::min)(std::size_t{6}, total - start); length >= 2; --length)
            {
                if (valid.count(source.substr(start, length)) != 0)
                {
                    pieces.push_back(source.substr(start, length));
                    if (solve(start + length, left - 1, budget))
                        return true;
                    pieces.pop_back();
                }
            }
            if (budget == 0)
                return false;
            pieces.push_back(source.substr(start, 1));
            if (solve(start + 1, left - 1, budget - 1))
                return true;
            pieces.pop_back();
            return false;
        };
    for (std::size_t abbreviated = 0; abbreviated <= count; ++abbreviated)
    {
        pieces.clear();
        if (solve(0, count, abbreviated))
            return true;
    }
    return false;
}
} // namespace

std::vector<int> MapImportFrequencies(const std::vector<std::optional<double>> &frequencies)
{
    const auto usable = [](const std::optional<double> &value) { return value && std::isfinite(*value); };
    std::vector<double> distinct;
    for (const auto &value : frequencies)
        if (usable(value))
            distinct.push_back(*value);
    std::sort(distinct.begin(), distinct.end());
    distinct.erase(std::unique(distinct.begin(), distinct.end()), distinct.end());

    std::vector<int> weights(frequencies.size(), kMinImportWeight);
    if (distinct.size() < 2)
        return weights;
    const double steps = static_cast<double>(distinct.size() - 1);
    for (size_t i = 0; i < frequencies.size(); ++i)
    {
        if (!usable(frequencies[i]))
            continue;
        const auto rank = std::lower_bound(distinct.begin(), distinct.end(), *frequencies[i]) - distinct.begin();
        weights[i] =
            kMinImportWeight + static_cast<int>(std::lround((kMaxImportWeight - kMinImportWeight) * (rank / steps)));
    }
    return weights;
}

std::string ComposeWubiPhraseCode(const std::string &word, const WubiCharCodes &char_codes)
{
    if (word.empty())
        return {};

    // 按码位切分，不能按字节：扩展区汉字一个码位 3~4 字节，按字节切会切出半个字。
    // utf8::next 按引用推进 it 并返回码位，所以要先记下起点再取 [start, it) 这一段。
    std::vector<std::string> chars;
    try
    {
        auto it = word.begin();
        while (it != word.end())
        {
            const auto start = it;
            utf8::next(it, word.end());
            chars.emplace_back(start, it);
        }
    }
    catch (...)
    {
        return {};
    }

    std::string code;
    const auto take = [&](size_t index, size_t width) {
        const std::string &full = PreferredWubiCode(char_codes, chars[index]);
        if (full.empty())
            return false;
        // 多字词要求该位恰好取到 width 个字母。取不满说明码表里这个字的码太短，硬拼会
        // 得到一个短一位的 key——它能查得到、能上屏，但永远凑不满 has_complete_code()
        // 要求的 4 位。宁可让这一步失败，也不能把这样的码写进 wubi86。
        // 单字传 npos 表示「全取」，不适用这条约束。
        if (width != std::string::npos && full.size() < width)
            return false;
        code.append(full, 0, width);
        return true;
    };

    const size_t n = chars.size();
    if (n == 1)
    {
        if (!take(0, std::string::npos))
            return {};
        return code;
    }

    bool ok = false;
    if (n == 2)
    {
        ok = take(0, 2) && take(1, 2);
    }
    else if (n == 3)
    {
        ok = take(0, 1) && take(1, 1) && take(2, 2);
    }
    else
    {
        // 4 字以上取首、次、三、末——末字是最后一个字，不是第 4 个字。
        // 5~8 字词实测 100% 命中这条规则。
        ok = take(0, 1) && take(1, 1) && take(2, 1) && take(n - 1, 1);
    }
    return ok ? code : std::string{};
}

bool NormalizeFullPinyin(const std::string &input, quanpin::Segments &segments, std::string &normalized,
                         std::size_t expected_syllables)
{
    std::string source;
    std::istringstream stream(input);
    for (std::string part; stream >> part;)
    {
        if (!source.empty() && source.back() != '\'' && part.front() != '\'')
            source.push_back('\'');
        source += part;
    }
    std::transform(source.begin(), source.end(), source.begin(),
                   [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });

    if (source.empty() || source.front() == '\'' || source.back() == '\'' || source.find("''") != std::string::npos)
    {
        return false;
    }

    if (source.find('\'') != std::string::npos)
    {
        segments = quanpin::split_segments(source);
    }
    else
    {
        segments = quanpin::cut_one_piece_min_segments(source, true);
        if (segments.empty())
            return false;
        if (expected_syllables != 0 && segments.size() != expected_syllables)
        {
            const auto alternatives = quanpin::enumerate_complete_segmentations(quanpin::build_syllable_graph(source));
            const auto match = std::find_if(
                alternatives.begin(), alternatives.end(),
                [expected_syllables](const quanpin::Segments &cut) { return cut.size() == expected_syllables; });
            if (match != alternatives.end())
                segments = *match;
        }
    }

    const auto &valid = quanpin::intact_pinyin_set();
    if (segments.empty() || !std::all_of(segments.begin(), segments.end(), [&valid](const std::string &segment) {
            return !segment.empty() && valid.find(segment) != valid.end();
        }))
    {
        return false;
    }

    std::string without_delimiters = quanpin::join_segments(segments);
    without_delimiters.erase(std::remove(without_delimiters.begin(), without_delimiters.end(), '\''),
                             without_delimiters.end());
    std::string source_without_delimiters = source;
    source_without_delimiters.erase(
        std::remove(source_without_delimiters.begin(), source_without_delimiters.end(), '\''),
        source_without_delimiters.end());
    if (without_delimiters != source_without_delimiters)
        return false;

    // 查询会先把 xvan、lue 归一成 xuan、lve 再查库，导入的键也得落在同一种写法上，否则永远查不到。
    for (auto &segment : segments)
        segment = quanpin::canonical_umlaut_spelling(std::move(segment));
    normalized = quanpin::join_segments(segments);
    return true;
}

bool NormalizeAbbreviatedPinyin(const std::string &input, const std::vector<std::string> &characters,
                                const PinyinReadings &readings, quanpin::Segments &segments, std::string &normalized,
                                std::string &message, std::string *typed)
{
    segments.clear();
    normalized.clear();
    message.clear();
    if (typed != nullptr)
        typed->clear();
    if (characters.empty())
    {
        message = "词条不能为空";
        return false;
    }

    // 与 NormalizeFullPinyin 同样清洗：空格当音节分隔，统一小写。
    std::string source;
    std::istringstream stream(input);
    for (std::string part; stream >> part;)
    {
        if (!source.empty() && source.back() != '\'' && part.front() != '\'')
            source.push_back('\'');
        source += part;
    }
    std::transform(source.begin(), source.end(), source.begin(),
                   [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });

    const auto &valid = quanpin::intact_pinyin_set();
    const auto is_letter = [](char ch) { return ch >= 'a' && ch <= 'z'; };
    const bool malformed = source.empty() || source.front() == '\'' || source.back() == '\'' ||
                           source.find("''") != std::string::npos ||
                           !std::all_of(source.begin(), source.end(),
                                        [&](char ch) { return ch == '\'' || is_letter(ch); });
    if (malformed)
    {
        message = "编码只能由拼音字母组成，音节之间可以用 ' 或空格分开";
        return false;
    }

    // 写了分隔符就按分隔符切，每一段正好对应一个字。
    quanpin::Segments pieces;
    bool split_ok = true;
    if (source.find('\'') != std::string::npos)
        pieces = quanpin::split_segments(source);
    else
        split_ok = SplitPinyinSlots(source, characters.size(), pieces);
    if (!split_ok || pieces.size() != characters.size())
    {
        message = "编码要一字一段，每段是完整拼音或一个首字母（词 " + std::to_string(characters.size()) +
                  " 字，编码 " + std::to_string(pieces.size()) + " 段）";
        return false;
    }

    for (std::size_t i = 0; i < pieces.size(); ++i)
    {
        std::string syllable = pieces[i];
        // 单字母的一律按这个字的读音补：a、o、e 自己是音节，但写成一段时说的是这个字读音的首字母。
        if (syllable.size() == 1 || valid.count(syllable) == 0)
        {
            if (syllable.size() != 1)
            {
                message = "「" + syllable + "」不是完整拼音；简拼一次只写一个首字母";
                return false;
            }
            syllable.clear();
            for (const std::string &candidate : readings(characters[i], pieces[i][0]))
            {
                if (!candidate.empty() && candidate.front() == pieces[i][0])
                {
                    syllable = candidate;
                    break;
                }
            }
            if (syllable.empty())
            {
                message = "「" + characters[i] + "」没有以 " + pieces[i] + " 开头的读音，请改写全拼";
                return false;
            }
        }
        segments.push_back(quanpin::canonical_umlaut_spelling(std::move(syllable)));
    }
    normalized = quanpin::join_segments(segments);
    if (typed != nullptr)
        *typed = source;
    return true;
}

std::string BuildAbbreviatedPinyinPattern(const quanpin::Segments &segments)
{
    std::string pattern;
    for (std::size_t i = 0; i < segments.size(); ++i)
    {
        pattern += segments[i];
        // 单字母是简拼，% 吃掉这个音节剩下的字母；整段拼音后面只能接分隔符或结尾。
        if (segments[i].size() == 1 && i + 1 < segments.size())
            pattern += "%";
        pattern += i + 1 < segments.size() ? '\'' : '%';
    }
    return pattern;
}

bool ShouldSkipImportLine(const std::string &line, bool &in_yaml_header)
{
    const auto begin = line.find_first_not_of(" \t");
    if (begin == std::string::npos)
        return true;
    const auto end = line.find_last_not_of(" \t");
    const auto size = end - begin + 1;
    if (size == 3 && line.compare(begin, 3, "---") == 0)
    {
        in_yaml_header = true;
        return true;
    }
    if (size == 3 && line.compare(begin, 3, "...") == 0)
    {
        in_yaml_header = false;
        return true;
    }
    if (in_yaml_header)
        return true;
    return line[begin] == '#';
}

bool ParseCodedImportLine(const std::string &line, std::string &word, std::string &code, int &weight,
                          std::string &message, int default_weight)
{
    const auto trim = [](std::string value) {
        const auto begin = value.find_first_not_of(' ');
        if (begin == std::string::npos)
            return std::string{};
        const auto end = value.find_last_not_of(' ');
        return value.substr(begin, end - begin + 1);
    };

    std::vector<std::string> fields;
    std::string::size_type start = 0;
    for (;;)
    {
        const auto separator = line.find('\t', start);
        fields.push_back(trim(line.substr(start, separator == std::string::npos ? separator : separator - start)));
        if (separator == std::string::npos)
            break;
        start = separator + 1;
    }
    if (fields.size() != 2 && fields.size() != 3)
    {
        message = "格式错误，应为：词语<Tab>编码[<Tab>权重]";
        return false;
    }

    word = fields[0];
    code = fields[1];
    if (word.empty() || code.empty())
    {
        message = "词语和编码不能为空";
        return false;
    }
    if (fields.size() == 2)
    {
        weight = default_weight;
        return true;
    }

    const std::string &weight_text = fields[2];
    if (weight_text.empty() || weight_text.find('=') != std::string::npos)
    {
        weight = default_weight;
        return true;
    }
    if (!std::all_of(weight_text.begin(), weight_text.end(), [](unsigned char ch) { return std::isdigit(ch); }))
    {
        message = "权重必须是非负整数";
        return false;
    }
    try
    {
        weight = std::stoi(weight_text);
        return true;
    }
    catch (...)
    {
        message = "权重数值无效";
        return false;
    }
}

bool QuickPhraseFitsNamedPipe(const std::string &phrase)
{
    try
    {
        return string_to_wstring(phrase).size() <= FanyImePipeLimits::CandidateTextMaxLength;
    }
    catch (...)
    {
        return false;
    }
}

std::string NormalizeQuickPhraseText(const std::string &text)
{
    std::string normalized;
    normalized.reserve(text.size());
    for (size_t i = 0; i < text.size(); ++i)
    {
        if (text[i] != '\r')
        {
            normalized += text[i];
            continue;
        }
        normalized += '\n';
        if (i + 1 < text.size() && text[i + 1] == '\n')
            ++i;
    }
    return normalized;
}

std::string EscapeQuickPhraseField(const std::string &text)
{
    std::string escaped;
    escaped.reserve(text.size());
    for (char ch : NormalizeQuickPhraseText(text))
    {
        switch (ch)
        {
        case '\\':
            escaped += "\\\\";
            break;
        case '\t':
            escaped += "\\t";
            break;
        case '\n':
            escaped += "\\n";
            break;
        default:
            escaped += ch;
            break;
        }
    }
    return escaped;
}

std::string UnescapeQuickPhraseField(const std::string &text)
{
    std::string unescaped;
    unescaped.reserve(text.size());
    for (size_t i = 0; i < text.size(); ++i)
    {
        if (text[i] != '\\' || i + 1 >= text.size())
        {
            unescaped += text[i];
            continue;
        }
        switch (text[i + 1])
        {
        case 'n':
            unescaped += '\n';
            ++i;
            break;
        case 't':
            unescaped += '\t';
            ++i;
            break;
        case '\\':
            unescaped += '\\';
            ++i;
            break;
        default:
            unescaped += text[i];
            break;
        }
    }
    return unescaped;
}
} // namespace SettingsDictionary::Validation
