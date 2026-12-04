// Buffer helpers for the right-click Cut/Copy/Paste/Select all menu.
#pragma once

#include <cstddef>
#include <string>

namespace q512::gui {

// Byte offsets into a UTF-8 C string. start == end means a caret and no selection.
struct TextRange
{
    int start{0};
    int end{0};
};

inline int TextRangeLo(TextRange r) { return r.start < r.end ? r.start : r.end; }
inline int TextRangeHi(TextRange r) { return r.start < r.end ? r.end : r.start; }
inline bool TextRangeHasSelection(TextRange r) { return r.start != r.end; }

// Clamp a range to [0, length]. Invalid ranges become a caret at the end.
TextRange ClampTextRange(const char* buf, TextRange range);

// Copy the selected bytes, or the whole field when there is no selection.
std::string CopyTextRange(const char* buf, TextRange range);

// Cut: same source as Copy, then delete those bytes from buf. Returns the
// copied text. No-op (empty result) when buf is empty.
std::string CutTextRange(char* buf, std::size_t buf_size, TextRange& range);

// Replace the selection (or insert at the caret) with clipboard. If decimal
// is set, only the characters 0-9 and '.' are kept (one leading '-' is also
// allowed so a signed amount can be pasted). Truncates to fit buf_size.
// Moves the caret to the end of the pasted text.
bool PasteTextRange(char* buf, std::size_t buf_size, TextRange& range,
                    const char* clipboard, bool decimal_only);

// Select the whole field. Returns false when it is empty.
bool SelectAllText(const char* buf, TextRange& range);

} // namespace q512::gui
