#include "wallet_gui/text_edit.hpp"

#include <cstring>

namespace q512::gui {
namespace {

int Len(const char* buf)
{
    return buf ? static_cast<int>(std::strlen(buf)) : 0;
}

void FilterDecimal(std::string& text)
{
    std::string out;
    out.reserve(text.size());
    bool seen_dot = false;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (c >= '0' && c <= '9') out.push_back(c);
        else if (c == '.' && !seen_dot) { out.push_back(c); seen_dot = true; }
        else if (c == '-' && out.empty()) out.push_back(c);
    }
    text.swap(out);
}

} // namespace

TextRange ClampTextRange(const char* buf, TextRange range)
{
    const int n = Len(buf);
    if (range.start < 0) range.start = 0;
    if (range.end < 0) range.end = 0;
    if (range.start > n) range.start = n;
    if (range.end > n) range.end = n;
    return range;
}

std::string CopyTextRange(const char* buf, TextRange range)
{
    if (!buf || !buf[0]) return {};
    range = ClampTextRange(buf, range);
    if (!TextRangeHasSelection(range)) return std::string(buf);
    return std::string(buf + TextRangeLo(range), buf + TextRangeHi(range));
}

std::string CutTextRange(char* buf, std::size_t buf_size, TextRange& range)
{
    (void)buf_size;
    if (!buf || !buf[0]) { range = {}; return {}; }
    range = ClampTextRange(buf, range);
    if (!TextRangeHasSelection(range)) {
        range.start = 0;
        range.end = Len(buf);
    }
    const std::string taken = CopyTextRange(buf, range);
    const int lo = TextRangeLo(range);
    const int hi = TextRangeHi(range);
    std::memmove(buf + lo, buf + hi, static_cast<std::size_t>(Len(buf) - hi) + 1);
    range.start = range.end = lo;
    return taken;
}

bool PasteTextRange(char* buf, std::size_t buf_size, TextRange& range,
                    const char* clipboard, bool decimal_only)
{
    if (!buf || buf_size < 2) return false;
    std::string paste = clipboard ? clipboard : "";
    // A text field never wants a trailing CR from a Windows clipboard.
    std::string cleaned;
    cleaned.reserve(paste.size());
    for (char c : paste) if (c != '\r') cleaned.push_back(c);
    paste.swap(cleaned);
    if (decimal_only) FilterDecimal(paste);
    if (paste.empty()) return false;

    range = ClampTextRange(buf, range);
    const int lo = TextRangeLo(range);
    const int hi = TextRangeHi(range);
    const int n = Len(buf);
    const int keep_tail = n - hi;
    const int capacity = static_cast<int>(buf_size - 1);
    int paste_n = static_cast<int>(paste.size());
    if (lo + paste_n + keep_tail > capacity) paste_n = capacity - lo - keep_tail;
    if (paste_n < 0) return false;

    if (paste_n != (hi - lo) && keep_tail > 0) {
        std::memmove(buf + lo + paste_n, buf + hi, static_cast<std::size_t>(keep_tail));
    }
    if (paste_n > 0) std::memcpy(buf + lo, paste.data(), static_cast<std::size_t>(paste_n));
    buf[lo + paste_n + keep_tail] = 0;
    range.start = range.end = lo + paste_n;
    return true;
}

bool SelectAllText(const char* buf, TextRange& range)
{
    const int n = Len(buf);
    range.start = 0;
    range.end = n;
    return n > 0;
}

} // namespace q512::gui
